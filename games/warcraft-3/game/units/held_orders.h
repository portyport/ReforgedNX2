#ifndef UNITS_HELD_ORDERS_H
#define UNITS_HELD_ORDERS_H

#include "server/game.h"
#include "core/component.h"

/* A script's order a unit holds for the end of its stun, or the "stop" a paused unit holds for its unpause (#3218,
 * held_orders.c). Added by G_HoldScriptOrder, one a unit: a later order replaces it. G_RunHeldOrder releases it as the
 * unit is free again and issues it through the script's order path, its event included. */
typedef struct {
    component_t component;
    uint32_t order;             /* order id */
    uint32_t type;              /* unitOrderTargetType_t: UNIT_ORDER_TARGET_NONE, _POINT or _ENTITY */
    vec2_t point;               /* world point of a point order */
    uint32_t target;            /* edict number of a target order's widget */
    uint32_t target_spawn;      /* its spawn_time: a reused slot is not the target */
} heldOrder_t;

bool G_UnitHoldsOrders(edict_t const *unit); /* stunned: a script's order waits for the stun's end */
bool G_HoldScriptOrder(edict_t *unit, uint32_t order, vec2_t const *point, edict_t *target, bool *accepted);
void G_UnpauseOrders(edict_t *unit); /* PauseUnit(u, false): its own order's event, unless a "stop" waits */
void G_RunHeldOrder(edict_t *unit);  /* each think of a unit neither paused nor stunned */

#endif
