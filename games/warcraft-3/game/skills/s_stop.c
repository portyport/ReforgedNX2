#include "s_cargo_query.h"
#include "s_skills.h"
#include "ai/bot_spawn_guard.h"

#define GUARD_STOP_SHORT 48.0f // world units; 1.29.2's units end the way back this far from their place (guard-home.j)

/* An idle unit takes a fight on: it goes back to where it stood once nobody is left to fight. Before #3014 only a
 * Stop left a place to go back to. A fight taken on the way back, or one after another, keeps the first place. An AI
 * script's captains and a creep's camp send their own units home. */
static void guard_fight_begins(edict_t *ent) {
    if (!ent || !ent->orders || ent->orders->creep_guard_enabled || ent->s.player >= PLAYER_NEUTRAL_AGGRESSIVE ||
        level.bots[ent->s.player].vm) return;
    if (ent->orders->guard_state == GUARD_NONE) {
        if (!ent->currentmove || ent->currentmove->think != ai_stand || ent->orders->holding_position ||
            (ent->aiflags & AI_IMMOBILE) || ent->orders->follow_target || ent->orders->patrol_a ||
            ent->orders->attackmove_waypoint) return;
        ent->orders->guard_position = ent->s.origin2;
    }
    ent->orders->guard_state = GUARD_COMBAT;
}

/* The unit stands with a fight behind it and nobody in reach: walk back, without an order, as 1.29.2's do. The end is
 * GUARD_STOP_SHORT before the place, and a way shorter than GUARD_RETURN_RADIUS is not walked at all. */
void G_GuardReturn(edict_t *ent) {
    if (!ent->orders || ent->orders->guard_state == GUARD_NONE || !ent->currentmove ||
        ent->currentmove->think != ai_stand || G_GetCurrentOrderId(ent) || !S_UnitCanTranslate(ent)) return;
    vec2_t const way = Vector2_sub(&ent->s.origin2, &ent->orders->guard_position);
    float const gap = Vector2_len(&way); /* no `far`: the Windows headers define it away */
    if (gap <= GUARD_RETURN_RADIUS) {
        ent->orders->guard_state = GUARD_NONE;
        return;
    }
    vec2_t const end = Vector2_mad(&ent->orders->guard_position, GUARD_STOP_SHORT / gap, &way);
    edict_t *waypoint = Waypoint_add(&end);
    if (!waypoint) return;
    order_move(ent, waypoint);
    ent->orders->guard_state = GUARD_RETURNING;
}

/* 1.29.2's unit takes the next enemy in range without a step towards home (guard-next-target.j). Queued orders, the
 * creeps' camp and a player's own order come before this (attack_finish_after_combat, A_ORDER_ACCEPTED). */
static bool guard_fight_ends(edict_t *ent) {
    if (!ent || !ent->orders || ent->orders->guard_state != GUARD_COMBAT || !ent->stand) return false;
    ent->stand(ent);
    if (ent->orders->guard_state != GUARD_COMBAT || !ent->currentmove || ent->currentmove->think != ai_stand) return true;
    G_UnitAcquire(ent);
    G_GuardReturn(ent);
    return true;
}

/* The walk back is no order: the unit looks for enemies on its usual scan. True when it took one on. */
bool G_GuardReturnScan(edict_t *ent) {
    if (ent->orders->guard_state != GUARD_RETURNING || !G_ShouldAcquireThisFrame(ent)) return false;
    umove_t const *walk = ent->currentmove;
    G_UnitAcquire(ent);
    return ent->currentmove != walk;
}

/* A new order, a Stop or a teleport leaves nothing to go back to. */
void G_ClearUnitGuardPosition(edict_t *ent) {
    if (!ent || !ent->orders) return;
    ent->orders->guard_state = GUARD_NONE;
}

/* A teleport ends the walk back, too: its goal stays behind. */
void G_GuardRelocated(edict_t *ent) {
    bool const walking = ent->orders && ent->orders->guard_state == GUARD_RETURNING;
    G_ClearUnitGuardPosition(ent);
    if (walking && ent->stand) ent->goalentity = NULL, ent->stand(ent);
}

// Disabled until stop owns a custom stand move; Linux -Wall warns on unused static hooks.
// static umove_t stop_stand = { "stand", ai_stand, NULL, CAbilityStop};

/* Apply Stop's shared cleanup, optionally preserving queued work. */
static void order_stop_state(edict_t *ent, bool preserve_queue) {
    if (S_GoldMineWorkerIsInside(ent))
        return;
    /* Channeling can retain the idle move, so Stop must cancel even without a move-leave notification. */
    S_SpellCancelChannel(ent);
    ent->orders->attackmove_waypoint = NULL;
    ent->orders->patrol_a = NULL;
    ent->orders->patrol_b = NULL;
    ent->orders->patrol_target = NULL;
    ent->orders->patrol_resume_pending = false;
    ent->orders->follow_target = NULL;
    ent->orders->follow_target_spawn_time = 0;
    ent->orders->holding_position = false;
    G_ClearUnitGuardPosition(ent);
    unit_leavecombat(ent);
    if (preserve_queue) unit_stand_no_queue(ent);
    else ent->stand(ent);
}

void order_stop(edict_t *ent) {
    G_ClearUnitOrderQueue(ent);
    order_stop_state(ent, false);
}

void order_stop_cleanup(edict_t *ent) {
    G_ClearUnitOrderQueue(ent);
    order_stop_state(ent, false);
}

void order_stop_queued(edict_t *ent) {
    order_stop_state(ent, true);
}

/* `stop` during a morph's hold waits for its end, as a move does (unit_issue_point_order). Fix (#3293): 1.29.2 took one
 * 0.3 s into a Gargoyle's takeoff at once, kept `unstoneform` current and issued the stop on the frame of ENDCAST
 * (spell-end-moments.j); ours stood the unit and ended the morph's order. True when it waits; its queue entry names the
 * order's id, so its event fires as it starts. */
bool S_StopWaits(edict_t *ent) {
    if (!S_SpellIsHeld(ent)) return false;
    G_ClearUnitOrderQueue(ent);
    return G_QueueUnitOrder(ent, "stop", UNIT_ORDER_TARGET_NONE, NULL, NULL, ent->s.player, 0.0f, G_OrderId("stop"));
}

static void AbilityStop_Command(edict_t *clent);

BZ_ABILITY_PROC(CAbilityStop) {
    if (msg == A_COMMAND) {
        AbilityStop_Command(call && call->entity ? call->entity : ent);
        return true;
    }
    if (msg == A_AUTO_COMBAT_START) guard_fight_begins(ent);
    else if (msg == A_AUTO_COMBAT_END) return guard_fight_ends(ent);
    else if (msg == A_ORDER_ACCEPTED) {
        G_ClearUnitGuardPosition(ent);
        if (G_GetCargo(ent) && !strcmp(call->order, "stop")) S_CargoKeepAboard(ent);
    }
    return false;
}

static void AbilityStop_Command(edict_t *clent) {
    gameClient_t *client = clent->client;
    FOR_CONTROLLABLE_SELECTED_UNITS(client, e) {
        if (client->menu.order_queued && G_UnitHasActiveOrder(e)) {
            if (G_QueueUnitOrder(e, "stop", UNIT_ORDER_TARGET_NONE, NULL, NULL, client->ps.number, 0.0f, 0)) {
                G_PublishIssuedImmediateOrder(e, G_OrderId("stop"), client->ps.number, "stop");
            }
        } else {
            unit_issueimmediateorder(e, "stop");
        }
    }
}
