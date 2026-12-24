/*
 * g_bot_home.c -- a computer player's unit as it comes into play: its guard orders, its AI's walk to its town (#1008)
 * and the AI gathering it there with AImove. The measurements are in docs/games/warcraft-3/player-ai-unit-homing.md.
 */
#include "g_local.h"
#include "skills/s_skills.h"
#include "ai/bot_captain.h"
#include "ai/bot_defend.h"
#include "ai/bot_release.h"
#include "ai/bot_spawn_guard.h"
#include "core/g_event_order.h"

#define BOT_CONTROL_COMPUTER 1 // JASS mapcontrol; common.j's MAP_CONTROL_COMPUTER, as gameClient_t.jass.controller holds it
#define BOT_GATHER_RANGE 856.0f // world units from the home; 1.29.2 gathered a Footman 855 away, not one 858 away

/* A melee script with separate captain homes sent its Footman and Priest to the defence captain. */
static botCaptain_t const *G_BotHomeCaptain(edict_t const *unit) {
    bot_t const *bot = unit->s.player < MAX_PLAYERS ? &level.bots[unit->s.player] : NULL;
    return bot && bot->vm && bot->captains[BOT_CAPTAIN_DEFENSE].home_valid ? &bot->captains[BOT_CAPTAIN_DEFENSE] : NULL;
}

/* The walk: a script's "move" on a widget that is no unit is refused (unit_issuetargetorder_now), so the AI's own order
 * publishes its event and walks as the captains' other moves do. */
static void G_BotWalkHome(edict_t *unit, botCaptain_t const *captain) {
    edict_t *home = Waypoint_addShared(&captain->home_widget);
    G_PublishIssuedTargetOrder(unit, G_OrderId("move"), home, unit->s.player, "move");
    order_move(unit, home);
}

/* The Paladin resumes after its own idle Holy Light, but the same spell ordered by script ends in place. */
void G_BotIdleCast(edict_t *unit) {
    if (!G_UnitIsHero(unit) || !G_BotHomeCaptain(unit)) return;
    bot_t *bot = &level.bots[unit->s.player];
    FOR_EACH_ARRAY(botHoming_t, it, bot->homing)
        if (it->unit == unit && it->spawn_time == unit->spawn_time && it->state == BOT_HOMING_OUT)
            it->idle_order = G_GetIssuedOrderId(unit);
}

/* The homing entry of a computer's unit in `state`, or NULL. */
static botHoming_t *G_BotHoming(edict_t const *unit, botHomingState_t state) {
    bot_t *bot = &level.bots[unit->s.player];
    FOR_EACH_ARRAY(botHoming_t, it, bot->homing)
        if (it->unit == unit && it->spawn_time == unit->spawn_time && it->state == state) return it;
    return NULL;
}

/* The attack captain has the unit now: nothing walks it back or gathers it at the defence captain's home any more, which
 * would pull it out of the wave. It stays the army's (G_BotArmyUnit). BZ_COMPAT_GUESS: 1.29.2 was not asked about a unit
 * that AddAssault takes on its walk home. */
void G_BotHomeTaken(edict_t const *unit) {
    FOR_EACH_ARRAY(botHoming_t, it, level.bots[unit->s.player].homing)
        if (it->unit == unit && it->spawn_time == unit->spawn_time) it->state = BOT_HOMING_HOME, it->foe = NULL;
}

/* A hit on the walk home (#1006). 1.29.2's Footman answered its first hit at once with a point attack where its
 * attacker stood (probe `fight` s1 and s2, 2.172 s and 2.125 s); one whose guard position was removed answered as any
 * idle unit does, with no order (s3). The engine's walking unit took the hit and walked on. */
void G_BotHomeHit(edict_t *unit, edict_t *attacker) {
    botCaptain_t const *captain = unit ? G_BotHomeCaptain(unit) : NULL;
    botHoming_t *it;
    if (!captain || !attacker || !(attacker->svflags & SVF_MONSTER) || !S_SpellIsEnemy(unit, attacker) ||
        !unit->currentmove || unit->currentmove->proc != CAbilityMove || !unit->goalentity ||
        Vector2_distance(&unit->goalentity->s.origin2, &captain->home_widget) > 1.0f ||
        !G_BotHoming(unit, BOT_HOMING_OUT) || !unit_issueorder(unit, "attack", &attacker->s.origin2) ||
        !(it = G_BotHoming(unit, BOT_HOMING_OUT))) return;
    it->state = BOT_HOMING_FIGHT, it->foe = attacker, it->foe_born = attacker->spawn_time;
    it->foe_at = attacker->s.origin2;
}

