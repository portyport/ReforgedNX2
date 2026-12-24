#include "g_local.h"
#include "jass/jass.h"

/* A computer's Hero came into play or gained levels: let its script's SetHeroLevels callback spend the points. 1.29.2
 * asks once all levels are in, and again as long as a point is left and the last question took one, by its answer or by
 * a SelectHeroSkill of the callback's own. GetHeroLevelAI is the level at which a Hero that spends every point got the
 * first of these, so one saved earlier counts as that earlier level (tools/parity/probes/ai-hero-skills.j, #2139). Fix:
 * we asked once for each level gained, always for that level, so a point saved before was never asked for. */
void G_BotHeroSkills(edict_t *hero) {
    bot_t *bot = hero->s.player < MAX_PLAYERS ? G_BotState(hero->s.player) : NULL;
    uint32_t points = UINT32_MAX;
    if (!bot || !bot->vm || !bot->hero_levels || !G_UnitIsHero(hero)) return;
    while (G_BotUnitAlive(hero) && hero->unit_state->hero.skillpoints && hero->unit_state->hero.skillpoints < points) {
        int32_t skill = 0;
        points = hero->unit_state->hero.skillpoints;
        bot->hero_id = hero->class_id;
        bot->hero_level = hero->unit_state->hero.level - points + 1;
        if (jass_evaluateplayerinteger(bot->vm, bot->hero_levels, bot->player, &skill) && skill > 0)
            (void)G_HeroLearnSkill(hero, jass_rawcode_swap((uint32_t)skill)); /* scripts return the big-endian rawcode */
        bot->hero_id = bot->hero_level = 0;
    }
}
