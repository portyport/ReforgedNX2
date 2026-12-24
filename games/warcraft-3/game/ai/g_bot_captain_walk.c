/*
 * g_bot_captain_walk.c -- where a computer's attack captain is: its own walk and the answers its script gets (#2139).
 *
 * 1.29.2, measured on Plunder Isle (docs/games/warcraft-3/player-ai-captain-walk.md): the attack captain is no unit. It
 * walks from its home to its goal, to the enemy its group fights and home again by itself, with or without units, and
 * CaptainIsHome, CaptainAtGoal and CaptainRetreating ask where it is. Ours had no place of its own and asked for every
 * member within 128 of the home instead, so a captain without units was never home: AMAI, which ends a retreat only
 * once its captain is, stayed in its first one for the rest of the game.
 */
#include "ai/bot_captain.h"
#include "skills/s_skills.h"

#define BOT_CAPTAIN_GOAL_RANGE 300.0f // world units; CaptainAtGoal: yes 239 to 286 from the goal, no at 297 and beyond
#define BOT_CAPTAIN_ARRIVE 200.0f // world units; how near its goal or its group's enemy it stops: 193 to 198
#define BOT_CAPTAIN_JOIN_RANGE 600.0f // world units; sent out, it comes to a group standing 625 away and not to one 575
#define BOT_CAPTAIN_PACE 522.0f // world units a second; without a group, and running home from a fight
#define BOT_CAPTAIN_SIZE 16.0f // world units; its collision without a unit to take it from, one path cell
#define BOT_CAPTAIN_STEP 16.0f // world units; half a path cell, so that it turns a corner where the flow field does
#define BOT_CAPTAIN_END 128.0f // world units; four path cells before the flow field's end it goes straight on
#define BOT_CAPTAIN_LOOK 500 // ms of game time between two decisions for its group

static botCaptain_t *captain_of(player_t *player) {
    bot_t *bot = player ? G_BotState(PLAYER_NUM(player)) : NULL;
    return bot ? &bot->captains[BOT_CAPTAIN_ATTACK] : NULL;
}

/* The living unit the captain goes for (AttackMoveKill, a suicide wave), or NULL. */
edict_t *G_BotCaptainTarget(botCaptain_t const *captain) {
    edict_t *target = captain->target;
    return target && target->spawn_time == captain->born && G_BotUnitAlive(target) && !G_IsDeferredFree(target) ?
        target : NULL;
}

/* Whether the captain is on its way to the free cell nearest `to`, where the flow field ends. Beside that cell the
 * field's directions swing to and fro, and nothing leads on from it. It asks for the field's own end: the nearest place
 * free of units too lay elsewhere beside a crowd, and to find it a frame copied the whole path map (#3394). */
static bool captain_before_end(botCaptain_t const *captain, vec2_t const *to, float size, uint8_t flags) {
    vec2_t end;
    return CM_FlowEndForRadiusFlags(to, size, flags, &end) &&
        Vector2_distance(&captain->at, &end) > BOT_CAPTAIN_END &&
        Vector2_distance(&captain->at, to) > Vector2_distance(&end, to) + CM_PathCellWorldSize();
}

/* One frame's walk toward `to`; true once the captain stands within `stop` of it. Straight over open ground, else along
 * the flow field its units walk by, which takes a few frames to build. From the field's end, or off the field, 1.29.2's
 * captain walks on through the trees: it reached a goal inside a wood that its Footmen could not. */
static bool captain_step(botCaptain_t *captain, vec2_t const *to, float stop) {
    edict_t const *lead = G_BotCaptainLead(captain);
    float const size = lead ? lead->collision : BOT_CAPTAIN_SIZE;
    uint8_t const flags = lead ? M_UnitStaticPathingFlags(lead) : CM_PATHING_UNWALKABLE;
    uint32_t field = 0;
    if (!CM_LineIsPathableForRadiusFlags(&captain->at, to, size, flags) &&
        captain_before_end(captain, to, size, flags) &&
        !(field = CM_RequestHeatmapForPointFlags(NULL, to, size, flags))) return false;
    for (float left = captain->pace * FRAMETIME / 1000.0f; left > 0; left -= BOT_CAPTAIN_STEP) {
        float const off = Vector2_distance(&captain->at, to) - stop;
        if (off <= 0) return true;
        vec2_t way = field ? get_flow_direction(field, captain->at.x, captain->at.y) : MAKE(vec2_t, 0, 0);
        if (Vector2_len(&way) <= 0) way = Vector2_sub(to, &captain->at);
        Vector2_normalize(&way);
        captain->at = Vector2_mad(&captain->at, MIN(MIN(left, BOT_CAPTAIN_STEP), off + 1.0f), &way);
    }
    return Vector2_distance(&captain->at, to) <= stop;
}

