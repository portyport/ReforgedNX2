/*
 * g_event_order.h - reordering the pending event queue (core/g_event_order.c): an order's own issued event goes
 * ahead of the events its ability published while carrying it out (docs/games/warcraft-3/issued-target-order-events.md).
 */
#ifndef G_EVENT_ORDER_H
#define G_EVENT_ORDER_H

#include <stdint.h>

#define ORDER_ID_NAMELESS 851974 // order id; nameless in 1.29.2's order table (OrderId2String gives ""), issued and ended at once by a unit taking up a guard or going home (ai/g_bot_home.c) and by a Peon out of its finished Burrow before harvest (#2123)

void G_RaiseQueuedEvents(uint32_t mark, uint32_t from);

#endif
