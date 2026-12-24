#include "g_local.h"
#include "hero_training_tier.h"

/* Transfer the completed hero from the live roster to prerequisite history when its edict retires. */
void G_RecordHeroTrainingRemoval(edict_t const *hero) {
    gameClient_t *owner;
    if (!hero->inuse || !G_UnitIsHero(hero) || G_UnitHasFlag(hero, UNIT_FLAG_TRAINING) ||
        (hero->aiflags & AI_ILLUSION)) return;
    owner = G_GetPlayerClientByNumber(hero->s.player);
    if (owner->ps.number == hero->s.player && owner->jass.removed_hero_tiers < UINT32_MAX)
        owner->jass.removed_hero_tiers++;
}
