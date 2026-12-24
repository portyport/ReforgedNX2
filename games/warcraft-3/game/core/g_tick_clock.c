/*
 * g_tick_clock.c -- 1.29.2's game clock, for the few orders of events our 100 ms frames cannot show. The measurements
 * are in docs/games/warcraft-3/tick-clock.md.
 */
#include "core/g_tick_clock.h"
#include "common/shared.h"

#include <math.h>

#define TICK_STEP 0.005f // seconds; one update of 1.29.2, the float itself (0.00499999988) and not 5 ms
#define TICK_LAP 300.0 // seconds; the clock starts over here, keeping what is above; no finish fits a lap of 290 or 310
#define TICK_MANTISSA 24 // bits of a float's mantissa, which every sum is cut to

/* One step from x. The sum is a float rounded toward zero, so the steps shorten as the clock rises: 4.99916 ms from 16
 * to 32 s, 4.99725 ms to 128 s, 4.98962 ms to 256 s. */
static double tick_add(double x) {
    double const sum = x + (double)TICK_STEP;
    int exponent;
    frexp(sum, &exponent);
    double const unit = ldexp(1.0, exponent - TICK_MANTISSA);
    return floor(sum / unit) * unit;
}

tickClock_t G_TickClock(double seconds) {
    double lap = 0, x = 0;
    for (;;) {
        double next = tick_add(x);
        int exponent;
        frexp(next, &exponent);
        double const top = ldexp(1.0, exponent), goal = MIN(MIN(top, TICK_LAP), seconds - lap);
        /* Every step within one power of two is as long as the last: take all but the last of them at once. */
        double const steps = x > 0 && x >= top / 2 ? floor((goal - x) / (next - x)) - 1 : 0;
        if (steps > 0) {
            x += steps * (next - x);
            next = tick_add(x);
        }
        if (next >= TICK_LAP) next -= TICK_LAP, lap += TICK_LAP, x -= TICK_LAP;
        if (lap + next > seconds) return MAKE(tickClock_t, lap + x, lap + next);
        x = next;
    }
}

/* A start counts from the step before it, and the end is the first step that reaches the whole time. */
bool G_TicksDone(uint32_t start, double seconds, uint32_t now) {
    double const due = G_TickClock(start / 1000.0).at + seconds;
    tickClock_t const end = G_TickClock(due);
    return (end.at >= due ? end.at : end.next) <= now / 1000.0;
}
