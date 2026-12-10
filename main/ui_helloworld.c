/*
 * "Hello World" page for the 10.1" 800x1280 panel.
 *
 * Everything is rendered straight into the RGB565 frame buffer, so the same
 * code runs on the ESP32-S31 RGB port and on the ESP32-P4 MIPI-DSI port.
 * No font engine, no LVGL: two fixed bitmap fonts (8x16 body, 16x32 headlines).
 */
#include "ui_helloworld.h"

#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_system.h"
#include "font8x16.h"
#include "font16x32.h"

#if CONFIG_IDF_TARGET_ESP32S31
#define UI_TARGET "ESP32-S31"
#define UI_IFACE  "RGB 24-bit"
#elif CONFIG_IDF_TARGET_ESP32P4
#define UI_TARGET "ESP32-P4"
#define UI_IFACE  "MIPI-DSI 2-lane"
#else
#define UI_TARGET "UNKNOWN"
#define UI_IFACE  "UNKNOWN"
#endif

typedef struct {
    uint8_t b;
    uint8_t g;
    uint8_t r;
} color_t;

/* Light theme: LCD frame-inversion flicker is far less visible on a bright
 * background, which is also why the vendor's all-white demo looked flicker
 * free on this panel. */
static const color_t COL_BG_TOP     = { .b = 252, .g = 250, .r = 248 };
static const color_t COL_BG_BOTTOM  = { .b = 236, .g = 231, .r = 226 };
static const color_t COL_WHITE      = { .b = 48, .g = 40, .r = 34 };   /* main ink */
static const color_t COL_DIM        = { .b = 130, .g = 120, .r = 110 };
static const color_t COL_ACCENT     = { .b = 220, .g = 120, .r = 30 }; /* blue */
static const color_t COL_CYAN       = { .b = 200, .g = 150, .r = 20 }; /* teal */
static const color_t COL_TRACK      = { .b = 228, .g = 224, .r = 220 };

static void fill_rect(const display_canvas_t *c, int x, int y, int w, int h, color_t col)
{
    if (w <= 0 || h <= 0) {
        return;
    }
    int x0 = x < 0 ? 0 : x;
    int y0 = y < 0 ? 0 : y;
    int x1 = (x + w) > (int)c->width ? (int)c->width : (x + w);
    int y1 = (y + h) > (int)c->height ? (int)c->height : (y + h);

    const uint16_t px = (uint16_t)(((col.r & 0xF8) << 8) | ((col.g & 0xFC) << 3) | (col.b >> 3));

    for (int yy = y0; yy < y1; yy++) {
        uint16_t *p = (uint16_t *)(c->fb + (size_t)yy * c->stride) + x0;
        for (int xx = x0; xx < x1; xx++) {
            *p++ = px;
        }
    }
}

/* Generic bitmap-font blitter. `font` points at glyph 0x20, each glyph is
 * `gh` rows of `bytes_per_row` bytes, bit 0 of the first byte = left pixel. */
static void draw_text_glyphs(const display_canvas_t *c, int x, int y, const char *s, int scale,
                             color_t col, const uint8_t *font, int gw, int gh, int bytes_per_row)
{
    for (; *s; s++, x += gw * scale) {
        if (*s < 0x20 || *s > 0x7E) {
            continue;
        }
        const uint8_t *glyph = font + (size_t)(*s - 0x20) * gh * bytes_per_row;
        for (int row = 0; row < gh; row++) {
            const uint8_t *row_bits = glyph + row * bytes_per_row;
            for (int bit = 0; bit < gw; bit++) {
                if (row_bits[bit >> 3] & (1u << (bit & 7))) {
                    fill_rect(c, x + bit * scale, y + row * scale, scale, scale, col);
                }
            }
        }
    }
}

static void draw_text(const display_canvas_t *c, int x, int y, const char *s, int scale, color_t col)
{
    draw_text_glyphs(c, x, y, s, scale, col, (const uint8_t *)font8x16_ascii,
                     FONT8X16_WIDTH, FONT8X16_HEIGHT, FONT8X16_BYTES_PER_ROW);
}

static void draw_headline(const display_canvas_t *c, int y, const char *s, int scale, color_t col)
{
    int width = (int)strlen(s) * FONT16X32_WIDTH * scale;
    int x = ((int)c->width - width) / 2;
    draw_text_glyphs(c, x < 0 ? 0 : x, y, s, scale, col, (const uint8_t *)font16x32_ascii,
                     FONT16X32_WIDTH, FONT16X32_HEIGHT, FONT16X32_BYTES_PER_ROW);
}