static botHoming_t *G_BotTrackHome(edict_t *unit) {
    bot_t *bot = &level.bots[unit->s.player];
    botHoming_t *list = gi.MemAlloc((ARRAY_COUNT(bot->homing) + 1) * sizeof(*list));
    if (bot->homing) memcpy(list, bot->homing, ARRAY_COUNT(bot->homing) * sizeof(*list)), gi.MemFree(bot->homing);
    bot->homing = list;
    bot->homing[ARRAY_COUNT(bot->homing)++] = MAKE(botHoming_t, .unit = unit, .spawn_time = unit->spawn_time);
    return &bot->homing[ARRAY_COUNT(bot->homing) - 1];
}

bool G_BotGuardRemoved(edict_t const *unit) {
    bot_t const *bot = &level.bots[unit->s.player];
    FOR_EACH_ARRAY(botHoming_t const, it, bot->removed_guards)
        if (it->unit == unit && it->spawn_time == unit->spawn_time) return true;
    return false;
}

static bool G_BotDropHome(edict_t *unit);
static bool G_BotUnscripted(edict_t *unit) {
    if (!G_BotUnitAlive(unit) || unit->s.player >= MAX_PLAYERS || level.bots[unit->s.player].vm ||
        G_UnitIsStructure(unit) || !unit->orders || unit->orders->creep_guard_enabled) return false;
    gameClient_t const *client = G_GetPlayerClientByNumber(unit->s.player);
    return client && client->jass.controller == BOT_CONTROL_COMPUTER;
}

static bool G_BotSpawnGuard(edict_t *unit) { return !G_UnitIsWorker(unit) && G_BotUnscripted(unit); }

/* #2198: a displaced guard fights its way back on waking. Retaliation alone missed the issued
 * point order. A newer order (including RemoveGuardPosition's Stop) supersedes the spawn guard. */
void G_BotWakeGuard(edict_t *unit) {
    if (!G_BotSpawnGuard(unit) || G_GetIssuedOrderId(unit) != ORDER_ID_NAMELESS ||
        G_UnitQueuedOrderCount(unit) || !S_UnitCanTranslate(unit)) return;
    vec2_t const start = unit->orders->creep_guard_origin;
    if (Vector2_distance(&unit->s.origin2, &start) <= GUARD_RETURN_RADIUS) return;
    /* Issue at expiry. Waiting for the next bot pass leaves an extra update without an order. */
    if (unit_issueorder(unit, "attack", &start))
        G_BotTrackHome(unit)->state = BOT_HOMING_GATHERED;
}

static bool G_BotOwnStep(botHoming_t const *it) {
    vec2_t point;
    return it && it->state == BOT_HOMING_STEP && G_GetIssuedOrderId(it->unit) == G_OrderId("move") &&
        G_GetIssuedOrderPoint(it->unit, &point) && point.x == it->flee_point.x && point.y == it->flee_point.y;
}

static void G_BotArrived(edict_t *unit) {
    FOR_LOOP(i, 2) {
        G_PublishIssuedImmediateOrder(unit, ORDER_ID_NAMELESS, unit->s.player, "");
        G_EndCurrentOrder(unit);
    }
}

/* Finish installing the stand move before issuing the attack back to the unit's own guard point.
 * A fresh order between those steps or during the return takes precedence. */
