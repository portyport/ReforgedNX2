#ifndef S_CARGO_TURN_H
#define S_CARGO_TURN_H
#include "s_cargo_lane.h"
#include "s_hit_clock.h"

#define BOARD_FACE_ANGLE 0.2f // radians; 1.29.2 admits an aligned Peon and turns one 11.49 degrees off first

/* Turn counts exclude the lower bound. A timer wins a tie with a movement update. */
static void cargo_start_turn(edict_t *unit) {
    if (level.timer_at) unit->movement->leg_started = level.timer_at - 1;
    unit_setanimation(unit, "stand");
    S_QueueFrameMove(unit);
}

/* Board checks facing before each turn. The first update can coincide with a map timer,
 * which runs first. An aligned passenger still waits for that update (#2273). */
static bool cargo_turn_due(edict_t *unit, uint64_t *remaining) {
    edict_t *hold = unit->goalentity;
    uint32_t const from = unit->movement->leg_started;
    if (!move_turn_count(from)) return false;
    vec2_t const dir = Vector2_sub(&hold->s.origin2, &unit->s.origin2);
    float const off = Vector2_len(&dir) > 0.001f ? acosf(cosf(atan2f(dir.y, dir.x) - unit->facing)) : 0;
    uint32_t const start = level.time > FRAMETIME ? level.time - FRAMETIME : 0;
    int32_t const lag = off > BOARD_FACE_ANGLE && unit->unitinfo.TurnSpeed > 0
        ? unit_turn_lag(unit, off, BOARD_FACE_ANGLE, from)
        : (int32_t)(level.time - S_NextMoveUpdate(MAX(from, start)));
    if (lag < 0) return false;
    *remaining = lag * TIMER_TICKS_PER_MS;
    return true;
}

/* A walk that has already taken a distance sample turned on its approach. */
static bool cargo_turning(edict_t *unit) {
    return unit->currentmove && unit->currentmove->proc == CAbilityBattlestations &&
        unit->currentmove->travel && unit->movement->last_distance < 0 && unit->goalentity &&
        unit->goalentity->inuse && S_CargoIsBurrow(unit->goalentity);
}

/* The entity pass advances incomplete turns even when no admission fell in the timer pass. */
static bool cargo_turn_pending(edict_t *unit) {
    if (!cargo_turning(unit)) return false;
    uint64_t left;
    bool const ready = cargo_turn_due(unit, &left);
    unit_facefrom(unit, unit->movement->leg_started);
    return !ready;
}
#endif
