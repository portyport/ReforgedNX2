/* A Hero morphing into another Hero type keeps what is its own (#1830). Retail 1.29.2
 * (tools/parity/probes/hero-morphs.j, level 10 Heroes): the Demon Hunter kept 1100 life and 8.5 armor into its demon
 * form, whose row reads 26 STR and 20 AGI to its 19 and 22, and took only Metamorphosis' 500 life (DataE); a Tinker
 * kept 7.2 armor and took Robo-Goblin's 1 (DataF); armor a trigger set to 0 stayed 0 (Robo-Goblin 1.0), and a Hero
 * whose Attack a trigger removed attacked in its form and after it. The engine rebuilt the form from its own row
 * (1775 life, 7.9 armor, 7.9 for the trigger's 0) and kept the Attack removed. Not measured: a form whose row has
 * other base life, armor or mana columns than the Hero's (the stock forms share them), and level-ups in a form. */

#include "units/hero_morph.h"
#include "skills/s_skills.h"

/* The part of each attribute a Hero type's row gives at `level`, as G_HeroApplyLevel derives it. */
static void hero_morph_levels(edict_t const *unit, uint32_t level, int32_t out[3]) {
    UnitBalance_t const *row = unit->data.UnitBalance;
    bool const restated = unit->runtime.flags & UNIT_BALANCE_RESTATED;
    float const steps = (float)(MAX(1u, level) - 1u);
    int32_t const base[3] = { row->strength, row->agility, row->intelligence };
    float const gain[3] = { restated ? unit->runtime.attribute_gain[0] : row->strengthPerLevel,
                            restated ? unit->runtime.attribute_gain[1] : row->agilityPerLevel,
                            restated ? unit->runtime.attribute_gain[2] : row->intelligencePerLevel };
    FOR_LOOP(i, 3) out[i] = base[i] + (int32_t)(steps * gain[i]);
}

/* The Hero's own armor: what a script or its attributes made it, without temporary bonuses and the form's own. */
static float hero_morph_armor(edict_t const *unit) {
    return unit->unit_state->armor_value - unit->unit_state->temporary_armor_bonus - S_TinkerRoboArmor(unit);
}

bool G_HeroMorphSave(edict_t const *unit, heroMorph_t *out) {
    if (!G_UnitIsHero(unit)) return false;
    out->hero = unit->unit_state->hero;
    memcpy(out->ranks, unit->unit_state->ranks, sizeof(out->ranks));
    hero_morph_levels(unit, out->hero.level, out->level_attr);
    out->armor = hero_morph_armor(unit);
    return true;
}

/* The new type keeps the Hero's level, XP, learned abilities and attribute values; its permanent attribute gains take
 * the two rows' difference, so the values stay and level-ups grow from them. Its armor stays the Hero's own, and an
 * Attack a script removed comes back. A morph into a type that is no Hero keeps none of it. */
void G_HeroMorphTake(edict_t *unit, heroMorph_t const *in) {
    doodadHero_t *hero = &unit->unit_state->hero;
    int32_t level[3];
    if (!G_UnitIsHero(unit)) return;
    hero_morph_levels(unit, in->hero.level, level);
    *hero = in->hero;
    hero->perm_str += in->level_attr[0] - level[0];
    hero->perm_agi += in->level_attr[1] - level[1];
    hero->perm_intel += in->level_attr[2] - level[2];
    memcpy(unit->unit_state->ranks, in->ranks, sizeof(in->ranks));
    S_AuraProviderOwnershipChanged(unit);
    G_HeroApplyLevel(unit, hero->level); /* derives the attributes, the form's own strength (Robo-Goblin) and stats */
    G_ApplyPermanentArmorBonus(unit, in->armor - hero_morph_armor(unit));
    G_ActorRestoreSkill(unit, BZ_AATK);
}
