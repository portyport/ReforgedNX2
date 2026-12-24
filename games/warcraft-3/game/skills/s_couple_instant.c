/*
 * s_couple_instant.c - Couple Instant (Acoi): an Archer and a Hippogryph become a Hippogryph Rider (#3079).
 *
 * 1.29.2 (tools/parity/probes/couple-orders.j, couple-breaks.j): both units of the pair are under an order. One walks to
 * the other and raises its spell events as it arrives, naming the other; the Rider enters there, with its facing, and
 * the two die without a killer. The row's "Move To Partner" (DataB) says who walks: set on the Hippogryph's Aco3, clear
 * on the Archer's Aco2.
 *   - The Hippogryph's `coupletarget`, `smart` or `coupleinstant` sends it off; the Archer is not told.
 *   - The Archer's `smart` or `coupleinstant` tells the Hippogryph to come (`coupletarget`). The Archer turns to it,
 *     raises its own spell events and waits. The two are bound: an order to either stops both.
 *   - The Archer's `coupletarget` tells nobody. It waits under that order for ever, also once the Hippogryph has died.
 * Ours sent the Hippogryph off without a word to scripts, refused all three orders and freed the two in silence.
 * TODO: a Hippogryph whose Archer dies issues `smart` at it, flies on to its place and stops there; ours stops at once.
 */

#include "s_skills.h"
#include "units/script_order.h"
#include "units/spent_unit.h"

#define COUPLE_REACH 36.0f // world units past both collisions; 1.29.2's pairs (32 and 8) merged 64 to 88 apart

static void ai_couple_walk(edict_t *unit);
static void ai_couple_wait(edict_t *unit);

static umove_t couple_move_walk = { "walk", ai_couple_walk, NULL, CAbilityCoupleInstant, .travel = true };
static umove_t couple_move_wait = { "stand", ai_couple_wait, NULL, CAbilityCoupleInstant };

/* The unit's part in a pair. Its move says whether it still plays it: a Hippogryph without the ability, called by its
 * Archer, hears of no A_MOVE_LEAVE as it takes another order. */
static couple_t *couple_of(edict_t const *unit) {
    return unit->currentmove == &couple_move_walk || unit->currentmove == &couple_move_wait ? G_GetCouple(unit) : NULL;
}

bool S_CoupleActive(edict_t const *unit) { return couple_of(unit) != NULL; }

static edict_t *couple_other(edict_t const *unit) {
    couple_t const *pair = couple_of(unit);
    edict_t *other = pair ? globals.edicts + pair->other : NULL;
    return other && other->inuse && other->spawn_time == pair->other_spawn && !G_IsDeferredFree(other) ? other : NULL;
}

/* The other of the pair while its own part names this unit too. */
static edict_t *couple_bound(edict_t const *unit) {
    edict_t *other = couple_other(unit);
    return other && couple_other(other) == unit ? other : NULL;
}

/* The unit's own Couple Instant for a partner of that type, 0 for none. */
static uint32_t couple_row(edict_t *unit, uint32_t partner) {
    orderSpells_t all;
    S_UnitSpellsForOrder(unit, "coupleinstant", 0, &all);
    FOR_LOOP(i, all.count)
        if (S_SpellDataId(all.codes[i], S_SpellLevel(unit, all.codes[i]), 1) == partner) return all.codes[i];
    return 0;
}

/* What the two become: by the walker's own row, else by its partner's. */
static uint32_t couple_result(edict_t *walker, edict_t *other, uint32_t *code) {
    edict_t *owner = (*code = couple_row(walker, other->class_id)) ? walker : other;
    if (!*code) *code = couple_row(other, walker->class_id);
    return *code ? S_SpellUnitId(*code, S_SpellLevel(owner, *code)) : 0;
}

/* A Hippogryph on its way to one Archer comes to no other: 1.29.2's second Archer only followed it. */
static bool couple_taken(edict_t const *other, edict_t const *unit) {
    edict_t const *with = couple_other(other);
    return with && with != unit && (other->currentmove == &couple_move_walk || couple_bound(other));
}

/* May `unit` begin its Couple Instant `code` with `other`? */
static bool couple_can(edict_t *unit, uint32_t code, edict_t *other) {
    uint32_t const level = S_SpellLevel(unit, code);
    return other != unit && other->s.player == unit->s.player && other->class_id == S_SpellDataId(code, level, 1) &&
        S_SpellIsAliveTarget(other) && !(other->s.renderfx & RF_HIDDEN) && !couple_taken(other, unit) &&
        !S_SpellOrdersLocked(other) && G_UnitAbilityResearchAvailable(unit, code) &&
        G_IsUnitAbilityAvailable(unit, code) && S_SpellAllowsTarget(code, unit, other) &&
        S_SpellCanActivate(unit, code, level, false);
}

