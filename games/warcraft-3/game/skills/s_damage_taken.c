/*
 * s_damage_taken.c — what a unit's own abilities leave of a hit, by the hit's attack type (#3084): Elune's Grace and the
 * Arcanite Shield (both made from AIdd), Defend, Magic Defense and the Runed Bracers.
 *
 * 1.29.2 has them in the unit's damage method, so they meet a script's damage, a weapon's and a spell's alike
 * (tools/parity/probes/grace-damage.j, grace-stack.j). Here each path had a list of its own: Elune's Grace met only a
 * weapon's hits, Defend them and a script's attacks, the bracers only spells, the shield nothing. They multiply.
 */
#include "s_skills.h"
#include "s_item_ratings.h"
#include "units/ability_ranks.h"

#define ID_DEFEND_PASSIVE MAKEFOURCC('A','I','d','d') // rawcode; base of Aegr and of the Arcanite Shield's ability
#define ID_DEFEND MAKEFOURCC('A','d','e','f') // rawcode; Defend, a status of that code while it is up
#define ID_MAGIC_DEFENSE MAKEFOURCC('A','m','d','f') // rawcode; Magic Defense, a status of that code while it is on
#define TAKEN_PIERCE_DATA 1 // Data column; DataA, the share taken of a Piercing hit
#define TAKEN_MAGIC_DATA 5 // Data column; DataE, the share taken of a Magic or Spells hit

static float taken_share(uint32_t code, uint32_t level, uint32_t atk) {
    return MAX(0.0f, S_SpellData(code, level, atk == ATK_PIERCE ? TAKEN_PIERCE_DATA : TAKEN_MAGIC_DATA));
}

static float taken_passive(edict_t *unit, uint32_t code, uint32_t level, uint32_t atk) {
    return code && level && G_AbilityCode(code) == ID_DEFEND_PASSIVE && G_UnitAbilityResearchAvailable(unit, code)
        ? taken_share(code, level, atk) : 1.0f;
}

/* Every one of the unit's passives counts, two Arcanite Shields twice (0.49 of a Piercing hit). */
static float taken_by_passives(edict_t *unit, uint32_t atk) {
    float share = 1.0f;
    if (unit->data.UnitAbilities && unit->data.UnitAbilities->abilList) {
        PARSE_LIST(unit->data.UnitAbilities->abilList, token, parse_segment) {
            uint32_t const code = strlen(token) == 4 && G_ActorHasSkill(unit, token) ? FS_SLKKey(token) : 0;
            share *= taken_passive(unit, code, G_AbilityRank(unit, code), atk);
        }
    }
    FOR_LOOP(i, ARRAY_COUNT(unit->unit_state->overrides.added)) {
        uint32_t const code = unit->unit_state->overrides.added[i];
        share *= taken_passive(unit, code, G_AbilityRank(unit, code), atk);
    }
    /* Fix (#3238): an ability counted above, whose level a script had set, counted here a second time. */
    FOR_LOOP(i, MAX_HERO_ABILITIES) {
        heroability_t const *rank = unit->unit_state->ranks + i;
        if (rank->level && !G_ActorHasSkill(unit, GetClassName(rank->code)))
            share *= taken_passive(unit, rank->code, rank->level, atk);
    }
    if (!G_InventoryCanUseItems(unit)) return share;
    FOR_LOOP(slot, G_EffectSlots(unit)) {
        edict_t *item = G_InventoryItem(unit, slot);
        cstring_t const list = item ? G_ItemAbilityList(item) : NULL;
        if (!list) continue;
        PARSE_LIST(list, token, parse_segment) {
            if (strlen(token) == 4 && G_AbilityCode(FS_SLKKey(token)) == ID_DEFEND_PASSIVE)
                share *= taken_share(FS_SLKKey(token), 1, atk);
        }
    }
    return share;
}

static float taken_by_stances(edict_t const *unit, uint32_t atk) {
    float share = 1.0f;
    FOR_LOOP(i, MAX_UNIT_STATUSES) {
        uint32_t const code = unit->unit_state->statuses[i].code;
        uint32_t const base = unit->unit_state->statuses[i].level ? G_AbilityCode(code) : 0;
        if (base == ID_DEFEND || base == ID_MAGIC_DEFENSE) share *= taken_share(code, G_UnitStatusLevel(unit, code), atk);
    }
    return share;
}

/* Magic Defense makes the unit spell-immune while it is on; ours only slowed it. */
bool S_MagicDefenseOn(edict_t const *unit) { return G_UnitStatusLevel(unit, ID_MAGIC_DEFENSE) > 0; }

/* What is left of DAMAGE by a hit of attack type ATK, before armor and the defense type. Only Piercing, Magic and Spells
 * hits have a share; the bracers' is for Spells and counts once however many the Hero holds. */
float S_DamageTaken(edict_t *unit, uint32_t atk, float damage) {
    if (!unit || !unit->unit_state || damage <= 0.0f || (atk != ATK_PIERCE && atk != ATK_MAGIC && atk != ATK_SPELLS))
        return damage;
    damage *= taken_by_passives(unit, atk) * taken_by_stances(unit, atk);
    if (atk != ATK_SPELLS) return damage;
    /* The Magic Resistance of 3.0's equipment adds up, up to all of the damage. */
    return damage * (1.0f - S_ItemSpellDamageReduction(unit)) * MAX(0.0f, 1.0f - S_Rating(unit, RATING_SPELL_RESIST));
}
