/*
 * ESP32-S31 RGB LCD port.
 *
 * ESP32-S31 has no MIPI-DSI PHY, its LCD path is LCD_CAM (RGB / I80).
 * This port drives a 24-bit RGB panel at 800x1280 using the frame buffer
 * allocated by the RGB driver in PSRAM.
 */
#include "sdkconfig.h"

#if CONFIG_IDF_TARGET_ESP32S31

#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "board_config.h"
#include "backlight.h"
#include "display_port.h"

#include "esp_cache.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_rgb.h"
#include "esp_log.h"

static const char *TAG = "lcd_rgb";

static esp_lcd_panel_handle_t s_panel;
static display_canvas_t s_canvas;

const char *display_name(void)
{
    return "ESP32-S31 RGB LCD (24-bit)";
}

esp_err_t display_backlight_set(uint8_t percent)
{
    return backlight_set(percent);
}

esp_err_t display_standby(bool standby)
{
    if (standby) {
        if (s_canvas.fb != NULL) {
            memset(s_canvas.fb, 0, s_canvas.bytes);
            ESP_RETURN_ON_ERROR(display_flush_region(0, 0, (int)s_canvas.width, (int)s_canvas.height),
                                TAG, "clear for standby");
        }
        return display_backlight_set(0);
    }
    return display_backlight_set(100);
}

esp_err_t display_init(void)
{
    ESP_RETURN_ON_ERROR(backlight_init(), TAG, "backlight init");
    ESP_RETURN_ON_ERROR(display_backlight_set(0), TAG, "backlight off");

    esp_lcd_rgb_panel_config_t cfg = {
        .clk_src = LCD_CLK_SRC_DEFAULT,
        .timings = {
            .pclk_hz = LCD_RGB_PCLK_HZ,
            .h_res = LCD_H_RES,
            .v_res = LCD_V_RES,
            .hsync_pulse_width = LCD_HSYNC_PULSE,
            .hsync_back_porch = LCD_HSYNC_BACK,
            .hsync_front_porch = LCD_HSYNC_FRONT,
            .vsync_pulse_width = LCD_VSYNC_PULSE,
            .vsync_back_porch = LCD_VSYNC_BACK,
            .vsync_front_porch = LCD_VSYNC_FRONT,
            .flags.pclk_active_neg = true,
        },
        .data_width = 16,
        .in_color_format = LCD_COLOR_FMT_RGB565,
        .out_color_format = LCD_COLOR_FMT_RGB565,
        .num_fbs = 1,
        .dma_burst_size = 64,
        .hsync_gpio_num = PIN_LCD_HSYNC,
        .vsync_gpio_num = PIN_LCD_VSYNC,
        .de_gpio_num = PIN_LCD_DE,
        .pclk_gpio_num = PIN_LCD_PCLK,
        .disp_gpio_num = -1,
        .data_gpio_nums = {
            PIN_LCD_DATA0, PIN_LCD_DATA1, PIN_LCD_DATA2, PIN_LCD_DATA3,
            PIN_LCD_DATA4, PIN_LCD_DATA5, PIN_LCD_DATA6, PIN_LCD_DATA7,
            PIN_LCD_DATA8, PIN_LCD_DATA9, PIN_LCD_DATA10, PIN_LCD_DATA11,
            PIN_LCD_DATA12, PIN_LCD_DATA13, PIN_LCD_DATA14, PIN_LCD_DATA15,
            PIN_LCD_DATA16, PIN_LCD_DATA17, PIN_LCD_DATA18, PIN_LCD_DATA19,
            PIN_LCD_DATA20, PIN_LCD_DATA21, PIN_LCD_DATA22, PIN_LCD_DATA23,
        },
        .flags.fb_in_psram = true,
    };

    ESP_LOGI(TAG, "create RGB panel %dx%d, pclk %d MHz", LCD_H_RES, LCD_V_RES,
             (int)(LCD_RGB_PCLK_HZ / 1000000));
    ESP_RETURN_ON_ERROR(esp_lcd_new_rgb_panel(&cfg, &s_panel), TAG, "new rgb panel");

    ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(s_panel), TAG, "panel reset");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(s_panel), TAG, "panel init");

    void *fb = NULL;
    ESP_RETURN_ON_ERROR(esp_lcd_rgb_panel_get_frame_buffer(s_panel, 1, &fb), TAG, "get fb");
    ESP_RETURN_ON_FALSE(fb != NULL, ESP_FAIL, TAG, "frame buffer is NULL");

    s_canvas.fb = (uint8_t *)fb;
    s_canvas.width = LCD_H_RES;
    s_canvas.height = LCD_V_RES;
    s_canvas.bytes_per_pixel = 2;
    s_canvas.stride = (size_t)LCD_H_RES * 2;
    s_canvas.bytes = s_canvas.stride * LCD_V_RES;
    ESP_LOGI(TAG, "frame buffer @%p, %u bytes", s_canvas.fb, (unsigned)s_canvas.bytes);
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

    uint8_t *start = s_canvas.fb + (size_t)y * s_canvas.stride + (size_t)x * s_canvas.bytes_per_pixel;
    size_t len = (size_t)h * s_canvas.stride;
    return esp_cache_msync(start, len, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
}

esp_err_t display_wait_vsync(uint32_t timeout_ms)
{
    /* The RGB port writes into the live frame buffer; give the caller a small
     * delay so the update is not spread over a whole scan. */
    vTaskDelay(pdMS_TO_TICKS(1));
    (void)timeout_ms;
    return ESP_OK;
}

/* Single buffered port: callers fall back to drawing into the canvas. */
uint8_t *display_back_buffer(uint32_t timeout_ms)
{
    (void)timeout_ms;
    return NULL;
}

esp_err_t display_present(void)
{
    return ESP_ERR_NOT_SUPPORTED;
}

#endif /* CONFIG_IDF_TARGET_ESP32S31 */
