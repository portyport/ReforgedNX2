#ifndef rect_h
#define rect_h

#include "vector2.h"

typedef struct rect {
    float x, y, w, h;
} rect_t;

int Rect_contains(rect_t const *rect, vec2_t const *point);
rect_t Rect_scale(rect_t const *rect, float scale);
rect_t Rect_div(rect_t const *rect, int res);
rect_t Rect_inset(rect_t const *rect, float inset);
rect_t Rect_offset(rect_t const *rect, vec2_t const *offset);
vec2_t Rect_center(rect_t const *rect);
rect_t Rect_bounds(vec2_t const *points, int count);

#endif /* rect_h */
