#ifndef UNITS_PRODUCTION_TICK_H
#define UNITS_PRODUCTION_TICK_H

#include <stdbool.h>

/* Whether timed production (training, research, a structure upgrade) is done on this tick: `done` of `total` after a
 * tick that added `step`. 1.29.2 finishes on the tick the time is up (#1720: a 60 s research started at 1.00 ends at
 * 61.00). The engine adds float steps, and 600 x 0.1f sums to just under 60, so a plain `done >= total` finished one
 * tick late; half a step of slack absorbs that rounding and can never finish a real tick early. Used by
 * skills/s_train.c and units/g_building.c, which also give an item no step in the frame it starts. */
static inline bool G_ProductionDue(float done, float total, float step) { return done + step * 0.5f >= total; }

#endif
