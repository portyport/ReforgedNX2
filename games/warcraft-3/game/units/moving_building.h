/* moving_building.c: buildings that walk, and the footprint, ground texture and shadow they leave behind (#3245). */
#ifndef UNITS_MOVING_BUILDING_H
#define UNITS_MOVING_BUILDING_H

#include "g_local.h"

bool G_BuildingTypeStays(edict_t const *unit);
bool G_BuildingStays(edict_t const *ent);
bool G_UnitStandsFast(edict_t const *unit);
bool G_BlocksByFootprint(edict_t const *ent);
bool G_FootprintHolds(edict_t const *ent);
bool G_HeldOrderIsOver(edict_t const *ent);

void left_footprint_think(edict_t *left);
bool G_LeftFootprintIsGone(edict_t const *ent);
edict_t const *G_FootprintOf(edict_t const *building);
void G_BuildingSteps(edict_t *building);
void G_CarryFootprint(edict_t *building);
void G_DropFootprint(edict_t *building);
void G_RestoreFootprints(void);

#endif
