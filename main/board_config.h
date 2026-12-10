/*
 * Board / panel configuration.
 *
 * The timing below is the one verified on the WT9932P4-TINY + 10.1" JD9365DA-H3
 * (800x1280) combination.  The "classic" 68 MHz / 960 Mbps values from the
 * vendor driver do NOT work with ESP-IDF v6.2 on this panel: the DSI bridge
 * underruns and the picture comes out as noise.  80 MHz + 2x1000 Mbps with
 * 16 bpp in/out is what actually locks.
 *
 * EVERY VALUE IN THE "板级引脚" SECTION IS BOARD SPECIFIC.
 * Check it against your schematic before flashing.
 */
#pragma once

#include "sdkconfig.h"

/* ==========================================================================
 * 1. Panel timing -- JD9365DA-H3, 800x1280, ~60 Hz
 *    refresh = 80MHz / (800+40+140+40) / (1280+4+16+16) = 59.6 Hz
 * ========================================================================== */
#define LCD_H_RES            800
#define LCD_V_RES            1280

#define LCD_HSYNC_PULSE      40
#define LCD_HSYNC_BACK       133
#define LCD_HSYNC_FRONT      40
#define LCD_VSYNC_PULSE      4
#define LCD_VSYNC_BACK       16
#define LCD_VSYNC_FRONT      16

/* MIPI-DSI link (ESP32-P4 only) */
#define LCD_DSI_LANE_NUM     2
#define LCD_DSI_LANE_MBPS    1000

/* DPI / RGB pixel clock.
 * The DPI clock source is PLL_F240M, so only 240/N MHz are reachable:
 * 80 MHz -> 60.0 Hz, 120 MHz -> 90.0 Hz (not usable), 40 MHz -> 30.0 Hz. */
#define LCD_RGB_PCLK_HZ      (80 * 1000 * 1000)

/* MIPI DSI PHY supply (internal LDO on ESP32-P4) */
#define LCD_DSI_LDO_CHAN     3
#define LCD_DSI_LDO_MV       2500

/* ==========================================================================
 * 2. Board pins
 * ========================================================================== */
#if CONFIG_IDF_TARGET_ESP32S31

/*
 * RGB LCD port (ESP32-S31 has LCD_CAM, 24 data lines max).
 * Defaults below follow the ESP-IDF rgb_panel example for ESP32-S31;
 * remap them to match WT9932S31-TINY if your board differs.
 */
#define PIN_LCD_VSYNC        45
#define PIN_LCD_HSYNC        44
#define PIN_LCD_DE           43
#define PIN_LCD_PCLK         40

#define PIN_LCD_DATA0        8    /* B0 */
#define PIN_LCD_DATA1        9
#define PIN_LCD_DATA2        10
#define PIN_LCD_DATA3        11
#define PIN_LCD_DATA4        12
#define PIN_LCD_DATA5        13
#define PIN_LCD_DATA6        14
#define PIN_LCD_DATA7        15   /* B7 */
#define PIN_LCD_DATA8        16   /* G0 */
#define PIN_LCD_DATA9        17
#define PIN_LCD_DATA10       18
#define PIN_LCD_DATA11       19
#define PIN_LCD_DATA12       33
#define PIN_LCD_DATA13       34
#define PIN_LCD_DATA14       35
#define PIN_LCD_DATA15       36   /* G7 */
#define PIN_LCD_DATA16       37   /* R0 */
#define PIN_LCD_DATA17       38
#define PIN_LCD_DATA18       39
#define PIN_LCD_DATA19       2
#define PIN_LCD_DATA20       3
#define PIN_LCD_DATA21       4
#define PIN_LCD_DATA22       5
#define PIN_LCD_DATA23       7    /* R7 */

#define PIN_LCD_BK           21   /* backlight enable / PWM */
#define PIN_LCD_RST          (-1) /* not needed for the RGB port */

#elif CONFIG_IDF_TARGET_ESP32P4

