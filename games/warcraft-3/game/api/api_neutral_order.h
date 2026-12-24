#ifndef api_neutral_order_h
#define api_neutral_order_h

#include "g_local.h"
#include "jass/jass.h"
#include "units/neutral_order.h"
#include "units/script_order.h"
#include "api_order_result.h"

/* forWhichPlayer's order to any unit (G_NeutralMayOrder). At a shop an immediate order is first its button: the player
 * buys the unit or item of that id through a customer of theirs in the shop's range (G_ShopSell). */
static uint32_t api_neutral_immediate(jass_t *j, uint32_t id) {
    player_t *player = jass_checkhandle(j, 1, "player");
    edict_t *unit = jass_checkhandle(j, 2, "unit");
    if (!player || !unit) return jass_pushboolean(j, false);
    if (G_ShopSell(PLAYER_ENT(player), unit, id)) return jass_pushboolean(j, true);
    return api_order_result(j, G_NeutralMayOrder(PLAYER_NUM(player), unit, id, NEUTRAL_ORDER_IMMEDIATE) &&
        !G_ShopSellsItem(unit, id) && !G_ShopSellsUnit(unit, id) && G_ScriptImmediateOrder(unit, id));
}

static uint32_t api_neutral_point(jass_t *j, uint32_t id) {
    player_t *player = jass_checkhandle(j, 1, "player");
    edict_t *unit = jass_checkhandle(j, 2, "unit");
    vec2_t const point = { jass_checknumber(j, 4), jass_checknumber(j, 5) };
    if (!player || !G_NeutralMayOrder(PLAYER_NUM(player), unit, id, NEUTRAL_ORDER_POINT)) return jass_pushboolean(j, false);
    return api_script_point_order(j, unit, id, &point);
}

/* A Tavern's awaken (852466) brings a dead Hero of forWhichPlayer back through a customer of theirs in range, as its
 * button does (G_AwakenHero, issue #692). */
static uint32_t api_neutral_target(jass_t *j, uint32_t id) {
    player_t *player = jass_checkhandle(j, 1, "player");
    edict_t *unit = jass_checkhandle(j, 2, "unit"), *target = jass_checkhandle(j, 4, "widget");
    if (!player || !unit) return jass_pushboolean(j, false);
    if (id == G_StringOrderId("awaken")) return jass_pushboolean(j, G_AwakenHero(PLAYER_ENT(player), unit, target));
    return api_order_result(j, G_NeutralMayOrder(PLAYER_NUM(player), unit, id, NEUTRAL_ORDER_TARGET) &&
        G_ScriptTargetOrder(unit, id, target));
}

static uint32_t IssueNeutralImmediateOrder(jass_t *j) { return api_neutral_immediate(j, G_StringOrderId(jass_checkstring(j, 3))); }
static uint32_t IssueNeutralImmediateOrderById(jass_t *j) { return api_neutral_immediate(j, (uint32_t)jass_checkinteger(j, 3)); }
static uint32_t IssueNeutralPointOrder(jass_t *j) { return api_neutral_point(j, G_StringOrderId(jass_checkstring(j, 3))); }
static uint32_t IssueNeutralPointOrderById(jass_t *j) { return api_neutral_point(j, (uint32_t)jass_checkinteger(j, 3)); }
static uint32_t IssueNeutralTargetOrder(jass_t *j) { return api_neutral_target(j, G_StringOrderId(jass_checkstring(j, 3))); }
static uint32_t IssueNeutralTargetOrderById(jass_t *j) { return api_neutral_target(j, (uint32_t)jass_checkinteger(j, 3)); }

#endif
