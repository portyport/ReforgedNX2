/*
 * s_bind.c -- what a unit that is held where it is still does (#2139).
 *
 * 1.29.2's, for a player's units, with the probes in docs/games/warcraft-3/bound-units.md:
 * - Under a net and in the pause Purge begins with, a unit keeps its order. It turns towards its way, stands, and walks
 *   on when it is free. It fights what it reaches.
 * - A net ends the work a unit does at a place for good: chopping with its order's event again, a channel with `stop`,
 *   repairing and building without one. So it does the way to an enemy (S_AttackNetEnds). The other ways go on
 *   afterwards. Purge ends nothing.
 * - Entangling Roots end every order there was.
 * - Told to walk under any of them, it waits and goes when it is free. Work and forms it refuses under a net and roots.
 * - Cyclone, Sleep, Aerial Shackles and Storm Bolt stun: units/held_orders.c.
 * Ours ended the walk under Purge, refused every walk order under the three, took every other, and a net took the goal
 * away under whatever the unit did: an attack-mover marched on the spot, and a Peasant between two chops read the goal of
 * nobody.
 */
#include "s_skills.h"
#include "units/leave_orders.h"
#include "units/script_order.h"

bool S_UnitIsEntanglingRooted(edict_t const *unit) {
    return unit && G_UnitStatusLevel(unit, MAKEFOURCC('B', 'E', 'e', 'r')); /* Distinct from generic ROOTED: Roots also disarms. */
}

bool S_UnitIsDisarmed(edict_t const *unit) {
    return S_UnitIsEntanglingRooted(unit) ||
           (unit && G_UnitStatusLevel(unit, MAKEFOURCC('B', 'm', 'l', 't')));
}

/* Held where it is, and awake: a net, Entangling Roots, the pause of a Purge. */
bool S_UnitIsBound(edict_t const *unit) {
    return unit_hasstatusstate(unit, WC3_STATUS_STATE_ROOTED) || S_PurgeIsImmobilized(unit);
}

/* Takes an order that walks, at once or, bound, when it is free. */
bool S_UnitTakesWalk(edict_t const *unit) {
    return unit && !S_ManaFlareActive(unit) && !G_UnitStandsFast(unit) && !S_UnitIsCycloned(unit) &&
        !unit_hasstatusstate(unit, WC3_STATUS_STATE_STUNNED);
}

/* Move owns translation eligibility. False means the unit cannot change position this tick. Entangling Roots is also a
 * disarm; attack owns that separate check. */
bool S_UnitCanTranslate(edict_t const *unit) { return S_UnitTakesWalk(unit) && !S_UnitIsBound(unit); }

/* Whether the unit works at a place, a walk there or back and the wait at a mine aside, with the event that ends this
 * work. A miner at work is inside its mine, out of a spell's reach. */
static bool bind_ends_work(edict_t *unit) {
    umove_t const *const move = unit->currentmove;
    abilityProc_t const proc = move && !move->travel ? move->proc : NULL;
    edict_t *const target = G_GetIssuedOrderTarget(unit);
    if (S_SpellIsChanneling(unit)) {
        G_PublishIssuedImmediateOrder(unit, G_OrderId("stop"), unit->s.player, "stop");
        return true;
    }
    /* TODO: a builder that roots catch gets `stop` and `repair` first (net-on-workers.j). */
    if (proc == CAbilityRepair || proc == CAbilityRepairGeneric) return true;
    if (proc != CAbilityHarvest && proc != CAbilityWispHarvest && proc != CAbilityAcolyteHarvest) return false;
    if (target) G_PublishIssuedTargetOrder(unit, G_GetIssuedOrderId(unit), target, unit->s.player, NULL);
    return true;
}

/* A net ends the work and the way to an enemy, and leaves every other order. */
void S_NetEndsWork(edict_t *unit) {
    if (!S_GoldMineWorkerIsInside(unit) && bind_ends_work(unit)) order_stop(unit);
    else S_AttackNetEnds(unit);
}

/* Entangling Roots leave no order; a Defend or Immolation of the unit issues its off order, as in a pause. */
void S_RootsEndOrder(edict_t *unit) {
    if (S_GoldMineWorkerIsInside(unit)) return;
    G_PublishLeaveOrders(unit);
    bind_ends_work(unit);
    order_stop(unit);
}

