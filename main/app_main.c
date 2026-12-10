/*
 * ESP32-S31 / ESP32-P4 -- 10.1" 800x1280 (JD9365DA-H3) display hello world.
 *
 * The display port (main/display_rgb.c or main/display_mipi.c) brings up the
 * panel and hands back a CPU-writable RGB565 canvas plus a flush helper.
 * Everything below is panel-agnostic.
 */
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"

#include "board_config.h"
#include "display_port.h"
#include "image_rx.h"
#include "screen_proto.h"
#include "ui_helloworld.h"
#include "usb_cdc.h"

static const char *TAG = "hello";

void app_main(void)
{
    ESP_LOGI(TAG, "==== JD9365 10.1\" 800x1280 display hello world ====");
    ESP_LOGI(TAG, "display port : %s", display_name());
    ESP_LOGI(TAG, "IDF version  : %s", esp_get_idf_version());

    ESP_ERROR_CHECK(display_init());

    const display_canvas_t *canvas = display_canvas();
    ESP_LOGI(TAG, "canvas       : %ux%u, %u bytes @ %p",
             (unsigned)canvas->width, (unsigned)canvas->height,
             (unsigned)canvas->bytes, canvas->fb);
    ESP_LOGI(TAG, "free heap    : %u B internal, %u B PSRAM",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));

#if LCD_SERIAL_IMAGE && LCD_SERIAL_STANDBY
    /* Host-controlled display: stay black/unlit until a stream or WAKE arrives.
     * This avoids the bright boot UI being visible in a dark room. */
    ESP_LOGI(TAG, "serial standby: black screen, panel off");
    memset(canvas->fb, 0, canvas->bytes);
    ESP_ERROR_CHECK(display_flush_region(0, 0, (int)canvas->width, (int)canvas->height));
#else
    ESP_LOGI(TAG, "drawing UI...");
#if LCD_TEST_BLACK
    /* Backlight vs LCD test: a uniform black screen shows nothing but the
     * backlight, so any flicker left is coming from the LED driver, not from
     * frame inversion. */
    {
        uint16_t *p = (uint16_t *)canvas->fb;
        for (size_t i = 0; i < (size_t)canvas->width * canvas->height; i++) {
            p[i] = 0;
        }
    }
    ESP_LOGW(TAG, "test: solid black");
#else
    ui_draw_static(canvas);
#endif
    ESP_ERROR_CHECK(display_flush_region(0, 0, (int)canvas->width, (int)canvas->height));

    /* Fade the backlight in so a blank frame is never visible. */
    for (int level = 0; level <= 100; level += 5) {
        display_backlight_set((uint8_t)level);
        vTaskDelay(pdMS_TO_TICKS(25));
    }
#endif

#if LCD_SERIAL_IMAGE
    /* Serial-screen mode: the host owns the picture from now on. */
    ESP_LOGI(TAG, "serial image mode ready");
    #if LCD_USB_BULK
    usb_cdc_start();
#endif
    screen_proto_start();
#if LCD_SERIAL_STANDBY
    screen_proto_standby();
#endif
    image_rx_start();
    while (true) {
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
#else
    ESP_LOGI(TAG, "entering render loop");
    uint32_t frame = 0;
    while (true) {
#if LCD_UI_ANIMATE
        vTaskDelay(pdMS_TO_TICKS(LCD_UI_FRAME_MS));
        /* Update right after VSYNC: the bottom band is scanned out last, so the
         * new pixels are in place long before the panel reads them. */
        display_wait_vsync(30);
        ui_anim_step(canvas, frame++);
        ESP_ERROR_CHECK(display_flush_region(0, UI_ANIM_DIRTY_Y, (int)canvas->width, UI_ANIM_DIRTY_H));
        /* Heartbeat: proves the render loop is alive even when the serial
         * monitor is connected long after boot. */
        if ((frame % 100) == 0) {
            ESP_LOGI(TAG, "alive: %u frames, heap %u B", (unsigned)frame,
                     (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
        }
#else
        vTaskDelay(pdMS_TO_TICKS(1000));
#endif
    }
#endif /* LCD_SERIAL_IMAGE */
}
