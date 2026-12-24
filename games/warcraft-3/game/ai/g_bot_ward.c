/*
 * g_bot_ward.c -- when a computer player's Hero places a carried Healing Ward (#580).
 *
 * 1.29.2 measured with build/retail hwd1-hwd4.j (eight computer Paladins of 1000 life with the item, each fighting a
 * Footman of 20000 life, life held at 300 to 780; three identical runs, docs/games/warcraft-3/player-ai.md,
 * "Healing Ward timing"): all 24 uses fell on whole multiples of 3 s of game time, unmoved by the AI's own start; none
 * while the Hero's order was a move; none while a live ward of its player reached it or it still had the ward's Boar,
 * so a Hero standing in its ward placed the next 33 s after the last. A fight is what G_BotUseCombatItem (g_bot.c)
 * calls one for the other items: an enemy within the flee policy's danger radius and the Hero in combat.
 */
#include "g_local.h"
#include "skills/s_skills.h"

#define BOT_WARD_CHECK_MS 3000 // ms of game time; hwd1-4's 24 uses all fell on its multiples, 1 to 3 s after the cut
/* 1.29.2's lone computer Paladin (1000 life) placed Healing Wards in a fight at 780, 776, 775, 600, 588, 500 and 300,
 * and kept them at 800 held for 14 s (#580, player-ai.md#heroes-use-their-items). BZ_COMPAT_GUESS: the cut between
 * 780 and 800 is not measured closer. */
#define BOT_HERO_WARD_LIFE 0.8f // fraction of max life; under it a hero in a fight places a Healing Ward

/* Does a live Healing Ward of `hero`'s player reach it with its regeneration aura? */
static bool bot_ward_reaches(edict_t *hero) {
    uint32_t alias, lvl;
    edict_t *ward;
    for (uint32_t i = 0; (ward = S_RegenAuraSource(i, false, &alias, &lvl)); i++) {
        abilityitem_t const from = S_AbilityItem(ward->summon_ability);
        if (alias && ward->s.player == hero->s.player && from.ability && from.ability->proc == CAbilityHealingWard &&
            S_RegenAuraReaches(ward, hero, G_AbilityLevel(alias, lvl))) return true;
    }
    return false;
}

/* The slot of the first Healing Ward item `hero` carries, or -1. */
static int32_t bot_ward_slot(edict_t const *hero) {
    FOR_LOOP(slot, G_InventoryCapacity(hero)) {
        abilityitem_t const use = S_AbilityItem(G_ItemUseCode(G_InventoryItem(hero, slot)));
        if (use.ability && use.ability->proc == CAbilityHealingWard) return (int32_t)slot;
    }
    return -1;
}

/* Each 3 s of game time, every Hero of the computer player in a fight under BOT_HERO_WARD_LIFE, not walking, with no
 * ward of its player in reach and no Boar on it, places a carried Healing Ward where it stands. Fix: the item policy's
 * once-a-second scan from an arbitrary phase placed it whenever its own ward was gone, 1-3 s off retail's points and
 * on top of another Hero's ward. TODO: hwd1's Paladin 1 placed its ward at 18 s and 33 s while its Boar still ran
 * out of reach (w614, w648); the other 22 uses and every held-back point match (#580). */
void G_BotUpdateHealingWards(player_t *player) {
    if ((uint64_t)level.framenum * FRAMETIME % BOT_WARD_CHECK_MS >= FRAMETIME) return;
    FILTER_EDICTS(hero, G_BotUnitAlive(hero) && hero->s.player == PLAYER_NUM(player) && G_UnitIsHero(hero)) {
        int32_t const slot = bot_ward_slot(hero);
        spellTarget_t const aim = MAKE(spellTarget_t, .type = SPELL_TARGET_POINT, .point = hero->s.origin2);
        if (slot < 0 || hero->health.value >= hero->health.max_value * BOT_HERO_WARD_LIFE ||
            !G_BotHostileNear(player, hero, false) || !unit_affectingcombat(hero) ||
            (hero->currentmove && hero->currentmove->proc == CAbilityMove) || bot_ward_reaches(hero) ||
            S_RegenGridNamedRunning(hero)) continue;
        G_OrderUseItem(hero, G_InventoryItem(hero, (uint32_t)slot), &aim);
    }
}
