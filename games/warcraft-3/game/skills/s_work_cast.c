/*
 * s_work_cast.c - the spell events of a worker's Repair and a transport's Load and Drop (#3201).
 *
 * 1.29.2 casts these commands (tools/parity/probes/work-spell-events.j, cargo-spell-events.j): SPELL_CHANNEL, CAST and
 * EFFECT together as the work begins, FINISH and ENDCAST naming no target as it ends, and ENDCAST alone, still naming
 * the target, when an order or a death cuts it. Ours carried them out in silence, so a map that limits repairs or counts
 * loads by "starts the effect of an ability" never heard them. docs/games/warcraft-3/work-spell-events.md has the
 * timelines.
 */

#include "s_skills.h"
#include "s_channel_end.h"

bool S_WorkCastActive(edict_t const *unit) { return G_GetWorkCast(unit) != NULL; }

static gameEventPointParams_t work_cast_event(edict_t *unit, workCast_t const *cast) {
    edict_t *target = cast->target && cast->target < globals.num_edicts ? globals.edicts + cast->target : NULL;
    if (target && (!target->inuse || target->spawn_time != cast->target_spawn)) target = NULL;
    return MAKE(gameEventPointParams_t, .edict = unit, .value = (int32_t)cast->code, .source = target,
                .point = cast->has_point ? &cast->point : NULL);
}

static bool work_cast_unit_current(edict_t const *unit, uint32_t serial) {
    return unit->inuse && unit->serial == serial && !G_IsDeferredFree(unit) && !M_IsDead(unit);
}

/* A "stop" in the EFFECT trigger keeps the work from happening in 1.29.2, so the triggers run before it does. Each event's
 * run before the next is raised, and a cut in one does not hold back the rest: 1.29.2's potion stopped or its drinker
 * killed at CHANNEL raised ENDCAST, the stop's order or the death, then CAST and EFFECT (item-spell-events.j). The three
 * were queued together, so the order and the death came after them (#3291). */
bool S_WorkCastBegin(edict_t *unit, uint32_t code, edict_t *target, vec2_t const *point) {
    static EVENTTYPE const begins[] = {
        EVENT_PLAYER_UNIT_SPELL_CHANNEL, EVENT_PLAYER_UNIT_SPELL_CAST, EVENT_PLAYER_UNIT_SPELL_EFFECT };
    uint32_t const serial = unit->serial, wanted = target ? target->s.number : 0;
    workCast_t *cast = G_AddWorkCast(unit);
    *cast = (workCast_t){ .component = cast->component, .code = code, .target = wanted,
                          .target_spawn = target ? target->spawn_time : 0, .has_point = point != NULL };
    if (point) cast->point = *point;
    workCast_t const begun = *cast; /* a trigger may free the cast */
    FOR_LOOP(i, sizeof(begins) / sizeof(*begins)) {
        if (!unit->inuse || unit->serial != serial) return false;
        S_SpellPublish(work_cast_event(unit, &begun), begins[i]);
        G_RunEventsNow();
    }
    if (!work_cast_unit_current(unit, serial)) return false;
    cast = G_GetWorkCast(unit);
    return cast && cast->code == code && cast->target == wanted; /* not another order's work begun in a trigger */
}

bool S_WorkCastFinish(edict_t *unit) {
    workCast_t const *cast = G_GetWorkCast(unit);
    if (!cast) return true;
    uint32_t const serial = unit->serial;
    umove_t const *move = unit->currentmove;
    gameEventPointParams_t const params = { .edict = unit, .value = (int32_t)cast->code };
    G_FreeWorkCast(unit);
    S_SpellPublish(params, EVENT_PLAYER_UNIT_SPELL_FINISH);
    S_SpellPublish(params, EVENT_PLAYER_UNIT_SPELL_ENDCAST);
    G_RunEventsNow();
    return work_cast_unit_current(unit, serial) && unit->currentmove == move && !G_GetWorkCast(unit);
}

void S_ItemCastFinish(edict_t *unit) {
    workCast_t const *cast = G_GetWorkCast(unit);
    if (!cast) return;
    gameEventPointParams_t const params = work_cast_event(unit, cast);
    G_FreeWorkCast(unit);
    S_SpellPublish(params, EVENT_PLAYER_UNIT_SPELL_FINISH);
    S_SpellPublish(params, EVENT_PLAYER_UNIT_SPELL_ENDCAST);
    G_RunEventsNow();
}

/* Ends the begun work without a word and hands its ENDCAST to the caller, `params->point` in `point`. */
bool S_TakeWorkCast(edict_t *unit, gameEventPointParams_t *params, vec2_t *point) {
    workCast_t const *cast = G_GetWorkCast(unit);
    if (!cast) return false;
    *params = work_cast_event(unit, cast);
    if (params->point) *point = cast->point, params->point = point;
    G_FreeWorkCast(unit);
    return true;
}

bool S_WorkCastCut(edict_t *unit) {
    gameEventPointParams_t params;
    vec2_t point;
    if (!S_TakeWorkCast(unit, &params, &point)) return false;
    S_SpellPublish(params, EVENT_PLAYER_UNIT_SPELL_ENDCAST);
    return true;
}

void S_WorkStartNow(edict_t *unit) {
    if (!S_RepairStartNow(unit) && !S_CargoLoadStartNow(unit)) S_CoupleStartNow(unit);
}