void G_BotReturnToSpawn(bot_t *bot) {
    uint32_t kept = 0;
    FOR_EACH_ARRAY(botHoming_t, it, bot->homing) {
        edict_t *unit = it->unit;
        bool const step = it->state == BOT_HOMING_STEP; /* a worker's run has no way back (#3001) */
        if (unit->spawn_time != it->spawn_time || &level.bots[unit->s.player] != bot ||
            !(step ? G_BotUnscripted(unit) : G_BotSpawnGuard(unit))) continue;
        if (step) {
            if (!G_BotOwnStep(it)) continue;
        } else if (it->state == BOT_HOMING_OUT) {
            if (G_GetIssuedOrderId(unit) != ORDER_ID_NAMELESS ||
                !unit_issueorder(unit, "attack", &unit->orders->creep_guard_origin)) continue;
            it->state = BOT_HOMING_GATHERED;
        } else {
            vec2_t point;
            if (G_GetIssuedOrderId(unit) != G_OrderId("attack") || !G_GetIssuedOrderPoint(unit, &point) ||
                Vector2_distance(&point, &unit->orders->creep_guard_origin) > 1.0f) continue;
            if (!G_GetCurrentOrderId(unit)) {
                G_BotArrived(unit);
                continue;
            }
        }
        bot->homing[kept++] = *it;
    }
    ARRAY_COUNT(bot->homing) = kept;
}

static bool G_BotBlockedPoint(edict_t const *unit) {
    vec2_t point;
    return G_GetIssuedOrderPoint(unit, &point) && !G_UnitHasFlag(unit, UNIT_FLAG_NO_PATHING) &&
        !CM_PointIsPathableForRadiusFlags(&point, unit->collision, M_UnitStaticPathingFlags(unit));
}

/* A blocked move gives a creep or computer 851974 even without a guard. Leave an active walk to
 * G_BotWalkBack, which publishes the pair after the stand transition has finished (#1164). */
static void G_BotMoveEnded(edict_t *unit) {
    gameClient_t const *client = unit->s.player < MAX_PLAYERS ? G_GetPlayerClientByNumber(unit->s.player) : NULL;
    if (!(unit->orders && unit->orders->creep_guard_enabled) &&
        (!client || client->jass.controller != BOT_CONTROL_COMPUTER)) return;
    botHoming_t *flight = client ? G_BotHoming(unit, BOT_HOMING_STEP) : NULL;
    bool const step = G_BotOwnStep(flight);
    if (!step && !G_BotBlockedPoint(unit)) return;
    if (G_BotHomeCaptain(unit)) {
        bot_t const *bot = &level.bots[unit->s.player];
        FOR_EACH_ARRAY(botHoming_t, it, bot->homing)
            if (it->unit == unit && it->spawn_time == unit->spawn_time && it->state == BOT_HOMING_OUT) return;
    }
    /* #2188. A disarmed Hero takes the step but never attacks back to spawn. Keep the step
     * identifiable until here so even a blocked destination cannot start the generic return. */
    if (step && G_BotSpawnGuard(unit) && !G_UnitIsHero(unit)) flight->state = BOT_HOMING_OUT;
    G_PublishIssuedImmediateOrder(unit, ORDER_ID_NAMELESS, unit->s.player, "");
    G_EndCurrentOrder(unit);
    if (!step && G_BotSpawnGuard(unit) && !G_BotGuardRemoved(unit)) G_BotTrackHome(unit);
}

/* #1737. 1.29.2's unit of a computer without a script attacks back to its post after any Attack order, on a target or
 * on a point, that ends more than GUARD_RETURN_RADIUS from it. Ours stayed where the fight had taken it. */
void G_BotGuardBack(edict_t *unit) {
    if (!G_BotSpawnGuard(unit) || G_BotGuardRemoved(unit) ||
        Vector2_distance(&unit->s.origin2, &unit->orders->creep_guard_origin) <= GUARD_RETURN_RADIUS) return;
    G_BotDropHome(unit);
    G_BotTrackHome(unit);
}

/* An attack-move or the walk on to a lost target is over: 851974 ahead of the way back, as for a direct Attack. The
 * attack back itself ends in G_BotReturnToSpawn, which publishes two. */
static void G_BotAttackEnded(edict_t *unit) {
    if (!G_BotSpawnGuard(unit) || G_BotGuardRemoved(unit) || G_BotHoming(unit, BOT_HOMING_GATHERED)) return;
    G_PublishIssuedImmediateOrder(unit, ORDER_ID_NAMELESS, unit->s.player, "");
    G_EndCurrentOrder(unit);
    G_BotGuardBack(unit);
}

/* G_EndCurrentOrder ended `order`, given on a point, at a target or on neither. An attack without either only stops the
 * unit (#3096): 1.29.2's raised no 851974 after it (neutral-orders.j), and ours did. */
