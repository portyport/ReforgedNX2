#include "g_local.h"

/* Gameplay changes phase 0.01 game hours past each authored boundary on the running 1.29.2 clock (#2347). */
#define DAY_NIGHT_OFFSET 0.01f
#define JUMP_MARGIN 0.005f // game hours; 1.29.2 keeps the previous phase within this distance (#2347)

void G_SetTimeOfDayScale(float scale) {
    /* Retail ignores a zero request. SuspendTimeOfDay owns the clock's pause (#2346). */
    if (scale != 0.0f && isfinite(scale))
        level.timeofday.scale = scale;
}

float G_GetTimeOfDayScale(void) {
    return level.timeofday.scale != 0.0f ? level.timeofday.scale : 1.0f;
}

static bool is_day(float hour, float offset) {
    float const dawn = game.constants.dawnTimeGameHours, dusk = game.constants.duskTimeGameHours;
    return hour >= dawn + offset && hour < dusk + offset;
}

/* Backward jumps to exactly 5.995 and 17.995 both yielded daylight on the stock clock. */
static bool early_day(float hour) {
    return hour >= game.constants.dawnTimeGameHours - JUMP_MARGIN &&
           hour <= game.constants.duskTimeGameHours - JUMP_MARGIN;
}

/* The existing running cutoff keeps the earlier phase until the clock leaves the window.
 * Select it before waking creeps so synchronous reads and the next clock step agree (#1406). */
static void queue_hour(float value, bool day) {
    if (!level.timeofday.false_time.active)
        level.timeofday.advanced = early_day(value) != day;
    level.timeofday.pending = value;
    level.timeofday.pending_valid = true;
    G_WakeCreepsIfDay();
}

/* Explicit day/night cheats select the requested phase even at the boundary. */
void G_SetTimeOfDay(float value) { queue_hour(value, is_day(value, 0)); }

/* #2347: scripted jumps used to discard the phase. Daylight can approach either boundary,
 * but jumping from late night to dawn or early morning to dusk crosses the other boundary first. */
void G_SetScriptTimeOfDay(float value) {
    float const dawn = game.constants.dawnTimeGameHours, dusk = game.constants.duskTimeGameHours;
    bool day;
    if (!G_IsNight())
        day = value >= dawn - JUMP_MARGIN && value < dusk + JUMP_MARGIN;
    else if (G_GetTimeOfDay() < dawn + DAY_NIGHT_OFFSET)
        day = value > dawn + JUMP_MARGIN && value < dusk;
    else
        day = value >= dawn && value <= dusk - JUMP_MARGIN;
    queue_hour(value, day);
}

void G_AdvanceDayNight(float before) {
    /* A scripted jump into either boundary window keeps its chosen phase as the clock leaves that window. */
    if (!level.timeofday.advanced)
        level.timeofday.advanced = early_day(before) == is_day(before, DAY_NIGHT_OFFSET);
}

bool G_IsNight(void) {
    float const hour = G_GetTimeOfDay();
    if (G_IsFalseTimeOfDay()) return !is_day(hour, 0);
    return level.timeofday.advanced ? !is_day(hour, DAY_NIGHT_OFFSET) : !early_day(hour);
}
