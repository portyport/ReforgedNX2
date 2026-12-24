/*
 * g_bot_defend.c -- a computer ally with SetDefendPlayer answers a hit on an allied building (#1627).
 *
 * Measured in 1.29.2 with tools/parity/probes/ally-defend.j, one scene per game (Lost Temple, the computer's melee
 * start and human.ai, four of its Footmen, three Neutral Hostile Footmen on a Farm of its ally; the measurements are
 * in docs/games/warcraft-3/player-ai-unit-homing.md, "An ally's building is hit"). The engine's answer goes through
 * the gathering of g_bot_home.c; the later whole-second move and attack orders are the AI script's captains.
 */
#include "g_local.h"
#include "skills/s_skills.h"
#include "ai/bot_defend.h"

/* 1.29.2's walking Footmen attacked on their gathering tick with the attacker about 2040 and 2360 from the home and
 * were gathered home with it about 2550, 2715 and 3560 away. TODO: the cut between 2360 and 2550 is not measured
 * closer, nor whether it counts from the home or from the unit. */
#define BOT_DEFEND_GATHER_REACH 2450.0f // world units from the home to the attacker; nearer, the gathering attacks it

/* Does `bot` defend the owner of `target` against `attacker`: its AI runs with SetDefendPlayer, the owner is another
 * player allied with it both ways, and the attacker is its enemy too. */
static bool G_BotDefends(bot_t const *bot, edict_t const *target, edict_t const *attacker) {
    player_t *owner = G_GetPlayerByNumber(target->s.player);
    return bot->vm && (bot->flags & BOT_DEFEND_PLAYER) && owner && owner != bot->player &&
        G_GetPlayerAlliance(bot->player, owner, ALLIANCE_PASSIVE) &&
        G_GetPlayerAlliance(owner, bot->player, ALLIANCE_PASSIVE) && attacker->s.player != PLAYER_NUM(bot->player) &&
        !G_GetPlayerAlliance(bot->player, G_GetPlayerByNumber(attacker->s.player), ALLIANCE_PASSIVE);
}

static bool G_BotFoeAlive(edict_t const *foe, uint32_t born) {
    return foe && foe->inuse && foe->spawn_time == born && !M_IsDead(foe);
}

static void G_BotDefendSet(botHoming_t *it, edict_t *foe) {
    it->state = BOT_HOMING_DEFEND, it->foe = foe, it->foe_born = foe->spawn_time, it->foe_at = foe->s.origin2;
}

/* The frame an allied building takes a hit, each of the bot's units gathered on its way home or idle at home gets
 * AImove where the attacker stands, at any distance (scenes 1, 2 and 4 to 7: the four Footmen on the hit's frame).
 * A hit on an allied unit is not answered (a paused Footman hit 2.2 s and 5.6 s into scenes 4 and 7). A unit still
 * walking home waits for its gathering tick (G_BotDefendGather). Ours sent nobody: only the defence captain's units,
 * which a melee AI never fills, answered (G_BotUpdateDefendPlayer). */
void G_BotAllyHit(edict_t *target, edict_t *attacker) {
    uint32_t const aimove = G_OrderId("AImove");
    if (!target || !attacker || !G_UnitIsStructure(target) || target->s.player >= MAX_PLAYERS || M_IsDead(attacker))
        return;
    FOR_LOOP(p, MAX_PLAYERS) {
        bot_t *bot = level.bots + p;
        if (!G_BotDefends(bot, target, attacker)) continue;
        FOR_EACH_ARRAY(botHoming_t, it, bot->homing) {
            edict_t *unit = it->unit;
            if (!G_BotFoeAlive(unit, it->spawn_time)) continue;
            if (it->state != BOT_HOMING_GATHERED && (it->state != BOT_HOMING_HOME || G_GetCurrentOrderId(unit))) continue;
            G_PublishIssuedPointOrder(unit, aimove, &attacker->s.origin2, unit->s.player, "AImove");
            order_move(unit, Waypoint_addShared(&attacker->s.origin2));
            G_BotDefendSet(it, attacker);
        }
    }
}

/* #1783. The chase puts the attacker in combat before it lands a blow. Check the building's
 * combat partner too, so a chaser cannot draw the gathering away from the actual hitter. */
static edict_t *G_BotDefendFoe(bot_t const *bot, botCaptain_t const *captain) {
    FILTER_EDICTS(foe, foe->inuse && !M_IsDead(foe) && foe->currentmove && foe->currentmove->proc == CAbilityAttack &&
        foe->goalentity && G_UnitIsStructure(foe->goalentity) && foe->goalentity->s.player < MAX_PLAYERS &&
        foe->goalentity->combatentity == foe && unit_affectingcombat(foe)) {
        if (G_BotDefends(bot, foe->goalentity, foe) &&
            Vector2_distance(&foe->s.origin2, &captain->home) < BOT_DEFEND_GATHER_REACH) return foe;
    }
    return NULL;
}

/* On its gathering tick a unit still walking home attacks where such an attacker stands instead of taking AImove home
 * (scene 0: the Footmen at 3.007 and 4.007 s, the Farm hit at 2.0 s). A farther fight leaves the gathering as it was
 * (scene 3). TODO: 1.29.2 then sent AImove to the attacker about 2 s after the gathering, not explained yet (#1783). */
bool G_BotDefendGather(bot_t const *bot, botHoming_t *it, botCaptain_t const *captain) {
    edict_t *foe = G_BotDefendFoe(bot, captain);
    if (!foe || !unit_issueorder(it->unit, "attack", &foe->s.origin2)) return false;
    G_BotDefendSet(it, foe);
    return true;
}

/* Where the AImove or the attack ends, the unit attacks where its attacker stands then, once (scene 4: 18.5 s, 7.5 s
 * after the hit), and is home again; with the attacker gone it stays idle. */
void G_BotDefendArrive(botHoming_t *it) {
    if (G_GetCurrentOrderId(it->unit)) return;
    it->state = BOT_HOMING_HOME;
    if (G_BotFoeAlive(it->foe, it->foe_born)) unit_issueorder(it->unit, "attack", &it->foe->s.origin2);
    it->foe = NULL;
}
