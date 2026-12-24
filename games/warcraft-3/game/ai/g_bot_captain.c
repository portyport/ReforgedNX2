/*
 * g_bot_captain.c -- the fight of a computer's attack captain: whom it takes, what its group is told then and what ends
 * it (#2139, #1734, #1633, #1621, #1622).
 *
 * 1.29.2, measured on Plunder Isle (docs/games/warcraft-3/player-ai-captain-fight.md): the captain fights, not each of
 * its units. Every half second it looks for an enemy in reach, and one that hits a member counts however far off it is.
 * The group gets "attack" at his place, in formation, and the units pick their targets there. It goes on until a kill
 * leaves nobody, until the enemy is gone or until the group has struck nobody for a while. Then everybody goes home or
 * on to the goal. Ours let every unit attack-move by itself and asked whether one of them had ever fought somebody who
 * still lived, so a script that waits for the end of a fight (common.ai's SleepInCombat) could wait for good.
 *
 * It turns home from a fight it is losing (SetGroupsFlee), measured on the walkback kit
 * (docs/games/warcraft-3/player-ai-captain-measured.md, "Group retreat"): four Footmen sent at 1 to 16 turned in the
 * tick one of them took a hit while the enemy's life near them was over 1.5 times theirs: at the first hit against 6, 8,
 * 12 and 16 (never when they merely picked targets), mid-fight against 4 and 5 once losses tipped the sums, never
 * against 1 and 3.
 */
#include "ai/bot_captain.h"
#include "core/g_event_order.h"
#include "skills/s_skills.h"
#include "units/point_order.h"

#define BOT_CAPTAIN_TAKE 470.0f // world units; the enemies it takes from where it stands, a building too: 438 to 470, none from 478
#define BOT_CAPTAIN_OWN 310.0f // world units; how near an enemy a member takes instead of the captain's or after a kill: 301, not 339
#define BOT_CAPTAIN_SPREAD 1055.0f // world units; a member's own fight is the captain's too, 905 from it; one 1055 to 1135 off is called back
#define BOT_CAPTAIN_PATIENCE 5500 // ms of game time; without a blow of its group's it lets an enemy go at a look after 5.5 to 6 s
#define BOT_CAPTAIN_TURN 300 // ms of game time; a hit so soon after it took an enemy or turned home changes nothing (about 0.3 s)
#define BOT_GROUP_FLEE_ENEMY_RADIUS 1200.0f // world units; BZ_COMPAT_GUESS: exact retail local-force comparison radius is unknown
#define BOT_GROUP_FLEE_POWER_RATIO 1.5f // enemy power over the group's; 1.29.2 turned home at 1680 vs 2520 life, fought on at 2100

/* BZ_COMPAT_GUESS: health-weighted unit level stands in for retail's battle strength. For a force of one unit type
 * it compares as the measured life sums do; mixed forces are unmeasured. */
static float captain_unit_power(edict_t *unit) {
    float health_fraction = 1.0f;
    float level = 1.0f;
    if (!G_BotUnitAlive(unit)) return 0.0f;
    if (unit->data.UnitBalance) level = (float)MAX(1, unit->data.UnitBalance->level);
    if (unit->health.max_value > 0.0f)
        health_fraction = MIN(1.0f, MAX(0.0f, unit->health.value / unit->health.max_value));
    return level * health_fraction;
}

/* BZ_COMPAT_GUESS: a creep counts only once it fights. 1.29.2's four Footmen fought on against five with two idle
 * Murlocs 1080 to 1320 away, inside BOT_GROUP_FLEE_ENEMY_RADIUS, that would have tipped the sums; whether retail
 * leaves out idle creeps or uses a smaller radius is unmeasured. */
static bool captain_enemy_combatant(edict_t *unit) {
    if (!G_BotUnitAlive(unit) || !(unit->svflags & SVF_MONSTER)) return false;
    if (unit->s.player == PLAYER_NEUTRAL_AGGRESSIVE && !unit_affectingcombat(unit)) return false;
    return (unit->unit_state->attack1.type != ATK_NONE && S_UnitAttackSlotEnabled(unit, 0)) ||
           (unit->unit_state->attack2.type != ATK_NONE && S_UnitAttackSlotEnabled(unit, 1));
}

static bool captain_enemy_near(botCaptain_t const *captain, edict_t *enemy) {
    FOR_EACH_ARRAY(edict_t *, member, captain->units)
        if (G_BotUnitAlive(*member) &&
            Vector2_distance(&(*member)->s.origin2, &enemy->s.origin2) <= BOT_GROUP_FLEE_ENEMY_RADIUS)
            return true;
    return false;
}

