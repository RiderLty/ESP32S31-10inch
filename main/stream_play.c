/*
 * Streaming playback, see stream_play.h and docs/stream_protocol.md.
 *
 * Synchronisation is two monotonic counters:
 *   s_head  frames committed by the producer (protocol task)
 *   s_tail  frames released by the consumer (stream task)
 * Slot i lives at pool + (i % slots) * SLOT_BYTES.  Each counter has exactly
 * one writer, so no lock is needed, only ordering (__atomic acquire/release).
 */
#include "stream_play.h"

#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_log.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"

#include "display_port.h"
#include "frame_decode.h"
#include "screen_proto.h"

static const char *TAG = "stream";

#define SLOT_BYTES          (384 * 1024)  /* biggest accepted JPEG */
#define MAX_SLOTS           128
#define DEFAULT_PREBUFFER   30
#define DEFAULT_INTERVAL_US 33333         /* 30 fps */
#define STALL_US            (3 * 1000 * 1000)
#define STATS_US            (5 * 1000 * 1000)
#define CREDIT_WAIT_MS      2000          /* only if the host ignores its credits */

static uint8_t *s_pool;
static uint32_t s_slots;
static uint32_t s_slot_len[MAX_SLOTS];

static uint32_t s_head;                   /* written by the producer only */
static uint32_t s_tail;                   /* written by the consumer only */
static uint32_t s_rejected;               /* written by the producer only */

static volatile bool s_active;
static volatile bool s_ending;
static volatile bool s_stop;
static volatile bool s_task_running;
static TaskHandle_t s_task;

static uint32_t s_interval_us;
static uint32_t s_prebuffer;

/* Producer side statistics */
static uint16_t s_expected_seq;
static uint32_t s_lost;
static volatile int64_t s_last_rx_us;

/* Consumer side statistics */
typedef struct {
    uint32_t shown;
    uint32_t bad;
    uint32_t underruns;
    uint32_t period_shown;
    int64_t period_start;
    int64_t dec_sum_us;
    int64_t dec_max_us;
    uint32_t dec_count;
} stream_stats_t;

static stream_stats_t s_st;

static inline uint32_t load_acq(const uint32_t *p)
{
    return __atomic_load_n(p, __ATOMIC_ACQUIRE);
}

static inline void store_rel(uint32_t *p, uint32_t v)
{
    __atomic_store_n(p, v, __ATOMIC_RELEASE);
}

static uint32_t buffered(void)
{
    return load_acq(&s_head) - load_acq(&s_tail);
}

static void send_credit(void)
{
    screen_reply("CR %u %u\n", (unsigned)(load_acq(&s_tail) + load_acq(&s_rejected)), (unsigned)s_slots);
}

void stream_init(uint8_t *pool, size_t pool_size)
{
    s_pool = pool;
    s_slots = (uint32_t)(pool_size / SLOT_BYTES);
    if (s_slots > MAX_SLOTS) {
        s_slots = MAX_SLOTS;
    }
    ESP_LOGI(TAG, "%u slots x %u KB", (unsigned)s_slots, (unsigned)(SLOT_BYTES / 1024));
}

bool stream_active(void)
{
    return s_active;
}

uint32_t stream_max_frame_len(void)
{
    return SLOT_BYTES;
}

/* ------------------------------------------------------------------------- */
/* Consumer                                                                  */
/* ------------------------------------------------------------------------- */

static void sleep_until(int64_t t_us)
{
    for (;;) {
        esp_task_wdt_reset();
        int64_t left = t_us - esp_timer_get_time();
        if (left <= 0 || s_stop) {
            return;
        }
        if (left >= 2000) {
            uint32_t ms = (uint32_t)(left / 1000) - 1;
            /* Keep feeding the task WDT even for a GIF frame with a very long
             * delay; do not sleep for the whole delay in one call. */
            if (ms > 1000) {
                ms = 1000;
            }
            vTaskDelay(pdMS_TO_TICKS(ms));
        } else {
            taskYIELD();
        }
    }
}

