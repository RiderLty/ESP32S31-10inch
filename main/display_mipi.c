/*
 * ESP32-P4 MIPI-DSI port (JD9365DA-H3, 2 data lanes).
 *
 * This is the only ESP32 variant that can drive the 10.1" JD9365 panel
 * directly: the panel accepts MIPI-DSI only (JD9365D datasheet, chapter 7),
 * and of the whole ESP32 family only ESP32-P4 has a DSI host + D-PHY.
 */
#include "soc/soc_caps.h"

#if SOC_MIPI_DSI_SUPPORTED

#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "board_config.h"
#include "backlight.h"
#include "display_port.h"
#include "esp_lcd_jd9365.h"

#include "esp_cache.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_ldo_regulator.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_log.h"

static const char *TAG = "lcd_mipi";

static esp_lcd_panel_handle_t s_panel;
static esp_lcd_dsi_bus_handle_t s_dsi_bus;
static esp_lcd_panel_io_handle_t s_dbi_io;
static display_canvas_t s_canvas;
static SemaphoreHandle_t s_vsync_sem;

/* Double buffering state (LCD_DPI_DIRECT_FB && LCD_DPI_NUM_FBS == 2). */
static uint8_t *s_fbs[2];
static int s_front;                       /* index of the buffer handed to the DPI */
static bool s_double;
static SemaphoreHandle_t s_fb_done_sem;
static volatile uint32_t s_fb_done_count; /* DMA finished fetching one whole frame */
static uint32_t s_release_at;             /* s_fb_done_count value that frees the back buffer */
static int s_isr_core;                    /* core the DPI interrupts were allocated on */

static bool IRAM_ATTR on_vsync(esp_lcd_panel_handle_t panel, esp_lcd_dpi_panel_event_data_t *edata, void *user_ctx)
{
    BaseType_t high_task_woken = pdFALSE;
    if (s_vsync_sem) {
        xSemaphoreGiveFromISR(s_vsync_sem, &high_task_woken);
    }
    return high_task_woken == pdTRUE;
}

/* Called from the DPI DMA "whole frame fetched" ISR, right after the driver
 * re-armed the DMA with the frame buffer selected by draw_bitmap().  This is
 * where a buffer swap actually takes effect. */
static bool IRAM_ATTR on_fb_complete(esp_lcd_panel_handle_t panel, esp_lcd_dpi_panel_event_data_t *edata, void *user_ctx)
{
    BaseType_t high_task_woken = pdFALSE;
    s_fb_done_count++;
    if (s_fb_done_sem) {
        xSemaphoreGiveFromISR(s_fb_done_sem, &high_task_woken);
    }
    return high_task_woken == pdTRUE;
}

uint8_t *display_back_buffer(uint32_t timeout_ms)
{
    if (!s_double) {
        return NULL;
    }
    TickType_t start = xTaskGetTickCount();
    TickType_t limit = pdMS_TO_TICKS(timeout_ms);
    while ((int32_t)(s_fb_done_count - s_release_at) < 0) {
        TickType_t spent = xTaskGetTickCount() - start;
        if (spent >= limit || xSemaphoreTake(s_fb_done_sem, limit - spent) != pdTRUE) {
            if ((int32_t)(s_fb_done_count - s_release_at) >= 0) {
                break;
            }
            return NULL;
        }
    }
    return s_fbs[s_front ^ 1];
}

esp_err_t display_present(void)
{
    if (!s_double) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    uint8_t *back = s_fbs[s_front ^ 1];
    /* For a buffer owned by the DPI driver this only writes back the cache and
     * selects it; the DMA picks it up when it restarts for the next frame. */
    ESP_RETURN_ON_ERROR(esp_lcd_panel_draw_bitmap(s_panel, 0, 0, LCD_H_RES, LCD_V_RES, back), TAG, "swap");
    /* The swap is live after the next frame-complete ISR.  On the ISR's own
     * core that ISR cannot be half way (it either ran completely before the
     * buffer was selected, or runs after it), so one more event is enough.
     * From the other core an ISR may already be in flight and have re-armed
     * the DMA with the old buffer: only the second event is safe there. */
    s_release_at = s_fb_done_count + ((xPortGetCoreID() == s_isr_core) ? 1 : 2);
    s_front ^= 1;
    s_canvas.fb = s_fbs[s_front];
    return ESP_OK;
}

