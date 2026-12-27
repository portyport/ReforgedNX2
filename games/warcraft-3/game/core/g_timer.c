#include "g_local.h"
#include "script/handle_ids.h"
#include "core/g_timer.h"
#include "script/wait_clock.h"
#include "skills/s_hit_clock.h"
#include "jass/jass.h"

/* A countdown never starts or reloads below this, so a callback that restarts its timer at 0 s cannot stall the
 * frame. 1.29.2 floors a period at 0.1 ms: a 0.0 s and a 0.00005 s periodic timer both expired 10002 times a second,
 * as a 0.0001 s one did (measured for issue #811). Counting whole milliseconds fired them 1000 times (#879). */
#define TIMER_MIN_PERIOD 1 // ticks; one TIMER_TICKS_PER_MS tick, 0.1 ms, the smallest period 1.29.2 runs

static uint32_t TimerDialogPlayerMask(void) {
    uint32_t mask = 0;
    FOR_LOOP(i, MIN((uint32_t)game.max_clients, (uint32_t)MAX_CLIENTS)) {
        uint32_t number = game.clients[i].ps.number;
        if (number < MAX_CLIENTS) mask |= 1u << number;
    }
    return mask;
}

static int64_t TimerDialogDisplaySeconds(timerdialog_t const *dialog) {
    if (dialog->real_time_end_ms < 0.0) return -1;
    if (dialog->real_time_end_ms > 0.0) {
        double const remaining = (dialog->real_time_end_ms - gi.MonotonicMilliseconds()) / 1000.0;
        return (uint32_t)MIN((double)UINT32_MAX, MAX(0.0, remaining));
    }
    uint64_t const ticks = G_TimerRemaining(dialog->timer), second = 1000u * TIMER_TICKS_PER_MS;
    return (uint32_t)(ticks / second + (ticks % second != 0));
}

/* Players who see a dialog whose whole second changed since it was last shown. Every displayed dialog is drawn in one
 * row (issue #474), so any one of them ticking resends the row; a per-player cache of the lowest dialog missed the
 * others' ticks. Display, title, colour and destroy changes dirty their players where they happen. */
static uint32_t TimerDialogTickedPlayers(void) {
    uint32_t mask = 0;
    FOR_LOOP(i, MAX_TIMERDIALOGS) {
        timerdialog_t const *dialog = &level.timer_dialogs[i];
        int32_t seconds;
        if (!dialog->inuse || !dialog->visible_clients) continue;
        seconds = (int32_t)TimerDialogDisplaySeconds(dialog);
        if (seconds == level.timer_dialog_shown_seconds[i]) continue;
        level.timer_dialog_shown_seconds[i] = seconds;
        mask |= dialog->visible_clients;
    }
    return mask;
}

/* Every GUI "Wait (game-time)" (Blizzard.j PolledWait) creates and destroys a timer, so slots that were never reused
 * ran out after 4096 waits and long spawn games stopped. A destroyed timer is reused once it has been dead for
 * TIMER_REUSE_DELAY_MS, oldest first, which leaves stale handles a grace period; the bumped generation keeps an old
 * timer's pending callbacks from firing on the new one. With every slot taken, the oldest destroyed one is used. */
#define TIMER_REUSE_DELAY_MS 10000

gtimer_t *G_AllocJassTimer(void) {
    gtimer_t *timer = NULL, *oldest = NULL;
    FOR_LOOP(i, level.num_timers) {
        gtimer_t *candidate = &level.timers[i];
        if (candidate->destroyed && (!oldest || candidate->destroyed_at < oldest->destroyed_at)) oldest = candidate;
    }
    if (oldest && (level.time - oldest->destroyed_at >= TIMER_REUSE_DELAY_MS || level.num_timers >= MAX_TIMERS))
        timer = oldest;
    else if (level.num_timers < MAX_TIMERS)
        timer = &level.timers[level.num_timers++];
    if (!timer) return NULL;
    uint32_t const generation = timer->generation + 1;
    uint32_t const lifetime = timer->lifetime_serial + 1;
    memset(timer, 0, sizeof(*timer));
    timer->generation = generation;
    timer->lifetime_serial = lifetime;
    return timer;
}

