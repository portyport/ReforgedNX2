#ifndef CORE_G_TICK_CLOCK_H
#define CORE_G_TICK_CLOCK_H

#include <stdbool.h>
#include <stdint.h>

/* The game clock of 1.29.2 (#2342): the steps its units are updated on, about 5 ms apart, where ours are FRAMETIME.
 * Scripts wake between two steps at their exact time, so which side of a wake an update falls on depends on these. */
typedef struct {
    double at, next; /* seconds: the last step at or before the time asked for, and the one after it */
} tickClock_t;

tickClock_t G_TickClock(double seconds);
/* Whether 1.29.2 has finished at `now` (ms) what was begun at `start` (ms) and takes `seconds`. */
bool G_TicksDone(uint32_t start, double seconds, uint32_t now);

#endif