void G_BotOrderEnded(edict_t *unit, uint32_t order, bool point, bool target) {
    if (order == G_OrderId("attack") && (point || target)) G_BotAttackEnded(unit);
    else if (point && order == G_OrderId("move")) G_BotMoveEnded(unit);
}

/* The old timer mistook a move into trees for a late order. Removing the trees at the same point removed
 * the return for Move and Patrol, and one of the two returns for attack-move. Patrol turns at the end of
 * its first leg without ending the order. The home walk itself is a target order and has no issued point. */
static void G_BotWalkBack(botHoming_t *it, botCaptain_t const *captain) {
    edict_t *unit = it->unit;
    uint32_t const id = G_GetIssuedOrderId(unit);
    bool const patrol = id == G_OrderId("patrol");
    bool const attack = id == G_OrderId("attack");
    if (it->idle_order != id) it->idle_order = 0;
    if (patrol) {
        if (!unit->orders->patrol_a || unit->orders->patrol_target != unit->orders->patrol_a) return;
    } else if (G_GetCurrentOrderId(unit)) return;
    if (!it->idle_order && !attack && !patrol && id != G_OrderId("move")) return;
    uint32_t const count = (attack || it->idle_order) + G_BotBlockedPoint(unit);
    it->idle_order = 0;
    FOR_LOOP(i, count) {
        G_PublishIssuedImmediateOrder(unit, ORDER_ID_NAMELESS, unit->s.player, "");
        G_EndCurrentOrder(unit);
        G_BotWalkHome(unit, captain);
    }
}

/* A computer player's unit or building coming into play, made by CreateUnit, trained or finished, issues "stop" and
 * 851974 with or without an AI script, as 1.29.2's did. With its AI running a unit then walks home, issuing "move" on
 * a target that is no unit, except a building, a unit that harvests (1.29.2 sent its Peasant and Militia harvesting
 * instead) and artillery (its Mortar Team, Catapult, Meat Wagon and Glaive Thrower went nowhere; its Siege Engine and
 * Flying Machine walked, so the weapon type decides, not the siege attack). Every unit but a worker joins the AI's
 * gathering, the Militia and the Mortar Team that did not walk too. A new worker takes its job around those orders
 * instead (G_BotNewWorkerJob, #1191). */
static bool G_BotNewWorkerJob(edict_t *unit, edict_t **job);
static void G_BotWorkerOrders(edict_t *unit, edict_t *job);
void G_BotSendHome(edict_t *unit) {
    gameClient_t const *client = unit && unit->s.player < MAX_PLAYERS ? G_GetPlayerClientByNumber(unit->s.player) : NULL;
    botCaptain_t const *captain;
    uint32_t weapon;
    edict_t *job;
    if (!client || client->jass.controller != BOT_CONTROL_COMPUTER || !unit->unit_state) return;
    if (G_UnitIsStructure(unit) || !G_BotNewWorkerJob(unit, &job)) G_PublishGuardOrders(unit);
    else G_BotWorkerOrders(unit, job);
    if (G_BotSpawnGuard(unit)) unit->orders->creep_guard_origin = unit->s.origin2;
    if (!level.bots[unit->s.player].vm || G_UnitIsStructure(unit)) return;
    /* A computer without a home leads its new units too: TownThreatened tells them from the town (#2908). */
    if (!G_UnitIsWorker(unit)) G_BotTrackHome(unit);
    if (!(captain = G_BotHomeCaptain(unit))) return;
    weapon = unit->unit_state->attack1.weapon;
    if (S_HarvestGathers(unit, RETURN_RESOURCE_GOLD) || weapon == WPN_ARTILLERY || weapon == WPN_ALINE) return;
    G_BotWalkHome(unit, captain);
}

static bool G_BotDropHome(edict_t *unit) {
    bot_t *bot = &level.bots[unit->s.player];
    bool found = false;
    uint32_t kept = 0;
    FOR_EACH_ARRAY(botHoming_t, it, bot->homing) {
        if (it->unit != unit) bot->homing[kept++] = *it;
        else if (it->spawn_time == unit->spawn_time) found = true;
    }
    ARRAY_COUNT(bot->homing) = kept;
    return found;
}

