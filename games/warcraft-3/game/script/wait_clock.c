#include "g_local.h"
#include "jass/jass.h"
#include "script/wait_clock.h"

/* A script turn takes 100 real ms. Retail's one-second waits take 11 turns at 60/80/100 game ms
 * each on Slow/Normal/Fast. Derive those from the same pacing as the server, without sampling wall time. */
uint32_t G_ScriptStep(void) {
    uint32_t const tick = G_GameSpeedTickMsec(level.setup.speed);
    return level.scriptsStarted ? (FRAMETIME * FRAMETIME + tick / 2) / tick : FRAMETIME;
}

/* Showing a dialog from running script lets the next turn finish. Restoring an existing dialog or
 * closing another client's connection has no opening turn. An intervening close cancels the request. */
void G_DialogPauseOpening(bool dialog) {
    if (!dialog) level.pause.dialog = 0;
    else if (!level.modal_paused && !level.script_paused && !level.pause.by && level.started &&
             level.vm && jass_isrunning(level.vm))
        level.pause.dialog = (level.timer_at ? level.timer_at : level.time) + 1;
}

/* Keep any older input ahead of the answer and leave newer events to the ordinary frame pass. */
static uint32_t dialog_events(void) {
    for (uint32_t n = level.events.write; n > level.events.read; --n) {
        EVENTTYPE const type = G_QueuedEvent(n - 1)->type;
        if (type == EVENT_DIALOG_CLICK || type == EVENT_DIALOG_BUTTON_CLICK) return n;
    }
    return 0;
}

/* In 1.29.2 the button event followed the last pre-pause wake by a quarter turn on all three
 * speeds (15/20/25 game ms). It precedes the timer pulse at that instant and the next wake. */
scriptFrame_t G_ScriptFrame(void) {
    if (!level.vm || level.time < FRAMETIME) return (scriptFrame_t){0};
    uint32_t const step = G_ScriptStep();
    uint32_t const offset = level.pause.dialog_held ? step / 4 : 0;
    uint32_t const turn = jass_waitframe(level.vm, level.time - FRAMETIME, step, offset);
    level.pause.dialog_held = false;
    return (scriptFrame_t){
        .step = step * TIMER_TICKS_PER_MS, .turn = turn * TIMER_TICKS_PER_MS,
        .answer = offset ? offset * TIMER_TICKS_PER_MS : UINT64_MAX, .events = offset ? dialog_events() : 0,
    };
}

/* PauseGame stops the script clocks at the next quarter turn. Requests at .540, 4.577 and 8.615
 * stopped at .550, 4.600 and 8.625 on Fast, before the pulse tied there. A dialog stops on a turn. */
uint64_t G_NextScriptTime(scriptFrame_t const *frame, uint64_t elapsed, bool timer_due) {
    if (!frame->step || frame->held) return UINT64_MAX;
    /* A dialog finishes the opening turn, including timers tied with its last wake. */
    if (level.modal_paused && !level.pause.dialog) return timer_due ? UINT64_MAX : elapsed;
    if (level.script_paused) return elapsed + (frame->turn - elapsed) % (frame->step / 4);
    return MIN(frame->turn, frame->answer);
}

/* A dialog opened by this turn gets the following one. An older opening can now stop the server. */
void G_RunScriptTime(scriptFrame_t *frame, uint64_t elapsed) {
    uint32_t const at = level.timer_at;
    if (level.script_paused || (level.modal_paused && !level.pause.dialog)) {
        frame->held = true;
        jass_freezewaits(level.vm, level.time - at);
        return;
    }
    if (elapsed == frame->answer) {
        frame->answer = UINT64_MAX;
        G_RunEventsThrough(frame->events);
        return;
    }
    frame->turn += frame->step;
    if (!jass_runwaits(level.vm, at, 0, level.pause.dialog)) return;
    if (!level.pause.dialog || at < level.pause.dialog) return;
    jass_waitboundary(level.vm, at);
    level.pause.dialog = 0;
    level.pause.dialog_held = true;
    G_RefreshPauseState();
}

static bool script_pause_runs(void) {
    return level.vm && level.script_paused && !level.modal_paused && !level.pause.by && !G_ScoreTransitionTerminal();
}

/* Only PauseGame leaves script waits and events running. A resumed action can release it, open a menu or
 * finish the match. Check ownership again between turns when the server delivers a batch.
 * Fix (#2994): the events of a paused turn run as a frame's do. Escape's trigger could not end a pause, and a thread
 * that a chat line started slept for good: its first wake waits for a run of events, and none came. */
void G_PausedScriptTurns(uint32_t msec) {
    while (msec && script_pause_runs()) {
        G_RunEvents();
        jass_runevents(level.vm);
        if (!script_pause_runs()) return;
        uint32_t const part = MIN(msec, FRAMETIME);
        uint32_t const active = jass_waitstep(level.vm);
        jass_runwaits(level.vm, level.time, part * (active ? active : G_ScriptStep()) / FRAMETIME, 0);
        msec -= part;
    }
}
