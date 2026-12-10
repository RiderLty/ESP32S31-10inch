/*
 * Serial screen: JPEG frame pool in PSRAM + local playback.
 *
 * The host uploads JPEG frames with a per-frame delay, then asks the board to
 * play them.  Playback uses absolute deadlines, so the animation timing is
 * independent of USB throughput and jitter.
 *
 * Playback pipeline (double buffered display):
 *   - frame N is on screen while frame N+1 is decoded into the back buffer
 *     (ESP32-P4 hardware JPEG decoder, software esp_jpeg as fallback);
 *   - at frame N+1's deadline the back buffer is presented; the swap happens
 *     at the next frame boundary of the DPI scan-out, so no scan line is ever
 *     visible.
 *
 * Replies ("OK\n", "EVT ...\n") go back over the USB CDC protocol channel.
 */
#include "screen_proto.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"

#include "display_port.h"
#include "frame_decode.h"
#include "image_rx.h"
#include "stream_play.h"
#include "usb_cdc.h"

static const char *TAG = "screen";

#define POOL_SIZE        (24 * 1024 * 1024)
#define MAX_FRAMES       512
#define FRAME_MAGIC      "P4SC"

/* If playback falls further behind than this, restart the schedule instead
 * of fast-forwarding through frames. */
#define RESYNC_US        (200 * 1000)

enum {
    MSG_FRM = 1,
    MSG_PLAY = 2,
    MSG_STOP = 3,
    MSG_CLEAR = 4,
    MSG_RESET = 5,
    MSG_STREAM_START = 6,
    MSG_SFRM = 7,
    MSG_STREAM_END = 8,
};

typedef struct {
    uint32_t offset;
    uint32_t size;
    uint16_t delay_ms;
} frame_t;

static uint8_t *s_pool;
static size_t s_pool_used;
static frame_t s_frames[MAX_FRAMES];
static int s_frame_count;
static volatile bool s_playing;
static volatile bool s_stop_request;
static SemaphoreHandle_t s_reply_lock;

static const display_canvas_t *canvas(void)
{
    return display_canvas();
}

/* ------------------------------------------------------------------------- */
/* Replies to the host (USB CDC)                                             */
/* ------------------------------------------------------------------------- */

void screen_reply(const char *fmt, ...)
{
    char line[192];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    if (n <= 0) {
        return;
    }
    if (n >= (int)sizeof(line)) {
        n = sizeof(line) - 1;
    }
    xSemaphoreTake(s_reply_lock, portMAX_DELAY);
    usb_cdc_write(line, (size_t)n);
    xSemaphoreGive(s_reply_lock);
}

/* ------------------------------------------------------------------------- */
/* Player                                                                    */
/* ------------------------------------------------------------------------- */

typedef struct {
    int frames;
    int late;               /* frames presented after their deadline */
    int64_t dec_sum_us;
    int64_t dec_max_us;
    int64_t wait_sum_us;    /* waiting for the back buffer to be released */
    int64_t t_start;
    dec_path_t path;
} play_stats_t;

static void stats_report(play_stats_t *st, int loop)
{
    if (st->frames == 0) {
        return;
    }
    int64_t span = esp_timer_get_time() - st->t_start;
    unsigned fps_x10 = span > 0 ? (unsigned)((int64_t)st->frames * 10000000 / span) : 0;
    ESP_LOGI(TAG, "loop %d: %d frames, %u.%u fps, decode avg %u us max %u us (%s), buf wait avg %u us, late %d",
             loop, st->frames, fps_x10 / 10, fps_x10 % 10,
             (unsigned)(st->dec_sum_us / st->frames), (unsigned)st->dec_max_us, frame_decode_path_name(st->path),
             (unsigned)(st->wait_sum_us / st->frames), st->late);
    screen_reply("EVT stats loop=%d frames=%d fps=%u.%u dec_avg_us=%u dec_max_us=%u path=%s wait_avg_us=%u late=%d\n",
          loop, st->frames, fps_x10 / 10, fps_x10 % 10,
          (unsigned)(st->dec_sum_us / st->frames), (unsigned)st->dec_max_us, frame_decode_path_name(st->path),
          (unsigned)(st->wait_sum_us / st->frames), st->late);
    memset(st, 0, sizeof(*st));
    st->t_start = esp_timer_get_time();
}

