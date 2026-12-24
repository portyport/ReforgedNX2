/*
 * g_bot_captain_orders.c -- the orders a computer's attack captain gives its group (#1623, #1734, #2139).
 *
 * 1.29.2, measured on Plunder Isle (docs/games/warcraft-3/player-ai-captain-walk.md): each is one group order, as a
 * script's GroupPointOrder is. Every member is issued the same point and walks to its own slot round it, all of them at
 * the slowest one's speed. AImove is a plain walk: nobody on it takes an enemy or answers a hit, the captain does that
 * for all of them (g_bot_captain.c). Ours sent each member by itself on an attack-move that it called AImove, so a wave
 * arrived one by one and stopped at whatever each one of them met.
 */
#include "ai/bot_captain.h"
#include "core/g_event_order.h"
#include "skills/s_skills.h"

#define BOT_CAPTAIN_BATCH 12 // units; one group order's: 15 Footmen came home to a grid of 12 and three round the same point
#define BOT_CAPTAIN_THERE 300.0f // world units; so near its captain's goal a member has arrived: past any place in a grid of 12

/* The first living member, whose ground and size the captain walks with, so that both share one flow field. */
edict_t *G_BotCaptainLead(botCaptain_t const *captain) {
    FOR_EACH_ARRAY(edict_t *const, member, captain->units) if (G_BotUnitAlive(*member)) return *member;
    return NULL;
}

/* The enemy a member fights now. combatentity is no answer: it names whom a unit fought last, also long after that. */
edict_t *G_BotCaptainMemberFoe(edict_t *unit) {
    edict_t *foe = unit->goalentity;
    return G_BotUnitAlive(unit) && unit->currentmove && unit->currentmove->proc == CAbilityAttack && foe && foe->inuse &&
        (foe->svflags & SVF_MONSTER) && foe->spawn_time == unit->unit_state->attack_target_spawn_time &&
        G_BotUnitAlive(foe) && !G_IsDeferredFree(foe) && S_SpellIsEnemy(unit, foe) ? foe : NULL;
}

/* A member that no order of the captain's reaches: at work inside the mine, or hidden by the script, which 1.29.2's
 * captain left where it was. */
static bool captain_member_away(edict_t const *unit) {
    return S_GoldMineWorkerIsInside(unit) || G_UnitHasFlag(unit, UNIT_FLAG_SCRIPT_HIDDEN);
}

/* A member that no order may move now: it would also break off its spell. */
static bool captain_member_held(edict_t *unit) { return S_SpellIsChanneling(unit) || captain_member_away(unit); }

/* Choose a reachable per-unit waypoint for AI orders without changing authored movement masks.
 * BZ_COMPAT_GUESS: partial destinations can finish an order short of the common goal. */
static vec2_t captain_member_point(edict_t const *unit, vec2_t const *goal) {
    vec2_t reachable;
    /* BZ_COMPAT_GUESS: no navigable candidate leaves the member where it stands instead of walking at the water. */
    return CM_ClosestReachablePointForRadiusFlags(&unit->s.origin2, goal, unit->collision, M_UnitStaticPathingFlags(unit),
                                                  &reachable) ? reachable : unit->s.origin2;
}

/* Whether an order to `to` is for this member. Only the walk home takes a caster out of its spell. It leaves alone whom a
 * trigger's own "move" has sent somewhere, while AImove calls that one back (ai-captain-replaced.j). The "move" of a unit
 * new to the group names the captain, not a point. */
static bool captain_orders_member(edict_t *unit, botCaptainOrder_t const *order) {
    bool const home = order->id == G_OrderId("move") && order->who == BOT_CAPTAIN_ALL;
    if (!G_BotUnitAlive(unit) || (home ? captain_member_away(unit) : captain_member_held(unit))) return false;
    if (home) return G_GetCurrentOrderId(unit) != order->id || G_GetIssuedOrderTarget(unit);
    if (order->who == BOT_CAPTAIN_ALL) return true;
    return !G_BotCaptainMemberFoe(unit) && (order->who == BOT_CAPTAIN_FREE || G_GetCurrentOrderId(unit) != order->id);
}

