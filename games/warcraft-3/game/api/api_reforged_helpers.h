#ifndef API_REFORGED_HELPERS_H
#define API_REFORGED_HELPERS_H

#include "g_local.h"
#include "jass/jass.h"
#include "skills/s_skills.h"

uint32_t BlzConvertColor(jass_t *j) {
    uint32_t a = (uint32_t)jass_checkinteger(j, 1) & 0xffu;
    uint32_t r = (uint32_t)jass_checkinteger(j, 2) & 0xffu;
    uint32_t g = (uint32_t)jass_checkinteger(j, 3) & 0xffu;
    uint32_t b = (uint32_t)jass_checkinteger(j, 4) & 0xffu;
    return jass_pushinteger(j, (int32_t)((a << 24) | (r << 16) | (g << 8) | b));
}

uint32_t BlzBitOr(jass_t *j) {
    return jass_pushinteger(j, jass_checkinteger(j, 1) | jass_checkinteger(j, 2));
}

uint32_t BlzBitAnd(jass_t *j) {
    return jass_pushinteger(j, jass_checkinteger(j, 1) & jass_checkinteger(j, 2));
}

uint32_t BlzBitXor(jass_t *j) {
    return jass_pushinteger(j, jass_checkinteger(j, 1) ^ jass_checkinteger(j, 2));
}

uint32_t BlzSetUnitSkin(jass_t *j) {
    edict_t *unit = jass_checkhandle(j, 1, "unit");
    uint32_t const skin = (uint32_t)jass_checkinteger(j, 2);
    if (unit && unit->unit_state && skin) G_SetSkin(unit, skin);
    return 0;
}

/* BlzPauseUnitEx nests like a stun: each true needs its false. It shares UNIT_FLAG_PAUSED with PauseUnit but keeps
 * its own count, so a script stun ending does not lift PauseUnit and the reverse. */
uint32_t BlzPauseUnitEx(jass_t *j) {
    edict_t *unit = jass_checkhandle(j, 1, "unit");
    bool const flag = jass_checkboolean(j, 2);
    if (!unit || !unit->unit_state || !(unit->s.flags & EF_UNIT)) return 0;
    bool const was_paused = G_UnitHasFlag(unit, UNIT_FLAG_PAUSED);
    if (flag) unit->unit_state->pause_count++;
    else if (unit->unit_state->pause_count) unit->unit_state->pause_count--;
    G_SetUnitFlag(unit, UNIT_FLAG_PAUSED, unit->unit_state->pause_count ||
                  G_UnitHasFlag(unit, UNIT_FLAG_SCRIPT_PAUSED) || S_MirrorImageHides(unit));
    if (G_UnitHasFlag(unit, UNIT_FLAG_PAUSED) != was_paused) G_InvalidateUnitInfoPanel(unit);
    return 0;
}

#endif
