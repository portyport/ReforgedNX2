#include "../cmath3.h"

int Rect_contains(rect_t const *rect, vec2_t const *point) {
    if (rect->x > point->x) return 0;
    if (rect->y > point->y) return 0;
    if (rect->x + rect->w <= point->x) return 0;
    if (rect->y + rect->h <= point->y) return 0;
    return 1;
}

rect_t Rect_scale(rect_t const *rect, float scale) {
    rect_t const screen = {
        .x = rect->x * scale,
        .y = rect->y * scale,
        .w = rect->w * scale,
        .h = rect->h * scale,
    };
    return screen;
}

rect_t Rect_div(rect_t const *rect, int res) {
    return Rect_scale(rect, 1.0 / res);
}

/* The same rect moved by offset, e.g. a text glyph's shadow copy. */
rect_t Rect_offset(rect_t const *rect, vec2_t const *offset) {
    return (rect_t){ .x = rect->x + offset->x, .y = rect->y + offset->y, .w = rect->w, .h = rect->h };
}

rect_t Rect_inset(rect_t const *rect, float inset) {
    return (rect_t){
        .x = rect->x + inset, .y = rect->y + inset,
        .w = rect->w - inset * 2, .h = rect->h - inset * 2,
    };
}

/* The smallest axis-aligned box holding every point; an empty list gives an empty box at the origin. */
rect_t Rect_bounds(vec2_t const *points, int count) {
    vec2_t lo, hi;
    if (!points || count <= 0) return (rect_t){ 0 };
    lo = hi = points[0];
    for (int i = 1; i < count; i++) {
        lo.x = fminf(lo.x, points[i].x); lo.y = fminf(lo.y, points[i].y);
        hi.x = fmaxf(hi.x, points[i].x); hi.y = fmaxf(hi.y, points[i].y);
    }
    return (rect_t){ lo.x, lo.y, hi.x - lo.x, hi.y - lo.y };
}

vec2_t Rect_center(rect_t const *rect) {
    vec2_t const center = {
        rect->x + rect->w * 0.5f,
        rect->y + rect->h * 0.5f,
    };
    return center;
}
