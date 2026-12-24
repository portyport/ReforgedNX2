/*
 * ability_off.c -- One unit's abilities that a script switched off or hid, and the speed its walk clip was made for.
 *
 * The Reforged missions switch a Hero's aura off for a cutscene and slow the walk clip of a Hero who strolls through it.
 */
#include "units/ability_off.h"
#include "skills/s_skills.h"

static bool ability_listed(uint32_t const *list, uint32_t count, uint32_t code) {
    FOR_LOOP(i, count) if (list[i] == code) return true;
    return false;
}

static bool ability_list_set(uint32_t *list, uint32_t *count, uint32_t code, bool on) {
    if (ability_listed(list, *count, code) == on) return false;
    if (on) {
        if (*count >= MAX_ABILITIES) {
            fprintf(stderr, "WC3: no room to switch ability %.4s off\n", (cstring_t)&code);
            return false;
        }
        list[(*count)++] = code;
        return true;
    }
    FOR_LOOP(i, *count) if (list[i] == code) { list[i] = list[--*count]; break; }
    return true;
}

static void ability_list_changed(edict_t *unit) {
    gameClient_t *client = G_GetPlayerClientByNumber(unit->s.player);
    if (client && client->ps.number == unit->s.player) G_InvalidateCommands(client);
}

void G_SetUnitAbilityOff(edict_t *unit, uint32_t code, bool off) {
    if (!unit || !code || (!off && !unit->unit_state)) return;
    G_InitUnitState(unit);
    edictAbilities_s *const abilities = &unit->unit_state->overrides;
    if (!ability_list_set(abilities->off, &abilities->off_count, code, off)) return;
    S_AuraProviderOwnershipChanged(unit);
    ability_list_changed(unit);
}

void G_SetUnitAbilityHidden(edict_t *unit, uint32_t code, bool hidden) {
    if (!unit || !code || (!hidden && !unit->unit_state)) return;
    G_InitUnitState(unit);
    edictAbilities_s *const abilities = &unit->unit_state->overrides;
    if (ability_list_set(abilities->hidden, &abilities->hidden_count, code, hidden)) ability_list_changed(unit);
}

bool G_UnitAbilityIsOff(edict_t const *unit, uint32_t code) {
    return unit && unit->unit_state && ability_listed(unit->unit_state->overrides.off, unit->unit_state->overrides.off_count, code);
}

bool G_UnitAbilityShown(edict_t const *unit, uint32_t code) {
    if (unit && unit->unit_state && ability_listed(unit->unit_state->overrides.hidden, unit->unit_state->overrides.hidden_count, code))
        return false;
    return G_IsOwnerAbilityAvailable(unit, code);
}

float G_UnitWalkClipSpeed(edict_t const *unit) {
    if (unit->unit_state && unit->unit_state->walk_clip_speed > 0.0f) return unit->unit_state->walk_clip_speed;
    return unit->data.UnitUI ? unit->data.UnitUI->animationWalkSpeed : 0.0f;
}

float G_UnitWalkClipRate(edict_t *unit) {
    float const made_for = G_UnitWalkClipSpeed(unit);
    float const speed = made_for > 0.0f ? S_UnitMoveSpeed(unit) : 0.0f;
    return speed > 0.0f ? speed / made_for : 1.0f;
}