/* Whether the fighting units hostile to `player` near the captain's group outweigh it. */
static bool captain_outweighed(botCaptain_t const *captain, player_t *player) {
    float own = 0.0f, against = 0.0f;
    FOR_EACH_ARRAY(edict_t *, member, captain->units) own += captain_unit_power(*member);
    FILTER_EDICTS(enemy, enemy->s.player != PLAYER_NUM(player) && captain_enemy_combatant(enemy) &&
        !G_GetPlayerAlliance(player, G_GetPlayerByNumber(enemy->s.player), ALLIANCE_PASSIVE) &&
        captain_enemy_near(captain, enemy)) against += captain_unit_power(enemy);
    return own > 0.0f && against > own * BOT_GROUP_FLEE_POWER_RATIO;
}

/* The enemy the captain fights while that lives, or NULL. */
edict_t *G_BotCaptainFoe(botCaptain_t const *captain) {
    edict_t *foe = captain->foe;
    return foe && foe->spawn_time == captain->foe_born && G_BotUnitAlive(foe) && !G_IsDeferredFree(foe) ? foe : NULL;
}

static void captain_set_foe(botCaptain_t *captain, edict_t *foe) {
    captain->foe = foe;
    captain->foe_born = foe->spawn_time;
    captain->foe_at = foe->s.origin2;
}

/* The nearest of the enemies its members fight and can still hurt. BZ_COMPAT_GUESS: not that of a member the captain would
 * call back. */
static edict_t *captain_fought(botCaptain_t const *captain) {
    edict_t *best = NULL;
    float nearest = FLT_MAX;
    FOR_EACH_ARRAY(edict_t *const, member, captain->units) {
        edict_t *foe = G_BotCaptainMemberFoe(*member);
        float const dist = foe && !S_UnitInvulnerable(foe) ? Vector2_distance(&foe->s.origin2, &captain->at) : FLT_MAX;
        if (dist < nearest && (captain->apart ||
            Vector2_distance(&(*member)->s.origin2, &captain->at) <= BOT_CAPTAIN_SPREAD)) best = foe, nearest = dist;
    }
    return best;
}

/* Whether the captain fights this unit: an enemy that somebody in its group can see and hit, a building or a paused one
 * too. An invulnerable one it left at once, a Farm at its goal (1.29.2), and a Gryphon Rider that hit its Footmen. */
static bool captain_can_fight(botCaptain_t const *captain, edict_t *foe) {
    edict_t *lead = G_BotCaptainLead(captain);
    if (!lead || !foe || !foe->inuse || !(foe->svflags & SVF_MONSTER) || !G_BotUnitAlive(foe) || G_IsDeferredFree(foe) ||
        !S_SpellIsEnemy(lead, foe) || S_UnitInvulnerable(foe) || S_UnitIsHiddenFromPlayer(foe, lead->s.player)) return false;
    FOR_EACH_ARRAY(edict_t *const, member, captain->units)
        if (G_BotUnitAlive(*member) && S_AttackCanTarget(*member, foe)) return true;
    return false;
}

/* The nearest enemy the captain takes from where it is. 1.29.2 left a creep asleep, beside its way and at its goal too,
 * but for the unit AttackMoveKill named (ai-captain-creeps.j). */
static edict_t *captain_prey(botCaptain_t const *captain) {
    edict_t *best = captain_fought(captain), *target = G_BotCaptainTarget(captain);
    float nearest = best ? Vector2_distance(&best->s.origin2, &captain->at) : FLT_MAX;
    FILTER_EDICTS(ent, ent->svflags & SVF_MONSTER) {
        float const dist = Vector2_distance(&ent->s.origin2, &captain->at);
        if (dist > BOT_CAPTAIN_TAKE || dist >= nearest || (G_UnitIsSleeping(ent) && ent != target) ||
            !captain_can_fight(captain, ent)) continue;
        best = ent, nearest = dist;
    }
    return best;
}

/* A member that attack-moves for its captain takes up an enemy in that tick: `foe`, from however far (908) and asleep or
 * not, if its player sees him, but one of its own that is close by before him. Without one to go for, or one it does not
 * see, it takes whom it has within `reach`. Whether it took one. */
static bool captain_join(edict_t *unit, edict_t *foe, float reach) {
    if (!G_BotUnitAlive(unit) || !S_AttackMoveWalking(unit) || !unit_has_attack(unit)) return false;
    bool const seen = foe && S_AttackCanTarget(unit, foe) && G_FowPlayerCanHoverEntity(unit->s.player, foe);
    edict_t *own = G_FindNearestEnemy(unit, seen ? BOT_CAPTAIN_OWN : reach);
    if (seen && own != foe) order_attack(unit, foe);
    if (own) order_attack(unit, own);
    return seen || own;
}

