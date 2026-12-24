/* Authored research gates shared by the command card and ability execution. */
#ifndef UNITS_ABILITY_REQUIRES_H
#define UNITS_ABILITY_REQUIRES_H

#include "g_local.h"

bool G_UnitAuthoredAbilityResearch(edict_t const *unit, uint32_t id, bool *visible, uint32_t *research, int32_t *level);

#endif
