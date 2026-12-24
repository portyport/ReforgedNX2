/*
 * Resolve the upgrade gates shared by command-card authoring and ability execution.
 */
#include "units/ability_requires.h"
#include "units/upgrade_effect.h"

/* Accumulated research availability and tooltip data for one unit ability. */
typedef struct {
    gameClient_t *owner;
    uint32_t upgrade;
    int32_t level;
    bool visible, available;
} abilityResearch_t;

/* An allowed upgrade exposes the slot, and a researched one enables it. */
static void AddAbilityResearch(abilityResearch_t *gate, uint32_t upgrade, int32_t level) {
    int32_t const max = gate->owner ? G_GetPlayerTechMaxAllowed(gate->owner, upgrade) : -1;
    gate->upgrade = upgrade;
    gate->level = level;
    if (max >= 0 && max < level) return;
    gate->visible = true;
    if (gate->owner && G_GetPlayerTechResearchedLevel(gate->owner, upgrade) >= level)
        gate->available = true;
}

/* Explicit Requires entries are gates even when Upgrades Used omits them, as with Rolf on the Batrider. */
static void ReadAbilityResearchProfile(AbilityData_t const *ability, abilityResearch_t *gate) {
    uint32_t const id = ability->id;
    if (!ability->checkDep && id != MAKEFOURCC('A','s','a','l') &&
        id != MAKEFOURCC('A','e','s','n') && id != MAKEFOURCC('A','a','v','e')) return;
    cstring_t const name = GetClassName(id);
    cstring_t const reqs = FindConfigValue(name, "Requires");
    cstring_t const levels = FindConfigValue(name, "Requiresamount");
    char token[64];

    for (uint32_t i = 0; reqs && G_CsvToken(reqs, i, token, sizeof(token)); i++) {
        if (strlen(token) != 4) continue;
        uint32_t const tech = FS_SLKKey(token);
        UpgradeData_t const *upgrade = G_UpgradeData(tech);
        if (!upgrade || upgrade->id != tech) continue;
        int32_t const level = levels && G_CsvToken(levels, i, token, sizeof(token)) ? atoi(token) : 1;
        AddAbilityResearch(gate, tech, MAX(1, level));
    }
}

/* rlev is an upgrade effect and applies only if the unit uses that upgrade. */
static void ReadAbilityResearchEffects(cstring_t upgrades, uint32_t ability, abilityResearch_t *gate) {
    char token[64];
    for (uint32_t i = 0; upgrades && G_CsvToken(upgrades, i, token, sizeof(token)); i++) {
        if (strlen(token) != 4) continue;
        uint32_t const id = FS_SLKKey(token);
        UpgradeData_t const *upgrade = G_UpgradeData(id);
        if (!upgrade || upgrade->id != id) continue;
        FOR_LOOP(j, sizeof(upgrade->effect) / sizeof(*upgrade->effect)) {
            if (upgrade->effect[j] != ID_UPGRADE_EFFECT_SPELL_LEVEL || upgrade->effectCode[j] != ability) continue;
            AddAbilityResearch(gate, id, 1);
            break;
        }
    }
}

/* Read both data paths so an implicit upgrade effect and an explicit requirement work independently. */
bool G_UnitAuthoredAbilityResearch(edict_t const *unit, uint32_t id, bool *visible, uint32_t *research, int32_t *level) {
    if (!unit || !id || !unit->data.UnitBalance) return true;
    AbilityData_t const *ability = G_AbilityData(id);
    if (!ability || ability->id != id) return true;
    gameClient_t *owner = G_GetPlayerClientByNumber(unit->s.player);
    abilityResearch_t gate = { .owner = owner && owner->ps.number == unit->s.player ? owner : NULL };

    ReadAbilityResearchProfile(ability, &gate);
    ReadAbilityResearchEffects(unit->data.UnitBalance->upgrades, id, &gate);
    if (visible) *visible = !gate.upgrade || gate.visible;
    if (research) *research = gate.upgrade;
    if (level) *level = gate.level;
    return !gate.upgrade || gate.available;
}
