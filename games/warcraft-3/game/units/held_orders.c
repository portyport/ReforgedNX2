/*
 * held_orders.c -- a script's orders to a stunned or paused unit (#3218).
 *
 * 1.29.2 (tools/parity/probes/held-orders.j, a Paladin 0.2 s into a 3 s Storm Bolt, a walking Footman under PauseUnit):
 * - A stunned unit takes every order a script gives it: the native answers true (smart at a point false, as always),
 *   no event comes, and the unit reads 851973. When the stun is over the order is issued with its event: a move walks,
 *   an attack attacks, a spell is cast. Sleep, Cyclone and Aerial Shackles hold a move the same way (#3179,
 *   hold-keeps-order.j, net-on-errands.j). What a net, Entangling Roots and Purge do: skills/s_bind.c.
 * - A paused unit refuses every order but "stop", without an event. The stop answers true and its event comes after
 *   the unpause, the unit's own order gone. Without one, its own order goes on there and raises its event again.
 * Ours refused the stunned unit's walks and spells and took the rest at once, with their events; the paused unit took
 * every order. Only a script's orders were measured, so only the script's order path (g_script_order.c) holds them.
 * See docs/games/warcraft-3/held-orders.md.
 */
#include "g_local.h"
#include "units/script_order.h"

bool G_UnitHoldsOrders(edict_t const *unit) {
    return unit && !M_IsDead((edict_t *)unit) && unit_hasstatusstate(unit, WC3_STATUS_STATE_STUNNED);
}

/* Whether the hold answers the order: a stunned unit keeps it for later, a paused one refuses it or keeps a stop. An
 * order without an id or at a widget that is gone goes the ordinary way, which refuses it. */
bool G_HoldScriptOrder(edict_t *unit, uint32_t order, vec2_t const *point, edict_t *target, bool *accepted) {
    bool const paused = unit && !M_IsDead(unit) && G_UnitHasFlag(unit, UNIT_FLAG_SCRIPT_PAUSED);
    if (!order || (target && !target->inuse) || (!paused && !G_UnitHoldsOrders(unit))) return false;
    if (!(*accepted = !paused || (order == G_OrderId("stop") && !point && !target))) return true;
    heldOrder_t *held = G_AddHeldOrder(unit);
    component_t const link = held->component;
    *held = (heldOrder_t){
        .component = link, .order = order, .point = point ? *point : (vec2_t){ 0.0f, 0.0f },
        .type = target ? UNIT_ORDER_TARGET_ENTITY : point ? UNIT_ORDER_TARGET_POINT : UNIT_ORDER_TARGET_NONE,
        .target = target ? target->s.number : 0, .target_spawn = target ? target->spawn_time : 0,
    };
    return true;
}

/* The unpause raises the event of the order the unit goes on with, after the script (the move's, measured). A held
 * stop takes its place in the unit's next think. TODO: a target or immediate order going on was not measured. */
void G_UnpauseOrders(edict_t *unit) {
    vec2_t point;
    uint32_t const order = G_GetCurrentOrderId(unit);
    if (G_GetHeldOrder(unit) || !order || !G_GetIssuedOrderPoint(unit, &point)) return;
    G_PublishPointOrderEvents(unit, order, &point);
}

void G_RunHeldOrder(edict_t *unit) {
    heldOrder_t const *found = G_GetHeldOrder(unit);
    if (!found || G_UnitHasFlag(unit, UNIT_FLAG_PAUSED) || G_UnitHoldsOrders(unit)) return;
    heldOrder_t const held = *found;
    bool construction;
    G_FreeHeldOrder(unit);
    if (M_IsDead(unit)) return;
    edict_t *target = held.type == UNIT_ORDER_TARGET_ENTITY && held.target < globals.num_edicts ?
        globals.edicts + held.target : NULL;
    if (held.type == UNIT_ORDER_TARGET_NONE) G_ScriptImmediateOrder(unit, held.order);
    else if (held.type == UNIT_ORDER_TARGET_POINT) G_ScriptPointOrder(unit, held.order, &held.point, &construction);
    else if (target && target->inuse && target->spawn_time == held.target_spawn) G_ScriptTargetOrder(unit, held.order, target);
    G_RunEventsNow(); /* its triggers run with it, as a script's order's do inside the native (api_order_result) */
}