/* One frame's walk in a fight, to within BOT_CAPTAIN_ARRIVE of its foe. Behind trees from him 1.29.2's captain went round
 * with its group (ai-captain-stray.j, scene 11); ours went straight through and met other enemies. Now, with no open way
 * to him, it follows the member nearest to him of those it has an open way to, and with none the field its group was sent
 * by: a new field for each step of a foe that walks would hold up everybody else's. */
static void captain_follow(botCaptain_t *captain) {
    edict_t const *foe = G_BotCaptainFoe(captain), *lead = G_BotCaptainLead(captain);
    vec2_t const at = foe ? foe->s.origin2 : captain->foe_at;
    float const off = Vector2_distance(&captain->at, &at);
    float const size = lead ? lead->collision : BOT_CAPTAIN_SIZE;
    uint8_t const flags = lead ? M_UnitStaticPathingFlags(lead) : CM_PATHING_UNWALKABLE;
    float nearest = FLT_MAX, stop = 0;
    if (off <= BOT_CAPTAIN_ARRIVE) return;
    vec2_t to = Vector2_lerp(&at, &captain->at, BOT_CAPTAIN_ARRIVE / off);
    if (!CM_LineIsPathableForRadiusFlags(&captain->at, &to, size, flags)) {
        to = captain->foe_at, stop = BOT_CAPTAIN_ARRIVE;
        FOR_EACH_ARRAY(edict_t *const, member, captain->units) {
            vec2_t const *place = &(*member)->s.origin2;
            float const dist = G_BotUnitAlive(*member) ? Vector2_distance(place, &at) : FLT_MAX;
            if (dist < nearest && CM_LineIsPathableForRadiusFlags(&captain->at, place, size, flags))
                nearest = dist, to = *place, stop = 0;
        }
    }
    captain_step(captain, &to, stop);
}

/* 1.29.2's captain goes at its slowest member's speed and keeps that pace when the last one leaves it on the way. */
static void captain_set_pace(botCaptain_t *captain) {
    float slowest = 0.0f;
    FOR_EACH_ARRAY(edict_t *, member, captain->units) {
        float const speed = G_BotUnitAlive(*member) ? S_UnitMoveSpeed(*member) : 0.0f;
        if (speed > 0.0f && (slowest == 0.0f || speed < slowest)) slowest = speed;
    }
    if (captain->state == BOT_CAPTAIN_RETREATING) captain->pace = BOT_CAPTAIN_PACE;
    else if (slowest > 0.0f) captain->pace = slowest;
}

/* The captain itself is on its way to `goal`, for `target` if it goes for a unit. Sent out from its home or its way back,
 * 1.29.2's comes to a group that stands far off. One that is out already keeps its place: common.ai repeats
 * AttackMoveKill every three seconds, and a member left at home would pull it back to the middle each time. In a fight
 * it goes to the goal alone and comes back, but AttackMoveKill leaves it there. */
void G_BotCaptainSetOut(botCaptain_t *captain, vec2_t const *goal, edict_t *target) {
    bool const out = captain->state == BOT_CAPTAIN_ACTIVE;
    vec2_t middle = { 0, 0 };
    uint32_t count = 0;
    captain->goal = *goal;
    captain->target = target;
    captain->born = target ? target->spawn_time : 0;
    captain->state = BOT_CAPTAIN_ACTIVE;
    captain->fresh = false;
    captain->called &= captain->foe != NULL;
    captain->apart = captain->foe && !target;
    captain->pace = BOT_CAPTAIN_PACE;
    captain_set_pace(captain);
    FOR_EACH_ARRAY(edict_t *, member, captain->units)
        if (G_BotUnitAlive(*member)) middle = Vector2_add(&middle, &(*member)->s.origin2), count++;
    if (out || captain->foe || !count) return;
    middle = Vector2_scale(&middle, 1.0f / (float)count);
    if (Vector2_distance(&captain->at, &middle) > BOT_CAPTAIN_JOIN_RANGE) captain->at = middle;
}

/* Send the captain out with its group, which goes on fighting if it does. A retreat ends with it: AttackMoveKill,
 * AttackMoveXY, CaptainAttack and SuicidePlayer all turned 1.29.2's captain and its group round in the middle of one.
 * Retail runs the triggers before the AI call returns (#1734). */