/* A computer guard moves away from what it cannot hurt. Non-Heroes then attack back to their post. The ordinary
 * 300-unit attack-move stranded Shades outside True Sight. A replacement order cancels the step.
 * Fix (#2139): only an unarmed one did; an armed one does it too, from an invulnerable enemy (creep-flee.j). */
bool G_BotFleeGuard(edict_t *unit, edict_t const *attacker) {
    vec2_t point;
    if (!G_BotUnscripted(unit) || G_BotGuardRemoved(unit) || !S_FleeStep(unit, attacker, &point)) return false;
    G_BotDropHome(unit);
    botHoming_t *it = G_BotTrackHome(unit);
    it->state = BOT_HOMING_STEP;
    it->flee_point = point;
    return true;
}

/* Drop the outgoing assignments before restoring any saved AI, even for slots without a script. */
void G_BotClearRemovedGuards(bot_t *bot) {
    if (!bot->vm) ARRAY_COUNT(bot->homing) = 0;
    if (bot->removed_guards) gi.MemFree(bot->removed_guards);
    if (bot->gatherers) gi.MemFree(bot->gatherers);
    bot->removed_guards = bot->gatherers = NULL;
    ARRAY_COUNT(bot->removed_guards) = ARRAY_COUNT(bot->gatherers) = 0;
}

static bool G_BotGoldWorker(edict_t *unit) {
    gameClient_t const *client = unit && unit->s.player < MAX_PLAYERS ? G_GetPlayerClientByNumber(unit->s.player) : NULL;
    return client && client->jass.controller == BOT_CONTROL_COMPUTER && G_UnitIsWorker(unit) && S_HarvestCanGold(unit);
}

/* Add or drop the unit in one of the bot's runtime lists, pruning dead and reused edicts; true when it was there. */
static bool G_BotListSet(botHoming_t **list, uint32_t *count, edict_t *unit, bool add) {
    bool found = false;
    uint32_t kept = 0;
    FOR_LOOP(i, *count) {
        botHoming_t const it = (*list)[i];
        if (!it.unit->inuse || it.unit->spawn_time != it.spawn_time) continue;
        if (it.unit == unit) {
            found = true;
            if (!add) continue;
        }
        (*list)[kept++] = it;
    }
    if (add && !found) {
        botHoming_t *grown = gi.MemAlloc((kept + 1) * sizeof(*grown));
        if (kept) memcpy(grown, *list, kept * sizeof(*grown));
        if (*list) gi.MemFree(*list);
        *list = grown;
        grown[kept++] = MAKE(botHoming_t, .unit = unit, .spawn_time = unit->spawn_time);
    }
    *count = kept;
    return found;
}

/* Remember only the exceptions. Recycle restores a removed guard and skips its first stop. */
static bool G_BotSetGuardRemoved(edict_t *unit, bool remove) {
    bot_t *bot = &level.bots[unit->s.player];
    return G_BotListSet(&bot->removed_guards, &ARRAY_COUNT(bot->removed_guards), unit, remove);
}

static void G_BotSetGatherer(edict_t *unit, bool add) {
    bot_t *bot = &level.bots[unit->s.player];
    G_BotListSet(&bot->gatherers, &ARRAY_COUNT(bot->gatherers), unit, add);
}

/* 1.29.2's harvest passes count only workers the AI itself sent to work: one the map or a recycle ordered to the
 * mine is assigned again (#1170). Without a target, asks whether the AI sent the unit. With one, marks it, and for
 * a worker without cargo publishes 851974 then smart on the tree or harvest on the free mine, as 1.29.2 did; the
 * old silent start, a Wisp's at a tree until #2139, left map triggers without either. False leaves the order to the
 * caller. */
bool G_BotGatherer(edict_t *unit, edict_t *target) {
    bot_t *bot = &level.bots[unit->s.player];
    bool const wood = target && target->targtype == TARG_TREE;
    if (!target) {
        FOR_EACH_ARRAY(botHoming_t, it, bot->gatherers) if (it->unit == unit && it->spawn_time == unit->spawn_time) return true;
        return false;
    }
    G_BotSetGatherer(unit, true);
    /* A Ghoul at its tree is no longer to be gathered at the home: 1.29.2 left it there, ours called it back once. */
    FOR_EACH_ARRAY(botHoming_t, it, bot->homing)
        if (it->unit == unit && it->spawn_time == unit->spawn_time) it->state = BOT_HOMING_HOME, it->foe = NULL;
    if ((unit->harvest && (unit->harvest->gold || unit->harvest->lumber)) ||
        !(wood ? S_HarvestGathers(unit, RETURN_RESOURCE_LUMBER) :
        !S_GoldMineIsOverlay(target) && S_HarvestCanGold(unit))) return false;
    G_PublishIssuedImmediateOrder(unit, ORDER_ID_NAMELESS, unit->s.player, "");
    G_EndCurrentOrder(unit);
    return unit_issuetargetorder(unit, wood ? "smart" : "harvest", target);
}

