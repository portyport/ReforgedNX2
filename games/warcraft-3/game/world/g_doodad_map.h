/*
 * world/g_doodad_map.h - map-local war3map.w3d doodad overrides.
 *
 * Owner: world/g_doodad_map.c. Consumers: core/g_metadata.c (G_SetMapUnitOverrides, G_Doodad).
 */
#ifndef G_DOODAD_MAP_H
#define G_DOODAD_MAP_H

#include "../g_unitrow.h"

void G_SetMapDoodadOverrides(mapInfo_t const *info);
Doodads_t const *G_MapDoodadData(uint32_t id);

#endif