static void sleep_until(int64_t t_us)
{
    for (;;) {
        int64_t left = t_us - esp_timer_get_time();
        if (left <= 0 || s_stop_request) {
            return;
        }
        if (left >= 2000) {
            /* Sleep to ~1 ms before the deadline, then spin on yields. */
            vTaskDelay(pdMS_TO_TICKS((uint32_t)(left / 1000) - 1));
        } else {
            taskYIELD();
        }
    }
}

static void play_task(void *arg)
{
    const display_canvas_t *c = canvas();
    int loops = (int)(intptr_t)arg;
    int done = 0;
    play_stats_t st = { 0 };

    /* Frame i is due at t0 + sum(delay[0..i-1]); the schedule runs across
     * loop boundaries so a looping GIF has no hiccup at the wrap. */
    int64_t t0 = esp_timer_get_time();
    int64_t due = 0;
    st.t_start = t0;

    while (!s_stop_request && (loops == 0 || done < loops)) {
        for (int i = 0; i < s_frame_count && !s_stop_request; i++) {
            const frame_t *f = &s_frames[i];

            int64_t tw = esp_timer_get_time();
            uint8_t *back = display_back_buffer(100);
            int64_t td = esp_timer_get_time();
            dec_path_t path = frame_decode(s_pool + f->offset, f->size, back ? back : c->fb);
            int64_t dec_us = esp_timer_get_time() - td;

            st.frames++;
            st.wait_sum_us += td - tw;
            st.dec_sum_us += dec_us;
            if (dec_us > st.dec_max_us) {
                st.dec_max_us = dec_us;
            }
            st.path = path;

            int64_t deadline = t0 + due;
            int64_t now = esp_timer_get_time();
            if (now - deadline > RESYNC_US) {
                /* Far behind (e.g. a very slow decode): restart the clock. */
                t0 = now - due;
                deadline = now;
            }
            if (now > deadline) {
                st.late++;
            }
            sleep_until(deadline);

            if (path != DEC_FAIL) {
                if (back) {
                    display_present();
                } else {
                    display_flush_region(0, 0, (int)c->width, (int)c->height);
                }
            }
            due += (int64_t)f->delay_ms * 1000;
        }
        done++;
        stats_report(&st, done);
    }

    s_playing = false;
    screen_reply("EVT done\n");
    vTaskDelete(NULL);
}

static void stop_play(void)
{
    if (!s_playing) {
        return;
    }
    s_stop_request = true;
    while (s_playing) {
        vTaskDelay(pdMS_TO_TICKS(5));
    }
}

static void start_play(uint16_t loops)
{
    if (s_frame_count == 0) {
        screen_reply("EVT empty\n");
        return;
    }
    stop_play();
    s_stop_request = false;
    s_playing = true;
    /* Same core as display_init() (app_main, core 0): buffer swaps are then
     * released one frame earlier (see display_present()). */
    xTaskCreatePinnedToCore(play_task, "play", 6144, (void *)(intptr_t)loops, 6, NULL, 0);
}

/* ------------------------------------------------------------------------- */
/* Parser                                                                    */
/* ------------------------------------------------------------------------- */

static void read_exact(uint8_t *buf, size_t len)
{
    size_t got = 0;
    while (got < len) {
        int n = transport_read_raw(buf + got, len - got);
        if (n > 0) {
            got += (size_t)n;
        } else {
            vTaskDelay(1);
        }
    }
}

/* Skip a payload we do not keep, so the byte stream stays in sync. */
static void drain(uint32_t len)
{
    uint8_t skip[256];
    while (len) {
        uint32_t chunk = len > sizeof(skip) ? sizeof(skip) : len;
        read_exact(skip, chunk);
        len -= chunk;
    }
}

static void handle_frame(uint32_t len)
{
    if (len < 2) {
        return;
    }
    uint32_t jpg_len = len - 2;
    uint8_t hdr[2];
    read_exact(hdr, sizeof(hdr));
    uint16_t delay_ms = (uint16_t)(hdr[0] | (hdr[1] << 8));

    if (s_frame_count >= MAX_FRAMES || s_pool_used + jpg_len > POOL_SIZE) {
        ESP_LOGW(TAG, "frame pool full (%d frames, %u bytes)", s_frame_count, (unsigned)s_pool_used);
        drain(jpg_len);
        return;
    }

    uint8_t *dst = s_pool + s_pool_used;
    read_exact(dst, jpg_len);
    s_frames[s_frame_count].offset = (uint32_t)s_pool_used;
    s_frames[s_frame_count].size = jpg_len;
    s_frames[s_frame_count].delay_ms = delay_ms;
    s_frame_count++;
    /* Keep every frame 64-byte aligned (cheap, and friendly to the DMA). */
    s_pool_used = (s_pool_used + jpg_len + 63) & ~(size_t)63;
}