/* The nearest partner in Area. 1.29.2 refuses `coupleinstant` to a unit that is in a pair already. */
static edict_t *couple_nearest(edict_t *unit, uint32_t code) {
    float least = S_SpellNumber(code, ABILITY_NUMBER_AREA, S_SpellLevel(unit, code));
    edict_t *best = NULL;
    if (S_CoupleActive(unit)) return NULL;
    FILTER_EDICTS(other, (other->svflags & SVF_MONSTER) && couple_can(unit, code, other)) {
        float const distance = Vector2_distance(&unit->s.origin2, &other->s.origin2);
        if (distance <= least && (!best || distance < least)) best = other, least = distance;
    }
    return best;
}

/* A stop that nobody ordered but that 1.29.2 tells of: the unit stands and its order is over. */
static void couple_stop(edict_t *unit) {
    G_FreeCouple(unit);
    order_stop(unit);
    G_PublishIssuedImmediateOrder(unit, G_OrderId("stop"), unit->s.player, "stop");
}

/* The partner that was called no longer comes. */
static void couple_wait_over(edict_t *unit) {
    S_WorkCastCut(unit);
    couple_stop(unit);
}

/* `unit` leaves its pair for another order or dies; the ENDCAST of one that waited is out by then (G_CutChannelForOrder).
 * One that called its partner tells of a stop of its own and sends the partner one, ahead of the new order's event. One
 * that was called ends the wait of the other. A partner nobody told goes on as it was. `gone`: the unit is dead or
 * removed and tells of nothing. */
static void couple_leave(edict_t *unit, bool gone) {
    couple_t const *pair = couple_of(unit);
    edict_t *other = couple_bound(unit);
    bool const called = pair && pair->called;
    if (!pair) return;
    G_FreeCouple(unit);
    if (called && !gone) G_PublishIssuedImmediateOrder(unit, G_OrderId("stop"), unit->s.player, "stop");
    if (other && called) couple_stop(other);
    else if (other && couple_of(other)->called) couple_wait_over(other);
}

/* `unit` takes its part in the pair, in place of what it did. */
static bool couple_take(edict_t *unit, edict_t *other, bool walks) {
    couple_t *pair;
    if (!G_CutChannelForOrder(unit)) return false;
    couple_leave(unit, false);
    unit_setmove(unit, walks ? &couple_move_walk : &couple_move_wait);
    pair = G_AddCouple(unit);
    *pair = (couple_t){ .component = pair->component, .other = other->s.number, .other_spawn = other->spawn_time };
    unit->goalentity = other;
    if (walks) move_reset_progress(unit);
    return true;
}

static bool couple_walks(edict_t *unit, uint32_t code) { return S_SpellData(code, S_SpellLevel(unit, code), 2) != 0.0f; }

/* The one that waits raises its spell events once it faces its partner: inside the order, or as soon as it has turned. */
static void couple_wait_begin(edict_t *unit, edict_t *other) {
    uint32_t const code = couple_row(unit, other->class_id);
    if (code && !S_WorkCastActive(unit) && S_SpellCastFaces(unit, code, &other->s.origin2))
        S_WorkCastBegin(unit, code, other, &other->s.origin2);
}

static void ai_couple_wait(edict_t *unit) {
    edict_t *other = couple_other(unit);
    if (couple_of(unit)->called && !couple_bound(unit)) couple_wait_over(unit);
    else if (other && !S_WorkCastActive(unit)) {
        unit->goalentity = other;
        unit_facegoal(unit);
        couple_wait_begin(unit, other);
    }
}

/* The walker has nobody to come to. The one that called it hears of this in couple_leave, or on its next think. */
static void couple_give_up(edict_t *walker) {
    S_WorkCastCut(walker);
    unit_stand(walker);
}

/* The two have met: the walker casts, the Rider enters at its place, and both are spent. */
static void couple_merge(edict_t *walker, edict_t *other) {
    uint32_t const serial = other->serial;
    uint32_t code, result = couple_result(walker, other, &code);
    edict_t *rider;
    if (!S_WorkCastBegin(walker, code, other, &other->s.origin2) || couple_other(walker) != other) return;
    if (!S_SpellIsAliveTarget(other)) { couple_give_up(walker); return; } /* a trigger of the cast killed it */
    rider = SP_SpawnAtLocationNoBirth(result, walker->s.player, &walker->s.origin2);
    if (!rider) {
        fprintf(stderr, "WC3_COUPLE: no %.4s from %.4s\n", (cstring_t)&result, (cstring_t)&code);
        couple_give_up(walker);
        return;
    }
    rider->s.angle = rider->facing = walker->facing;
    if (rider->stand) rider->stand(rider);
    G_UnitEnteredWorld(rider);
    if (couple_bound(walker)) couple_wait_over(other);
    S_WorkCastCut(walker);
    G_FreeCouple(walker);
    G_RunEventsNow();
    if (!G_IsDeferredFree(walker) && !M_IsDead(walker)) G_SpendUnit(walker, NULL);
    if (other->inuse && other->serial == serial && !G_IsDeferredFree(other) && !M_IsDead(other)) G_SpendUnit(other, NULL);
    if (rider->inuse && !M_IsDead(rider)) G_ActivateUnitFood(rider);
}