esp_err_t display_wait_vsync(uint32_t timeout_ms)
{
    if (s_vsync_sem == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    /* Drop a stale token from a previous frame, then wait for the next one. */
    xSemaphoreTake(s_vsync_sem, 0);
    return xSemaphoreTake(s_vsync_sem, pdMS_TO_TICKS(timeout_ms)) == pdTRUE ? ESP_OK : ESP_ERR_TIMEOUT;
}

const char *display_name(void)
{
    return "ESP32-P4 MIPI-DSI (JD9365, 2-lane)";
}

esp_err_t display_backlight_set(uint8_t percent)
{
    return backlight_set(percent);
}

/* JD9365 DCS commands used for the panel's own backlight.  They are separate
 * from the vendor init table: 51h/53h/55h inside that table live in page 0x02
 * (manufacturer register space), while these are the standard DCS commands in
 * page 0.  WRCTRLD bit2 (BL) cuts the module's backlight circuit outright. */
#define JD_DCS_WRDISBV  0x51
#define JD_DCS_WRCTRLD  0x53

static esp_err_t panel_backlight(bool on)
{
    if (s_dbi_io == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (on) {
        ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(s_dbi_io, JD_DCS_WRDISBV,
                                                      (uint8_t[]) { LCD_PANEL_BL_LEVEL }, 1),
                            TAG, "panel brightness");
        return esp_lcd_panel_io_tx_param(s_dbi_io, JD_DCS_WRCTRLD,
                                         (uint8_t[]) { LCD_PANEL_BL_ON_VALUE }, 1);
    }
    return esp_lcd_panel_io_tx_param(s_dbi_io, JD_DCS_WRCTRLD,
                                     (uint8_t[]) { LCD_PANEL_BL_OFF_VALUE }, 1);
}

esp_err_t display_standby(bool standby)
{
    if (s_panel == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    if (standby) {
        /* Leave a black frame in both buffers so DISPON on wake never flashes
         * the old picture, then cut the backlight and blank the LCD. */
        if (s_canvas.fb != NULL) {
            if (s_double) {
                memset(s_fbs[0], 0, s_canvas.bytes);
                memset(s_fbs[1], 0, s_canvas.bytes);
                ESP_RETURN_ON_ERROR(esp_cache_msync(s_fbs[0], s_canvas.bytes,
                                                    ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED),
                                    TAG, "sync fb0");
                ESP_RETURN_ON_ERROR(esp_cache_msync(s_fbs[1], s_canvas.bytes,
                                                    ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED),
                                    TAG, "sync fb1");
            } else {
                memset(s_canvas.fb, 0, s_canvas.bytes);
                ESP_RETURN_ON_ERROR(esp_cache_msync(s_canvas.fb, s_canvas.bytes,
                                                    ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED),
                                    TAG, "sync fb");
            }
        }
        esp_err_t bl = panel_backlight(false);
        if (bl != ESP_OK) {
            ESP_LOGW(TAG, "panel backlight off failed: %s", esp_err_to_name(bl));
        }
        return esp_lcd_panel_disp_on_off(s_panel, false);
    }

    ESP_RETURN_ON_ERROR(esp_lcd_panel_disp_on_off(s_panel, true), TAG, "DISPON");
    return panel_backlight(true);
}

/* VDD_MIPI_DPHY must be 2.5 V; on P4 it is normally fed by the internal LDO. */
static esp_err_t dsi_phy_power_on(void)
{
    esp_ldo_channel_handle_t ldo = NULL;
    esp_ldo_channel_config_t cfg = {
        .chan_id = LCD_DSI_LDO_CHAN,
        .voltage_mv = LCD_DSI_LDO_MV,
    };
    ESP_RETURN_ON_ERROR(esp_ldo_acquire_channel(&cfg, &ldo), TAG, "acquire LDO%d", LCD_DSI_LDO_CHAN);
    ESP_LOGI(TAG, "MIPI-DSI PHY powered from LDO%d @ %d mV", LCD_DSI_LDO_CHAN, LCD_DSI_LDO_MV);
    return ESP_OK;
}

esp_err_t display_init(void)
{
    ESP_RETURN_ON_ERROR(backlight_init(), TAG, "backlight init");
    ESP_RETURN_ON_ERROR(display_backlight_set(0), TAG, "backlight off");
    ESP_RETURN_ON_ERROR(dsi_phy_power_on(), TAG, "DSI PHY power");

    esp_lcd_dsi_bus_config_t bus_cfg = {
        .bus_id = 0,
        .num_data_lanes = LCD_DSI_LANE_NUM,
        .phy_clk_src = 0,
        .lane_bit_rate_mbps = LCD_DSI_LANE_MBPS,
        /* Keep the clock lane in HS: some panels lose lock if it drops to LP
         * during blanking and then show a rolling/torn picture. */
        .flags.clock_lane_force_hs = 1,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_dsi_bus(&bus_cfg, &s_dsi_bus), TAG, "new dsi bus");
    ESP_LOGI(TAG, "DSI bus: %d lanes @ %d Mbps", LCD_DSI_LANE_NUM, LCD_DSI_LANE_MBPS);

    esp_lcd_dbi_io_config_t dbi_cfg = {
        .virtual_channel = 0,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_dbi(s_dsi_bus, &dbi_cfg, &s_dbi_io), TAG, "new dbi io");

    /* Verified configuration for this panel: RGB565 in AND out.  The JD9365
     * COLMOD documentation suggests 24 bpp, but on this module the bridge
     * only produces a stable picture when the DSI stream is 16 bpp; 24 bpp
     * underruns the bridge and the panel shows noise. */
    esp_lcd_dpi_panel_config_t dpi_cfg = {
        .dpi_clk_src = MIPI_DSI_DPI_CLK_SRC_DEFAULT,
        .dpi_clock_freq_mhz = LCD_RGB_PCLK_HZ / 1000000,
        .virtual_channel = 0,
        .in_color_format = LCD_COLOR_FMT_RGB565,
        .out_color_format = LCD_COLOR_FMT_RGB565,
#if LCD_DPI_DIRECT_FB
        .num_fbs = LCD_DPI_NUM_FBS,
#else
        .num_fbs = 1,
#endif
        .video_timing = {
            .h_size = LCD_H_RES,
            .v_size = LCD_V_RES,
            .hsync_back_porch = LCD_HSYNC_BACK,
            .hsync_pulse_width = LCD_HSYNC_PULSE,
            .hsync_front_porch = LCD_HSYNC_FRONT,
            .vsync_back_porch = LCD_VSYNC_BACK,
            .vsync_pulse_width = LCD_VSYNC_PULSE,
            .vsync_front_porch = LCD_VSYNC_FRONT,
        },
        .flags.disable_lp = 1,
    };

    jd9365_vendor_config_t vendor_cfg = {
        .init_cmds = NULL,          /* use the vendor default sequence built into the driver */
        .init_cmds_size = 0,
        .mipi_config = {
            .dsi_bus = s_dsi_bus,
            .dpi_config = &dpi_cfg,
        },
    };
    esp_lcd_panel_dev_config_t dev_cfg = {
        .reset_gpio_num = PIN_LCD_RST,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 24,
        .vendor_config = &vendor_cfg,
    };

    ESP_LOGI(TAG, "create JD9365 panel %dx%d, DPI clock %d MHz", LCD_H_RES, LCD_V_RES,
             (int)(LCD_RGB_PCLK_HZ / 1000000));
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_jd9365(s_dbi_io, &dev_cfg, &s_panel), TAG, "new jd9365 panel");
    s_isr_core = xPortGetCoreID();   /* interrupts are bound to the allocating core */

    ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(s_panel), TAG, "panel reset");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(s_panel), TAG, "panel init");

    s_vsync_sem = xSemaphoreCreateBinary();
    s_fb_done_sem = xSemaphoreCreateBinary();
    ESP_RETURN_ON_FALSE(s_vsync_sem != NULL && s_fb_done_sem != NULL, ESP_ERR_NO_MEM, TAG, "no mem for vsync sem");
    esp_lcd_dpi_panel_event_callbacks_t cbs = {
        .on_frame_buf_complete = on_fb_complete,
        .on_vsync = on_vsync,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_dpi_panel_register_event_callbacks(s_panel, &cbs, NULL), TAG, "register callbacks");

    /* Direct rendering into the controller frame buffer: no per-frame copy,
     * so nothing can tear or starve the DSI DMA. */
    s_canvas.width = LCD_H_RES;
    s_canvas.height = LCD_V_RES;
    s_canvas.bytes_per_pixel = 2;
    s_canvas.stride = (size_t)LCD_H_RES * 2;
    s_canvas.bytes = s_canvas.stride * LCD_V_RES;