timerdialog_t *G_AllocTimerDialog(gtimer_t *timer) {
    FOR_LOOP(i, MAX_TIMERDIALOGS) if (!level.timer_dialogs[i].inuse) {
        timerdialog_t *dialog = &level.timer_dialogs[i];
        memset(dialog, 0, sizeof(*dialog));
        dialog->inuse = true;
        dialog->serial = ++level.board_serial;
        dialog->script_id = G_AllocJassObjectId(NULL);
        dialog->timer = timer;
        WC3_TIMERDIALOG_LOG("create dialog=%ld timer=%p running=%d remaining=%llu\n",
                            (long)i, (void *)timer, timer ? timer->running : 0,
                            (unsigned long long)G_TimerRemaining(timer));
        return dialog;
    }
    return NULL;
}

void G_FreeTimerDialog(timerdialog_t *dialog) {
    uint32_t dirty;
    if (!dialog || !dialog->inuse) return;
    dirty = dialog->visible_clients;
    G_EndJassNumber(dialog->script_id);
    memset(dialog, 0, sizeof(*dialog));
    level.timer_dialog_dirty_clients |= dirty;
    G_TimerDialogsHidden(dirty);
}

void G_SetTimerDialogVisible(timerdialog_t *dialog, player_t *player, bool visible) {
    uint32_t mask, old_mask;
    if (!dialog || !dialog->inuse) return;
    if (player) {
        uint32_t number = PLAYER_NUM(player);
        if (number >= MAX_CLIENTS) return;
        mask = 1u << number;
    } else {
        mask = TimerDialogPlayerMask();
    }
    old_mask = dialog->visible_clients;
    dialog->visible_clients = visible ? (old_mask | mask) : (old_mask & ~mask);
    level.timer_dialog_dirty_clients |= mask;
    G_TimerDialogsHidden(old_mask & ~dialog->visible_clients);
    G_TimerDialogsShown(dialog->visible_clients & ~old_mask);
    WC3_TIMERDIALOG_LOG("display dialog=%ld player=%d visible=%d clients=0x%08x->0x%08x timer_running=%d remaining=%llu\n",
                        (long)(dialog - level.timer_dialogs), player ? (int)PLAYER_NUM(player) : -1,
                        visible, (unsigned)old_mask, (unsigned)dialog->visible_clients,
                        dialog->timer ? dialog->timer->running : 0,
                        (unsigned long long)G_TimerRemaining(dialog->timer));
}

bool G_IsTimerDialogVisible(timerdialog_t const *dialog, player_t const *player) {
    uint32_t mask;
    if (!dialog || !dialog->inuse) return false;
    if (player) {
        uint32_t number = PLAYER_NUM(player);
        return number < MAX_CLIENTS && (dialog->visible_clients & (1u << number));
    }
    mask = TimerDialogPlayerMask();
    return mask && (dialog->visible_clients & mask) == mask;
}

void G_MarkTimerDialogDirty(timerdialog_t const *dialog) {
    if (dialog && dialog->inuse) level.timer_dialog_dirty_clients |= dialog->visible_clients;
}

void G_SetTimerDialogRealTime(timerdialog_t *dialog, float seconds) {
    if (!dialog || !dialog->inuse) return;
    dialog->real_time_end_ms = seconds > 0.0f ? gi.MonotonicMilliseconds() + 1000.0 * seconds : -1.0;
    G_MarkTimerDialogDirty(dialog);
}

void G_ClearTimerDialogRealTime(void) {
    FOR_LOOP(i, MAX_TIMERDIALOGS) level.timer_dialogs[i].real_time_end_ms = 0.0;
}

/* HH:MM:SS, hours shown at zero too: 1.29.2 drew a 90 s dialog as "00:00:39" and a 3725 s one as "01:01:14" on a probe
 * map, where we drew MM:SS ("62:05"). */
void G_FormatTimerDialogValue(timerdialog_t const *dialog, string_t out, size_t out_size) {
    if (!out || !out_size) return;
    int64_t const seconds = TimerDialogDisplaySeconds(dialog);
    if (seconds < 0) {
        *out = '\0';
        return;
    }
    snprintf(out, out_size, "%02u:%02u:%02u", (unsigned)(seconds / 3600), (unsigned)(seconds / 60 % 60),
             (unsigned)(seconds % 60));
}

uint64_t G_TimerRemaining(gtimer_t const *timer) { return timer ? timer->remaining : 0; }

/* A script's seconds as ticks, to the nearest one: 0.0002f is 1.9999999 ticks and must stay 2. */
uint64_t G_TimerTicks(float seconds) { return (uint64_t)llroundf(MAX(0.0f, seconds) * 1000.0f * TIMER_TICKS_PER_MS); }