static void stats_tick(int64_t now, bool force)
{
    int64_t span = now - s_st.period_start;
    if (!force && span < STATS_US) {
        return;
    }
    unsigned fps_x10 = span > 0 ? (unsigned)((int64_t)s_st.period_shown * 10000000 / span) : 0;
    unsigned dec_avg = s_st.dec_count ? (unsigned)(s_st.dec_sum_us / s_st.dec_count) : 0;
    screen_reply("EVT sstats fps=%u.%u buffered=%u underruns=%u rx=%u shown=%u bad=%u lost=%u dec_avg_us=%u dec_max_us=%u\n",
                 fps_x10 / 10, fps_x10 % 10, (unsigned)buffered(), (unsigned)s_st.underruns,
                 (unsigned)load_acq(&s_head), (unsigned)s_st.shown, (unsigned)(s_st.bad + load_acq(&s_rejected)),
                 (unsigned)s_lost, dec_avg, (unsigned)s_st.dec_max_us);
    s_st.period_start = now;
    s_st.period_shown = 0;
    s_st.dec_sum_us = 0;
    s_st.dec_max_us = 0;
    s_st.dec_count = 0;
}

static void stream_task(void *arg)
{
    (void)arg;
    const display_canvas_t *c = display_canvas();
    bool filling = true;          /* (re)buffering before playback */
    bool stall_reported = false;
    int64_t next = 0;

    /* If JPEG decode / display present deadlocks, stop feeding the task WDT so
     * CONFIG_ESP_TASK_WDT_PANIC reboots the whole board instead of freezing
     * forever on the last frame. */
    esp_task_wdt_add(NULL);

    memset(&s_st, 0, sizeof(s_st));
    s_st.period_start = esp_timer_get_time();

    while (!s_stop) {
        esp_task_wdt_reset();
        int64_t now = esp_timer_get_time();
        uint32_t avail = buffered();
        stats_tick(now, false);

        if (filling) {
            uint32_t need = s_prebuffer;
            if (avail >= need || (s_ending && avail > 0)) {
                filling = false;
                stall_reported = false;
                next = now;
                ESP_LOGI(TAG, "playing, %u frames buffered", (unsigned)avail);
            } else if (s_ending) {
                break;  /* nothing left to play */
            } else {
                if (avail == 0 && !stall_reported && now - s_last_rx_us > STALL_US) {
                    screen_reply("EVT stall\n");
                    stall_reported = true;
                }
                ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(20));
                continue;
            }
        }

        if (avail == 0) {
            if (s_ending) {
                break;
            }
            s_st.underruns++;
            filling = true;
            screen_reply("EVT underrun buffered=0\n");
            continue;
        }

        uint32_t tail = load_acq(&s_tail);
        uint32_t idx = tail % s_slots;
        uint8_t *back = display_back_buffer(100);

        int64_t t0 = esp_timer_get_time();
        dec_path_t path = frame_decode(s_pool + (size_t)idx * SLOT_BYTES, s_slot_len[idx], back ? back : c->fb);
        int64_t dec_us = esp_timer_get_time() - t0;

        /* The JPEG is no longer needed: hand the slot back to the host. */
        store_rel(&s_tail, tail + 1);
        send_credit();

        if (path == DEC_FAIL) {
            s_st.bad++;
            continue;
        }
        s_st.dec_sum_us += dec_us;
        s_st.dec_count++;
        if (dec_us > s_st.dec_max_us) {
            s_st.dec_max_us = dec_us;
        }

        sleep_until(next);
        if (s_stop) {
            break;
        }
        if (back) {
            display_present();
        } else {
            display_flush_region(0, 0, (int)c->width, (int)c->height);
        }
        s_st.shown++;
        s_st.period_shown++;

        /* Fixed cadence on the board clock.  Latency does not matter, so a
         * late frame just shifts the schedule instead of being skipped. */
        next += s_interval_us;
        now = esp_timer_get_time();
        if (now - next > (int64_t)s_interval_us * 2) {
            next = now;
        }
    }

    bool finished = !s_stop;
    stats_tick(esp_timer_get_time(), true);
    if (finished) {
        screen_reply("EVT stream_done\n");
    }
    ESP_LOGI(TAG, "stream task exit (%s), shown %u", finished ? "done" : "stopped", (unsigned)s_st.shown);
    s_active = false;
    s_task = NULL;
    s_task_running = false;
    esp_task_wdt_delete(NULL);
    vTaskDelete(NULL);
}