/* A worker's job around its guard orders: 851974 and the job, stop, 851974 and the job again; with no job only the
 * 851974s. 1.29.2 gave a new worker this (#1191) and a recycled gold worker the same after a first stop (#1170). */
static void G_BotWorkerOrders(edict_t *unit, edict_t *job) {
    cstring_t const order = job && job->targtype == TARG_TREE ? "smart" : "harvest";
    G_PublishIssuedImmediateOrder(unit, ORDER_ID_NAMELESS, unit->s.player, "");
    G_EndCurrentOrder(unit);
    if (job) unit_issuetargetorder(unit, order, job);
    G_PublishGuardOrders(unit);
    if (job) unit_issuetargetorder(unit, order, job);
}

static edict_t *G_BotWorkerMine(edict_t *unit) {
    player_t *player = &G_GetPlayerClientByNumber(unit->s.player)->ps;
    int32_t town = G_BotTownWithMine(player);
    return town >= 0 ? G_BotTownMine(player, town) : NULL;
}

/* A new worker's job, as measured on a Human base with and without the melee script: a Peasant or Peon harvests the
 * town's Gold Mine, a Wisp takes a tree, an Acolyte has none. False where it was not measured: a Haunted or Entangled
 * Mine, whose new workers keep the plain guard orders. */
static bool G_BotNewWorkerJob(edict_t *unit, edict_t **job) {
    edict_t *mine = G_BotWorkerMine(unit);
    if (mine && S_GoldMineIsOverlay(mine)) return false;
    if (G_BotGoldWorker(unit)) *job = mine;
    else if (S_WispHarvestCanLumber(unit)) *job = G_BotTownTree(&G_GetPlayerClientByNumber(unit->s.player)->ps, 0);
    else if (G_UnitIsWorker(unit)) *job = NULL;
    else return false;
    return true;
}

/* In 1.29.2 a Peasant or Peon recycled with or without a script takes two guard assignments, each
 * followed by a harvest if the town still has a mine, and a Wisp two of a tree (#2139): the orders of a new worker.
 * Leave the script's harvester reservations alone, but the worker is no longer one the AI sent: its next harvest
 * pass assigns it again, a woodcutter back to a tree. */
static void G_BotRecycleWorker(edict_t *unit) {
    edict_t *job = NULL;
    G_BotSetGatherer(unit, false);
    if (!G_BotSetGuardRemoved(unit, false)) unit_issueimmediateorder(unit, "stop");
    if (G_BotGoldWorker(unit)) G_BotWorkerOrders(unit, G_BotWorkerMine(unit));
    else if (G_BotNewWorkerJob(unit, &job)) G_BotWorkerOrders(unit, job);
    else G_PublishGuardOrders(unit);
}

/* RemoveGuardPosition: 1.29.2 stopped a computer's new unit on its walk home, near or far, and the AI never gathered
 * it (guard probe s1, s3, s4); a paused one no longer held the gathering back (s10). It stopped a new Wisp and Ghoul
 * and a captain's Footmen under way too, and every pass leaves the unit to the script from then on
 * (g_bot_release.c). Only Peasants, Peons and the units of a computer without a script were remembered (#2139). */
void G_BotRemoveHome(edict_t *unit) {
    gameClient_t const *client = unit && unit->s.player < MAX_PLAYERS ? G_GetPlayerClientByNumber(unit->s.player) : NULL;
    if (!client || !G_BotUnitAlive(unit) || G_UnitIsStructure(unit) ||
        (client->jass.controller != BOT_CONTROL_COMPUTER && !level.bots[unit->s.player].vm)) return;
    G_BotDropHome(unit);
    G_BotLeaveCaptains(unit);
    G_BotSetGatherer(unit, false);
    if (!G_BotSetGuardRemoved(unit, true)) unit_issueimmediateorder(unit, "stop");
}

