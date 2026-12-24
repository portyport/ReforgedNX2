#ifndef WC3_WAIT_CLOCK_H
#define WC3_WAIT_CLOCK_H

#include <stdbool.h>
#include <stdint.h>

/* Script dispatch positions in timer ticks from this frame's start. Held countdowns resume in
 * the next simulation frame, while combat and day time still finish the current server tick. */
typedef struct {
    uint64_t turn, answer, step;
    uint32_t events; /* end of the pending dialog input in the event queue */
    bool held;
} scriptFrame_t;

uint32_t G_ScriptStep(void);
void G_DialogPauseOpening(bool dialog);
scriptFrame_t G_ScriptFrame(void);
uint64_t G_NextScriptTime(scriptFrame_t const *frame, uint64_t elapsed, bool timer_due);
void G_RunScriptTime(scriptFrame_t *frame, uint64_t elapsed);
void G_PausedScriptTurns(uint32_t msec);
void G_RunEventsThrough(uint32_t end);

#endif