/* ------------------------------------------------------------------------- */
/* Control                                                                   */
/* ------------------------------------------------------------------------- */

void stream_stop(void)
{
    s_active = false;
    if (!s_task_running) {
        return;
    }
    s_stop = true;
    if (s_task) {
        xTaskNotifyGive(s_task);
    }
    while (s_task_running) {
        vTaskDelay(pdMS_TO_TICKS(5));
    }
}

void stream_start(uint16_t seq, uint32_t frame_interval_us, uint16_t prebuffer_frames)
{
    stream_stop();

    s_interval_us = frame_interval_us ? frame_interval_us : DEFAULT_INTERVAL_US;
    s_prebuffer = prebuffer_frames ? prebuffer_frames : DEFAULT_PREBUFFER;
    if (s_prebuffer > s_slots) {
        s_prebuffer = s_slots;
    }
    store_rel(&s_head, 0);
    store_rel(&s_tail, 0);
    store_rel(&s_rejected, 0);
    s_expected_seq = 0;
    s_lost = 0;
    s_last_rx_us = esp_timer_get_time();
    s_ending = false;
    s_stop = false;
    s_active = true;
    s_task_running = true;

    /* Core 0, like the pool player: buffer swaps are released one frame
     * earlier on the display ISR's core (see display_present()). */
    if (xTaskCreatePinnedToCore(stream_task, "stream", 6144, NULL, 6, &s_task, 0) != pdPASS) {
        s_active = false;
        s_task_running = false;
        ESP_LOGE(TAG, "no memory for the stream task");
        screen_reply("EVT error stream_task\n");
        return;
    }
    ESP_LOGI(TAG, "start: %u us/frame, prebuffer %u", (unsigned)s_interval_us, (unsigned)s_prebuffer);
    screen_reply("OK 6 %u slots=%u slot_bytes=%u\n", seq, (unsigned)s_slots, (unsigned)SLOT_BYTES);
    send_credit();
}

void stream_end(void)
{
    if (s_active) {
        s_ending = true;
        if (s_task) {
            xTaskNotifyGive(s_task);
        }
    }
}

/* ------------------------------------------------------------------------- */
/* Producer                                                                  */
/* ------------------------------------------------------------------------- */

uint8_t *stream_frame_begin(uint32_t len)
{
    if (!s_active || s_ending || len == 0 || len > SLOT_BYTES) {
        return NULL;
    }
    /* With credits respected there is always a free slot; waiting here only
     * covers a misbehaving host (and risks USB RX drops, hence the warning). */
    int waited = 0;
    while (load_acq(&s_head) - load_acq(&s_tail) >= s_slots) {
        if (!s_active || waited >= CREDIT_WAIT_MS) {
            ESP_LOGW(TAG, "host ignored its credits, dropping a frame");
            return NULL;
        }
        vTaskDelay(1);
        waited++;
    }
    return s_pool + (size_t)(load_acq(&s_head) % s_slots) * SLOT_BYTES;
}

static void note_seq(uint16_t seq)
{
    if (seq != s_expected_seq) {
        s_lost += (uint16_t)(seq - s_expected_seq);
    }
    s_expected_seq = (uint16_t)(seq + 1);
    s_last_rx_us = esp_timer_get_time();
}

void stream_frame_commit(uint16_t seq, uint32_t len)
{
    uint32_t head = load_acq(&s_head);
    s_slot_len[head % s_slots] = len;
    note_seq(seq);
    store_rel(&s_head, head + 1);   /* publishes the slot (release) */
    if (s_task) {
        xTaskNotifyGive(s_task);
    }
}

void stream_frame_reject(uint16_t seq)
{
    if (!s_active) {
        return;
    }
    note_seq(seq);
    store_rel(&s_rejected, load_acq(&s_rejected) + 1);
    send_credit();
}