/* RecycleGuardPosition starts a fresh walk even after arrival. A removed guard skips the first stop.
 * The Footman lowers Defend before taking the new guard position, even when it was already down: then the order's
 * event comes alone, since a script's "undefend" on it is refused (#3199). */
void G_BotRecycleHome(edict_t *unit) {
    if (!G_BotUnitAlive(unit) || G_UnitIsStructure(unit)) return;
    if (G_UnitIsWorker(unit)) {
        G_BotRecycleWorker(unit);
        return;
    }
    G_BotSetGuardRemoved(unit, false);
    if (!G_BotHomeCaptain(unit)) return;
    if (G_BotDropHome(unit)) unit_issueimmediateorder(unit, "stop");
    if (S_UnitAbilityForOrder(unit, "undefend", true) && !unit_issueimmediateorder(unit, "undefend"))
        G_PublishIssuedImmediateOrder(unit, G_OrderId("undefend"), unit->s.player, "undefend");
    G_BotSendHome(unit);
}

/* A captain's walk widget is moved when an AImove pass finds a building standing on it (#1165): 1.29.2 kept the
 * target at the home while a Farm stood there alone, or while units stood around the home, and gave the next walkers
 * the free cell the placement search finds from the home once units were gathered beside the Farm: (-336,-272) for a
 * Farm at (-320,-192) on the home (-320,-224), (-272,-176) for one at (-320,-256) with a Footman stopped at
 * (-302,-135). The widget stays there when the Farm goes. A building covers the widget by its collision circle,
 * as it blocks the search. */
static void G_BotMoveWidgets(bot_t *bot) {
    edict_t marker = MAKE(edict_t, .svflags = SVF_MONSTER);
    FOR_LOOP(i, BOT_CAPTAIN_COUNT) {
        botCaptain_t *captain = &bot->captains[i];
        bool covered = false;
        if (!captain->home_valid) continue;
        FILTER_EDICTS(ent, ent->inuse && G_UnitIsStructure(ent) && !M_IsDead(ent) &&
            Vector2_distance(&ent->s.origin2, &captain->home_widget) < ent->collision) covered = true;
        if (covered) G_FindUnitUnstuckPosition(&marker, &captain->home, &captain->home_widget);
    }
}

/* AImove to the home: the gathering. */
static void G_BotGather(botHoming_t *it, botCaptain_t const *captain) {
    G_PublishIssuedPointOrder(it->unit, G_OrderId("AImove"), &captain->home, it->unit->s.player, "AImove");
    order_move(it->unit, Waypoint_addShared(&captain->home));
    it->state = BOT_HOMING_GATHERED;
}

/* The single pursuer's point is known. With several attackers the defence captain can
 * pick a different one (#1372), so do not substitute the first hit's source. */
static bool G_BotSolePursuer(edict_t *unit, edict_t *foe) {
    if (foe->goalentity != unit || !foe->currentmove || foe->currentmove->proc != CAbilityAttack ||
        !S_SpellIsEnemy(unit, foe)) return false;
    FILTER_EDICTS(other, other != foe && other->inuse && other->goalentity == unit &&
        other->currentmove && other->currentmove->proc == CAbilityAttack && !M_IsDead(other))
        return false;
    return true;
}

/* The answer to a hit lasts while the attacker lives. Once it died or was removed 1.29.2's Footman issued 851974, a
 * point attack where the attacker last stood and AImove home in one instant (`fight` s1 at its death 4.938 s, s2 at
 * its removal 10.000 s). An order of another kind ends the answer and leaves the unit out, as before the hit. */
