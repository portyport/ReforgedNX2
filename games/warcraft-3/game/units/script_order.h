#ifndef UNITS_SCRIPT_ORDER_H
#define UNITS_SCRIPT_ORDER_H

#include "server/game.h"
#include "skills/s_skills.h"

bool G_ScriptOrderActive(void);
bool G_ScriptGroupTargetActive(void);
void G_RecordPointOrder(edict_t *unit, uint32_t id, vec2_t const *point);
void G_RecordNonpointOrder(edict_t *unit, uint32_t id, edict_t *target);
bool G_CutChannelForOrder(edict_t *unit); /* false: an ENDCAST trigger killed or removed the unit */
bool G_OrderHoldsAcquire(edict_t const *unit); /* the order an instant cast, toggle or bare order ends (#1521) */
void G_PublishPointOrderEvents(edict_t *unit, uint32_t id, vec2_t const *point);
uint32_t G_EndedOrderInItsEvent(edict_t const *unit); /* the order of its running event, where it is over; g_events.c */
bool G_IssuePointBuildOrder(edict_t *builder, uint32_t building_id, vec2_t const *location); /* skills/s_build.c */
bool G_UseItemNow(edict_t *unit, uint32_t slot, abilityCall_t *call); /* an item without a target; g_item_order.c */
void G_CutItemUse(edict_t const *item);
void G_SpendItemUse(edict_t *unit, edict_t *item); /* g_items.c */
bool G_ItemUseIsInstant(ability_t const *ability, uint32_t code);
bool G_ScriptImmediateOrder(edict_t *unit, uint32_t order);
bool G_ScriptPointOrder(edict_t *unit, uint32_t order, vec2_t const *point, bool *held_for_construction);
bool G_ScriptTargetOrder(edict_t *unit, uint32_t order, edict_t *target);
bool G_ScriptGroupTargetOrder(edict_t *const *units, uint32_t count, uint32_t order, edict_t *target);
uint32_t G_UnitSpellForOrder(edict_t *unit, cstring_t order);
bool G_ScriptGroupPointOrder(edict_t *const *units, uint32_t count, uint32_t order, vec2_t const *point);

#endif
