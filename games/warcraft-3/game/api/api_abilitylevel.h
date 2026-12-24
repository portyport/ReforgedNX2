#ifndef api_abilitylevel_h
#define api_abilitylevel_h

#include "g_local.h"
#include "jass/jass.h"

/* The Blz ability natives that read an ability's data for a level: cooldown and mana cost, of the type and of one
 * unit's copy (docs/games/warcraft-3/reforged-maps.md#ability-levels). */

/* The ability's data at the level a script names. 1.29.2 counts it from 1 in every Blz ability native and answers 0
 * (NULL here) outside the ability's levels: BlzGetAbilityCooldown('ANlm', 3) is level 3's 32, level 4 of the three
 * reads 0 though its data column holds 35 (tools/parity/probes/blz-ability-levels.j). The level used to be read as
 * 0-based, level + 1, as in Reforged (#1462). */
static abilityLevel_t const *JassAbilityLevel(uint32_t code, int32_t level) {
    return level >= 1 && level <= G_AbilityData(code)->levels ? G_AbilityLevel(code, (uint32_t)level) : NULL;
}
uint32_t BlzGetAbilityCooldown(jass_t *j) {
    abilityLevel_t const *row = JassAbilityLevel((uint32_t)jass_checkinteger(j, 1), jass_checkinteger(j, 2));
    return jass_pushnumber(j, row ? row->cool : 0.0f);
}
uint32_t BlzGetAbilityManaCost(jass_t *j) {
    abilityLevel_t const *row = JassAbilityLevel((uint32_t)jass_checkinteger(j, 1), jass_checkinteger(j, 2));
    return jass_pushinteger(j, row ? (int32_t)row->cost : 0);
}
uint32_t BlzGetUnitAbilityCooldown(jass_t *j) {
    edict_t *unit = jass_checkhandle(j, 1, "unit");
    uint32_t const code = (uint32_t)jass_checkinteger(j, 2);
    int32_t const level = jass_checkinteger(j, 3);
    abilityLevel_t const *row = unit ? JassAbilityLevel(code, level) : NULL;
    return jass_pushnumber(j, row && G_UnitAbilityLevel(unit, code) ? S_SpellUnitCooldown(unit, code, (uint32_t)level) : 0.0f);
}
uint32_t BlzGetUnitAbilityManaCost(jass_t *j) {
    edict_t *unit = jass_checkhandle(j, 1, "unit");
    uint32_t const code = (uint32_t)jass_checkinteger(j, 2);
    int32_t const level = jass_checkinteger(j, 3);
    abilityLevel_t const *row = unit ? JassAbilityLevel(code, level) : NULL;
    return jass_pushinteger(j, row && G_UnitAbilityLevel(unit, code) ? (int32_t)S_SpellUnitCost(unit, code, (uint32_t)level) : 0);
}
/* One rank's mana cost on one unit's ability (1-based; level 0 writes nothing): the rank's next cast pays it and the
 * command card shows it. 1.29.2 charged a rank 1 cast the 20 set at level 1; the native was missing (#1509). */
uint32_t BlzSetUnitAbilityManaCost(jass_t *j) {
    edict_t *unit = jass_checkhandle(j, 1, "unit");
    uint32_t const code = (uint32_t)jass_checkinteger(j, 2);
    int32_t const level = jass_checkinteger(j, 3);
    if (unit && level >= 1 && G_UnitAbilityLevel(unit, code)) S_SpellSetUnitCost(unit, code, (uint32_t)level, jass_checkinteger(j, 4));
    return 0;
}

#endif