void G_BotCaptainSend(bot_t *bot, vec2_t const *goal, edict_t *target) {
    botCaptain_t *captain = &bot->captains[BOT_CAPTAIN_ATTACK];
    G_BotCaptainSetOut(captain, goal, target);
    if (captain->foe) return;
    G_BotCaptainOrder(bot, &MAKE(botCaptainOrder_t, .id = G_OrderId("AImove"), .to = *goal, .who = BOT_CAPTAIN_ALL));
    G_RunEventsNow();
}

/* The captain turns home with its whole group, which leaves a fight for it. Only its run home (BOT_CAPTAIN_RETREATING)
 * ends that fight: after CaptainGoHome it comes back (G_BotCaptainRejoin). Without a group 1.29.2's is at its home at
 * once. */
void G_BotCaptainReturn(bot_t *bot, botCaptainState_t state) {
    botCaptain_t *captain = &bot->captains[BOT_CAPTAIN_ATTACK];
    bool const alone = !G_BotCaptainLead(captain);
    captain->goal = captain->home;
    captain->target = NULL;
    captain->fresh = false;
    captain->state = alone ? BOT_CAPTAIN_IDLE : state;
    if (alone) captain->at = captain->home_widget;
    if (alone || state == BOT_CAPTAIN_RETREATING) captain->foe = NULL, captain->turned = level.time;
    captain->apart = captain->foe != NULL;
    if (captain->home_valid)
        G_BotCaptainOrder(bot, &MAKE(botCaptainOrder_t, .id = G_OrderId("move"), .to = captain->home, .who = BOT_CAPTAIN_ALL));
}

/* 1.29.2 ignores CaptainGoHome while the captain is near its home, on its way out too, and while it retreats. */
void G_BotCaptainGoHome(player_t *player) {
    if (!player || !G_BotState(PLAYER_NUM(player)) || G_BotCaptainIsHome(player) || G_BotCaptainRetreating(player)) return;
    G_BotCaptainReturn(G_BotState(PLAYER_NUM(player)), BOT_CAPTAIN_RETURNING);
    G_RunEventsNow();
}

void G_BotCaptainAttack(player_t *player, float x, float y) {
    bot_t *bot = player ? G_BotState(PLAYER_NUM(player)) : NULL;
    if (bot && isfinite(x) && isfinite(y)) G_BotCaptainSend(bot, &MAKE(vec2_t, x, y), NULL);
}

/* AttackMoveKill, which common.ai repeats every three seconds while its target lives: the whole group goes where the
 * target stands now. The captain waits there until the target is dead. */
void G_BotAttackMoveKill(player_t *player, edict_t *target) {
    bot_t *bot = player ? G_BotState(PLAYER_NUM(player)) : NULL;
    if (bot && G_BotUnitAlive(target)) G_BotCaptainSend(bot, &target->s.origin2, target);
}

/* BZ_COMPAT_GUESS: the captain lets go of AttackMoveKill's unit and walks on to where that stood. 1.29.2's changed
 * nothing about a CaptainAttack, and after an AttackMoveKill its group attacked the target at once from 950 away. */
void G_BotClearCaptainTargets(player_t *player) {
    botCaptain_t *captain = captain_of(player);
    if (captain) captain->target = NULL;
}

bool G_BotCaptainRetreating(player_t *player) {
    botCaptain_t const *captain = captain_of(player);
    return captain && captain->state == BOT_CAPTAIN_RETREATING;
}

/* The attack captain's own fight: 1.29.2 answers yes from the moment it takes an enemy until the group's order home or
 * on, at rest and on the way home too, and no while a member alone fights out of its reach. Ours asked whether a member
 * had anything it once fought: a Footman that its own Blood Mage's Flame Strike had burnt fought him for the rest of the
 * game, common.ai's SleepInCombat waited for the end of it and a stock computer never attacked again. */
bool G_BotCaptainInCombat(player_t *player, bool attack) {
    bot_t *bot = player ? G_BotState(PLAYER_NUM(player)) : NULL;
    if (!bot || attack) return bot && bot->captains[BOT_CAPTAIN_ATTACK].foe;
    FOR_EACH_ARRAY(edict_t *, unit, bot->captains[BOT_CAPTAIN_DEFENSE].units)
        if (G_BotUnitAlive(*unit) && unit_affectingcombat(*unit) && S_SpellIsEnemy(*unit, (*unit)->combatentity)) return true;
    return false;
}