static void draw_text_centered(const display_canvas_t *c, int y, const char *s, int scale, color_t col)
{
    int x = ((int)c->width - (int)strlen(s) * FONT8X16_WIDTH * scale) / 2;
    draw_text(c, x < 0 ? 0 : x, y, s, scale, col);
}

static color_t lerp_color(color_t a, color_t b, int t, int tmax)
{
    color_t out;
    out.b = (uint8_t)(a.b + (b.b - a.b) * t / tmax);
    out.g = (uint8_t)(a.g + (b.g - a.g) * t / tmax);
    out.r = (uint8_t)(a.r + (b.r - a.r) * t / tmax);
    return out;
}

/* A few saturated colours used by the animation. */
static color_t palette(uint32_t i)
{
    static const color_t colors[] = {
        { .b = 255, .g = 210, .r = 40 },   /* cyan-ish */
        { .b = 255, .g = 60,  .r = 240 },  /* magenta  */
        { .b = 40,  .g = 200, .r = 255 },  /* amber    */
        { .b = 80,  .g = 230, .r = 60 },   /* green    */
        { .b = 240, .g = 120, .r = 30 },   /* blue     */
    };
    return colors[i % (sizeof(colors) / sizeof(colors[0]))];
}

void ui_draw_static(const display_canvas_t *c)
{
    /* Vertical gradient background, one row at a time. */
    for (int y = 0; y < (int)c->height; y++) {
        fill_rect(c, 0, y, (int)c->width, 1, lerp_color(COL_BG_TOP, COL_BG_BOTTOM, y, (int)c->height));
    }

    /* Top accent strip: horizontal colour sweep. */
    for (int x = 0; x < (int)c->width; x++) {
        fill_rect(c, x, 0, 1, 10, lerp_color(COL_CYAN, COL_ACCENT, x, (int)c->width));
    }

    draw_text_centered(c, 96, "ESP-IDF DISPLAY BRING-UP", 2, COL_DIM);

    /* Big title, 16x32 font at 4x -> 64x128 per character. */
    draw_headline(c, 230, "Hello", 4, COL_WHITE);
    draw_headline(c, 380, "World", 4, COL_ACCENT);

    fill_rect(c, ((int)c->width - 260) / 2, 548, 260, 8, COL_CYAN);

    draw_text_centered(c, 600, "10.1\" 800x1280 IPS", 3, COL_WHITE);
    draw_text_centered(c, 676, "JD9365DA-H3", 2, COL_DIM);

    /* Runtime information block, centred column. */
    char line[48];
    int x0 = 256;
    int y = 810;

    snprintf(line, sizeof(line), "TARGET  %s", UI_TARGET);
    draw_text(c, x0, y, line, 2, COL_WHITE);
    y += 44;

    snprintf(line, sizeof(line), "IFACE   %s", UI_IFACE);
    draw_text(c, x0, y, line, 2, COL_WHITE);
    y += 44;

    snprintf(line, sizeof(line), "IDF     v%s", esp_get_idf_version());
    draw_text(c, x0, y, line, 2, COL_WHITE);
    y += 44;

    snprintf(line, sizeof(line), "PSRAM   %u KB free", (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
    draw_text(c, x0, y, line, 2, COL_DIM);

    draw_text_centered(c, 1112, "RENDER LOOP", 2, COL_DIM);
}

void ui_anim_step(const display_canvas_t *c, uint32_t frame)
{
    const int track_x = 60;
    const int track_y = 1150;
    const int track_w = (int)c->width - 2 * track_x;
    const int track_h = 28;

    /* Clear the track, then draw the growing bar plus a moving marker. */
    fill_rect(c, track_x, track_y, track_w, track_h, COL_TRACK);

    int w = (int)((frame * 8) % (uint32_t)track_w);
    fill_rect(c, track_x, track_y, w, track_h, palette(frame / 20));

    int marker_x = track_x + w;
    if (marker_x > track_x + track_w - 18) {
        marker_x = track_x + track_w - 18;
    }
    /* Keep the marker inside the cleared track, otherwise its overhang would
     * leave a white trail above and below the bar from frame to frame. */
    fill_rect(c, marker_x, track_y, 18, track_h, COL_WHITE);
}