static void G_BotHomeFight(botHoming_t *it, botCaptain_t const *captain) {
    edict_t *unit = it->unit, *foe = it->foe;
    bool const same = foe->inuse && foe->spawn_time == it->foe_born; /* else the slot was freed, maybe reused */
    bool const alive = same && !M_IsDead(foe) && !G_IsDeferredFree(foe); /* RemoveUnit frees after the frame */
    if (same) it->foe_at = foe->s.origin2;
    /* Its own step and the 851974 that ends it keep the original foe until death or a replacement order. */
    if (alive && G_BotOwnStep(it)) {
        /* #1372. The gathering tick can interrupt a step while the same foe is still
         * attacking. Waiting for arrival lost the mid-walk point attack entirely. */
        if (level.time % 1000 < FRAMETIME && G_BotSolePursuer(unit, foe) &&
            unit_issueorder(unit, "attack", &it->foe_at))
            it->state = BOT_HOMING_FIGHT;
        return;
    }
    if (alive && it->state == BOT_HOMING_STEP && G_GetIssuedOrderId(unit) == ORDER_ID_NAMELESS) return;
    it->state = BOT_HOMING_FIGHT;
    if (alive && G_GetIssuedOrderId(unit) == G_OrderId("attack")) return;
    it->foe = NULL, it->state = BOT_HOMING_OUT;
    if (alive) return;
    G_PublishIssuedImmediateOrder(unit, ORDER_ID_NAMELESS, unit->s.player, "");
    G_EndCurrentOrder(unit);
    unit_issueorder(unit, "attack", &it->foe_at);
    if (captain->home_valid) G_BotGather(it, captain);
}

static bool G_BotInGatherRange(edict_t const *unit, botCaptain_t const *captain) {
    return Vector2_distance(&unit->s.origin2, &captain->home) < BOT_GATHER_RANGE;
}

/* The AI's walk back and gathering, run every frame.
 * Gathering: a gathered unit that has arrived issues 851974 twice; one ordered elsewhere since is done. On the first
 * frame of each game second (1.29.2's tick came at whole seconds + 0.008) the units not yet gathered get AImove to the
 * home, whatever their orders: it overrode a script's move. Nobody does while one of them is hidden or out of
 * BOT_GATHER_RANGE. Fix (#2139): the others were gathered around a unit that a script had hidden or sent away, and a
 * paused unit held them back at the home too: in the scenes that rule came from it stood far away (take s22, back s14,
 * guard s9). A paused unit in range gets the order once it is free. */
void G_BotGatherHome(bot_t *bot) {
    botCaptain_t const *captain = &bot->captains[BOT_CAPTAIN_DEFENSE];
    uint32_t const aimove = G_OrderId("AImove");
    uint32_t kept = 0;
    bool held = false, gathered = false;
    FOR_EACH_ARRAY(botHoming_t, it, bot->homing) {
        edict_t *unit = it->unit;
        if (!unit->inuse || unit->spawn_time != it->spawn_time || M_IsDead(unit)) continue;
        if (it->state == BOT_HOMING_FIGHT || it->state == BOT_HOMING_STEP) G_BotHomeFight(it, captain);
        if (it->state == BOT_HOMING_DEFEND) G_BotDefendArrive(it);
        if (it->state == BOT_HOMING_OUT && captain->home_valid) G_BotWalkBack(it, captain);
        if (it->state == BOT_HOMING_GATHERED && G_GetIssuedOrderId(unit) != aimove) it->state = BOT_HOMING_HOME;
        if (it->state == BOT_HOMING_GATHERED && !G_GetCurrentOrderId(unit)) {
            G_BotArrived(unit);
            it->state = BOT_HOMING_HOME;
        }
        held |= it->state == BOT_HOMING_OUT &&
            (G_UnitHasFlag(unit, UNIT_FLAG_SCRIPT_HIDDEN) || !G_BotInGatherRange(unit, captain));
        bot->homing[kept++] = *it;
    }
    ARRAY_COUNT(bot->homing) = kept;
    if (level.time % 1000 >= FRAMETIME || !captain->home_valid) return;
    FOR_EACH_ARRAY(botHoming_t, it, bot->homing) {
        if (it->state != BOT_HOMING_OUT || !G_BotInGatherRange(it->unit, captain) ||
            G_UnitHasFlag(it->unit, UNIT_FLAG_PAUSED) || G_UnitHasFlag(it->unit, UNIT_FLAG_SCRIPT_HIDDEN)) continue;
        /* An ally's building is under attack nearby (#1627): its Footmen went one by one, at 3.007 and 4.007 s. */
        if (G_BotDefendGather(bot, it, captain) || held) continue;
        G_BotGather(it, captain);
        gathered = true;
    }
    if (gathered) G_BotMoveWidgets(bot);
}
