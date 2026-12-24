#include "../g_local.h"
#include "g_event_order.h"

/* Moves the events queued from ordinal `from` on to ordinal `mark`, keeping their order and that of the events queued
 * between. 1.29.2 fires an order's issued event as the order is given, before its ability acts: a Burrow's
 * battlestations event came before the Peons' stops and boards it caused (burrow-stations.j, #2158). The engine can
 * publish it only once the ability accepted the order, so it is published after and raised here. Fix (#3293): the ability
 * may have run what it queued (G_RunEventsNow); an event raised into that part of the queue never ran. */
void G_RaiseQueuedEvents(uint32_t mark, uint32_t from) {
    mark = MAX(mark, level.events.read);
    for (uint32_t n = from; n < level.events.write; n++)
        for (uint32_t k = n; k > mark + (n - from); k--) {
            gameEvent_t const swap = *G_QueuedEvent(k);
            *G_QueuedEvent(k) = *G_QueuedEvent(k - 1), *G_QueuedEvent(k - 1) = swap;
        }
}
