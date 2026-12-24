#include "units/hero_regeneration.h"
#include "skills/s_skills.h"

float G_HeroStrengthRegeneration(edict_t const *unit) {
    if (!unit->unit_state ||
        (G_UnitHasFlag(unit, UNIT_FLAG_SCRIPT_PAUSED) && !G_UnitHasFlag(unit, UNIT_FLAG_PAUSED_STRENGTH_REGEN)))
        return 0.0f;
    float const rate = game.constants.combatConstantsLoaded ? game.constants.strRegenBonus : 0.05f;
    return unit->unit_state->hero.str * rate;
}

float G_UnitNaturalManaRegeneration(edict_t *unit) {
    bool const hero = G_UnitIsHero(unit);
    bool const paused_hero = G_UnitHasFlag(unit, UNIT_FLAG_SCRIPT_PAUSED) && hero;
    float const rate = game.constants.combatConstantsLoaded ? game.constants.intRegenBonus : 0.05f;
    /* A script can raise the live cap without giving a Hero an authored mana pool (#1691). */
    float const base = !paused_hero && !S_UnitAbilityEvent(unit, A_NATURAL_MANA_REGEN_BLOCKED) &&
        (!hero || unit->data.UnitBalance->baseMana > 0.0f)
        ? unit->data.UnitBalance->manaRegen : 0.0f;
    float const attribute = unit->unit_state &&
        (!paused_hero || G_UnitHasFlag(unit, UNIT_FLAG_PAUSED_INTELLIGENCE_REGEN))
        ? unit->unit_state->hero.intel * rate : 0.0f;
    return base + attribute;
}
