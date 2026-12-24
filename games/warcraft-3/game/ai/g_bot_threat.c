/*
 * g_bot_threat.c -- TownThreatened: whether an enemy's hit threatens a computer's town (#2908).
 *
 * Measured in 1.29.2 with tools/parity/probes/town-threatened.j; docs/games/warcraft-3/ai-town-threatened.md has the
 * rows and what they leave open. Ours answered true for any attack order on any owned unit anywhere, so a computer
 * whose army fought in the field built its towers and held its attacks for two thirds of a Footman Frenzy game.
 */
#include "skills/s_skills.h"
#include "ai/bot_threat.h"

/* A Paladin was in reach 1610.4 east of the start with a Farm (collision 72) at 640, and 1072.6 from a Town Hall
 * (collision 176); out of it at 1613.1 and 1075.2: 898.4 to 899.2 past either building's collision. A Footman was in
 * reach 912 from a paused Peasant (16) and 930 from a Knight (32), and out of it at 920 and 960. */
#define BOT_TOWN_REACH 899.0f // world units from the collision edge of a unit of the town to the centre of the unit hit
#define BOT_THREAT_END 2000 // ms of game time, the even seconds an answer ends at
#define BOT_THREAT_LOOK 1000 // ms between a SetMeleeAI script's looks at its threat
#define BOT_THREAT_LOOKS 3 // looks after the first one that end the answer, 3.0 s in every row measured

static bool G_BotThreatStands(botThreat_t const *threat) {
    edict_t const *foe = threat->unit;
    return foe && foe->inuse && foe->spawn_time == threat->born && !M_IsDead(foe) && !G_IsDeferredFree(foe);
}

bool G_BotTownThreatened(player_t *player) {
    return player && PLAYER_NUM(player) < MAX_PLAYERS && G_BotThreatStands(&level.bots[PLAYER_NUM(player)].threat);
}

/* The computer's army: what a captain took and, once the script called StopGathering (common.ai's InitAI does), all that
 * came into play while it ran, workers apart. A unit older than the script and in no captain is none of it. */
static bool G_BotArmyUnit(bot_t const *bot, edict_t const *unit) {
    if (bot->threat.leads)
        FOR_EACH_ARRAY(botHoming_t, it, bot->homing) if (it->unit == unit && it->spawn_time == unit->spawn_time) return true;
    FOR_LOOP(i, BOT_CAPTAIN_COUNT)
        FOR_EACH_ARRAY(edict_t *, member, bot->captains[i].units) if (*member == unit) return true;
    return false;
}

/* An enemy's hit threatens the town near anything of it: a building, a worker or a unit the AI does not lead. Such a
 * target is near itself, so it counts anywhere on the map, one of the army only beside the others. The collision is the
 * authored one of the unit's own rows, as for weapon reach: a building's edict holds half its pathing core, 64 for a
 * Farm, which left out a Hero that 1.29.2 counts. */
static bool G_BotNearTown(bot_t const *bot, edict_t const *target) {
    FILTER_EDICTS(ent, ent->inuse && ent->s.player == target->s.player && (ent == target || !M_IsDead(ent)) &&
        ((ent->svflags & SVF_MONSTER) || G_UnitIsStructure(ent)) && Vector2_distance(&ent->s.origin2, &target->s.origin2) <=
        BOT_TOWN_REACH + G_UnitRowsCollision(ent->data.UnitBalance, ent->data.UnitData) && !G_BotArmyUnit(bot, ent)) return true;
    return false;
}

/* The first hit's attacker stays until the answer ends. */
void G_BotTownHit(edict_t *target, edict_t *attacker) {
    bot_t *bot = target->s.player < MAX_PLAYERS ? &level.bots[target->s.player] : NULL;
    if (!bot || !bot->vm || !bot->threat.captains || !S_SpellIsEnemy(target, attacker) ||
        G_BotThreatStands(&bot->threat) || !G_BotNearTown(bot, target)) return;
    bot->threat.unit = attacker, bot->threat.born = attacker->spawn_time;
    bot->threat.hold = 0;
}

/* The army fights the attacker itself, within its weapon's reach: an attacker 900 away held the answer once the army
 * stood at it, one still walked to at the even second did not. Fights elsewhere do not hold it. */
static bool G_BotArmyFights(bot_t const *bot, edict_t const *foe) {
    FILTER_EDICTS(unit, unit->inuse && unit->s.player == PLAYER_NUM(bot->player) && unit->goalentity == foe &&
        unit->currentmove && unit->currentmove->proc == CAbilityAttack && !M_IsDead(unit) && G_BotArmyUnit(bot, unit) &&
        S_AttackCanReachFrom(unit, &unit->s.origin2)) return true;
    return false;
}

/* An answer ends at the next even second of game time, whenever the script started. A SetMeleeAI script also looks once a
 * second, counted from its CreateCaptains: one that still stands at a look lasts until the third look after it. With the
 * captains made at 5.6 s, hits at 19.805, 27.102 and 34.406 s ended at 20.023, 30.625 and 37.625; with captains from the
 * start, hits at 64.906 and 69.602 at 68.016 and 70.016. While the army fights the attacker each look begins anew.
 * TODO: a computer with no army or one far too weak sometimes keeps the answer until its attacker dies, not explained. */
void G_BotThreatTick(bot_t *bot) {
    botThreat_t *threat = &bot->threat;
    if (!threat->unit) return;
    if (!G_BotThreatStands(threat) || (level.time % BOT_THREAT_END < FRAMETIME && !(threat->melee && threat->hold) &&
        !G_BotArmyFights(bot, threat->unit))) threat->unit = NULL;
    if (!threat->unit || !threat->melee || (level.time - threat->beat) % BOT_THREAT_LOOK >= FRAMETIME) return;
    if (!threat->hold || G_BotArmyFights(bot, threat->unit)) threat->hold = BOT_THREAT_LOOKS;
    else if (!--threat->hold) threat->unit = NULL;
}