#if LCD_DPI_DIRECT_FB
#if LCD_DPI_NUM_FBS >= 2
    void *fb0 = NULL, *fb1 = NULL;
    ESP_RETURN_ON_ERROR(esp_lcd_dpi_panel_get_frame_buffer(s_panel, 2, &fb0, &fb1), TAG, "get fbs");
    ESP_RETURN_ON_FALSE(fb0 != NULL && fb1 != NULL, ESP_FAIL, TAG, "frame buffer is NULL");
    s_fbs[0] = (uint8_t *)fb0;
    s_fbs[1] = (uint8_t *)fb1;
    s_front = 0;               /* the driver starts scanning fbs[0] */
    s_double = true;
    s_canvas.fb = s_fbs[0];
    ESP_LOGI(TAG, "double buffered: fb0 @%p, fb1 @%p, DPI ISR on core %d", fb0, fb1, s_isr_core);
#else
    void *fb = NULL;
    ESP_RETURN_ON_ERROR(esp_lcd_dpi_panel_get_frame_buffer(s_panel, 1, &fb), TAG, "get fb");
    ESP_RETURN_ON_FALSE(fb != NULL, ESP_FAIL, TAG, "frame buffer is NULL");
    s_canvas.fb = (uint8_t *)fb;
#endif
#else
    s_canvas.fb = heap_caps_aligned_calloc(64, 1, s_canvas.bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    ESP_RETURN_ON_FALSE(s_canvas.fb != NULL, ESP_ERR_NO_MEM, TAG, "no mem for draw buffer");
#endif

    ESP_LOGI(TAG, "draw buffer @%p, %u bytes", s_canvas.fb, (unsigned)s_canvas.bytes);
    return ESP_OK;
}

