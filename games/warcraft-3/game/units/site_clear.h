#ifndef UNITS_SITE_CLEAR_H
#define UNITS_SITE_CLEAR_H

#include "g_local.h"
#include "units/moving_building.h" /* G_BuildingStays: what no site sends away */

bool G_BuildUnitCanDisplace(edict_t *builder, edict_t *ent); /* g_building.c: an own unit a site may send away */
void S_PatrolDefer(edict_t *ent); /* s_patrol.c: the patrol goes on once the orders given meanwhile are done */
void G_ClearSite(edict_t *builder, uint32_t building_id, vec2_t const *site);

#endif
