/*
 * Minimal display port abstraction.
 *
 * The application only ever sees a CPU-mapped frame buffer in RGB888
 * (byte order B, G, R) -- exactly what both the RGB LCD peripheral and the
 * MIPI-DSI DPI path consume.  That keeps the UI code completely portable
 * between ESP32-S31 (RGB) and ESP32-P4 (MIPI-DSI).
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

typedef struct {
    uint8_t *fb;      /*!< Frame buffer base, RGB565 little-endian */
    uint32_t width;   /*!< Horizontal resolution in pixels */
    uint32_t height;  /*!< Vertical resolution in pixels */
    size_t stride;    /*!< Bytes per line (= width * bytes_per_pixel) */
    size_t bytes;     /*!< Total frame buffer size */
    uint8_t bytes_per_pixel; /*!< 2 for RGB565 */
} display_canvas_t;

/** Bring up the LCD controller + panel, and fill in the canvas. */
esp_err_t display_init(void);

/** Frame buffer description, valid after display_init(). */
const display_canvas_t *display_canvas(void);

/** Backlight brightness, 0..100 %%. */
esp_err_t display_backlight_set(uint8_t percent);

/** Enter/leave standby.  Both ports go dark: the frame buffers are cleared and
 *  the backlight is switched off (MIPI: DCS 53h WRCTRLD BL=0, which cuts the
 *  panel's own LED driver; RGB: the backlight GPIO). */
esp_err_t display_standby(bool standby);

/** Write back / copy a dirty frame buffer region to the panel. */
esp_err_t display_flush_region(int x, int y, int w, int h);

/** Block until the panel starts a new frame (tear-free updates). */
esp_err_t display_wait_vsync(uint32_t timeout_ms);

/* ------------------------------------------------------------------------- */
/* Double buffering (tear-free full-frame updates)                           */
/*                                                                           */
/*   uint8_t *bb = display_back_buffer(50);   // waits until it is released  */
/*   ... render a whole frame into bb ...                                    */
/*   display_present();                       // swaps at the frame boundary */
/*                                                                           */
/* canvas->fb always points at the front (scanned-out) buffer, so code that  */
/* draws straight into the canvas + display_flush_region() keeps working.    */
/* ------------------------------------------------------------------------- */

/** Back buffer that is not being scanned out, or NULL if the port is single
 *  buffered or the previous swap did not complete within timeout_ms. */
uint8_t *display_back_buffer(uint32_t timeout_ms);

/** Show the back buffer from the next frame on (cache write-back included).
 *  Returns immediately; the old front becomes the back buffer once the
 *  scan-out has really moved away from it (display_back_buffer() waits).
 *  Called from the core that ran display_init() (core 0, app_main) the old
 *  buffer is released one frame earlier than from the other core. */
esp_err_t display_present(void);

/** Human readable port name, e.g. "ESP32-S31 RGB LCD". */
const char *display_name(void);