/* Under a net and roots a worker gathers, repairs and builds nothing, not even where it stands, and the buttons for it
 * are dark (hud/card_lit.c). Purge's pause bars none of it. */
bool S_BindBarsWork(edict_t const *unit) { return unit_hasstatusstate(unit, WC3_STATUS_STATE_ROOTED); }

/* Whether the hold keeps the unit from this ability: each one from Blink (input-held-clicks.j), a net and roots from its
 * work, Unsummon, Call to Arms and every other form (input-held-cards.j). Avatar, Defend, Wind Walk and its other spells
 * it uses as ever. Ours took them all. */
bool S_BindBarsAbility(edict_t const *unit, uint32_t code) {
    static abilityProc_t const work[] = {
        CAbilityHarvest, CAbilityHarvestLumber, CAbilityWispHarvest, CAbilityAcolyteHarvest, CAbilityRepair,
        CAbilityRepairGeneric, CAbilityUnsummon, CAbilityMilitia,
    };
    ability_t const *const ability = S_UnitIsBound(unit) ? S_AbilityItem(code).ability : NULL;
    if (!ability) return false;
    if (ability->proc == CAbilityBlink) return true;
    if (!S_BindBarsWork(unit)) return false;
    FOR_LOOP(i, sizeof(work) / sizeof(*work)) if (ability->proc == work[i]) return true;
    return S_SpellIsForm(code);
}

/* What a worker under a net or roots refuses: every harvest, and a `smart` at a tree, which a click makes a walk to the
 * tree then, as for a unit that gathers no wood (G_SmartTreeWalk). At a mine it refuses a script's `smart`; a click's is
 * taken and lost (S_BindLosesOrder). */
bool S_BindRefusesOrder(edict_t const *unit, cstring_t order, edict_t const *target) {
    if (!S_BindBarsWork(unit)) return false;
    if (!strcmp(order, "harvest")) return true;
    if (strcmp(order, "smart")) return false;
    if (target->targtype == TARG_TREE) return S_HarvestGathers(unit, RETURN_RESOURCE_LUMBER);
    return G_ScriptOrderActive() && S_HarvestGathers(unit, RETURN_RESOURCE_GOLD) &&
        (S_GoldMineCanHarvest(target) || S_GoldMineIsOverlay(target));
}

/* The orders a held unit takes and loses at once, their event aside: a patrol, and a `smart` at an item or a building
 * out of its reach, to which it turns all the same. 1.29.2 ends a `smart` 0.1 to 0.15 s after the click and the turn goes
 * on (input-held-clicks.j). A move, an attack-move and the way after another unit wait for the end of the hold. */
void S_BindLosesOrder(edict_t *unit) {
    uint32_t const order = G_GetCurrentOrderId(unit);
    edict_t *const target = G_GetIssuedOrderTarget(unit);
    bool lost = order == G_OrderId("patrol");
    if (!S_UnitIsBound(unit)) return;
    if (target && order == G_OrderId("smart")) {
        if (G_IsItem(target)) lost = M_DistanceToGoal(unit) > G_ItemReach(ITEM_REACH_PICKUP);
        else if (G_UnitIsStructure(target) && unit->currentmove->proc != CAbilityAttack)
            lost = S_BindBarsWork(unit) || unit->orders->follow_target == target;
    }
    if (!lost) return;
    order_stop(unit);
    G_EndCurrentOrder(unit);
    if (!target) return;
    unit->facegoal = atan2f(target->s.origin2.y - unit->s.origin2.y, target->s.origin2.x - unit->s.origin2.x);
    unit->facestep = unit->unitinfo.TurnSpeed, unit->facefrom = level.time;
}

/* A stun or a pause ends the swing, the chop or the hammering a unit is at, and it stands. The work starts over once the
 * unit is free: 1.29.2 issues its order again (hold-keeps-order.j, input-held-poses.j). Fix (#2139): it froze in its pose
 * and went on with what was left of the swing. The approach of each work starts it, or goes after a target that left. */
void S_WorkStartsOver(edict_t *unit) {
    umove_t const *const move = unit->currentmove;
    if (!move || move->travel) return;
    if (move->proc == CAbilityAttack || move->proc == CAbilityAttackGround) S_AttackStartsOver(unit);
    else if (move->proc == CAbilityHarvest) harvest_walk(unit);
    else if (move->proc == CAbilityRepair || move->proc == CAbilityRepairGeneric) S_RepairStartsOver(unit);
}
