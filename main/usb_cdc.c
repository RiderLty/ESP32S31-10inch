/*
 * High-speed USB CDC-ACM transport (esp_tinyusb).
 *
 * esp_tinyusb handles the ESP32-P4 USB-OTG HS PHY setup (the HS PHY lives on
 * rhport 1).  Incoming bytes are drained in the CDC RX callback into a
 * FreeRTOS stream buffer; usb_cdc_read() also falls back to polling TinyUSB's
 * CDC FIFO so the transport keeps working even if the callback is not
 * delivered by the DCD layer.
 */
#include "usb_cdc.h"

#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/stream_buffer.h"

#include "esp_log.h"
#include "tusb.h"
#include "tinyusb.h"
#include "tinyusb_cdc_acm.h"
#include "tinyusb_default_config.h"

static const char *TAG = "usb_cdc";

#define RX_STREAM_SIZE (32 * 1024)

static StreamBufferHandle_t s_rx_stream;
static volatile unsigned s_rx_total;
static bool s_ready;

static void cdc_rx_callback(int itf, cdcacm_event_t *event)
{
    if (event->type != CDC_EVENT_RX || s_rx_stream == NULL) {
        return;
    }
    uint8_t buf[512];
    size_t len = 0;
    while (tinyusb_cdcacm_read((tinyusb_cdcacm_itf_t)itf, buf, sizeof(buf), &len) == ESP_OK && len > 0) {
        /* Block briefly when the parser is behind: this back-pressures the USB
         * endpoint (NAK) instead of dropping bytes and corrupting a frame. */
        xStreamBufferSend(s_rx_stream, buf, len, pdMS_TO_TICKS(20));
        s_rx_total += (unsigned)len;
        len = 0;
    }
}

/* Keeps an eye on the USB state: useful because the data path can only be
 * debugged from these counters. */
static void usb_diag_task(void *arg)
{
    (void)arg;
    unsigned last = 0;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(2000));
        ESP_LOGI(TAG, "mounted=%d dtr=%d avail=%u total=%u (+%u)", tud_mounted(),
                 tud_cdc_connected(), (unsigned)tud_cdc_available(), (unsigned)s_rx_total,
                 (unsigned)(s_rx_total - last));
        last = s_rx_total;
    }
}

void usb_cdc_start(void)
{
    s_rx_stream = xStreamBufferCreate(RX_STREAM_SIZE, 1);
    if (s_rx_stream == NULL) {
        ESP_LOGE(TAG, "no mem for RX stream buffer");
        return;
    }

    tinyusb_config_t tusb_cfg = TINYUSB_DEFAULT_CONFIG();
    esp_err_t err = tinyusb_driver_install(&tusb_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "tinyusb_driver_install failed: 0x%x", err);
        return;
    }

    tinyusb_config_cdcacm_t acm_cfg = {
        .cdc_port = TINYUSB_CDC_ACM_0,
        .callback_rx = cdc_rx_callback,
    };
    err = tinyusb_cdcacm_init(&acm_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "cdcacm init failed: 0x%x", err);
        return;
    }

    s_ready = true;
    xTaskCreate(usb_diag_task, "usb_diag", 3072, NULL, 4, NULL);
    ESP_LOGI(TAG, "CDC-ACM ready");
}

bool usb_cdc_connected(void)
{
    return tud_mounted();
}

bool usb_cdc_mounted(void)
{
    return tud_mounted();
}

int usb_cdc_read(uint8_t *buf, size_t len)
{
    if (!s_ready) {
        return 0;
    }
    size_t got = xStreamBufferReceive(s_rx_stream, buf, len, 0);
    if (got > 0) {
        return (int)got;
    }
    uint32_t avail = tud_cdc_available();
    if (avail > 0) {
        uint32_t want = (len < avail) ? (uint32_t)len : avail;
        uint32_t n = tud_cdc_read(buf, want);
        s_rx_total += n;
        return (int)n;
    }
    return 0;
}

void usb_cdc_write(const void *buf, size_t len)
{
    if (!s_ready) {
        return;
    }
    const uint8_t *p = (const uint8_t *)buf;
    while (len > 0) {
        uint32_t n = tud_cdc_write(p, (uint32_t)len);
        tud_cdc_write_flush();
        if (n == 0) {
            /* Do not stall the caller: drop the rest if the host is not
             * draining the IN endpoint. */
            ESP_LOGW(TAG, "cdc tx stalled (%u left)", (unsigned)len);
            return;
        }
        p += n;
        len -= n;
    }
    tud_cdc_write_flush();
}
