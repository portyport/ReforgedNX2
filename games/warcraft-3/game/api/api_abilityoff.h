#ifndef api_abilityoff_h
#define api_abilityoff_h

#include "g_local.h"
#include "jass/jass.h"
#include "units/ability_off.h"

/* BlzUnitDisableAbility and BlzUnitHideAbility (1.31): one unit's ability off, or its button off the card. */

/* BZ_COMPAT_GUESS: a state, not a count: the missions switch auras on more often than off. */
uint32_t BlzUnitDisableAbility(jass_t *j) {
    edict_t *unit = jass_checkhandle(j, 1, "unit");
    uint32_t const code = (uint32_t)jass_checkinteger(j, 2);
    bool const off = jass_checkboolean(j, 3);
    G_SetUnitAbilityOff(unit, code, off);
    G_SetUnitAbilityHidden(unit, code, off && jass_checkboolean(j, 4));
    return 0;
}

uint32_t BlzUnitHideAbility(jass_t *j) {
    G_SetUnitAbilityHidden(jass_checkhandle(j, 1, "unit"), (uint32_t)jass_checkinteger(j, 2), jass_checkboolean(j, 3));
    return 0;
}

#endif
