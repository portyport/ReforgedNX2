#ifndef G_TIMER_H
#define G_TIMER_H

#include <stdbool.h>
#include <stdint.h>

struct gtimer_s;
struct gtimerdialog_s;
float G_TimerElapsed(struct gtimer_s const *timer, bool own_expiry);
uint64_t G_TimerMoment(void); /* the game time in ticks (TIMER_TICKS_PER_MS), also inside a timer's callback */
void G_SetTimerDialogRealTime(struct gtimerdialog_s *dialog, float seconds);
void G_ClearTimerDialogRealTime(void);

#endif
