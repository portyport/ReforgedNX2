/*
 * spent_unit.c - units an ability uses up: an Archer and a Hippogryph that become a Rider, a Rider that parts (#3079),
 * and an Acolyte that a Sacrificial Pit made a Shade of (#3075).
 *
 * 1.29.2 lets them die (tools/parity/probes/couple-orders.j, sacrifice-order.j): a death event without a killer, or with
 * the Pit, hidden at once and gone 3.0 s later, their types' UnitData `death`. Ours freed them without a word, so a map
 * that counts its Archers by their deaths kept counting the ones that had mounted.
 */

#include "g_local.h"
#include "units/spent_unit.h"

void G_SpendUnit(edict_t *unit, edict_t *killer) {
    uint32_t const serial = unit->serial;
    unit->aiflags |= AI_CORPSE_UNRAISABLE | AI_CORPSE_NO_DECAY;
    unit_die(unit, killer);
    if (!unit->inuse || unit->serial != serial) return;
    unit->s.renderfx |= RF_HIDDEN;
    if (unit->sound) unit->sound->world_pending = 0; /* nobody sees it fall, so nobody hears it */
}
