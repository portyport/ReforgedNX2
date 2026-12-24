/* A transport's Load order (Aloa): the transport goes to the unit and takes it (#1687). The hold itself, boarding and
 * unloading are in s_cargo.c. */
#include "s_cargo_load.h"
#include "s_cargo_query.h"

#define BZ_ALOA MAKEFOURCC('A','l','o','a')

/* 1.29.2 took the Footman 152 to 156 between centres (zeppelin-load.j): Load's own 80, not the hold's 160, beyond
 * both collisions (Zeppelin 48, Footman 31). */
static float cargo_load_reach(edict_t *transport, edict_t *target) {
    uint32_t const alias = S_CargoActorAbilityAlias(transport, BZ_ALOA);
    float const range = alias ? MAX(0.0f, G_AbilityLevel(alias, 1)->range) : 0.0f;
    return range + transport->collision + target->collision;
}

void S_CargoOrderEnd(edict_t *transport) {
    transport->goalentity = NULL;
    transport->orders->resource_goal = NULL;
    unit_stand(transport);
}

static void cargo_load_done(edict_t *transport) {
    if (S_WorkCastFinish(transport)) S_CargoOrderEnd(transport);
}

/* The unit is aboard and the order ends on the next think: 1.29.2's SPELL_FINISH came 0.02 s after the load. */
static umove_t cargo_load_move_done = { "stand", cargo_load_done, NULL, CAbilityCargoLoad };

/* Fix (#3201): the transport is at the unit. Load raises its spell events there, naming the unit and its place, and
 * takes it after them, so a "stop" in the EFFECT trigger leaves it out (cargo-spell-events.j). Ours raised none. The
 * unit taken gets a stop and, with Defend, an undefend event, as 1.29.2's Footman did. */
static void cargo_load_take(edict_t *transport, edict_t *target) {
    unit_setmove(transport, &cargo_load_move_done);
    if (!S_WorkCastBegin(transport, S_CargoActorAbilityAlias(transport, BZ_ALOA), target, &target->s.origin2) ||
        !S_CargoBoardTargetValid(target, transport)) return;
    G_PublishIssuedImmediateOrder(target, G_OrderId("stop"), target->s.player, "stop");
    if (S_UnitAbilityForOrder(target, "undefend", true))
        G_PublishIssuedImmediateOrder(target, G_OrderId("undefend"), target->s.player, "undefend");
    S_CargoTryLoad(transport, target);
}

/* The load order's walk: the unit stands where it is and the transport comes to it. */
static void ai_cargo_load_walk(edict_t *transport) {
    edict_t *target = transport->orders->resource_goal;

    if (!S_CargoBoardTargetValid(target, transport)) {
        S_CargoOrderEnd(transport);
        return;
    }
    transport->goalentity = target;
    if (!S_MoveToLoadRange(transport, cargo_load_reach(transport, target))) return;
    cargo_load_take(transport, target);
    if (transport->currentmove == &cargo_load_move_done) cargo_load_done(transport); /* a frame is longer than 0.02 s */
}

static umove_t cargo_load_move_walk = { "walk", ai_cargo_load_walk, NULL, CAbilityCargoLoad, .travel = true };

/* A script's load order on a unit (IssueTargetOrder(zeppelin, "load", unit)): 1.29.2 answered true for an own unit
 * at any distance and false for an enemy, with no event. A transport that cannot move takes only a unit in reach, as
 * its button does. TODO: 1.29.2's Burrow refuses it (cargo-spell-events.j), and a mine's spell events are not measured. */
bool S_CargoOrderLoad(edict_t *transport, edict_t *target) {
    if (!S_CargoBoardTargetValid(target, transport)) return false;
    if ((transport->aiflags & AI_IMMOBILE) || !S_UnitCanTranslate(transport)) return S_CargoTryLoadOrdered(transport, target);
    transport->orders->resource_goal = target;
    transport->goalentity = target;
    move_reset_progress(transport);
    unit_setmove(transport, &cargo_load_move_walk);
    return true;
}

/* A unit in reach is taken inside the order call, as in 1.29.2; it waited for the transport's next think. */
bool S_CargoLoadStartNow(edict_t *transport) {
    edict_t *target = transport->currentmove == &cargo_load_move_walk ? transport->orders->resource_goal : NULL;
    if (!target) return false;
    if (Vector2_distance(&transport->s.origin2, &target->s.origin2) <= cargo_load_reach(transport, target))
        cargo_load_take(transport, target);
    return true;
}

bool S_CargoLoadMoveLeave(edict_t *transport, abilityCall_t const *call) {
    if (!transport || (transport->currentmove != &cargo_load_move_walk && transport->currentmove != &cargo_load_move_done) ||
        (call && call->next_move_proc == CAbilityCargoLoad)) return false;
    S_WorkCastCut(transport);
    transport->orders->resource_goal = NULL;
    return true;
}