const display_canvas_t *display_canvas(void)
{
    return &s_canvas;
}

esp_err_t display_flush_region(int x, int y, int w, int h)
{
    if (w <= 0 || h <= 0) {
        return ESP_OK;
    }
    if (x < 0) {
        w += x;
        x = 0;
    }
    if (y < 0) {
        h += y;
        y = 0;
    }
    if (x + w > (int)s_canvas.width) {
        w = (int)s_canvas.width - x;
    }
    if (y + h > (int)s_canvas.height) {
        h = (int)s_canvas.height - y;
    }
    if (w <= 0 || h <= 0) {
        return ESP_OK;
    }
#if LCD_DPI_DIRECT_FB
    uint8_t *start = s_canvas.fb + (size_t)y * s_canvas.stride + (size_t)x * s_canvas.bytes_per_pixel;
    size_t len = (size_t)h * s_canvas.stride;
    return esp_cache_msync(start, len, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
#else
    /* draw_bitmap() expects a compact source buffer; our canvas is full width,
     * so this is only valid for full-width regions (which is all we flush).
     * Copy in bands: one big 2 MB memcpy starves the DSI DMA and corrupts the
     * picture, small bands with a 1 tick gap keep the bridge fed. */
    if (x != 0 || w != (int)s_canvas.width) {
        return ESP_ERR_INVALID_ARG;
    }

    const int band = 64;
    int y_end = y + h;
    for (int yy = y; yy < y_end; yy += band) {
        int hh = (yy + band > y_end) ? (y_end - yy) : band;
        const uint8_t *src = s_canvas.fb + (size_t)yy * s_canvas.stride;
        esp_err_t err = esp_lcd_panel_draw_bitmap(s_panel, 0, yy, w, yy + hh, src);
        if (err != ESP_OK) {
            return err;
        }
        vTaskDelay(1);
    }
    return ESP_OK;
#endif
}

#endif /* SOC_MIPI_DSI_SUPPORTED */
