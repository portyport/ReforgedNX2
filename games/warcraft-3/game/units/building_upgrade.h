#ifndef UNITS_BUILDING_UPGRADE_H
#define UNITS_BUILDING_UPGRADE_H

#include "g_local.h"

/* Parameters for starting one in-place building upgrade (units/g_building.c). When quiet is true, the caller owns
 * error reporting and HUD refresh across a multi-selected subgroup so batch upgrades emit one refresh and stay silent
 * on partial affordability (issue #2757). */
typedef struct {
    edict_t *building;
    uint32_t unit_id;
    bool quiet;
    buildCommandState_t *state; /* optional failure state output */
    string_t reason;            /* optional failure reason output */
    uint32_t reason_size;
} buildingUpgradeStartParams_t;

bool G_TryStartBuildingUpgrade(buildingUpgradeStartParams_t const *params);
void G_StopBuildingUpgradeQuiet(edict_t *building, bool refund);
void G_RefreshBuildingUpgradeUI(uint32_t player);
void G_BeginBuildingUpgradeLook(edict_t *building); /* units/g_upgrade_progress.c */

/* A producer takes no training, research or revival while it is built, unsummoned or upgraded in place, whoever asks:
 * the command card, a map script, the AI natives or the SC2 API. Fix (#2886): the checks knew only some of the three,
 * so a computer researched in a hall still becoming its next tier and a script researched in an unfinished Lumber
 * Mill. 1.29.2 refuses all of them (tools/parity/probes/upgrading-hall.j). */
static inline bool G_ProducerOccupied(edict_t const *producer) {
    return G_GetConstruction(producer) || G_BuildingIsUnsummoning(producer) || G_BuildingUpgradeActive(producer);
}

#endif