/* The captain takes `foe`: everybody who does not fight already goes at him. A hit takes it out of its run home. */
static void captain_take(bot_t *bot, edict_t *foe) {
    botCaptain_t *captain = &bot->captains[BOT_CAPTAIN_ATTACK];
    captain_set_foe(captain, foe);
    captain->turned = level.time;
    captain->apart = false;
    if (captain->state == BOT_CAPTAIN_RETREATING) captain->state = BOT_CAPTAIN_RETURNING;
    G_BotCaptainOrder(bot, &MAKE(botCaptainOrder_t, .id = G_OrderId("attack"), .to = captain->foe_at, .who = BOT_CAPTAIN_FREE));
    FOR_EACH_ARRAY(edict_t *, member, captain->units) captain_join(*member, foe, G_AcquisitionRange(*member));
    captain->blow = captain_fought(captain) ? level.time : 0;
}

/* The fight is over. After its last kill a captain that is on its way, out or home, runs home, whether its script called it
 * or not (#1622). It goes on when its foe is gone some other way, when AttackMoveKill's target still lives or when there
 * is another enemy, in its reach or in a member's hands, which it takes at its next look. At rest it stays there. */
static void captain_end_fight(bot_t *bot, bool killed) {
    botCaptain_t *captain = &bot->captains[BOT_CAPTAIN_ATTACK];
    bool const out = captain->state == BOT_CAPTAIN_ACTIVE, rests = captain->state <= BOT_CAPTAIN_GATHERING;
    captain->foe = NULL;
    captain->apart = false;
    if (killed && !rests && !G_BotCaptainTarget(captain) && !captain_prey(captain)) {
        G_BotCaptainReturn(bot, BOT_CAPTAIN_RETREATING);
        return;
    }
    if (!out) captain->state = BOT_CAPTAIN_GATHERING, captain->goal = captain->home;
    if (out || captain->home_valid)
        G_BotCaptainOrder(bot, &MAKE(botCaptainOrder_t, .id = G_OrderId("AImove"), .to = captain->goal, .who = BOT_CAPTAIN_ALL));
}

/* #1737, #1734. Those who fought the lost enemy report it in that tick, also during their backswing: 851974, then "attack"
 * at his place, and the next enemy within `reach`. A listener can replace an order or change the group. Whether one of
 * them has somebody again. */
static bool captain_report_loss(botCaptain_t *captain, edict_t *foe, float reach) {
    vec2_t const at = foe->s.origin2;
    uint32_t const count = ARRAY_COUNT(captain->units);
    bool more = false;
    for (uint32_t i = count; i-- > 0 && count == ARRAY_COUNT(captain->units) && captain->foe;) {
        edict_t *unit = captain->units[i];
        uint32_t const serial = unit->serial;
        if (!G_BotUnitAlive(unit) || G_IsDeferredFree(unit) || !unit->currentmove ||
            unit->currentmove->proc != CAbilityAttack || unit->goalentity != foe || unit->orders->attack_ordered ||
            unit->unit_state->attack_target_spawn_time != foe->spawn_time) continue;
        G_PublishIssuedImmediateOrder(unit, ORDER_ID_NAMELESS, unit->s.player, "");
        G_RunEventsNow();
        if (count != ARRAY_COUNT(captain->units) || captain->units[i] != unit || unit->serial != serial ||
            G_GetCurrentOrderId(unit) != ORDER_ID_NAMELESS) continue;
        unit_issue_point_order(unit, "attack", &MAKE(pointOrderParams_t, .point = &at, .issuer_player = unit->s.player));
        more |= captain_join(unit, NULL, reach);
        G_RunEventsNow();
    }
    return more;
}

/* An enemy is lost: killed (unit_die, his life already 0), taken off the map by a script or no longer to be hurt. The
 * captain that fought him goes on with the next one its group has taken up in that tick, or is through, also while a
 * member still fights somebody else (ai-captain-kills.j, scene 3). The loss of any other enemy changes nothing: 1.29.2's
 * captain walked on past a Farm that died 500 ahead of it (ai-captain-pass.j). Runs on every death, so a captain at peace
 * costs one look. */
void G_BotCaptainLost(edict_t *foe, bool killed) {
    if (!foe || !(foe->svflags & SVF_MONSTER)) return;
    FOR_LOOP(i, MAX_PLAYERS) {
        bot_t *bot = &level.bots[i];
        botCaptain_t *captain = &bot->captains[BOT_CAPTAIN_ATTACK];
        if (captain->foe != foe || captain->foe_born != foe->spawn_time) continue;
        captain->blow = level.time;
        edict_t *next = captain_report_loss(captain, foe, BOT_CAPTAIN_OWN) && captain->foe ? captain_fought(captain) : NULL;
        if (next) captain_set_foe(captain, next);
        else if (captain->foe) captain_end_fight(bot, killed);
        G_RunEventsNow();
    }
}