bool G_BotCaptainIsHome(player_t *player) {
    botCaptain_t const *captain = captain_of(player);
    return captain && Vector2_distance(&captain->at, &captain->home) < BOT_CAPTAIN_HOME_RANGE;
}

/* Only a captain that was sent out has a goal, and a new one: the home CreateCaptains gave it. After its first trip
 * 1.29.2's answers as CaptainIsHome does at home and on its way there. */
bool G_BotCaptainAtGoal(player_t *player) {
    botCaptain_t const *captain = captain_of(player);
    if (!captain || (captain->state != BOT_CAPTAIN_ACTIVE && !captain->fresh)) return G_BotCaptainIsHome(player);
    return Vector2_distance(&captain->at, &captain->goal) < BOT_CAPTAIN_GOAL_RANGE;
}

/* The captain's look at its group each half second. A fight comes first. After an AddAssault the new members of one that
 * is out get its goal. One at rest goes up to its home with the whole group: on AImove for a new captain, which 1.29.2
 * sent to its first home, and on "move" after a trip. */
static void captain_look(bot_t *bot) {
    botCaptain_t *captain = &bot->captains[BOT_CAPTAIN_ATTACK];
    bool const called = captain->called;
    captain->called = false;
    if (G_BotCaptainLook(bot, called) || !called) return;
    if (captain->state == BOT_CAPTAIN_IDLE) captain->state = BOT_CAPTAIN_GATHERING;
    if (captain->state == BOT_CAPTAIN_ACTIVE || captain->fresh) {
        G_BotCaptainOrder(bot, &MAKE(botCaptainOrder_t, .id = G_OrderId("AImove"), .to = captain->goal, .who = BOT_CAPTAIN_NEW));
        return;
    }
    captain->goal = captain->home;
    if (captain->home_valid)
        G_BotCaptainOrder(bot, &MAKE(botCaptainOrder_t, .id = G_OrderId("move"), .to = captain->home, .who = BOT_CAPTAIN_FREE));
}

/* The captain reached its goal and has found nobody to fight there: on to a target that has walked off or that a suicide
 * wave's stage lay on the way to, or home by itself with CaptainRetreating false (1.29.2). */
static void captain_arrive(bot_t *bot) {
    botCaptain_t *captain = &bot->captains[BOT_CAPTAIN_ATTACK];
    edict_t *target = G_BotCaptainTarget(captain);
    if (!target) G_BotCaptainReturn(bot, BOT_CAPTAIN_RETURNING);
    else if (Vector2_distance(&target->s.origin2, &captain->at) > BOT_CAPTAIN_ARRIVE)
        G_BotCaptainSend(bot, &target->s.origin2, target);
}

/* One frame of the attack captain, before its script asks (G_BotRunFrame). */
void G_BotCaptainWalk(bot_t *bot) {
    botCaptain_t *captain = &bot->captains[BOT_CAPTAIN_ATTACK];
    bool const look = level.time % BOT_CAPTAIN_LOOK < FRAMETIME;
    uint32_t const from = level.events.write;
    edict_t *foe = G_BotCaptainFoe(captain);
    if (foe && S_UnitInvulnerable(foe)) G_BotCaptainLost(foe, true); /* before its members let him go by themselves */
    if (look) captain_look(bot);
    if (level.events.write != from) G_RunEventsNow(); /* a listener may change the group before it is walked here */
    if (captain->state == BOT_CAPTAIN_IDLE && !captain->foe) return;
    captain_set_pace(captain);
    if (captain->foe && !captain->apart) {
        captain_follow(captain);
        return;
    }
    bool const back = captain->state == BOT_CAPTAIN_RETURNING || captain->state == BOT_CAPTAIN_RETREATING;
    bool const there = captain_step(captain, &captain->goal, back ? BOT_CAPTAIN_REST : BOT_CAPTAIN_ARRIVE);
    if (captain->apart) {
        if (there) G_BotCaptainRejoin(bot);
    } else if (captain->state != BOT_CAPTAIN_ACTIVE) {
        if (there) captain->state = BOT_CAPTAIN_IDLE;
    } else {
        /* Alone, it is home in the instant its target is gone (1.29.2). */
        bool const alone = !G_BotCaptainLead(captain), lost = alone && captain->target && !G_BotCaptainTarget(captain);
        if (lost || (there && (look || alone))) captain_arrive(bot);
    }
    if (look && !there && !captain->foe) G_BotCaptainGather(captain);
}
