#pragma once

#include <stdint.h>

#include "display_port.h"

/* Vertical band touched by ui_anim_step(); flush only this region per frame. */
#define UI_ANIM_DIRTY_Y 1090
#define UI_ANIM_DIRTY_H 190

/** Paint the static "Hello World" page into the frame buffer. */
void ui_draw_static(const display_canvas_t *c);

/** Animate the bottom progress bar; call it periodically (about 20 fps). */
void ui_anim_step(const display_canvas_t *c, uint32_t frame);
