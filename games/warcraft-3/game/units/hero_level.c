#include "units/hero_level.h"

/* AHer's caster art carries the animation sound event. Playing the temporary model lets the renderer resolve
 * the map's authored sound and play it at the Hero. Previously the level transition submitted no presentation. */
void G_HeroPresentLevelGain(edict_t *hero) {
    if (G_UnitIsHero(hero))
        G_SpawnAbilityEffectTarget(MAKEFOURCC('A', 'H', 'e', 'r'), WC3_EFFECT_CASTER, 0, hero, NULL, true);
}

void G_HeroSetXP(edict_t *hero, uint32_t xp) {
    G_HeroSetXPWithPresentation(hero, xp, true);
}

void G_HeroSetLevelWithPresentation(edict_t *hero, uint32_t level, bool show) {
    uint32_t const previous = hero->unit_state->hero.level;
    G_HeroSetLevel(hero, level);
    if (show && hero->unit_state->hero.level > previous) G_HeroPresentLevelGain(hero);
}
