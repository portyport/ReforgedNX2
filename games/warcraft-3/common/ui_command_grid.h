#ifndef UI_COMMAND_GRID_H
#define UI_COMMAND_GRID_H

#include "command_card.h"
#include "ui_constants.h"

/* The native command grid's top-left corner and pitch, in canvas units. The HUD writes the anchors and the
 * controller reads them back before the widescreen layout stretches the root. */
static vec2_t const ui_grid_origin = { 0.6175f, 0.4660f }, ui_grid_pitch = { 0.0434f, 0.0440f };

static inline vec2_t UI_CommandPosition(int col, int row) {
    return (vec2_t){ ui_grid_origin.x + col * ui_grid_pitch.x, ui_grid_origin.y + row * ui_grid_pitch.y };
}

/* One-based, row major. Classic buttons anchor left, the wide HUD anchors the same button by its right edge.
 * A screen-space x would change the slot with the aspect ratio. Only accept the wire's rounding error. */
static inline int UI_CommandSlot(uiFrame_t const *frame) {
    uiFramePoint_t const *x = frame->points.x, *y = frame->points.y;
    if (!y[FPP_MIN].used || (!x[FPP_MIN].used && !x[FPP_MAX].used)) return 0;
    float const left = x[FPP_MIN].used ? x[FPP_MIN].offset / UI_FRAMEPOINT_SCALE :
        UI_BASE_WIDTH + x[FPP_MAX].offset / UI_FRAMEPOINT_SCALE - frame->size.width;
    float const top = -y[FPP_MIN].offset / UI_FRAMEPOINT_SCALE;
    int const col = lroundf((left - ui_grid_origin.x) / ui_grid_pitch.x);
    int const row = lroundf((top - ui_grid_origin.y) / ui_grid_pitch.y);
    if (col < 0 || col >= COMMAND_CARD_COLUMNS || row < 0 || row >= COMMAND_CARD_ROWS) return 0;
    vec2_t const pos = UI_CommandPosition(col, row);
    float const epsilon = 2.0f / UI_FRAMEPOINT_SCALE;
    if (fabsf(pos.x - left) > epsilon || fabsf(pos.y - top) > epsilon) return 0;
    return 1 + row * COMMAND_CARD_COLUMNS + col;
}

#endif
