/*
 * Full-screen JPEG -> RGB565 frame buffer decoding.
 *
 * ESP32-P4: hardware JPEG decoder (about 20 ms for 800x1280), software
 * esp_jpeg (tjpgd) as a fallback for progressive / odd-sized pictures.
 */
#pragma once

#include <stdint.h>

typedef enum {
    DEC_HW_DIRECT,   /*!< hardware decoder straight into the frame buffer */
    DEC_HW_COPY,     /*!< hardware decoder into an aligned scratch, then copy */
    DEC_SW,          /*!< esp_jpeg (tjpgd) software decoder */
    DEC_FAIL,
} dec_path_t;

/** Set up the hardware decoder.  Call after display_init(), before the big
 *  PSRAM allocations (it may need a 2 MB scratch buffer). */
void frame_decode_init(void);

/** Decode a full-screen JPEG into dst (a display frame buffer). */
dec_path_t frame_decode(const uint8_t *jpg, uint32_t len, uint8_t *dst);

/** Short name of a decode path, for logs and stats. */
const char *frame_decode_path_name(dec_path_t path);
