#include "g_local.h"
#include "units/bare_order.h"

/* The Cancel button's order (851976) on a structure, issued by a script. 1.29.2 answers true and cancels what the
 * button would (tools/parity/probes/econ-production.j, #1677): a construction site is refunded and removed (#700), an
 * upgrade gives 75% back, a training or researching building drops the last item of its queue with a full refund. The
 * engine took it only on a construction site. An idle producer (the probe's Lumber Mill) takes it and does nothing;
 * fix (#3096): all of them raise the issued event first, which ours left out, and a building that produces nothing, a
 * Farm, an Orc Burrow or a shop, refuses it (order-bare.j), which ours took. Units other than structures refuse it. */
bool G_IssueCancelOrder(edict_t *self) {
    bool const site = G_GetConstruction(self) != NULL;
    if (!site && !G_UnitIsStructure(self)) return false;
    uint32_t const count = G_ProductionQueueCount(self);
    bool const upgrading = G_BuildingUpgradeActive(self);
    if (!site && !upgrading && !count && !G_UnitProduces(self)) return false;
    G_PublishIssuedImmediateOrder(self, ORDER_ID_CANCEL, self->s.player, NULL);
    G_EndCurrentOrder(self);
    return site ? G_CancelStructureConstruction(self) : upgrading ? G_CancelBuildingUpgrade(self) : !count || G_CancelTrainingQueueItem(self, count - 1, true);
}
