#ifndef WC3_LEAVE_ORDERS_H
#define WC3_LEAVE_ORDERS_H

#include "g_local.h"

/* The off orders of Defend and Immolation that 1.29.2 issues as their unit goes out of play or is switched off
 * (leave_orders.c, docs/games/warcraft-3/issued-target-order-events.md#off-orders-as-a-unit-goes). */

uint32_t G_PublishLeaveOrders(edict_t *unit); // the off orders, the toggles in place; how many
uint32_t G_RemoveLeaveToggles(edict_t *unit); // takes the toggles away, then issues their off orders; how many
uint32_t G_RemoveLeaveToggle(edict_t *unit, uint32_t code); // UnitRemoveAbility of one: 1 when it issued, else 0
bool G_LeaveOrderEvent(EVENTTYPE type, int32_t order_id); // an order event that runs for a unit RemoveUnit queued

#endif