/*
 * MIPI-DSI port (the only way to drive the JD9365 panel).
 * The 15-pin FFC carries DSI + backlight + reset.  On this setup the backlight
 * is enabled by the panel rail itself (PIN_LCD_BK = -1) and the JD9365 is reset
 * over DSI (SWRESET), so no GPIO is driven.
 */
#define PIN_LCD_BK           (-1)
#define PIN_LCD_RST          (-1)

#else
#error "This project only supports ESP32-S31 (RGB) and ESP32-P4 (MIPI-DSI)."
#endif

/* Backlight PWM */
#define LCD_BK_PWM_FREQ_HZ   5000
#define LCD_BK_PWM_RES       LEDC_TIMER_10_BIT
#define LCD_BK_LEVEL_ON      1   /* set to 0 if your backlight is active-low */

/* MIPI port: draw straight into the controller frame buffer (no per-frame
 * copy).  Set to 0 to render into a separate buffer and push it with
 * esp_lcd_panel_draw_bitmap() instead. */
#ifndef LCD_DPI_DIRECT_FB
#define LCD_DPI_DIRECT_FB    1
#endif

/* MIPI port: number of DPI frame buffers (direct mode only).  2 = double
 * buffering: whole frames are rendered into the back buffer and swapped at the
 * frame boundary (no visible scan line).  1 = old single-buffer behaviour. */
#ifndef LCD_DPI_NUM_FBS
#define LCD_DPI_NUM_FBS      2
#endif

/* Animate the bottom progress bar.  Set to 0 for a completely static image. */
#ifndef LCD_UI_ANIMATE
#define LCD_UI_ANIMATE       1
#endif

/* Panel backlight (JD9365 internal LED driver on this module).
 *   DCS 53h WRCTRLD: BCTRL (bit5) = brightness block on, BL (bit2) = backlight
 *   circuit on/off, DD (bit3) = dimming.  Times out the module's boost driver,
 *   which is the only software path to really switch the LEDs off: the backlight
 *   rail has no GPIO on the P4 board (PIN_LCD_BK == -1). */
#ifndef LCD_PANEL_BL_ON_VALUE
#define LCD_PANEL_BL_ON_VALUE  0x24   /* BCTRL=1, DD=0, BL=1 */
#endif
#ifndef LCD_PANEL_BL_OFF_VALUE
#define LCD_PANEL_BL_OFF_VALUE 0x20   /* BCTRL=1, DD=0, BL=0 */
#endif
#ifndef LCD_PANEL_BL_LEVEL
#define LCD_PANEL_BL_LEVEL     0xFF   /* DCS 51h brightness, 00h..FFh */
#endif

/* Bring-up: fill the panel with black after init (backlight vs LCD test). */
#ifndef LCD_TEST_BLACK
#define LCD_TEST_BLACK       0
#endif

/* Serial-screen mode: after boot the host pushes raw RGB565 frames over the
 * console port (see main/image_rx.c and tools/send_image.py). */
#ifndef LCD_SERIAL_IMAGE
#define LCD_SERIAL_IMAGE     1
#endif

/* Boot directly into standby instead of the bright hello-world UI.  The frame
 * buffers are cleared, the panel gets DCS DISPOFF and WRCTRLD BL=0 (the JD9365
 * cuts the module's own backlight circuit), until the host starts a stream or
 * sends WAKE. */
#ifndef LCD_SERIAL_STANDBY
#define LCD_SERIAL_STANDBY   1
#endif

/* Animation update interval.  The panel scans at 60 Hz; 33 ms gives 30 fps. */
#ifndef LCD_UI_FRAME_MS
#define LCD_UI_FRAME_MS      33
#endif

/* High-speed USB bulk transport (TinyUSB vendor class).  Needs the P4 HS PHY
 * on rhport1; keep disabled until that path is verified. */
#ifndef LCD_USB_BULK
#define LCD_USB_BULK         1
#endif
