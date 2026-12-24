/*
 * units/g_buff_map.h - map-local war3map.w3h buff and effect overrides.
 *
 * Owner: units/g_buff_map.c. Consumers: core/g_metadata.c (G_SetMapAbilityOverrides,
 * G_AbilityBuffData, ConfigValueLayers).
 */
#ifndef G_BUFF_MAP_H
#define G_BUFF_MAP_H

#include "../g_unitrow.h"

void G_SetMapBuffOverrides(mapInfo_t const *info);
AbilityBuffData_t const *G_MapBuffData(uint32_t id);
cstring_t G_MapBuffText(cstring_t category, cstring_t field);

#endif
