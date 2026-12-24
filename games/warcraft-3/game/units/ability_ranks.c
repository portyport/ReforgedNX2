#include "units/ability_ranks.h"

/* Fix (#3238): the entries were the five of a Hero's skills, and a script's levels took them too. The four upgrades of a
 * Custom Hero Line War Hero left one, so he learned one of his skills and the rest did nothing, without a word. */
heroability_t *G_FreeAbilityRank(edict_t *unit, uint32_t code) {
    FOR_LOOP(i, unit->unit_state ? MAX_HERO_ABILITIES : 0) {
        if (!unit->unit_state->ranks[i].level) return unit->unit_state->ranks + i;
    }
    fprintf(stderr, "Ability levels: '%.4s' of unit %u is past the %d a unit may have\n", (cstring_t)&code,
            (unsigned)unit->s.number, MAX_HERO_ABILITIES);
    return NULL;
}

uint32_t G_AbilityRank(edict_t const *unit, uint32_t code) {
    FOR_LOOP(i, unit->unit_state ? MAX_HERO_ABILITIES : 0) {
        heroability_t const *rank = unit->unit_state->ranks + i;
        if (rank->level && rank->code == code) return rank->level;
    }
    return 1;
}

/* A level a script set on an added ability cost no point, so it counts for none. */
uint32_t G_HeroSpentPoints(edict_t const *hero) {
    uint32_t spent = 0;
    FOR_LOOP(i, hero->unit_state ? MAX_HERO_ABILITIES : 0) {
        heroability_t const *rank = hero->unit_state->ranks + i;
        if (rank->level && G_HeroHasCandidateSkill(hero, rank->code)) spent += rank->level;
    }
    return spent;
}