float G_TimerSeconds(uint64_t ticks) { return (float)((double)ticks / (1000.0 * TIMER_TICKS_PER_MS)); }

/* The game time in ticks, to the one: a timer started 0.1 ms after another has the same level.timer_at. */
uint64_t G_TimerMoment(void) {
    return (uint64_t)(level.timer_at ? level.timer_at : level.time) * TIMER_TICKS_PER_MS - level.timer_early;
}

/* During its own expiry, a periodic timer reports the completed period even though it has re-armed (#1796).
 * A zero or negative period still counts down one scheduling tick. It reports no elapsed time before expiry. */
float G_TimerElapsed(gtimer_t const *timer, bool own_expiry) {
    if (!timer) return 0.0f;
    bool const expiring = timer->periodic && own_expiry && timer->remaining == MAX(timer->duration, TIMER_MIN_PERIOD);
    if (expiring || !timer->remaining)
        return timer->duration ? G_TimerSeconds(timer->duration) : timer->negative_timeout;
    return G_TimerSeconds(timer->duration - MIN(timer->duration, timer->remaining));
}

void G_TimerStart(gtimer_t *timer, uint64_t ticks, bool periodic, jassFunc_t const *handler) {
    if (!timer) return;
    timer->generation++;
    timer->start_order = ++level.last_timer_start_order;
    timer->negative_timeout = 0.0f;
    timer->handler = handler; timer->duration = ticks; timer->remaining = MAX(ticks, TIMER_MIN_PERIOD);
    timer->periodic = periodic; timer->paused = false; timer->running = true;
    FOR_LOOP(i, MAX_TIMERDIALOGS) if (level.timer_dialogs[i].inuse && level.timer_dialogs[i].timer == timer)
        WC3_TIMERDIALOG_LOG("start dialog=%d duration=%llu periodic=%d visible=0x%08x\n",
                            i, (unsigned long long)ticks, periodic,
                            (unsigned)level.timer_dialogs[i].visible_clients);
}

void G_TimerPause(gtimer_t *timer) {
    if (!timer || !timer->running || timer->paused) return;
    timer->generation++;
    timer->paused = true;
}

void G_TimerResume(gtimer_t *timer) {
    if (!timer || !timer->running || !timer->paused) return;
    timer->paused = false;
}

void G_TimerDestroy(gtimer_t *timer) {
    if (!timer || timer->destroyed) return;
    G_EndJassNumber(timer->script_id);
    timer->generation++;
    timer->running = false;
    timer->paused = true;
    timer->destroyed = true;
    timer->destroyed_at = level.time;
    /* An expiry registration on this timer could otherwise fire for the timer that reuses the slot. */
    FOR_LOOP(i, level.events.registry_high_water) {
        event_t *event = &level.events.handlers[i];
        if (event->inuse && event->type == EVENT_GAME_TIMER_EXPIRED && event->timer == timer) G_RetireEvent(event);
    }
}

bool G_TimerCoroutineValid(handle_t handle, uint32_t generation) {
    gtimer_t const *timer = handle;
    /* A one-shot timer is marked not-running when it expires, but its handler
     * still must run. Periodic timers remain running until explicitly paused. */
    return timer && !timer->paused && timer->generation == generation &&
        (!timer->periodic || timer->running);
}

void G_UpdateTimerDialogs(void) {
    level.timer_dialog_dirty_clients |= TimerDialogTickedPlayers();
    FOR_LOOP(i, MIN((uint32_t)game.max_clients, (uint32_t)MAX_CLIENTS)) {
        gameClient_t *client = &game.clients[i];
        uint32_t player_num = client->ps.number;
        edict_t *ent;

        if (!client->connected || player_num >= MAX_CLIENTS) continue;
        if (!(level.timer_dialog_dirty_clients & (1u << player_num))) continue;
        ent = G_GetPlayerEntityByNumber(player_num);
        if (!ent || !ent->client) continue;
        UI_WriteTimerDialogs(ent);
        level.timer_dialog_dirty_clients &= ~(1u << player_num);
    }
}

/* One expiry: the timer's callback and its expiry triggers, run now (until they finish or wait), so each sees the
 * timers as they stand at its own moment and what an earlier expiry of the frame did, as in 1.29.2. */
