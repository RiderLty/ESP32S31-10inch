/* Host-side preview harness: renders ui_helloworld.c into a PPM file. */
#include <stdio.h>
#include <stdlib.h>

#include "display_port.h"
#include "ui_helloworld.h"

#define W 800
#define H 1280

static unsigned char fb[W * H * 2]; /* RGB565 */

size_t heap_caps_get_free_size(unsigned caps)
{
    (void)caps;
    return 4 * 1024 * 1024;
}

const char *esp_get_idf_version(void)
{
    return "6.2.0";
}

int main(int argc, char **argv)
{
    display_canvas_t c = {
        .fb = fb,
        .width = W,
        .height = H,
        .stride = W * 2,
        .bytes = sizeof(fb),
        .bytes_per_pixel = 2,
    };
    int frames = argc > 1 ? atoi(argv[1]) : 0;
    const char *out = argc > 2 ? argv[2] : "out.ppm";

    ui_draw_static(&c);
    for (int i = 0; i < frames; i++) {
        ui_anim_step(&c, (uint32_t)i);
    }

    FILE *f = fopen(out, "wb");
    if (!f) {
        return 1;
    }
    fprintf(f, "P6\n%d %d\n255\n", W, H);
    /* Expand RGB565 to RGB888 for the PPM. */
    for (int i = 0; i < W * H; i++) {
        uint16_t px = ((const uint16_t *)fb)[i];
        unsigned char rgb[3] = {
            (unsigned char)(((px >> 11) & 0x1F) << 3),
            (unsigned char)(((px >> 5) & 0x3F) << 2),
            (unsigned char)((px & 0x1F) << 3),
        };
        fwrite(rgb, 1, 3, f);
    }
    fclose(f);
    return 0;
}
