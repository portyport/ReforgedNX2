#ifndef g_day_night_h
#define g_day_night_h

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    int32_t hour;
    int32_t minute;
    int32_t ticks_remaining;
    bool active;
    bool initialized;
} falseTimeofday_t;

typedef struct {
    double elapsed;
    float pending;
    float scale; /* zero-initialized maps use the default rate of 1 */
    bool pending_valid;
    bool suspended;
    bool advanced; /* select running cutoffs, including a jump that keeps the pre-transition phase */
    falseTimeofday_t false_time;
} timeOfDay_t;

bool G_IsNight(void);
void G_SetScriptTimeOfDay(float value);
void G_AdvanceDayNight(float before);
void G_AdvanceDayClock(double seconds);
void G_SetTimeOfDayScale(float scale);
float G_GetTimeOfDayScale(void);

#endif