static void handle_stream_frame(uint16_t seq, uint32_t len)
{
    uint8_t *slot = stream_frame_begin(len);
    if (slot == NULL) {
        drain(len);
        stream_frame_reject(seq);
        return;
    }
    read_exact(slot, len);
    stream_frame_commit(seq, len);
}

/* Frame pool mode and stream mode share the PSRAM pool: entering one ends
 * the other. */
static void stop_all(void)
{
    stop_play();
    stream_stop();
}

static void clear_screen(void)
{
    const display_canvas_t *c = canvas();
    uint8_t *back = display_back_buffer(100);
    if (back) {
        memset(back, 0, c->bytes);
        display_present();
    } else {
        memset(c->fb, 0, c->bytes);
        display_flush_region(0, 0, (int)c->width, (int)c->height);
    }
}

static void proto_task(void *arg)
{
    (void)arg;
    char win[4] = { 0 };
    for (;;) {
        uint8_t b;
        int n = transport_read_raw(&b, 1);
        if (n != 1) {
            vTaskDelay(1);
            continue;
        }
        memmove(win, win + 1, 3);
        win[3] = (char)b;
        if (memcmp(win, FRAME_MAGIC, 4) != 0) {
            continue;
        }
        memset(win, 0, sizeof(win));

        uint8_t hdr[7];
        read_exact(hdr, sizeof(hdr));
        uint8_t type = hdr[0];
        uint16_t seq = (uint16_t)(hdr[1] | (hdr[2] << 8));
        uint32_t len = (uint32_t)hdr[3] | ((uint32_t)hdr[4] << 8) | ((uint32_t)hdr[5] << 16) | ((uint32_t)hdr[6] << 24);

        switch (type) {
        case MSG_SFRM:
            handle_stream_frame(seq, len);
            continue;   /* flow control is the CR line, no OK per frame */
        case MSG_STREAM_START: {
            uint8_t p[6] = { 0 };
            read_exact(p, len < sizeof(p) ? len : sizeof(p));
            if (len > sizeof(p)) {
                drain(len - sizeof(p));
            }
            uint32_t interval_us = (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
            uint16_t prebuffer = (uint16_t)(p[4] | (p[5] << 8));
            stop_play();
            s_frame_count = 0;   /* the stream overwrites the pool */
            s_pool_used = 0;
            stream_start(seq, interval_us, prebuffer);
            continue;   /* stream_start() sent its own OK + CR */
        }
        case MSG_STREAM_END:
            stream_end();
            break;
        case MSG_FRM:
            if (stream_active()) {
                stream_stop();
            }
            handle_frame(len);
            break;
        case MSG_PLAY: {
            uint8_t p[2] = { 0, 0 };
            if (len >= 2) {
                read_exact(p, 2);
            }
            uint16_t loops = (uint16_t)(p[0] | (p[1] << 8));
            stream_stop();
            start_play(loops);
            break;
        }
        case MSG_STOP:
            stop_all();
            break;
        case MSG_CLEAR:
            stop_all();
            clear_screen();
            break;
        case MSG_RESET:
            /* Forget all uploaded frames (send before uploading a new GIF). */
            stop_all();
            s_frame_count = 0;
            s_pool_used = 0;
            break;
        default:
            break;
        }

        ESP_LOGI(TAG, "msg type=%u seq=%u len=%u frames=%d", type, seq, (unsigned)len, s_frame_count);
        screen_reply("OK %u %u frames=%d free=%u\n", type, seq, s_frame_count, (unsigned)(POOL_SIZE - s_pool_used));
    }
}

void screen_proto_start(void)
{
    s_reply_lock = xSemaphoreCreateMutex();

    frame_decode_init();

    s_pool = heap_caps_aligned_alloc(64, POOL_SIZE, MALLOC_CAP_SPIRAM);
    if (s_pool == NULL || s_reply_lock == NULL) {
        ESP_LOGE(TAG, "no PSRAM for the frame pool");
        return;
    }
    ESP_LOGI(TAG, "JPEG frame pool: %u MB in PSRAM @%p, %u B PSRAM left", (unsigned)(POOL_SIZE / (1024 * 1024)), s_pool,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));

    stream_init(s_pool, POOL_SIZE);
    xTaskCreate(proto_task, "proto", 6144, NULL, 5, NULL);
}

size_t screen_pool_free(void)
{
    return POOL_SIZE - s_pool_used;
}
