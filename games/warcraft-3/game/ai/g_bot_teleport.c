/* Computer Heroes return to defend a town or escape a hit with their Staff (#1651, #1653). */
#include "ai/bot_hit.h"
#include "ai/bot_salve.h"
#include "skills/s_skills.h"

#define BOT_STAFF_LIFE 300.0f // hit points before damage, regardless of maximum life
#define BOT_TOWN_HIT_RANGE 1076.0f // from the Hall to the victim, measured east and south on Echo Isles

static bool bot_teleport(edict_t *hero, edict_t *hall, bool defend) {
    if (!G_BotUnitAlive(hero) || !G_UnitIsHero(hero) || !hero->inventory || G_BotReadingPortal(hero)) return false;
    FOR_LOOP(slot, G_InventoryCapacity(hero)) {
        edict_t *item = G_InventoryItem(hero, slot);
        uint32_t const code = G_ItemUseCode(item);
        if (!code) continue;
        uint32_t const kind = G_AbilityCode(code);
        if (kind != MAKEFOURCC('A','H','m','t') && !(defend && kind == MAKEFOURCC('A','I','t','p'))) continue;
        if (!hall) hall = G_BotMainHall(G_GetPlayerByNumber(hero->s.player));
        if (!G_BotUnitAlive(hall)) return false;
        spellTarget_t const aim = { .type = SPELL_TARGET_UNIT, .entity = hall };
        if (G_OrderUseItem(hero, item, &aim)) return true;
    }
    return false;
}

/* Town Portal grants invulnerability. Order it after the triggering damage so it cannot block that hit. */
void G_BotTeleportHit(edict_t *unit, edict_t *attacker, float life) {
    bot_t *bot = G_BotState(unit->s.player);
    if (!bot || !bot->vm || !bot->captains[BOT_CAPTAIN_DEFENSE].home_valid || !G_BotUnitAlive(unit) ||
        !attacker || !attacker->inuse || !(attacker->svflags & SVF_MONSTER) || !S_SpellIsEnemy(unit, attacker))
        return;
    if ((bot->flags & BOT_HEROES_FLEE) && life <= BOT_STAFF_LIFE && G_UnitIsHero(unit) &&
        !S_UnitInvulnerable(unit) && !S_UnitIsInvisibleToPlayer(unit, attacker->s.player) &&
        bot_teleport(unit, NULL, false)) return;
    FOR_EACH_ARRAY(botTown_t, town, bot->towns) {
        edict_t *hall = town->hall;
        if (!G_BotUnitAlive(hall) || hall->spawn_time != town->spawn_time || hall->s.player != unit->s.player ||
            Vector2_distance(&unit->s.origin2, &hall->s.origin2) > BOT_TOWN_HIT_RANGE) continue;
        FILTER_EDICTS(hero, hero->s.player == unit->s.player && hero->inventory) {
            if (bot_teleport(hero, hall, true)) return;
        }
    }
}
