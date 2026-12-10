/*
 * Full-screen JPEG -> RGB565 frame buffer decoding (see frame_decode.h).
 */
#include "frame_decode.h"

#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "soc/soc_caps.h"
#include "esp_cache.h"
#include "esp_log.h"
#include "jpeg_decoder.h"
#if SOC_JPEG_DECODE_SUPPORTED
#include "driver/jpeg_decode.h"
#endif

#include "display_port.h"

static const char *TAG = "decode";

/* RGB565 byte order of the hardware decoder output.  The panel takes the same
 * little-endian RGB565 that esp_jpeg produces; flip to _RGB if red and blue
 * come out swapped. */
#ifndef SCREEN_JPEG_RGB_ORDER
#define SCREEN_JPEG_RGB_ORDER  JPEG_DEC_RGB_ELEMENT_ORDER_BGR
#endif

static const char *const s_path_name[] = { "hw", "hw+copy", "sw", "fail" };

#if SOC_JPEG_DECODE_SUPPORTED
static jpeg_decoder_handle_t s_hw_dec;
static uint8_t *s_dec_scratch;     /* only used if the DPI buffers are not cache aligned */
static size_t s_dec_scratch_size;
#endif

const char *frame_decode_path_name(dec_path_t path)
{
    return (unsigned)path < sizeof(s_path_name) / sizeof(s_path_name[0]) ? s_path_name[path] : "?";
}

static int jpeg_sw_decode(const uint8_t *jpg, uint32_t len, uint8_t *dst)
{
    const display_canvas_t *c = display_canvas();
    esp_jpeg_image_cfg_t cfg = {
        .indata = (uint8_t *)jpg,
        .indata_size = len,
        .outbuf = dst,
        .outbuf_size = (uint32_t)c->bytes,
        .out_format = JPEG_IMAGE_FORMAT_RGB565
    };
    esp_jpeg_image_output_t out = { 0 };
    esp_err_t err = esp_jpeg_decode(&cfg, &out);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "jpeg decode failed 0x%x", err);
        return -1;
    }
    return 0;
}

#if SOC_JPEG_DECODE_SUPPORTED
static bool hw_outbuf_ok(const void *buf, size_t size)
{
    size_t align = esp_cache_get_line_size_by_addr(buf);
    if (align < 4) {
        align = 4;
    }
    return ((uintptr_t)buf % align) == 0 && (size % align) == 0;
}

/* Copy the decoded picture into a frame buffer that is not being scanned out.
 * Bands with a yield in between leave PSRAM bandwidth for the DPI DMA. */
static void copy_bands(uint8_t *dst, const uint8_t *src, size_t bytes)
{
    const size_t band = 128 * 1024;
    for (size_t off = 0; off < bytes; off += band) {
        size_t n = (bytes - off) < band ? (bytes - off) : band;
        memcpy(dst + off, src + off, n);
        taskYIELD();
    }
}
#endif

void frame_decode_init(void)
{
#if SOC_JPEG_DECODE_SUPPORTED
    jpeg_decode_engine_cfg_t eng = {
        .intr_priority = 0,
        .timeout_ms = 200,
    };
    if (jpeg_new_decoder_engine(&eng, &s_hw_dec) != ESP_OK) {
        ESP_LOGW(TAG, "no hardware JPEG decoder, using software decoding");
        s_hw_dec = NULL;
        return;
    }

    /* The DPI driver does not guarantee cache-line aligned frame buffers; the
     * hardware decoder needs that for its output.  If either buffer is off,
     * decode into an aligned scratch buffer and copy. */
    const display_canvas_t *c = display_canvas();
    uint8_t *bb = display_back_buffer(100);
    bool aligned = hw_outbuf_ok(c->fb, c->bytes) && (bb == NULL || hw_outbuf_ok(bb, c->bytes));
    if (!aligned) {
        jpeg_decode_memory_alloc_cfg_t mem = { .buffer_direction = JPEG_DEC_ALLOC_OUTPUT_BUFFER };
        s_dec_scratch = jpeg_alloc_decoder_mem(c->bytes, &mem, &s_dec_scratch_size);
    }
    ESP_LOGI(TAG, "hardware JPEG decoder ready (frame buffers %s%s)",
             aligned ? "cache aligned, direct output" : "unaligned, scratch + copy",
             (!aligned && s_dec_scratch == NULL) ? ", NO scratch memory" : "");
#endif
}

dec_path_t frame_decode(const uint8_t *jpg, uint32_t len, uint8_t *dst)
{
    const display_canvas_t *c = display_canvas();
#if SOC_JPEG_DECODE_SUPPORTED
    if (s_hw_dec) {
        jpeg_decode_cfg_t cfg = {
            .output_format = JPEG_DECODE_OUT_FORMAT_RGB565,
            .rgb_order = SCREEN_JPEG_RGB_ORDER,
            .conv_std = JPEG_YUV_RGB_CONV_STD_BT601,
        };
        bool direct = hw_outbuf_ok(dst, c->bytes);
        uint8_t *out = direct ? dst : s_dec_scratch;
        uint32_t out_cap = direct ? (uint32_t)c->bytes : (uint32_t)s_dec_scratch_size;
        if (out != NULL) {
            uint32_t out_size = 0;
            esp_err_t err = jpeg_decoder_process(s_hw_dec, &cfg, jpg, len, out, out_cap, &out_size);
            if (err == ESP_OK && out_size == c->bytes) {
                if (!direct) {
                    copy_bands(dst, out, c->bytes);
                }
                return direct ? DEC_HW_DIRECT : DEC_HW_COPY;
            }
            /* Not a full-screen baseline JPEG (or a decoder error): the
             * software decoder handles progressive files and odd sizes. */
            ESP_LOGW(TAG, "hw decode: err 0x%x, %u bytes out, using sw", err, (unsigned)out_size);
        }
    }
#endif
    return jpeg_sw_decode(jpg, len, dst) == 0 ? DEC_SW : DEC_FAIL;
}