static void G_TimerExpire(gtimer_t *timer) {
    timer->remaining = timer->periodic ? MAX(timer->duration, TIMER_MIN_PERIOD) : 0;
    timer->running = timer->periodic;
    if (timer->handler)
        jass_resume(level.vm, jass_startcoroutine(level.vm, &MAKE(jassContext_t,
            .func = timer->handler, .timer = timer,
            .timer_generation = timer->generation, .timer_pending = true)));
    jass_settimercontext(timer);
    /* Up to the last registration, read again each time as a trigger may add one: a timer that runs every 0.03 s walked
     * all MAX_EVENTS slots for each expiry. */
    for (uint32_t i = 0; i < G_EventRegistryHighWater(); i++) {
        event_t const *event = &level.events.handlers[i];
        if (event->inuse && event->type == EVENT_GAME_TIMER_EXPIRED && event->timer == timer)
            jass_calltriggerwithtimer(level.vm, event->trigger, timer);
    }
    jass_settimercontext(NULL);
}

/* The counting timer that expires first within `left` ticks. On a tie, 1.29.2 fires the first start. */
static gtimer_t *G_NextTimer(uint64_t left) {
    gtimer_t *next = NULL;
    FOR_LOOP(i, level.num_timers) {
        gtimer_t *timer = &level.timers[i];
        if (timer->running && !timer->paused && timer->remaining <= left &&
            (!next || timer->remaining < next->remaining ||
             (timer->remaining == next->remaining && timer->start_order < next->start_order)))
            next = timer;
    }
    return next;
}

/* Count every running timer down by `ticks`. */
static void G_AdvanceTimers(uint64_t ticks, bool held) {
    S_AdvanceFrameRegen(ticks);
    if (held) return;
    FOR_LOOP(i, level.num_timers) {
        gtimer_t *timer = &level.timers[i];
        if (timer->running && !timer->paused) timer->remaining = timer->remaining > ticks ? timer->remaining - ticks : 0;
    }
}

/* Run this frame's FRAMETIME through the timers in time order: every expiry that falls in it fires at its own moment,
 * with the other timers counted down to that moment, as 1.29.2 does (issue #811: its 0.02 s periodic timer counted
 * 1000 in exactly 20 s, each expiry saw its own TimerGetElapsed, and a 0.03 s and a 0.05 s timer interleaved by time).
 * Taking one frame off each timer and firing it at most once ran every short period at 10 Hz. A timer a callback
 * starts, pauses or resumes counts from that moment. Countdown rather than a level.time deadline: a save carries no
 * clock-absolute state, so a loaded timer resumes with exactly the time it had left. */
void G_RunTimers(void) {
    uint64_t const frame = (uint64_t)FRAMETIME * TIMER_TICKS_PER_MS;
    uint64_t left = frame;
    scriptFrame_t scripts = G_ScriptFrame();
    bool const override = level.timeofday.false_time.active;
    gtimer_t *timer;
    /* A false clock consumes one whole frame, even when it expires during this update. */
    if (override) G_UpdateTimeOfDay();
    S_CollectFrameHits();
    for (;;) {
        uint64_t hit_left;
        timer = scripts.held ? NULL : G_NextTimer(left);
        /* On a tie the timer still sees the pre-hit state, as at the frame boundary. */
        bool const hit = S_NextFrameHit(&hit_left) && (!timer || left - hit_left < timer->remaining);
        uint64_t const next = hit ? left - hit_left : timer ? timer->remaining : UINT64_MAX;
        uint64_t const script = G_NextScriptTime(&scripts, frame - left, timer && !timer->remaining);
        bool const dispatch = script <= frame && script - (frame - left) <= next;
        if (!dispatch && !timer && !hit) break;
        uint64_t const at = dispatch ? script - (frame - left) : next;
        G_AdvanceTimers(at, scripts.held);
        if (!override) G_AdvanceDayClock(at / (1000.0 * TIMER_TICKS_PER_MS));
        left -= at;
        level.timer_at = level.time - (uint32_t)(left / TIMER_TICKS_PER_MS);
        level.timer_early = (uint32_t)(left % TIMER_TICKS_PER_MS);
        if (dispatch) G_RunScriptTime(&scripts, script);
        else if (hit) S_RunFrameHit();
        else {
            level.timer_order = timer->start_order;
            G_TimerExpire(timer);
        }
        level.timer_order = 0;
        level.timer_at = level.timer_early = 0;
    }
    G_AdvanceTimers(left, scripts.held);
    if (!override) G_AdvanceDayClock(left / (1000.0 * TIMER_TICKS_PER_MS));
}