/* One order for the captain's group or a part of it, the last to join first. 1.29.2 orders a large group twelve at a time,
 * and each twelve stand in a grid of their own. The events wait for G_RunEventsNow, which the caller calls where a
 * listener may change the group. */
void G_BotCaptainOrder(bot_t *bot, botCaptainOrder_t const *order) {
    botCaptain_t const *captain = &bot->captains[BOT_CAPTAIN_ATTACK];
    bool const alone = (bot->flags & BOT_AMPHIBIOUS) && !(bot->flags & BOT_DISABLE_PATHING);
    edict_t *group[BOT_CAPTAIN_BATCH];
    uint32_t left = 0;
    for (uint32_t i = ARRAY_COUNT(captain->units); i-- > 0;) {
        if (captain_orders_member(captain->units[i], order)) {
            group[left++] = captain->units[i];
            if (order->id != G_OrderId("attack")) unit_leavecombat(captain->units[i]);
        }
        if (!left || (i && left < BOT_CAPTAIN_BATCH)) continue;
        if (!alone) S_MoveScriptGroupOrder(group, left, order->id, &order->to);
        FOR_LOOP(n, alone ? left : 0) {
            vec2_t const point = captain_member_point(group[n], &order->to);
            G_IssuePointOrderById(group[n], order->id, &point);
        }
        left = 0;
    }
}

/* 1.29.2's order for one member: 851974, then `name` on the captain itself. The unit walks to `to`. */
static void captain_call(botCaptain_t const *captain, edict_t *unit, cstring_t name, vec2_t const *to) {
    G_PublishIssuedImmediateOrder(unit, ORDER_ID_NAMELESS, unit->s.player, "");
    G_PublishIssuedTargetOrder(unit, G_OrderId(name), Waypoint_addShared(&captain->at), unit->s.player, name);
    order_move(unit, Waypoint_addShared(to));
}

/* A unit new to the group. 1.29.2 calls it with "move", which walks no unit into a fight, and gives the whole group "move"
 * home at one of its next looks (#1623). One that fights stays in its fight until then, and one the script has hidden only
 * stops, whatever it was on (ai-assault-released.j). */
void G_BotCaptainCall(botCaptain_t *captain, edict_t *unit) {
    bool const hidden = G_UnitHasFlag(unit, UNIT_FLAG_SCRIPT_HIDDEN);
    captain->called = true;
    if (!captain->home_valid || G_BotCaptainMemberFoe(unit) || (!hidden && captain_member_held(unit))) return;
    if (!hidden) {
        captain_call(captain, unit, "move", &captain->at);
        return;
    }
    G_PublishIssuedImmediateOrder(unit, ORDER_ID_NAMELESS, unit->s.player, "");
    G_EndCurrentOrder(unit);
    order_stop(unit);
}

/* The captain still walks, and a member has nothing to do: it was held up or has done what a trigger ordered. 1.29.2 calls
 * it at once, "AImove" on the way out and "move" home, and it goes along with the captain to where he stops
 * (ai-captain-replaced.j). Ours walks it there. One that is there already waits for him. */
void G_BotCaptainGather(botCaptain_t const *captain) {
    bool const out = captain->state == BOT_CAPTAIN_ACTIVE;
    if (!out && !captain->home_valid) return;
    FOR_EACH_ARRAY(edict_t *const, member, captain->units)
        if (G_BotUnitAlive(*member) && !G_GetCurrentOrderId(*member) && !captain_member_held(*member) &&
            S_UnitTakesWalk(*member) && !G_BotCaptainMemberFoe(*member) &&
            Vector2_distance(&(*member)->s.origin2, &captain->goal) > BOT_CAPTAIN_THERE)
            captain_call(captain, *member, out ? "AImove" : "move", &captain->goal);
}