/* The attack captain whose group `unit` is in, or NULL. */
botCaptain_t *G_BotCaptainOf(edict_t const *unit) {
    bot_t *bot = unit ? G_BotState(unit->s.player) : NULL;
    if (!bot) return NULL;
    FOR_EACH_ARRAY(edict_t *const, member, bot->captains[BOT_CAPTAIN_ATTACK].units)
        if (*member == unit) return &bot->captains[BOT_CAPTAIN_ATTACK];
    return NULL;
}

/* An attack of `attacker`'s hit `unit`, which lives (G_BotFleeHit, after the damage). The captain whose group struck stays
 * in its fight. The one whose group was struck takes the attacker, on its way home too, but not on its run home while it
 * is still away from there. In a fight away from home it turns round when it is outweighed. */
void G_BotCaptainHit(edict_t *unit, edict_t *attacker) {
    botCaptain_t *striker = G_BotCaptainOf(attacker), *captain = G_BotCaptainOf(unit);
    if (striker && striker->foe && S_SpellIsEnemy(attacker, unit)) striker->blow = level.time;
    if (!captain || level.time - captain->turned < BOT_CAPTAIN_TURN) return;
    bot_t *bot = &level.bots[unit->s.player];
    bool const away = Vector2_distance(&captain->at, &captain->home) >= BOT_CAPTAIN_HOME_RANGE;
    if (!captain->foe) {
        if (!(away && captain->state == BOT_CAPTAIN_RETREATING) && captain_can_fight(captain, attacker))
            captain_take(bot, attacker);
    } else if (away && (bot->flags & BOT_GROUPS_FLEE) && captain_outweighed(captain, G_GetPlayerByNumber(unit->s.player))) {
        G_BotCaptainReturn(bot, BOT_CAPTAIN_RETREATING);
    }
}

/* The captain is where its script sent it in the middle of a fight. After CaptainGoHome the group, which went along, is
 * told to attack the same enemy again. */
void G_BotCaptainRejoin(bot_t *bot) {
    botCaptain_t *captain = &bot->captains[BOT_CAPTAIN_ATTACK];
    edict_t *foe = G_BotCaptainFoe(captain);
    captain->apart = false;
    if (captain->state == BOT_CAPTAIN_RETURNING && foe) captain_take(bot, foe);
}

/* Those who have nobody at a look go for an enemy too: for the captain's when another one fights already, 706 away in
 * 1.29.2, else for one of their own. Its three walked at one that had hit them from 1500 off, saw him 707 and 570 away and
 * took him up together when the first had come within 500 of him (ai-captain-stray.j, scene 9). The wait for a blow starts
 * again with that meeting, but not with another one, so that an enemy out of everybody's reach cannot hold the fight. */
static void captain_join_all(botCaptain_t *captain) {
    edict_t *fought = captain_fought(captain);
    FOR_LOOP(pass, 2) {
        FOR_EACH_ARRAY(edict_t *, member, captain->units)
            captain_join(*member, fought ? G_BotCaptainFoe(captain) : NULL, G_AcquisitionRange(*member));
        if (fought || !(fought = captain_fought(captain))) break;
        if (!captain->apart) captain_set_foe(captain, fought);
    }
    if (fought && !captain->blow) captain->blow = level.time;
}

/* The captain's look round each half second, `called` when AddAssault gave it new units. It takes the nearest enemy, but
 * for its run home, and goes with the one its group is on. One that is gone or has taken no blow for a while it lets go.
 * Whether it fights now. */
bool G_BotCaptainLook(bot_t *bot, bool called) {
    botCaptain_t *captain = &bot->captains[BOT_CAPTAIN_ATTACK];
    edict_t *fought = captain->foe ? captain_fought(captain) : NULL, *prey;
    if (!captain->foe) {
        if (captain->state != BOT_CAPTAIN_RETREATING && (prey = captain_prey(captain))) captain_take(bot, prey);
        return captain->foe;
    }
    if (fought && !captain->apart) captain_set_foe(captain, fought);
    if (G_BotCaptainLead(captain) && (fought || G_BotCaptainFoe(captain))) {
        if (called)
            G_BotCaptainOrder(bot, &MAKE(botCaptainOrder_t, .id = G_OrderId("attack"), .to = captain->foe_at, .who = BOT_CAPTAIN_NEW));
        captain_join_all(captain);
        if (level.time - (captain->blow ? captain->blow : captain->turned) < BOT_CAPTAIN_PATIENCE) return true;
        if (G_BotCaptainFoe(captain)) captain_report_loss(captain, captain->foe, 0);
    }
    if (captain->foe) captain_end_fight(bot, false);
    return captain->foe;
}