static void ai_couple_walk(edict_t *unit) {
    edict_t *other = couple_other(unit);
    uint32_t code;
    bool const comes = other && S_SpellIsAliveTarget(other) && !(other->s.renderfx & RF_HIDDEN) &&
        couple_result(unit, other, &code) &&
        !(unit->movement && (unit->movement->flow_unreachable || unit->movement->flow_goal_reached));
    unit->goalentity = comes ? other : NULL;
    if (!comes) couple_give_up(unit);
    else if (S_MoveToLoadRange(unit, unit->collision + other->collision + COUPLE_REACH)) couple_merge(unit, other);
}

/* The order's own event is out: a unit that waits begins, after it has told its partner to come. */
bool S_CoupleStartNow(edict_t *unit) {
    edict_t *other = couple_other(unit);
    if (!other || unit->currentmove != &couple_move_wait) return S_CoupleActive(unit);
    if (G_GetCurrentOrderId(unit) != G_OrderId("coupletarget")) {
        G_ClearUnitOrderQueue(other);
        /* a trigger of the cast it cuts there may take either away */
        if (!couple_take(other, unit, true) || couple_other(unit) != other) return true;
        couple_of(unit)->called = true;
        G_PublishIssuedTargetOrder(other, G_OrderId("coupletarget"), unit, unit->s.player, "coupletarget");
        S_UnitAbilityOrderAccepted(other, "coupletarget");
    }
    couple_wait_begin(unit, other);
    return true;
}

bool S_CoupleCast(edict_t *unit, uint32_t code) {
    edict_t *other = couple_nearest(unit, code);
    if (!other || !couple_take(unit, other, couple_walks(unit, code))) return false;
    G_PublishIssuedTargetOrder(unit, G_OrderId("coupleinstant"), other, unit->s.player, "coupleinstant");
    return S_CoupleStartNow(unit);
}

bool S_CoupleOrder(edict_t *unit, uint32_t code, edict_t *other) {
    float const area = S_SpellNumber(code, ABILITY_NUMBER_AREA, S_SpellLevel(unit, code));
    return couple_can(unit, code, other) && Vector2_distance(&unit->s.origin2, &other->s.origin2) <= area &&
        G_IssueUnitTargetOrder(unit, "smart", other, false, unit->s.player);
}

uint32_t S_CoupleResult(edict_t *unit) {
    edict_t *walker = unit->currentmove == &couple_move_walk ? unit : NULL;
    uint32_t code;
    if (!walker)
        FILTER_EDICTS(ent, ent->inuse && ent->currentmove == &couple_move_walk && couple_other(ent) == unit) walker = ent;
    return walker && couple_other(walker) ? couple_result(walker, couple_other(walker), &code) : 0;
}

/* `coupletarget` and `smart` at a partner, from any distance. A `smart` it does not answer becomes a follow. */
static abilityOrderResult_t couple_target_order(edict_t *unit, abilityCall_t const *call) {
    uint32_t const code = call->item->code;
    if (!call->order || !call->entity || (strcmp(call->order, "smart") && strcmp(call->order, "coupletarget")) ||
        !couple_can(unit, code, call->entity)) return ABILITY_ORDER_UNHANDLED;
    return couple_take(unit, call->entity, couple_walks(unit, code)) ? ABILITY_ORDER_ACCEPTED : ABILITY_ORDER_REJECTED;
}

BZ_ABILITY_PROC(CAbilityCoupleInstant) {
    switch (msg) {
    case A_VALIDATE: return couple_nearest(ent, call->item->code) != NULL;
    case A_ISSUED_TARGET_ORDER: return couple_target_order(ent, call);
    case A_MOVE_LEAVE:
        if (call->next_move_proc != CAbilityCoupleInstant) couple_leave(ent, M_IsDead(ent) || G_IsDeferredFree(ent));
        return false;
    case A_UNIT_REMOVE: couple_leave(ent, true); return false;
    default: return CAbilitySimpleSpell(ent, msg, call);
    }
}
