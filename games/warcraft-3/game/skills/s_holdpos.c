#include "s_skills.h"
#include "units/moving_building.h"
#include "units/script_order.h"

static void ai_holdpos_stand(edict_t *self) {
    if (G_UnitQueuedOrderCount(self) && G_UnitStartNextQueuedOrder(self))
        return;
    /* Hold used to start a fight even for a worker, which stays passive in 1.29.2. */
    if (!G_ShouldAcquireThisFrame(self) || G_UnitIsWorker(self))
        return;
    /* Hold Position still detects hostile units at the data-defined acquisition
     * radius; the order controls the post-acquisition chase, not perception. */
    edict_t *enemy = G_FindNearestEnemy(self, G_AcquisitionRange(self));
    if (enemy) {
        order_attack(self, enemy);
    }
}

umove_t holdpos_move_stand = { "stand", ai_holdpos_stand, unit_stand };
umove_t holdpos_move_stand_ready = { "stand ready", ai_holdpos_stand, unit_stand };

/* Hold Position owns the persistent idle move while its no-chase policy is active. */
static void AbilityHoldPosition_Command(edict_t *clent);

BZ_ABILITY_PROC(CAbilityHoldPosition) {
    if (msg == A_COMMAND) {
        AbilityHoldPosition_Command(call && call->entity ? call->entity : ent);
        return true;
    }
    if (msg == A_UNIT_STAND && ent && ent->orders && ent->orders->holding_position) {
        unit_setmove(ent, unit_affectingcombat(ent) ? &holdpos_move_stand_ready : &holdpos_move_stand);
        return true;
    }
    return false;
}

static bool hold_position_state(edict_t *unit, bool preserve_queue) {
    /* Fix (#2939): 1.29.2's towers, wards, rooted Ancients and units without Move refuse it (remove-move-morph.j). */
    if (!unit || M_IsDead(unit) || S_GoldMineWorkerIsInside(unit) || G_UnitStandsFast(unit))
        return false;
    /* Hold is an authoritative replacement order just like Stop. Interrupt an
     * active channel or cast before installing the persistent no-chase state. */
    if (!G_CutChannelForOrder(unit)) return false; /* #3278 */
    S_SpellCancelChannel(unit);
    unit->orders->attackmove_waypoint = NULL;
    unit->orders->patrol_a = NULL;
    unit->orders->patrol_b = NULL;
    unit->orders->patrol_target = NULL;
    unit->orders->follow_target = NULL;
    G_ClearUnitGuardPosition(unit);
    unit->orders->holding_position = true;
    unit_leavecombat(unit);
    if (preserve_queue) unit_stand_no_queue(unit);
    else unit_stand(unit);
    G_InvalidateUnitShortcutsForUnit(unit);
    return true;
}

bool S_HoldPosition(edict_t *unit) {
    if (!unit || G_UnitStandsFast(unit)) return false;
    G_ClearUnitOrderQueue(unit);
    return hold_position_state(unit, false);
}

bool S_HoldPositionQueued(edict_t *unit) {
    return hold_position_state(unit, true);
}

/* Apply Hold Position to controllable selections, preserving Shift-queued FIFO work. */
static void AbilityHoldPosition_Command(edict_t *clent) {
    gameClient_t *client = clent->client;
    FOR_CONTROLLABLE_SELECTED_UNITS(client, e) {
        if (client->menu.order_queued && G_UnitHasActiveOrder(e)) {
            if (G_QueueUnitOrder(e, "holdposition", UNIT_ORDER_TARGET_NONE, NULL, NULL, client->ps.number, 0.0f, 0)) {
                G_PublishIssuedImmediateOrder(e, G_OrderId("holdposition"), client->ps.number, "holdposition");
            }
        } else {
            unit_issueimmediateorder(e, "holdposition");
        }
    }
}
