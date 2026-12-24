/* The talents of 3.0's heroes: an ability of the code ATal, which stock heroes get from their backpack, has a level for
 * each tier, and that level's BuffID lists the abilities to choose one from. A Tome of Talent grants a point, a point
 * buys one ability, and it stays (docs/games/warcraft-3/equipment.md).
 *
 * Not checked against 3.0.1: that a tier opens with the one before it, and that BlzResetUnitTalents gives the points
 * back rather than taking them too. */
#include "units/equipment.h"

uint32_t G_TalentTiers(edict_t const *unit) {
    uint32_t const ability = G_HeldAbility(unit, MAKEFOURCC('A','T','a','l'));
    return ability ? (uint32_t)MAX(0, MIN((int32_t)G_AbilityData(ability)->levels, MAX_TALENT_TIERS)) : 0;
}

uint32_t G_TalentCode(edict_t const *unit, uint32_t tier, uint32_t choice) {
    uint32_t const ability = G_HeldAbility(unit, MAKEFOURCC('A','T','a','l'));
    uint32_t index = 0;
    if (!ability || tier >= G_TalentTiers(unit)) return 0;
    cstring_t const list = G_AbilityLevel(ability, tier + 1)->buffID;
    if (!list) return 0;
    PARSE_LIST(list, name, parse_segment) {
        if (index++ == choice) return strlen(name) == 4 ? FS_SLKKey(name) : 0;
    }
    return 0;
}

void G_GrantTalentPoints(edict_t *unit, int32_t points) {
    if (!unit || !G_UnitIsHero(unit)) return;
    G_InitInventory(unit);
    unit->inventory->talent_points = (uint8_t)MAX(0, MIN(unit->inventory->talent_points + points, UINT8_MAX));
    G_RefreshInventoryUI(unit);
}

bool G_TalentOpen(edict_t const *unit, uint32_t tier) {
    return unit->inventory && unit->inventory->talent_points && tier < G_TalentTiers(unit) &&
           !unit->inventory->talents[tier] && (!tier || unit->inventory->talents[tier - 1]);
}

bool G_TakeTalent(edict_t *unit, uint32_t tier, uint32_t choice) {
    if (!unit || !unit->inuse || !G_TalentOpen(unit, tier)) return false;
    uint32_t const code = G_TalentCode(unit, tier, choice);
    if (!code) return false;
    unit->inventory->talents[tier] = (uint8_t)(choice + 1);
    unit->inventory->talent_points--;
    if (G_ActorAddSkill(unit, code)) G_ActorSetSkillPermanent(unit, code, true);
    G_RefreshInventoryUI(unit);
    return true;
}

void G_ResetTalents(edict_t *unit) {
    if (!unit || !unit->inventory) return;
    FOR_LOOP(tier, MAX_TALENT_TIERS) {
        uint8_t const taken = unit->inventory->talents[tier];
        if (!taken) continue;
        unit->inventory->talents[tier] = 0;
        G_ActorRemoveSkill(unit, G_TalentCode(unit, tier, taken - 1u));
        if (unit->inventory->talent_points < UINT8_MAX) unit->inventory->talent_points++;
    }
    G_RefreshInventoryUI(unit);
}

void G_RestoreTalents(edict_t *unit, uint8_t const taken[MAX_TALENT_TIERS], uint32_t points) {
    if (!unit || !G_UnitIsHero(unit) || (!points && !taken[0])) return;
    G_InitInventory(unit);
    unit->inventory->talent_points = (uint8_t)MIN(points, UINT8_MAX);
    FOR_LOOP(tier, MAX_TALENT_TIERS) {
        uint32_t const code = taken[tier] ? G_TalentCode(unit, tier, taken[tier] - 1u) : 0;
        if (!code) continue;
        unit->inventory->talents[tier] = taken[tier];
        if (G_ActorAddSkill(unit, code)) G_ActorSetSkillPermanent(unit, code, true);
    }
}
