#include "g_local.h"
#include "ai/bot_captain.h"
#include "ai/bot_enemy.h"
#include "ai/bot_hit.h"
#include "ai/bot_release.h"
#include "ai/bot_route.h"
#include "ai/bot_save.h"
#include "ai/bot_site.h"
#include "ai/bot_threat.h"
#include "ai/bot_tree.h"
#include "ai/bot_trainer.h"
#include "ai/bot_salve.h"
#include "ai/bot_units.h"
#include "jass/jass.h"
#include "skills/s_skills.h"
#include "units/stock.h"
#include <stdarg.h>
#include <math.h>

#define BOT_GUARD_RETURN_RANGE 82.006f // world units; avoid resetting movement for guards already standing near their post
#define BOT_BUILD_GRID 32.0f // world units; WC3 structures snap to this placement-cell interval
#define BOT_MINE_FACE_REACH 2.0f // ratio to a mine's nearest ground; BZ_COMPAT_GUESS: a square footprint's face is up to
                                 // sqrt(2) as far, plus cell rounding; tells the mine's own face from ground past trees
#define BOT_BUILD_SEARCH_RINGS 32 // 32-unit grid rings; searches 1024 world units around a town for legal placement
#define BOT_DEFAULT_REPLACEMENT_COUNT 3
#define BOT_INDIVIDUAL_FLEE_SCAN_MS 250u // BZ_COMPAT_GUESS: retail reevaluation cadence is unknown
#define BOT_INDIVIDUAL_FLEE_DANGER_RADIUS 800.0f // BZ_COMPAT_GUESS: hostile proximity radius is unknown
#define BOT_FLEE_UNIT_LIFE 150.0f // hit points before the hit; 1.29.2's units stepped back from a hit taken at 148
                                  // and never at 150, whatever their maximum life (200, 360 to 1000; #868)
#define BOT_FLEE_BAND_FIRST 200.0f // hit points; the lowest of the hundreds above which a hit also steps a unit back
#define BOT_FLEE_BAND_LAST 600.0f // hit points; the highest: 1.29.2 stepped at 600 and 605, never at 700 to 1909
#define BOT_FLEE_BAND_WIDTH 10.0f // hit points above the hundred; stepped at 409.9 and 605, never at 410 or 610
#define BOT_HERO_ITEM_SCAN_MS 1000u // ms; 1.29.2 sends its idle hero for an item on a 1 s tick (#869)
#define BOT_HERO_ITEM_RADIUS 1000.0f // world units past the hero's edge; 1.29.2's took 1030, left 1050 (#869)
#define BOT_HERO_BUY_SCAN_MS 2000u // BZ_COMPAT_GUESS: retail shop-purchase cadence is unknown
/* 1.29.2's computer heroes drank a Potion of Restoration in a fight at 87.5 and 90 hit points and kept it at 105 and
 * 101, a Mountain King with 700 and an Archmage with 450 alike (player-ai.md#heroes-use-their-items): a number of hit
 * points, not a fraction or what the hero misses. The scripted hit spent it at 99 and kept it at 100. */
#define BOT_HERO_LAST_LIFE 100.0f // hit points; under them a hero drinks its Potion of Restoration as a hit lands
/* #1651: Scroll of Regeneration counted three eligible units, including a wounded carrier. */
#define BOT_HERO_AREA_ITEM_UNITS 3 // units, the hero included, short of what an area item restores before it is read
#define BOT_FIGURINE_ENEMIES 3 // enemies; 1.29.2 kept the Book against two even at 20% life
#define BOT_FIGURINE_RADIUS 500.0f // world units to the counted unit's edge (Peasant 516, Footman 531, Knight 532)
#define BOT_DEFEND_PLAYER_SCAN_MS 500u // BZ_COMPAT_GUESS: retail defense response cadence is unknown

/* G_BotHarvestTarget's lists: the player's finished gold drop-offs, gathered once so the owner of each mine is told
 * from them instead of from a scan of every edict per mine (#1267), and the mines or trees it chooses from, in edict
 * order. Static, as the game runs on one thread at a time. */
static edict_t *bot_gold_drops[MAX_ENTITIES], *bot_harvest_targets[MAX_ENTITIES];

#ifdef WC3_TRACE_AI
#define BOT_TRACE_WAIT_INTERVAL_MS 10000u
#define BOT_TRACE_ASSAULT_MOVE_INTERVAL_MS 10000u
#define BOT_TRACE_ASSAULT_MOVE_EPSILON 8.0f

typedef struct botTraceAssaultMove_s {
    edict_t *unit;
    uint32_t player, last_report;
    vec2_t last_position, start_position;
    bool terminal_reported;
} botTraceAssaultMove_t;

static botTraceAssaultMove_t bot_trace_assault_moves[MAX_ENTITIES];

typedef struct botTraceWait_s {
    struct botTraceWait_s *next;
    handle_t coroutine;
    uint32_t yielded_at, last_report, wake_time;
    bool waiting;
    char initial_function[96], function[96], callchain[512];
} botTraceWait_t;

static botTraceWait_t *bot_trace_waits[MAX_PLAYERS];
#endif

/* What one unit of a SetProduce request is once the player's Heroes are looked at; G_BotProduce's training branch
 * dispatches on it (G_BotHeroRequest decides). */
typedef enum {
    BOT_HERO_TRAIN, /* no Hero matter: train the unit at a producer */
    BOT_HERO_REVIVED, /* the player's dead Hero of the type entered an Altar's revive queue */
    BOT_HERO_REFUSED, /* a dead Hero no Altar can take now */
} botHeroRequest_t;

/* When a computer hero uses an item of one class, read by the hero item policy. The moments of the classes that
 * restore nothing are 1.29.2's, measured (docs/games/warcraft-3/player-ai.md#heroes-use-their-items). */
typedef enum {
    BOT_ITEM_RESTORE, /* when it misses what the item gives back, at its class's moment (G_BotUseRestoreItem) */
    BOT_ITEM_BUFF, /* in a fight, while no status of the class runs on it: with no target, or on itself */
    BOT_ITEM_FOE, /* in a fight, on the enemy it attacks, or where it stands for an item aimed at a point */
    BOT_ITEM_LAST, /* as an enemy's weapon hit lands on it under BOT_HERO_LAST_LIFE hit points (G_BotUnitHit) */
    BOT_ITEM_WARD, /* in a fight, under BOT_HERO_WARD_LIFE of its life, where it stands, while none of its wards lives */
    BOT_ITEM_HIT, /* items chosen when a hostile hit lands (G_BotUnitHit) */
} botItemUse_t;

/* An AbilityData class (the `code` column) whose item a computer hero uses, and when. A restore class names the
 * Data fields of the item's own row (1 = DataA) that hold the hit points and the mana one use restores and the one
 * that says a hit ends the effect (AIrg's Dispel On Attack), 0 for none; an item whose row has an Area restores
 * every friend inside it. Rows of bot_item_classes, owned by the hero item policy (G_BotUseRestoreItem,
 * G_BotUseCombatItem). */
typedef struct {
    uint32_t code;
    botItemUse_t use;
    uint8_t life, mana, dispel;
} botItemClass_t;

/* Never used, as in 1.29.2's measured games: Scroll of Town Portal (AItp), Anti-magic Potion (Aami), Potion of Speed
 * (AIsp), Wands of Negation (AIdi) and Illusion (AIil), Staff of Sanctuary (ANsa); the Potions of Mana and Mana Stone
 * (AIma) and Scroll of Mana (AImr), kept by lone Mountain Kings and Paladins at 5% mana, in a fight and out of one
 * (the engine drank them under a quarter of its mana until #580's measurement). Scroll of Restoration (AIra) too: a
 * lone Paladin kept it in 21 measured scenes at any life and mana. These items and the Potion of Restoration only pay
 * a heal the Hero has chosen and cannot afford (ai_cast_pay in skills/s_ai_cast.c), as 1.29.2's Paladins read and
 * drank them for a Holy Light on a friend under attack (#580). */
static botItemClass_t const bot_item_classes[] = {
    { MAKEFOURCC('A','I','h','e'), BOT_ITEM_HIT, 1, 0 }, /* ItemHeal: Potion of Healing, Health Stone */
    { MAKEFOURCC('A','I','r','e'), BOT_ITEM_LAST }, /* ItemRestore: Potion of Restoration */
    { MAKEFOURCC('A','I','r','g'), BOT_ITEM_RESTORE, 1, 2, 5 }, /* ItemRegenerate: Salve, Clarity, Regeneration */
    { MAKEFOURCC('A','I','h','a'), BOT_ITEM_HIT, 1, 0 }, /* ItemAreaHeal: Scroll of Healing, for the hero alone */
    { MAKEFOURCC('A','r','o','a'), BOT_ITEM_BUFF }, /* Roar: Scroll of the Beast */
    { MAKEFOURCC('A','I','d','a'), BOT_ITEM_BUFF }, /* ItemDefenseAoe: Scroll of Protection */
    { MAKEFOURCC('A','I','s','a'), BOT_ITEM_HIT }, /* Scroll of Speed against a faster attacker */
    { MAKEFOURCC('A','l','s','h'), BOT_ITEM_BUFF }, /* Lightning Shield: Wand of Lightning Shield */
    { MAKEFOURCC('A','c','y','c'), BOT_ITEM_FOE }, /* Cyclone: Wand of the Wind */
    { MAKEFOURCC('A','U','i','n'), BOT_ITEM_FOE }, /* Inferno: Inferno Stone (AIin) */
    { MAKEFOURCC('A','H','m','t'), BOT_ITEM_HIT }, /* Staff of Teleportation */
    { MAKEFOURCC('A','I','t','p'), BOT_ITEM_HIT }, /* Scroll of Town Portal */
    { MAKEFOURCC('A','h','w','d'), BOT_ITEM_WARD }, /* Healing Ward: Healing Wards (AIhw) */
};

bot_t *G_BotState(uint32_t player) {
    return player < MAX_PLAYERS ? &level.bots[player] : NULL;
}

static int32_t G_BotTownCount(player_t *);

#ifdef WC3_TRACE_AI
static int32_t G_BotTracePlayer(jass_t *vm) {
    jass_t *root;
    if (!vm) return -1;
    root = jass_getroot(vm);
    FOR_LOOP(player, MAX_PLAYERS)
        if (level.bots[player].vm == root) return (int32_t)player;
    return -1;
}
#endif

void G_BotTrace(uint32_t player, jass_t *vm, cstring_t event, cstring_t format, ...) {
#ifdef WC3_TRACE_AI
    bot_t *bot = G_BotState(player);
    char detail[512] = "", callchain[512] = "(unavailable)";
    cstring_t function = "(engine)";
    va_list args;

    if (!bot || !bot->vm || (vm && jass_getroot(vm) != bot->vm)) return;
    if (format) {
        va_start(args, format);
        vsnprintf(detail, sizeof(detail), format, args);
        va_end(args);
    }
    if (vm) {
        cstring_t current = jass_currentfunctionname(vm);
        function = current && *current ? current : "(unknown)";
        jass_formatcallchain(vm, callchain, sizeof(callchain));
        if (!callchain[0]) strlcpy(callchain, "(empty)", sizeof(callchain));
    }
    fprintf(stderr,
            "WC3_AI_TRACE time=%u player=%u script=\"%s\" event=%s function=\"%s\" callchain=\"%s\"%s%s\n",
            (unsigned)G_Time(), player, bot->script, event ? event : "event", function,
            callchain, detail[0] ? " " : "", detail);
#else
    (void)player; (void)vm; (void)event; (void)format;
#endif
}

void G_BotTraceAssaultUnit(edict_t *unit, cstring_t event, cstring_t format, ...) {
#ifdef WC3_TRACE_AI
    botTraceAssaultMove_t *trace;
    char detail[512];
    va_list args;
    if (!unit || unit->s.number >= MAX_ENTITIES) return;
    trace = bot_trace_assault_moves + unit->s.number;
    if (trace->unit != unit || trace->player >= MAX_PLAYERS) return;
    detail[0] = '\0';
    if (format) {
        va_start(args, format);
        vsnprintf(detail, sizeof(detail), format, args);
        va_end(args);
    }
    G_BotTrace(trace->player, NULL, event, "%s", detail);
#else
    (void)unit; (void)event; (void)format;
#endif
}

void G_BotTraceCoroutine(jass_t *vm, handle_t coroutine, cstring_t function,
                         cstring_t phase, uint32_t now, uint32_t wake_time,
                         bool yielded, bool done) {
#ifdef WC3_TRACE_AI
    int32_t player = G_BotTracePlayer(vm);
    botTraceWait_t **link, *wait;
    if (player < 0 || !coroutine) return;
    link = bot_trace_waits + player;
    while (*link && (*link)->coroutine != coroutine) link = &(*link)->next;
    wait = *link;

    if (phase && !strcmp(phase, "resume")) {
        char callchain[512];
        uint32_t slept_ms = wait && wait->waiting && now >= wait->yielded_at ? now - wait->yielded_at : 0;
        uint32_t requested_ms = wait && wait->waiting ? wait->wake_time - wait->yielded_at : 0;
        if (!wait) {
            wait = gi.MemAlloc(sizeof(*wait));
            if (!wait) return;
            memset(wait, 0, sizeof(*wait));
            wait->coroutine = coroutine;
            wait->next = bot_trace_waits[player];
            bot_trace_waits[player] = wait;
        }
        if (!wait->initial_function[0])
            strlcpy(wait->initial_function, function && *function ? function : "(unknown)",
                    sizeof(wait->initial_function));
        strlcpy(wait->function, function && *function ? function : "(unknown)", sizeof(wait->function));
        jass_formatcallchain(vm, callchain, sizeof(callchain));
        strlcpy(wait->callchain, callchain[0] ? callchain : "(empty)", sizeof(wait->callchain));
        if (requested_ms)
            fprintf(stderr,
                    "WC3_AI_TRACE time=%u player=%d script=\"%s\" event=coroutine_resumed function=\"%s\" callchain=\"%s\" requested_ms=%u actual_ms=%u deadline=%u\n",
                    (unsigned)now, player, level.bots[player].script, wait->function,
                    wait->callchain, requested_ms, slept_ms, (unsigned)wait->wake_time);
        wait->waiting = false;
        return;
    }
    if (phase && !strcmp(phase, "yield") && yielded && !done) {
        char callchain[512];
        if (!wait) {
            wait = gi.MemAlloc(sizeof(*wait));
            if (!wait) return;
            memset(wait, 0, sizeof(*wait));
            wait->coroutine = coroutine;
            wait->next = bot_trace_waits[player];
            bot_trace_waits[player] = wait;
        }
        wait->waiting = true;
        wait->yielded_at = wait->last_report = now;
        wait->wake_time = wake_time;
        strlcpy(wait->function, function && *function ? function : "(unknown)", sizeof(wait->function));
        jass_formatcallchain(vm, callchain, sizeof(callchain));
        strlcpy(wait->callchain, callchain[0] ? callchain : "(empty)", sizeof(wait->callchain));
        fprintf(stderr,
                "WC3_AI_TRACE time=%u player=%d script=\"%s\" event=coroutine_yield function=\"%s\" callchain=\"%s\" requested_ms=%u deadline=%u\n",
                (unsigned)now, player, level.bots[player].script, wait->function,
                wait->callchain, (unsigned)(wake_time - now), (unsigned)wake_time);
        return;
    }
    if (done || (phase && !strcmp(phase, "done"))) {
        if (wait && !strcmp(wait->initial_function, "main"))
            fprintf(stderr,
                    "WC3_AI_TRACE time=%u player=%d script=\"%s\" event=script_main_done function=\"%s\" callchain=\"%s\"\n",
                    (unsigned)now, player, level.bots[player].script, wait->function, wait->callchain);
        if (wait) { *link = wait->next; gi.MemFree(wait); }
    } else if (!yielded || (phase && !strcmp(phase, "return"))) {
        if (wait) { *link = wait->next; gi.MemFree(wait); }
    }
#else
    (void)vm; (void)coroutine; (void)function; (void)phase;
    (void)now; (void)wake_time; (void)yielded; (void)done;
#endif
}

void G_BotTraceWaits(uint32_t player) {
#ifdef WC3_TRACE_AI
    bot_t *bot = G_BotState(player);
    uint32_t now = G_Time();
    if (!bot || !bot->vm || bot->paused) return;
    for (botTraceWait_t *wait = bot_trace_waits[player]; wait; wait = wait->next) {
        uint32_t remaining;
        if (!wait->waiting) continue;
        if ((uint32_t)(now - wait->last_report) < BOT_TRACE_WAIT_INTERVAL_MS) continue;
        wait->last_report = now;
        remaining = wait->wake_time > now ? wait->wake_time - now : 0;
        fprintf(stderr,
                "WC3_AI_TRACE time=%u player=%u script=\"%s\" event=waiting coroutine=%p function=\"%s\" callchain=\"%s\" waited_ms=%u wake_in_ms=%u\n",
                (unsigned)now, player, bot->script, wait->coroutine, wait->function, wait->callchain,
                (unsigned)(now - wait->yielded_at), (unsigned)remaining);
    }
#else
    (void)player;
#endif
}

static void G_BotTraceClearWaits(uint32_t player) {
#ifdef WC3_TRACE_AI
    botTraceWait_t *wait = bot_trace_waits[player];
    while (wait) {
        botTraceWait_t *next = wait->next;
        gi.MemFree(wait);
        wait = next;
    }
    bot_trace_waits[player] = NULL;
#else
    (void)player;
#endif
}

static void G_BotClearCaptains(bot_t *bot) {
    FOR_LOOP(i, BOT_CAPTAIN_COUNT) {
        if (bot->captains[i].units) gi.MemFree(bot->captains[i].units);
        memset(bot->captains + i, 0, sizeof(bot->captains[i]));
    }
}

/* KillUnit changes life immediately while ordinary death also carries SVF_DEADMONSTER. Fix: an owner-only edict is
 * a marker (a Construction Site Indicator, a rally flag), never a unit; the indicator of an ordered Barracks or
 * Blacksmith took the computer's trainees and researches before the worker began building. */
bool G_BotUnitAlive(edict_t *unit) {
    return unit && unit->inuse && unit->health.value > 0 && !(unit->svflags & (SVF_DEADMONSTER | SVF_OWNER_ONLY));
}

/* The army's attack-move, which a script refreshes every few seconds (AttackMoveKill, SuicideOnPlayer, the defense
 * of an ally). Fix: order_attackmove cancels a channel, so each refresh broke the Blizzard a member had just begun.
 * A channelling member keeps its channel and takes the next refresh. A retreat (a move order) still interrupts it. */
static void G_BotAttackMove(edict_t *unit, edict_t *waypoint) {
    if (!S_SpellIsChanneling(unit)) order_attackmove(unit, waypoint);
}

static bool G_BotCreepCandidate(edict_t *unit) {
    return G_BotUnitAlive(unit) && unit->s.player == PLAYER_NEUTRAL_AGGRESSIVE &&
        (unit->svflags & SVF_MONSTER) && !G_UnitIsBuilding(unit->class_id);
}

/* CreepsOnMap: demo.ai only sends its creep assault while the map has a creep left for GetCreepCamp to find. */
bool G_BotCreepsOnMap(void) {
    FILTER_EDICTS(unit, G_BotCreepCandidate(unit)) return true;
    return false;
}

/* PurchaseZeppelin is a common.ai convenience action. Retail-facing
 * documentation requires an owned Hero near a Goblin Laboratory. Reuse the
 * neutral-unit shop path so authored stock, activation range, resources, food,
 * exit placement, and restock timing remain authoritative. */
void G_BotPurchaseZeppelin(player_t *player) {
    uint32_t const zeppelin = MAKEFOURCC('n','z','e','p');
    uint32_t player_num;
    gameClient_t *client;
    edict_t *clent;
    edict_t *best_shop = NULL;
    float best_distance = 0.0f;

    if (!player || (player_num = PLAYER_NUM(player)) >= MAX_PLAYERS) return;
    client = G_GetPlayerClientByNumber(player_num);
    clent = G_GetPlayerEntityByNumber(player_num);
    if (!client || !clent || !clent->client) return;

    FILTER_EDICTS(shop, shop->inuse && shop->s.player == PLAYER_NEUTRAL_PASSIVE &&
                         G_ShopSellsUnit(shop, zeppelin)) {
        edict_t *nearest_hero = NULL;
        float nearest_distance = 0.0f;
        float radius = G_ShopActivationRadius(shop);

        FILTER_EDICTS(hero, G_BotUnitAlive(hero) && hero->s.player == player_num && G_UnitIsHero(hero)) {
            float distance = Vector2_distance(&shop->s.origin2, &hero->s.origin2);
            float reach = radius + MAX(0.0f, shop->collision) + MAX(0.0f, hero->collision);
            if (distance > reach) continue;
            if (!nearest_hero || distance < nearest_distance ||
                (distance == nearest_distance && hero->s.number < nearest_hero->s.number)) {
                nearest_hero = hero;
                nearest_distance = distance;
            }
        }
        if (!nearest_hero) continue;

        if (!best_shop || nearest_distance < best_distance ||
            (nearest_distance == best_distance && shop->s.number < best_shop->s.number)) {
            best_shop = shop;
            best_distance = nearest_distance;
        }
    }

    if (best_shop) G_ShopPurchaseUnit(clent, best_shop, zeppelin);
}

/* common.ai uses this as a shared assault rendezvous, not as an order primitive.
 * Publish the same target into each mutually-passive ally's bot slot so a later
 * GetAllianceTarget observes the common value. Publishing NULL clears that shared
 * value for the current alliance, matching the stock join-ally-force consume path. */
void G_BotSetAllianceTarget(player_t *player, edict_t *target) {
    uint32_t owner;
    if (!player) return;
    owner = PLAYER_NUM(player);
    if (owner >= MAX_PLAYERS) return;

    FOR_LOOP(i, MAX_PLAYERS) {
        player_t *other = &game.clients[i].ps;
        if (i != owner && (!G_GetPlayerAlliance(player, other, ALLIANCE_PASSIVE) ||
                           !G_GetPlayerAlliance(other, player, ALLIANCE_PASSIVE))) continue;
        level.bots[i].alliance_target = target;
    }
}

edict_t *G_BotGetAllianceTarget(player_t *player) {
    bot_t *bot;
    if (!player || PLAYER_NUM(player) >= MAX_PLAYERS) return NULL;
    bot = G_BotState(PLAYER_NUM(player));
    if (!bot || !G_BotUnitAlive(bot->alliance_target)) {
        if (bot) bot->alliance_target = NULL;
        return NULL;
    }
    return bot->alliance_target;
}

/* Stop only active gather orders; carried resources remain available for an explicit return order. */
void G_BotStopGathering(player_t *player) {
    bot_t *bot = player ? G_BotState(PLAYER_NUM(player)) : NULL;
    if (!player) return;
    if (bot) bot->threat.leads = true;
    FILTER_EDICTS(unit, unit->inuse && unit->s.player == PLAYER_NUM(player) && unit->currentmove &&
        (unit->currentmove->proc == CAbilityHarvest || unit->currentmove->proc == CAbilityGoldMine ||
         unit->currentmove->proc == CAbilityWispHarvest)) {
        S_GoldMineReleaseWorker(unit);
        order_stop_cleanup(unit);
    }
}

static bool G_BotHarvesterReserved(bot_t *bot, edict_t *unit) {
    FOR_EACH_ARRAY(edict_t *, assigned, bot->harvesters) if (*assigned == unit) return true;
    return false;
}

static void G_BotReserveHarvester(bot_t *bot, edict_t *unit) {
    uint32_t count = ARRAY_COUNT(bot->harvesters);
    edict_t * *units = gi.MemAlloc((count + 1) * sizeof(*units));
    if (count) memcpy(units, bot->harvesters, count * sizeof(*units));
    if (bot->harvesters) gi.MemFree(bot->harvesters);
    bot->harvesters = units; ARRAY_COUNT(bot->harvesters) = count + 1; bot->harvesters[count] = unit;
}

void G_BotClearHarvest(player_t *player) {
    bot_t *bot = player ? G_BotState(PLAYER_NUM(player)) : NULL;
    if (!bot) return;
    if (bot->harvesters) gi.MemFree(bot->harvesters);
    bot->harvesters = NULL; ARRAY_COUNT(bot->harvesters) = 0;
}

/* Town IDs are the player's towns in the order their finished halls were first seen, matching the expansion index
 * used by common.ai. A town hall is a unit whose classification list names TownHall (UNIT_TYPE_TOWNHALL): 1.29.2's data
 * marks every race's halls so, and common.ai's TownHasHall/TownHasMine and the "hall" GetEnemyBase returns are about
 * them. Towns were gold drop-offs before, which missed the Necropolis and Tree of Life (they return lumber only) and
 * maps whose base is a building the map marks TownHall, such as Footmen Frenzy's barracks: GetEnemyBase found no
 * enemy base and the AI never attacked. */
bool G_BotIsHall(player_t *player, edict_t *ent) {
    /* The Construction Site Indicator of an ordered hall (G_CreateBuildPreview, shown to its owner only) is a
     * spawned unit of the hall's type and passed for a finished hall while the worker walked to the site;
     * G_BotUnitAlive refuses it. */
    return ent->s.player == PLAYER_NUM(player) && G_BotUnitAlive(ent) && !G_GetConstruction(ent) &&
           G_UnitHasClassification(ent, WC3_UNIT_TYPE_TOWNHALL); /* the owner first: G_BotTowns asks every unit */
}

/* A new town at the end of the player's list; ids never move, so towns are only ever added. */
static botTown_t *G_BotAddTown(bot_t *bot) {
    botTown_t *towns = gi.MemAlloc((ARRAY_COUNT(bot->towns) + 1) * sizeof(*towns));
    if (bot->towns) memcpy(towns, bot->towns, ARRAY_COUNT(bot->towns) * sizeof(*towns));
    if (bot->towns) gi.MemFree(bot->towns);
    bot->towns = towns;
    return towns + ARRAY_COUNT(bot->towns)++;
}

/* The player's towns, brought up to date with the halls that stand now; every town query starts here. A town was
 * its standing hall before, so it vanished with the hall and the next town took its id: common.ai's MeleeTownHall
 * ("if TownHasMine(townid) and not TownHasHall(townid)") never saw the town it is written for, and a computer that
 * lost its last hall built nothing again. Now a lost hall leaves its town in place, and a finished hall no town
 * knows takes the nearest town without one inside the build search's reach (where SetProduce(1, hall, town) put
 * it), or else starts a new town. BZ_COMPAT_GUESS: how near a new hall must stand to be the old town's is unknown. */
static bot_t *G_BotTowns(player_t *player) {
    float const reach = BOT_BUILD_SEARCH_RINGS * BOT_BUILD_GRID;
    bot_t *bot = player ? G_BotState(PLAYER_NUM(player)) : NULL;
    if (!bot) return NULL;
    FOR_EACH_ARRAY(botTown_t, town, bot->towns) {
        if (town->hall && (town->hall->spawn_time != town->spawn_time || !G_BotIsHall(player, town->hall)))
            town->hall = NULL;
        if (town->hall) town->origin = town->hall->s.origin2; /* an uprooted Tree of Life takes its town along */
    }
    FILTER_BOT_UNITS(ent, G_BotIsHall(player, ent)) {
        botTown_t *town = NULL;
        float best = 0;
        bool known = false;
        FOR_EACH_ARRAY(botTown_t, it, bot->towns) {
            float dist = MAX(fabsf(it->origin.x - ent->s.origin2.x), fabsf(it->origin.y - ent->s.origin2.y));
            if (it->hall == ent) known = true;
            if (it->hall || dist > reach || (town && dist >= best)) continue;
            town = it; best = dist;
        }
        if (known) continue;
        if (!town) town = G_BotAddTown(bot);
        *town = MAKE(botTown_t, .origin = ent->s.origin2, .hall = ent, .spawn_time = ent->spawn_time);
    }
    /* A finished Haunted or Entangled mine of the player founds a town where none is near. undead.ai expands with
     * BasicExpansion(c_mines < 2, UNDEAD_MINE), haunting the mine first, and only then asks MeleeTownHall(1,
     * NECROPOLIS_1), which builds where TownHasMine(1) and not TownHasHall(1): only a hall founded a town, so the
     * haunted expansion was no town, GetMinesOwned stayed 1 and no Necropolis was asked for there. A hall finished
     * later at the site takes the town over above. */
    /* The cheap tests first: S_GoldMineIsOverlay reads the ability list of every edict it is asked of (#1267). */
    FILTER_BOT_UNITS(ent, ent->s.player == PLAYER_NUM(player) && G_BotUnitAlive(ent) && !G_GetConstruction(ent) &&
                          S_GoldMineIsOverlay(ent)) {
        bool near = false;
        FOR_EACH_ARRAY(botTown_t, it, bot->towns)
            near |= MAX(fabsf(it->origin.x - ent->s.origin2.x), fabsf(it->origin.y - ent->s.origin2.y)) <= reach;
        if (!near) *G_BotAddTown(bot) = MAKE(botTown_t, .origin = ent->s.origin2);
    }
    return bot;
}

static int32_t G_BotTownCount(player_t *player) {
    bot_t *bot = G_BotTowns(player);
    return bot ? (int32_t)ARRAY_COUNT(bot->towns) : 0;
}

/* Where the town is, with or without a hall; NULL for an id the player has no town for. */
static vec2_t const *G_BotTownOrigin(player_t *player, int32_t town) {
    bot_t *bot = G_BotTowns(player);
    return bot && town >= 0 && town < (int32_t)ARRAY_COUNT(bot->towns) ? &bot->towns[town].origin : NULL;
}

/* The hall of the town with this id (TownHasHall); NULL while the town has none. */
edict_t *G_BotTown(player_t *player, int32_t town) {
    bot_t *bot = G_BotTowns(player);
    return bot && town >= 0 && town < (int32_t)ARRAY_COUNT(bot->towns) ? bot->towns[town].hall : NULL;
}

/* The player's base for the engine's own searches (home, enemy base, expansion ranking): the hall of its first town
 * that has one. It was town 0's, which is the same hall until that town loses its own. */
edict_t *G_BotMainHall(player_t *player) {
    bot_t *bot = G_BotTowns(player);
    if (!bot) return NULL;
    FOR_EACH_ARRAY(botTown_t, town, bot->towns)
        if (town->hall) return town->hall;
    return NULL;
}

/* Whether the AI's unit counts see this unit as a class_id. A building upgrading in place is an unfinished unit of
 * its target type from the moment the upgrade starts, as in 1.29.2: common.ai's TownCountEx adds the unfinished
 * Keeps to the finished Town Halls, StartUnit would ask again for a Keep it could not see, and undead.ai upgrades
 * one Ziggurat at a time by asking for one Spirit Tower more than are finished. */
bool G_BotUnitCountsAs(edict_t const *ent, uint32_t class_id, bool done) {
    bool const morph = G_BuildingUpgradeActive(ent);
    return (morph ? G_GetResearch(ent)->upgrade : ent->class_id) == class_id &&
        (!done || (!morph && !G_GetConstruction(ent) && !G_UnitHasFlag(ent, UNIT_FLAG_TRAINING)));
}

int32_t G_BotTownUnitCount(player_t *player, uint32_t class_id, int32_t town_id, bool done) {
    int32_t count = 0;
    if (!player || !G_BotTownOrigin(player, town_id) || !class_id) return 0;
    FILTER_BOT_UNITS(ent, ent->inuse && ent->s.player == PLAYER_NUM(player) && !(ent->svflags & SVF_DEADMONSTER) &&
                          G_BotUnitCountsAs(ent, class_id, done) && G_BotUnitAtTown(player, ent, town_id)) count++;
    if (!done) FILTER_BOT_UNITS(builder, builder->s.player == PLAYER_NUM(player) && G_BotUnitAlive(builder) &&
                                         (builder->orders ? builder->orders->build_project : 0) == class_id && G_BotUnitAtTown(player, builder, town_id)) count++;
    return count;
}

/* The id of the player's town the mine belongs to: the nearest, unless a gold drop-off of no town is nearer still
 * (-1 then, and for a player without a town). The towns are the ones G_BotTowns brought up to date and the drop-offs
 * bot_gold_drops: both were refreshed here for every mine before, three scans of every edict per mine, which made one
 * computer's TownHasMine, GetMinesOwned and HarvestGold cost up to 280 ms once a game second (#1267). */
static int32_t G_BotMineOwner(bot_t const *bot, uint32_t drops, edict_t const *mine) {
    int32_t best = -1;
    float best_dist = 0;
    /* A town owns a mine as a gold drop-off does. Only drop-offs did before, so the Necropolis and the Tree of
     * Life, which take lumber alone, owned no mine: TownHasMine was false, TownWithMine -1 and GetMinesOwned 0 for
     * an Undead or Night Elf computer, and undead.ai never called HarvestGold. A town that lost its hall owns its
     * mine from its site, or MeleeTownHall's TownHasMine would be false exactly when the hall is to be rebuilt. */
    FOR_EACH_ARRAY(botTown_t, town, bot->towns) {
        float dist = Vector2_distance(&town->origin, &mine->s.origin2);
        if (best < 0 || dist < best_dist) { best = (int32_t)(town - bot->towns); best_dist = dist; }
    }
    FOR_LOOP(i, drops)
        if (best < 0 || Vector2_distance(&bot_gold_drops[i]->s.origin2, &mine->s.origin2) < best_dist) return -1;
    return best;
}

/* A town's mine is the Haunted or Entangled mine the player owns there before any free Gold Mine, however near:
 * Acolytes and Wisps can gather at no other. S_GoldMineCanHarvest left those overlays out and passed the Gold Mine
 * hidden under one, another player's too. */
static edict_t *G_BotHarvestTarget(player_t *player, int32_t town, returnResource_t resource) {
    vec2_t const *at = G_BotTownOrigin(player, town); /* brings the towns up to date; nothing below changes them */
    bot_t const *bot = G_BotState(PLAYER_NUM(player));
    edict_t probe = { .s.player = PLAYER_NUM(player) };
    vec2_t origin;
    edict_t *best = NULL;
    float best_dist = 0;
    bool best_own = false;
    uint32_t drops = 0, count = 0;
    if (!at) return NULL;
    origin = *at;
    if (resource == RETURN_RESOURCE_GOLD) {
        FILTER_BOT_UNITS(drop, S_CanReturnResourceAt(&probe, drop, RETURN_RESOURCE_GOLD)) bot_gold_drops[drops++] = drop;
        count = S_GoldMinesFor(PLAYER_NUM(player), bot_harvest_targets);
    } else {
        FILTER_EDICTS(ent, ent->inuse && ent->targtype == TARG_TREE && !M_IsDead(ent)) bot_harvest_targets[count++] = ent;
    }
    FOR_LOOP(i, count) {
        edict_t *ent = bot_harvest_targets[i];
        float dist = Vector2_distance(&origin, &ent->s.origin2);
        bool own = resource == RETURN_RESOURCE_GOLD && S_GoldMineIsOverlay(ent);
        if (resource == RETURN_RESOURCE_GOLD && G_BotMineOwner(bot, drops, ent) != town) continue;
        if (best && (own < best_own || (own == best_own && dist >= best_dist))) continue;
        best = ent; best_dist = dist; best_own = own;
    }
    return best;
}

/* TownHasMine: asked of a town with or without a hall, as common.ai's MeleeTownHall and GuardSecondary do. */
edict_t *G_BotTownMine(player_t *player, int32_t town) {
    return G_BotHarvestTarget(player, town, RETURN_RESOURCE_GOLD);
}

/* The tree nearest a town: a new Wisp's job. A harvest pass's woodcutters go to G_BotNextTree's list instead. */
edict_t *G_BotTownTree(player_t *player, int32_t town) { return G_BotHarvestTarget(player, town, RETURN_RESOURCE_LUMBER); }

int32_t G_BotTownWithMine(player_t *player) {
    for (int32_t town = 0, count = G_BotTownCount(player); town < count; town++)
        if (G_BotTownMine(player, town)) return town;
    return -1;
}

/* A Gold Mine with gold that nobody has haunted or entangled: one an expansion can be built at. S_GoldMineCanHarvest,
 * used before, passed the Gold Mine hidden under every Haunted and Entangled mine, the player's own main mine too. */
static bool G_BotFreeMine(player_t *player, edict_t *mine) {
    return !S_GoldMineIsOverlay(mine) && S_GoldMineGoldFor(PLAYER_NUM(player), mine) > 0;
}

edict_t *G_BotExpansionMine(player_t *player) {
    bot_t *bot = player ? G_BotState(PLAYER_NUM(player)) : NULL;
    botExpansion_t *expansion = bot ? &bot->expansion : NULL;
    edict_t *mine;
    if (!expansion || !expansion->valid || expansion->entity_number >= globals.num_edicts) return NULL;
    mine = globals.edicts + expansion->entity_number;
    if (!mine->inuse || mine->spawn_time != expansion->spawn_time || !G_BotFreeMine(player, mine)) {
        expansion->valid = false;
        return NULL;
    }
    return mine;
}

/* A mine a town stands at: a town hall or a gold drop-off of any player, finished or not, stands within the build
 * search's reach and has no other mine nearer. Only the drop-off nearest the mine on the whole map was looked at,
 * which always belonged to someone, so GetNextExpansion found no mine for any race; and a Necropolis or a Tree of
 * Life, which take no gold, claimed none. A Haunted or Entangled mine on it is no free mine (G_BotFreeMine).
 * BZ_COMPAT_GUESS: how 1.29.2 tells a taken mine from a free one is not known. */
static bool G_BotMineTaken(edict_t *mine) {
    float const reach = BOT_BUILD_SEARCH_RINGS * BOT_BUILD_GRID;
    FILTER_EDICTS(hall, G_BotUnitAlive(hall) && (G_UnitHasClassification(hall, WC3_UNIT_TYPE_TOWNHALL) ||
                        S_UnitTypeReturnsGold(hall->class_id))) {
        float dist = Vector2_distance(&hall->s.origin2, &mine->s.origin2);
        bool other = false;
        if (MAX(fabsf(hall->s.origin2.x - mine->s.origin2.x), fabsf(hall->s.origin2.y - mine->s.origin2.y)) > reach)
            continue;
        FILTER_EDICTS(it, it != mine && it->inuse && !M_IsDead(it) && S_GoldMineIsMine(it) &&
                          Vector2_distance(&hall->s.origin2, &it->s.origin2) < dist) { other = true; break; }
        if (!other) return true;
    }
    return false;
}

int32_t G_BotNextExpansion(player_t *player) {
    bot_t *bot = player ? G_BotState(PLAYER_NUM(player)) : NULL;
    edict_t *main_town = G_BotMainHall(player), *best = NULL;
    float best_dist = 0;
    if (!bot || !main_town) { if (bot) bot->expansion.valid = false; return -1; }
    if (G_BotExpansionMine(player)) {
        edict_t *builder = NULL;
        if (!bot->expansion.build_accepted) return 0;
        FILTER_EDICTS(unit, G_BotUnitAlive(unit) && unit->s.player == PLAYER_NUM(player) &&
                            (unit->orders ? unit->orders->build_project : 0) == bot->expansion.hall_id) { builder = unit; break; }
        if (builder) return 0;
        G_BotTrace(PLAYER_NUM(player), NULL, "expansion_order_lost", "hall=%.4s mine=(%.1f,%.1f)",
            (cstring_t)&bot->expansion.hall_id, bot->expansion.position.x, bot->expansion.position.y);
        bot->expansion.valid = false;
        bot->expansion.build_accepted = false;
        bot->expansion.hall_id = 0;
    }
    /* BZ_COMPAT_GUESS: rank viable unclaimed mines by distance to the first owned town hall. */
    FILTER_EDICTS(mine, G_BotFreeMine(player, mine) && !G_BotMineTaken(mine)) {
        float dist = Vector2_distance(&main_town->s.origin2, &mine->s.origin2);
        if (!best || dist < best_dist || (dist == best_dist && mine->s.number < best->s.number)) {
            best = mine; best_dist = dist;
        }
    }
    if (!best) { bot->expansion.valid = false; return -1; }
    bot->expansion.entity_number = best->s.number;
    bot->expansion.spawn_time = best->spawn_time;
    bot->expansion.position = best->s.origin2;
    bot->expansion.hall_id = 0;
    bot->expansion.valid = true;
    bot->expansion.build_accepted = false;
    return 0;
}

vec2_t G_BotExpansionPosition(player_t *player) {
    edict_t *mine = G_BotExpansionMine(player);
    return mine ? mine->s.origin2 : MAKE(vec2_t, 0, 0);
}

/* A worker free to found an expansion: one that gathers gold by any race's ability class (S_HarvestGathers) and
 * builds something, standing in the open. It was an Ahar worker, so an Undead or Night Elf computer had none:
 * common.ai's StartExpansion gives GetExpansionPeon to SetExpansion with the race's hall or UNDEAD_MINE. A Wisp
 * inside its Entangled Mine is hidden cargo and takes no build order. */
static bool G_BotExpansionWorker(player_t *player, edict_t *worker) {
    return G_BotUnitAlive(worker) && worker->s.player == PLAYER_NUM(player) && !G_GetConstruction(worker) &&
        !G_UnitHasFlag(worker, UNIT_FLAG_TRAINING) && !(worker->orders ? worker->orders->build_project : 0) &&
        !S_GoldMineWorkerIsInside(worker) && !(worker->s.renderfx & RF_HIDDEN) && !G_BotGuardRemoved(worker) && !G_BuildingUpgradeActive(worker) &&
        S_HarvestGathers(worker, RETURN_RESOURCE_GOLD) && worker->data.UnitProfile && worker->data.UnitProfile->builds;
}

edict_t *G_BotExpansionPeon(player_t *player) {
    edict_t *mine = G_BotExpansionMine(player), *best = NULL;
    float best_dist = 0;
    if (!mine || !player) return NULL;
    FILTER_EDICTS(worker, G_BotExpansionWorker(player, worker)) {
        float dist = Vector2_distance(&mine->s.origin2, &worker->s.origin2);
        if (!best || dist < best_dist || (dist == best_dist && worker->s.number < best->s.number)) {
            best = worker; best_dist = dist;
        }
    }
    return best;
}

/* A hall serves its mine only from a site its workers walk straight to the mine from: stepping from the mine's centre
 * toward the site, the first ground a worker can stand on, within `reach`, is the mine's face on that side, and the
 * line from there to the site must be walkable. A site in the worker's walkable region can still be behind a tree line
 * from the mine; past `reach` the first ground is beyond trees that hug the mine. */
static bool G_BotSiteFacesMine(vec2_t const *mine, vec2_t const *site, float radius, float reach) {
    float const len = Vector2_distance(mine, site);
    for (float t = 0.0f; t <= MIN(len, reach); t += BOT_BUILD_GRID * 0.5f) {
        vec2_t const face = Vector2_lerp(mine, site, t / len);
        if (CM_PointIsPathableForRadius(&face, radius)) return CM_LineIsWalkableForRadius(&face, site, radius);
    }
    return false;
}

bool G_BotSetExpansion(player_t *player, edict_t *worker, uint32_t hall_id) {
    bot_t *bot = player ? G_BotState(PLAYER_NUM(player)) : NULL;
    edict_t *mine = G_BotExpansionMine(player);
    UnitBalance_t const *balance = hall_id ? G_UnitBalance(hall_id) : NULL;
    UnitProfile_t const *profile = hall_id ? G_UnitProfile(hall_id) : NULL;
    float const radius = MAX(0.0f, worker ? worker->collision : 0.0f);
    uint32_t region, count;
    float reach;
    vec2_t center, face;
    vec2_t const *sites;
    if (!bot || !mine || !worker || !G_BotExpansionWorker(player, worker) || !balance || !profile ||
        !G_UnitIsBuilding(hall_id) || !G_WorkerCanBuild(worker, hall_id) ||
        player->stats[PLAYERSTATE_RESOURCE_GOLD] < balance->goldCost ||
        player->stats[PLAYERSTATE_RESOURCE_LUMBER] < balance->lumberCost) return false;
    center = bot->expansion.position;
    /* Fix: a site was taken only on a straight walkable line from the worker, in the main base thousands of units
     * away. On Lost Temple there was none, and SetExpansion's false ends every pass of common.ai's OneBuildLoop before
     * the House, Keep and army it asks for after the expansion (#585). A line from beside the mine failed as well:
     * the pathable point nearest a mine backed by trees is behind it, out of sight of the open side. The site and the
     * mine must be in the worker's walkable region (it gets there by its own routing), and the site must face the
     * mine. */
    if (!(region = CM_StaticRegionForRadius(&worker->s.origin2, radius)) || CM_StaticRegionForRadius(&center, radius) != region ||
        !CM_ClosestPathablePointForRadius(&center, radius, &face)) return false;
    reach = BOT_MINE_FACE_REACH * Vector2_distance(&center, &face);
    /* undead.ai expands with UNDEAD_MINE: a building made on a mine (isBuildOn) goes on the mine itself, as the
     * player's own Haunt order and Blizzard.j's IssueBuildOrderByIdLocBJ put it. The ring search below never
     * reaches a mine's centre, so the Acolyte never left. */
    if (G_UnitData(hall_id)->isBuildOn) {
        if (!G_IssueBuildOrder(worker, hall_id, &center)) return false;
        bot->expansion.hall_id = hall_id; bot->expansion.build_accepted = true;
        return true;
    }
    /* Fix (#1605): 1.29.2's Peasant went to the build-grid site nearest the mine (G_BotExpansionSites); the first
     * site of 32-unit rings from 544 out stood (-544,-544) and (384,544) off Plunder Isle's mines where 1.29.2's
     * stood (-576,-512) and (512,576). A hall that takes no gold (Necropolis, Tree of Life) starts beside the mine,
     * where a Tree of Life can entangle it. */
    sites = G_BotExpansionSites(&center, hall_id, &count);
    FOR_LOOP(i, count) {
        vec2_t const point = sites[i];
        if (CM_StaticRegionForRadius(&point, radius) != region || !G_BotSiteFacesMine(&center, &point, radius, reach))
            continue;
        if (G_IssueBuildOrder(worker, hall_id, &point)) {
            bot->town_spot_valid = false;
            bot->expansion.hall_id = hall_id;
            bot->expansion.build_accepted = true;
            G_BotTrace(PLAYER_NUM(player), NULL, "expansion_ordered", "worker=%d hall=%.4s point=(%.1f,%.1f)",
                worker->s.number, (cstring_t)&hall_id, point.x, point.y);
            return true;
        }
    }
    G_BotTrace(PLAYER_NUM(player), NULL, "expansion_no_site", "worker=%d hall=%.4s mine=(%.1f,%.1f)",
        worker->s.number, (cstring_t)&hall_id, center.x, center.y);
    return false;
}

uint32_t G_BotMinesOwned(player_t *player) {
    uint32_t count = 0;
    for (int32_t town = 0, towns = G_BotTownCount(player); town < towns; town++)
        if (G_BotTownMine(player, town)) count++;
    return count;
}

uint32_t G_BotGoldOwned(player_t *player) {
    uint32_t gold = 0;
    for (int32_t town = 0, towns = G_BotTownCount(player); town < towns; town++) {
        edict_t *mine = G_BotTownMine(player, town);
        gold += S_GoldMineGoldFor(PLAYER_NUM(player), mine); /* a Haunted or Entangled mine holds none of its own */
    }
    return gold;
}

/* A unit is at the town it stands nearest to, a town without a hall included: the barracks beside a lost hall
 * stays that town's, and the hall a worker builds there counts for it. */
bool G_BotUnitAtTown(player_t *player, edict_t *unit, int32_t town_id) {
    bot_t *bot;
    int32_t nearest = -1;
    float best_dist = 0;
    if (town_id < 0) return true;
    bot = G_BotTowns(player);
    if (!bot) return false;
    FOR_EACH_ARRAY(botTown_t, town, bot->towns) {
        float dist = Vector2_distance(&town->origin, &unit->s.origin2);
        if (nearest < 0 || dist < best_dist) { nearest = (int32_t)(town - bot->towns); best_dist = dist; }
    }
    return nearest == town_id;
}

/* Fix: a worker inside a gold mine (a Peasant's trip, a Wisp boarded in its Entangled Mine, hidden cargo) was taken.
 * Its build order was accepted but never carried out, and its build_project kept G_BotBuildPending true, so a Night
 * Elf computer built nothing more after its first Moon Wells (#583). 1.29.2 takes none on a move order (#2905). */
static bool G_BotBuilder(player_t *player, edict_t *worker, uint32_t class_id) {
    return G_BotUnitAlive(worker) && worker->s.player == PLAYER_NUM(player) && !G_GetConstruction(worker) &&
        !S_GoldMineWorkerIsInside(worker) && !(worker->s.renderfx & RF_HIDDEN) &&
        !G_UnitHasFlag(worker, UNIT_FLAG_TRAINING) && !(worker->orders ? worker->orders->build_project : 0) &&
        !G_BotWorkerBusy(worker) && !unit_is_walking(worker) &&
        G_WorkerCanBuild(worker, class_id);
}

/* Pending footprints are not baked yet, so building orders go out one at a time: a later order could take an
 * earlier one's site. */
static bool G_BotBuildPending(player_t *player) {
    FILTER_EDICTS(unit, G_BotUnitAlive(unit) && unit->s.player == PLAYER_NUM(player) && (unit->orders ? unit->orders->build_project : 0))
        return true;
    return false;
}

/* A building made on a mine (isBuildOn: the Haunted Gold Mine) goes on the town's free mine, by the worker nearest
 * it. undead.ai's undead_mine(town) asks SecondaryTown(town, 1, UNDEAD_MINE) behind TownHasMine(town); the ring
 * search of other buildings never reaches a mine's centre, so an Undead expansion was never haunted. */
static botBuild_t G_BotBuildOnTownMine(player_t *player, uint32_t class_id, int32_t town_id) {
    edict_t *mine = G_BotTownMine(player, town_id < 0 ? 0 : town_id), *best = NULL;
    float best_dist = 0;
    if (!mine || !G_BotFreeMine(player, mine) || G_BotBuildPending(player)) return BOT_BUILD_NONE;
    FILTER_EDICTS(worker, G_BotBuilder(player, worker, class_id)) {
        float dist = Vector2_distance(&mine->s.origin2, &worker->s.origin2);
        if (!best || dist < best_dist) { best = worker; best_dist = dist; }
    }
    return best && G_IssueBuildOrder(best, class_id, &mine->s.origin2) ? BOT_BUILD_STARTED : BOT_BUILD_NONE;
}

/* qsort order of workers, the newest first: an edict's serial grows with each unit made (G_InitEdict). */
static int G_BotNewerFirst(void const *a, void const *b) {
    uint32_t const x = (*(edict_t *const *)a)->serial, y = (*(edict_t *const *)b)->serial;
    return (x < y) - (x > y);
}

static botBuild_t G_BotBuildNearTown(player_t *player, uint32_t class_id, int32_t town_id) {
    bot_t *bot = player ? G_BotState(PLAYER_NUM(player)) : NULL;
    /* The search is centred on the town, not on its hall: with the hall gone no building was ever ordered again,
     * the hall itself least of all. A request that names no town still goes to the first one. */
    int32_t const town = town_id < 0 ? 0 : town_id;
    vec2_t const *origin = G_BotTownOrigin(player, town);
    edict_t const *mine;
    botSiteQuery_t query = { .class_id = class_id };
    if (!bot || !origin || G_BotBuildPending(player)) return BOT_BUILD_NONE;
    /* Fix (#1414): 1.29.2 searches from halfway between the hall and its mine and keeps both clear;
     * the search ran round the hall and put the first Farms in the mine's path. */
    mine = G_BotTownMine(player, town);
    query.center = mine ? Vector2_lerp(origin, &mine->s.origin2, 0.5f) : *origin;
    if (bot->town_spot_valid) query.center = bot->town_spot;
    /* Fix (#1481): the order goes to the newest free worker that reaches the site. 1.29.2 gave a town's five
     * Peasants their Farms from the last made to the first; the oldest, first in edict order, was given each. */
    FILTER_EDICTS(worker, G_BotBuilder(player, worker, class_id)) ARRAY_COUNT(query.crew)++;
    if (!ARRAY_COUNT(query.crew)) return BOT_BUILD_NONE;
    query.crew = gi.MemAlloc(ARRAY_COUNT(query.crew) * sizeof(*query.crew));
    ARRAY_COUNT(query.crew) = 0;
    FILTER_EDICTS(worker, G_BotBuilder(player, worker, class_id)) query.crew[ARRAY_COUNT(query.crew)++] = worker;
    qsort(query.crew, ARRAY_COUNT(query.crew), sizeof(*query.crew), G_BotNewerFirst);
    botBuild_t const result = G_BotOrderBuilding(&query);
    gi.MemFree(query.crew);
    return result;
}

/* A Keep, a Guard Tower or a Spirit Tower is in no worker's Builds: it is the Upgrade of a building the player
 * owns, and 1.29.2's scripts ask for it with the same SetProduce as a Barracks. The command state is the player's
 * own, so the cost, the requirements and a busy building (training, researching, upgrading) refuse it. */
static bool G_BotUpgradeBuilding(player_t *player, uint32_t class_id, int32_t town_id) {
    gameClient_t *client = G_GetPlayerClientByNumber(PLAYER_NUM(player));
    FILTER_EDICTS(ent, G_BotUnitAlive(ent) && ent->s.player == PLAYER_NUM(player) &&
        G_ProducerCanUpgrade(ent, class_id) && G_BotUnitAtTown(player, ent, town_id) &&
        G_GetBuildingUpgradeCommandState(&(buildingUpgradeCommandParams_t){
            .client = client, .producer = ent, .unit_id = class_id }) == BUILD_COMMAND_AVAILABLE)
        return G_StartBuildingUpgrade(ent, class_id);
    return false;
}

/* The revival is the player's own command at a finished Altar of the requested town: G_QueueHeroRevive checks the
 * Hero, the price (never a hero token) and the queue, charges, and owns the refund. */
static bool G_BotReviveHero(player_t *player, edict_t *hero, int32_t town_id) {
    FILTER_EDICTS(altar, G_BotUnitAlive(altar) && !G_GetConstruction(altar) && !G_BuildingIsUnsummoning(altar) &&
        G_BotUnitAtTown(player, altar, town_id) && G_QueueHeroRevive(altar, hero)) return true;
    return false;
}

/* Decides one unit of a SetProduce request before any producer is looked for. While no Altar can take a dead Hero
 * nothing is trained in its place, with or without the type limit. Fix (#2905): CampaignAI's SetNewHeroes(false)
 * refused a Hero the player does not own; 1.29.2 trains it all the same, in a melee and in a campaign AI. */
static botHeroRequest_t G_BotHeroRequest(player_t *player, uint32_t class_id, int32_t town_id) {
    edict_t *dead = G_BotDeadHero(player, class_id);
    if (!dead) return BOT_HERO_TRAIN;
    return G_BotReviveHero(player, dead, town_id) ? BOT_HERO_REVIVED : BOT_HERO_REFUSED;
}

/* common.ai has already bounded qty by resources; each accepted action still performs authoritative checks/payment.
 * Answers how many of the qty started (a revival, a queued trainee, an ordered building or upgrade). */
uint32_t G_BotProduce(player_t *player, int32_t qty, uint32_t class_id, int32_t town_id) {
    int32_t requested = qty;
    uint32_t made = 0;
    cstring_t stop_reason = "request_satisfied";
    if (!player || qty <= 0 || !class_id) return 0;
#ifdef WC3_DEBUG_AI
    fprintf(stderr, "WC3_DEBUG_AI produce request player=%u qty=%d id=%.4s town=%d\n",
        PLAYER_NUM(player), qty, (cstring_t)&class_id, town_id);
#endif
    while (qty-- > 0) {
        if (G_UnitIsBuilding(class_id)) {
            /* Fix: every building id went to a worker, so an upgrade-only id (hkee, hgtw, ostr, unp1, etoa) was
             * refused all game and the computer stayed on tier 1. An owned building that upgrades into it does so
             * in place; each owns its footprint, so qty of them may start in one request. */
            if (G_BotUpgradeBuilding(player, class_id, town_id)) {
                made++;
                continue;
            }
            botBuild_t (*const site)(player_t *, uint32_t, int32_t) = G_UnitData(class_id)->isBuildOn ?
                G_BotBuildOnTownMine : G_BotBuildNearTown;
            botBuild_t const build = site(player, class_id, town_id);
            stop_reason = build == BOT_BUILD_HELD ? "build_site_held" : "no_worker_or_build_site";
            if (build == BOT_BUILD_HELD) continue; /* 1.29.2 asked again for each building of the request (#1522) */
            if (build == BOT_BUILD_NONE) break;
            made++;
            stop_reason = "serialized_building_placement";
            break; /* common.ai retries deficits; one pending footprint at a time prevents overlapping reservations. */
        } else {
            /* Fix: a request for a Hero the player owns dead went to training, which the type limit of a melee
             * game refused for the rest of the game and a campaign answered with a second, level 1 Hero. It is
             * the scripts' request to revive that Hero; while no Altar can take it, nothing is trained instead. */
            botHeroRequest_t hero = G_BotHeroRequest(player, class_id, town_id);
            if (hero == BOT_HERO_REFUSED) {
                stop_reason = "no_altar_can_revive_hero";
                break;
            }
            if (hero == BOT_HERO_REVIVED) {
                made++;
                continue;
            }
            edict_t *producer = NULL;
            float producer_dist = 0.0f;
            edict_t *town = town_id < 0 ? G_BotTown(player, 0) : G_BotTown(player, town_id);
            /* Fix (#1606): 1.29.2 trains one unit at a time in each producer, the next a second or two after the
             * last one finished (buildlogq). The engine filled queues up to MAX_BUILD_QUEUE, so common.ai's StartUnit
             * counted seven Peasants in the first frame and the build order ran four times as fast. Only an idle
             * producer takes a unit, the nearest to the town first. */
            FILTER_EDICTS(ent, G_BotTrainer(player, ent, class_id, town_id) == BUILD_COMMAND_AVAILABLE &&
                !G_BotTrainerBusy(ent)) {
                float dist = town ? Vector2_distance(&town->s.origin2, &ent->s.origin2) : 0.0f;
                if (!producer || dist < producer_dist) producer = ent, producer_dist = dist;
            }
            if (!producer) {
                stop_reason = "no_idle_producer";
                break;
            }
            if (!SP_TrainUnit(producer, class_id)) {
                stop_reason = "train_command_rejected";
                break;
            }
        }
        made++;
    }
#ifdef WC3_TRACE_AI
    if (made < (uint32_t)requested) {
        if (G_UnitIsBuilding(class_id)) {
            G_BOT_TRACE(PLAYER_NUM(player), NULL, "production_shortfall",
                       "requested=%d started=%u unit=%.4s town=%d stop=%s",
                       requested, made, (cstring_t)&class_id, town_id, stop_reason);
        } else {
            int32_t owned_producers = 0, busy_producers = 0, wrong_town = 0;
            int32_t train_absent = 0, train_hidden = 0, train_disabled = 0;
            int32_t train_unaffordable = 0, queue_available = 0, queue_full = 0;
            FILTER_EDICTS(ent, G_BotUnitAlive(ent) && ent->s.player == PLAYER_NUM(player) &&
                G_UnitIsBuilding(ent->class_id)) {
                owned_producers++;
                if (G_GetConstruction(ent) || G_UnitHasFlag(ent, UNIT_FLAG_TRAINING)) {
                    busy_producers++;
                } else if (!G_BotUnitAtTown(player, ent, town_id)) {
                    wrong_town++;
                } else {
                    switch (G_GetTrainCommandState(G_GetPlayerClientByNumber(ent->s.player),
                                                   ent, class_id, NULL, 0)) {
                        case BUILD_COMMAND_ABSENT: train_absent++; break;
                        case BUILD_COMMAND_HIDDEN: train_hidden++; break;
                        case BUILD_COMMAND_DISABLED: train_disabled++; break;
                        case BUILD_COMMAND_UNAFFORDABLE: train_unaffordable++; break;
                        case BUILD_COMMAND_AVAILABLE:
                            if (G_ProductionQueueCount(ent) >= MAX_BUILD_QUEUE) queue_full++;
                            else queue_available++;
                            break;
                    }
                }
            }
            G_BOT_TRACE(PLAYER_NUM(player), NULL, "production_shortfall",
                       "requested=%d started=%u unit=%.4s town=%d stop=%s producers=%d busy=%d wrong_town=%d absent=%d hidden=%d disabled=%d unaffordable=%d queue_slots=%d queue_full=%d",
                       requested, made, (cstring_t)&class_id, town_id, stop_reason,
                       owned_producers, busy_producers, wrong_town, train_absent,
                       train_hidden, train_disabled, train_unaffordable,
                       queue_available, queue_full);
        }
    }
#endif
#ifdef WC3_DEBUG_AI
    fprintf(stderr, "WC3_DEBUG_AI produce result id=%.4s made=%u\n", (cstring_t)&class_id, made);
#endif
#ifndef WC3_TRACE_AI
    (void)requested;
    (void)stop_reason;
#endif
    return made;
}

/* SetUpgrade is a one-shot AI request. common.ai handles resource planning and retries;
 * the engine selects any completed owned producer whose ordinary research command is available. */
bool G_BotUpgrade(player_t *player, uint32_t upgrade_id) {
    gameClient_t *client;
    if (!player || !upgrade_id || !(client = PLAYER_CLIENT(player))) return false;
    FILTER_EDICTS(ent, G_BotUnitAlive(ent) && ent->s.player == PLAYER_NUM(player) &&
        !G_GetConstruction(ent) && !G_UnitHasFlag(ent, UNIT_FLAG_TRAINING) &&
        G_GetResearchCommandState(client, ent, upgrade_id, NULL, NULL, 0) == BUILD_COMMAND_AVAILABLE)
        if (G_QueueResearch(ent, upgrade_id)) return true;
    return false;
}

/* At work on the resource now. For gold that is also an Acolyte at its Haunted Mine and a Wisp inside its Entangled
 * Mine or walking to board it; for lumber also a Wisp at its tree. Only Harvest's own two moves counted before. */
static bool G_BotHarvesting(edict_t *unit, returnResource_t resource) {
    abilityProc_t proc = unit->currentmove ? unit->currentmove->proc : NULL;
    edict_t *mine;
    if (resource != RETURN_RESOURCE_GOLD) return proc == CAbilityHarvest || proc == CAbilityWispHarvest;
    if (proc == CAbilityGoldMine || proc == CAbilityAcolyteHarvest) return true;
    if (proc == CAbilityBattlestations) mine = unit->orders ? unit->orders->resource_goal : NULL;
    else mine = unit->s.renderfx & RF_HIDDEN ? S_CargoTransportForUnit(unit) : NULL; /* cargo is hidden: scan then */
    return mine && S_GoldMineIsOverlay(mine);
}

/* A ClearHarvestAI pass preserves active jobs, then assigns each remaining worker once. */
void G_BotHarvest(player_t *player, int32_t town_id, int32_t peons, bool gold) {
    bot_t *bot = player ? G_BotState(PLAYER_NUM(player)) : NULL;
    returnResource_t resource = gold ? RETURN_RESOURCE_GOLD : RETURN_RESOURCE_LUMBER;
    edict_t *town, *target;
    /* The town may have no hall: undead.ai's harvest_gold calls HarvestGold(town, 5) behind TownHasMine alone. Its
     * workers gather at the site and carry to the drop-off their own ability finds. */
    if (!bot || peons <= 0 || !(target = G_BotHarvestTarget(player, town_id, resource))) return;
    if (!gold) G_BotPrepareTrees(&bot->towns[town_id]);
    town = G_BotTown(player, town_id);
    /* elf.ai gathers at its expansion with HarvestGold(T+1, 5) and never asks for an Entangled Gold Mine, and a
     * Wisp gathers at no other mine: the town's Tree of Life entangles a free mine first. Nothing did, so a Night
     * Elf expansion's Wisps stood by a mine they cannot enter. BZ_COMPAT_GUESS: when 1.29.2 entangles is unknown. */
    if (gold && town && !S_GoldMineIsOverlay(target)) S_EntangleGoldMine(town, target);
    FILTER_BOT_UNITS(unit, peons > 0 && G_BotUnitAlive(unit) && unit->s.player == PLAYER_NUM(player) &&
        G_BotHarvesting(unit, resource) && G_BotGatherer(unit, NULL) && !G_BotHarvesterReserved(bot, unit) &&
        !G_BotCaptainHasUnit(bot, unit)) {
        G_BotReserveHarvester(bot, unit); peons--;
    }
    while (peons-- > 0) {
        edict_t *best = NULL;
        bool best_led = false;
        /* Preserve accepted construction orders; harvest reassignment used to strand their pending footprints.
         * A worker is any unit whose abilities gather this resource (S_HarvestGathers), where it was a unit with
         * Ahar: Acolytes, Wisps and Ghouls never gathered for a computer. */
        FILTER_BOT_UNITS(unit, G_BotUnitAlive(unit) && unit->s.player == PLAYER_NUM(player) && !G_UnitHasFlag(unit, UNIT_FLAG_TRAINING) &&
            !G_GetConstruction(unit) && !(unit->orders ? unit->orders->build_project : 0) &&
            !(G_BotGatherer(unit, NULL) && (G_BotHarvesting(unit, RETURN_RESOURCE_GOLD) || G_BotHarvesting(unit, RETURN_RESOURCE_LUMBER))) &&
            !G_BotWorkerBusy(unit) && S_HarvestGathers(unit, resource) &&
            !G_BotHarvesterReserved(bot, unit) && !G_BotCaptainLeads(bot, BOT_CAPTAIN_DEFENSE, unit)) {
            bool const led = G_BotCaptainLeads(bot, BOT_CAPTAIN_ATTACK, unit);
            /* Fix (#1295): the newest worker first, whatever its distance. 1.29.2's passes sent six new Peasants
             * newest first, gold and wood, nearest or farthest (probes treeorder, goldorder, woodorder); the
             * worker nearest the town went first. BZ_COMPAT_GUESS: and those of no captain before the others. */
            if (!best || (led == best_led ? unit->serial > best->serial : best_led)) best = unit, best_led = led;
        }
        if (!best) return;
        /* Fix (#2139): the attack captain's units stayed with it. 1.29.2's pass for more Ghouls than were free took all
         * three of the group back to the trees (ai-captain-wood.j), which is how undead.ai gets those it no longer
         * asks AddAssault for. */
        if (best_led) G_BotLeaveCaptains(best);
        G_BotReserveHarvester(bot, best);
        /* A woodcutter carrying nothing takes the town's next listed tree (#1226); one carrying goes home first. */
        if (!gold && !(best->harvest && (best->harvest->gold || best->harvest->lumber)) &&
            !(target = G_BotNextTree(&bot->towns[town_id]))) return;
        if (G_BotGatherer(best, target)) continue;
        if ((best->harvest ? best->harvest->gold : 0))
            harvest_gold_return_to(best, town ? town : S_FindNearestResourceDropoff(best, RETURN_RESOURCE_GOLD));
        else if ((best->harvest ? best->harvest->lumber : 0))
            harvest_lumber_return_to(best, town ? town : S_FindNearestResourceDropoff(best, RETURN_RESOURCE_LUMBER));
        else S_HarvestGather(best, target);
    }
}

/* Blizzard AI owns one assault and one defense captain; recreation drops all prior membership and orders. */
void G_BotCreateCaptains(player_t *player) {
    bot_t *bot = player ? G_BotState(PLAYER_NUM(player)) : NULL;
    if (!bot) return;
    G_BotClearCaptains(bot);
    if (!bot->threat.captains) bot->threat.beat = level.time;
    bot->threat.captains = true;
    /* common.ai recreates the captains after startup, which erased the destination of every new unit. */
    if (bot->vm) G_BotTownHome(bot);
    botCaptain_t *captain = &bot->captains[BOT_CAPTAIN_ATTACK];
    captain->goal = captain->home;
    captain->fresh = captain->home_valid;
}

/* Captain members remain in TownCount, so common.ai adds this count when requesting their replacements. */
uint32_t G_BotIgnoredUnits(player_t *player, uint32_t class_id) {
    bot_t *bot = player ? G_BotState(PLAYER_NUM(player)) : NULL;
    uint32_t count = 0;
    if (!bot) return 0;
    FOR_LOOP(i, BOT_CAPTAIN_COUNT) FOR_EACH_ARRAY(edict_t *, unit, bot->captains[i].units)
        if (G_BotUnitAlive(*unit) && (*unit)->s.player == PLAYER_NUM(player) && (*unit)->class_id == class_id) count++;
    FOR_EACH_ARRAY(botGuardPost_t, post, bot->guards)
        if (G_BotUnitAlive(post->unit) && post->unit->s.player == PLAYER_NUM(player) && post->unit->class_id == class_id) count++;
    return count;
}

/* Blizzard scores heroes and ordinary units separately so one healthy category cannot hide the other's losses. */
int32_t G_BotCaptainReadiness(player_t *player, bool mana) {
    bot_t *bot = player ? G_BotState(PLAYER_NUM(player)) : NULL;
    float cur[2] = {0}, max[2] = {0};
    if (!bot) return 100;
    FOR_EACH_ARRAY(edict_t *, unit, bot->captains[BOT_CAPTAIN_ATTACK].units) {
        uint32_t hero;
        if (!G_BotUnitAlive(*unit)) continue;
        hero = G_UnitIsHero(*unit) ? 1 : 0;
        cur[hero] += mana ? (*unit)->mana.value : (*unit)->health.value;
        max[hero] += mana ? (*unit)->mana.max_value : (*unit)->health.max_value;
    }
    /* The original fixed-real divider defines equal operands, including 0/0, as 1.0. */
    FOR_LOOP(i, 2) cur[i] = cur[i] == max[i] ? 100.0f : cur[i] * 100.0f / max[i];
    return (int32_t)MIN(cur[0], cur[1]);
}

void G_BotAddGuardPost(player_t *player, uint32_t class_id, float x, float y) {
    bot_t *bot = player ? G_BotState(PLAYER_NUM(player)) : NULL;
    botGuardPost_t *guards;
    uint32_t count;
    if (!bot || !class_id) return;
    count = ARRAY_COUNT(bot->guards); guards = gi.MemAlloc((count + 1) * sizeof(*guards));
    if (count) memcpy(guards, bot->guards, count * sizeof(*guards));
    if (bot->guards) gi.MemFree(bot->guards);
    bot->guards = guards; ARRAY_COUNT(bot->guards) = count + 1;
    bot->guards[count] = MAKE(botGuardPost_t, .class_id = class_id, .origin = MAKE(vec2_t, x, y),
                                   .replacements_used = 0);
}

/* JASS AI guard-post operations affect bot posts, not creep pursuit.
 * Only assigned posts are eligible; arbitrary units and players without an
 * active bot are safe no-ops. */
void G_BotRemoveGuardPosition(edict_t *unit) {
    bot_t *bot;
    uint32_t count;
    if (!unit) return;
    G_BotRemoveHome(unit);
    bot = G_BotState(unit->s.player);
    if (!bot) return;
    count = ARRAY_COUNT(bot->guards);
    for (uint32_t i = 0; i < count; ++i) {
        if (bot->guards[i].unit != unit) continue;
        if (i + 1 < count)
            memmove(bot->guards + i, bot->guards + i + 1,
                    (count - i - 1) * sizeof(*bot->guards));
        ARRAY_COUNT(bot->guards) = count - 1;
        return;
    }
}

void G_BotRecycleGuardPosition(edict_t *unit) {
    bot_t *bot;
    if (!unit) return;
    bot = G_BotState(unit->s.player);
    if (!bot) return;
    G_BotRecycleHome(unit);
    FOR_EACH_ARRAY(botGuardPost_t, post, bot->guards) {
        if (post->unit != unit) continue;
        /* Permit regular FillGuardPosts logic to reclaim a spare or train a
         * replacement; the slot's position and class are preserved. */
        post->unit = NULL;
        post->replacement_pending = false;
        return;
    }
}

void G_BotRemoveAllGuardPositions(player_t *player) {
    bot_t *bot = player ? G_BotState(PLAYER_NUM(player)) : NULL;
    if (bot) ARRAY_COUNT(bot->guards) = 0;
}

static bool G_BotGuardHasUnit(bot_t *bot, edict_t *unit) {
    FOR_EACH_ARRAY(botGuardPost_t, post, bot->guards) if (post->unit == unit) return true;
    return false;
}

static bool G_BotGuardReplacementTraining(player_t *player, uint32_t class_id) {
    if (!player || !class_id) return false;
    FILTER_EDICTS(unit, unit->inuse && unit->s.player == PLAYER_NUM(player) &&
        unit->class_id == class_id && G_UnitHasFlag(unit, UNIT_FLAG_TRAINING)) return true;
    return false;
}

/* Guard posts reserve ordinary completed units independently from the two captain rosters.
 * If a vacant post has exhausted the spare pool, FillGuardPosts requests one ordinary trained
 * replacement at a time and consumes the per-post replacement budget only after queue acceptance. */
void G_BotFillGuardPosts(player_t *player) {
    bot_t *bot = player ? G_BotState(PLAYER_NUM(player)) : NULL;
    if (!bot) return;
    FOR_EACH_ARRAY(botGuardPost_t, post, bot->guards) {
        if (G_BotUnitAlive(post->unit) && post->unit->s.player == PLAYER_NUM(player) && post->unit->class_id == post->class_id) continue;
        post->unit = NULL;
        FILTER_EDICTS(unit, !post->unit && G_BotUnitAlive(unit) && unit->s.player == PLAYER_NUM(player) &&
            unit->class_id == post->class_id && !G_GetConstruction(unit) && !G_UnitHasFlag(unit, UNIT_FLAG_TRAINING) &&
            G_BotUnitFree(bot, unit) && !G_BotGuardHasUnit(bot, unit)) post->unit = unit;
        if (post->unit) { post->replacement_pending = false; continue; }
        if (post->replacement_pending) {
            if (G_BotGuardReplacementTraining(player, post->class_id)) continue;
            post->replacement_pending = false;
        }
        if (post->replacements_used < bot->replacement_count && G_BotProduce(player, 1, post->class_id, -1)) {
            post->replacement_pending = true;
            post->replacements_used++;
        }
    }
}

/* A fighting guard keeps its combat target; an idle guard outside its post radius walks home. */
void G_BotReturnGuardPosts(player_t *player) {
    bot_t *bot = player ? G_BotState(PLAYER_NUM(player)) : NULL;
    if (!bot) return;
    FOR_EACH_ARRAY(botGuardPost_t, post, bot->guards) {
        if (!G_BotUnitAlive(post->unit)) { post->unit = NULL; continue; }
        /* Retail trains Hero guard replacements but does not send Heroes back to the authored guard point. */
        if (G_UnitIsHero(post->unit)) continue;
        if (!unit_affectingcombat(post->unit) && Vector2_distance(&post->unit->s.origin2, &post->origin) > BOT_GUARD_RETURN_RANGE)
            order_move(post->unit, Waypoint_addShared(&post->origin));
    }
}

void G_BotSetStagePoint(player_t *player, float x, float y) {
    bot_t *bot = player ? G_BotState(PLAYER_NUM(player)) : NULL;
    if (!bot) return;
    bot->stage = MAKE(vec2_t, x, y); bot->stage_valid = true;
}

void G_BotShiftTownSpot(player_t *player, float x, float y) {
    bot_t *bot = player ? G_BotState(PLAYER_NUM(player)) : NULL;
    if (!bot) return;
    bot->town_spot = MAKE(vec2_t, x, y);
    bot->town_spot_valid = true;
}

/* Assault targeting stays inside ordinary combat validity: visible, live
 * units and buildings, so waves never issue rejected attacks at hidden units,
 * items, waypoints, corpses, or the attackers themselves. A negative target
 * suicides against any hostile owner; otherwise only the named player's
 * forces qualify. */
typedef struct {
    edict_t **entities;
    uint32_t count, capacity;
} botAssaultTargets_t;

/* How G_BotSuicideWave launches the attack captain; set by the SuicidePlayer and SuicidePlayerUnits natives. */
enum {
    BOT_SUICIDE_FULL = 1 << 0, /* hold the wave until the roster has its requested size */
    BOT_SUICIDE_UNITS = 1 << 1, /* send it at the target player's units only */
};

/* A single SuicideUnit batch issues several orders synchronously. Target
 * ownership, hostility and viewer visibility do not change between those
 * orders, so evaluate the expensive player-local visibility predicate once
 * per possible enemy and reuse the resulting ordered list for each attacker. */
static void G_BotCollectAssaultTargets(player_t *player, int32_t target,
                                      botAssaultTargets_t *targets) {
    if (!player || !targets) return;
    targets->count = 0;
    if (!targets->entities) return;
    FILTER_EDICTS(ent, ent->inuse && !(ent->svflags & (SVF_DEADMONSTER | SVF_NOCLIENT)) &&
        ent->health.value > 0 && ((ent->svflags & SVF_MONSTER) || G_UnitIsStructure(ent)) &&
        (target >= 0 ? ent->s.player == (uint32_t)target : G_BotIsHostile(player, ent)) &&
        !S_UnitIsHiddenFromPlayer(ent, PLAYER_NUM(player))) {
        if (targets->count == targets->capacity) {
            uint32_t const capacity = MIN(globals.num_edicts, MAX(64u, targets->capacity * 2u));
            edict_t **entities = gi.MemAlloc ? gi.MemAlloc(capacity * sizeof(*entities)) : NULL;
            if (!entities) {
                if (gi.MemFree) gi.MemFree(targets->entities);
                targets->entities = NULL;
                targets->count = targets->capacity = 0;
                return;
            }
            if (targets->count) memcpy(entities, targets->entities, targets->count * sizeof(*entities));
            if (gi.MemFree) gi.MemFree(targets->entities);
            targets->entities = entities;
            targets->capacity = capacity;
        }
        targets->entities[targets->count++] = ent;
    }
}

static void G_BotAssaultTargetsInit(botAssaultTargets_t *targets) {
    uint32_t const capacity = MIN(globals.num_edicts, 64u);
    if (!targets || !capacity || !gi.MemAlloc) return;
    targets->entities = gi.MemAlloc(capacity * sizeof(*targets->entities));
    if (targets->entities) targets->capacity = capacity;
}

static edict_t *G_BotAssaultTarget(player_t *player, edict_t *self, int32_t target,
                                   botAssaultTargets_t const *targets) {
    edict_t *best = NULL;
    float best_dist = 0;
    if (!G_BotUnitAlive(self) || !targets) return NULL;
    if (!targets->entities) {
        if (!player) return NULL;
        FILTER_EDICTS(ent, ent != self && ent->inuse && !(ent->svflags & (SVF_DEADMONSTER | SVF_NOCLIENT)) &&
            ent->health.value > 0 && ((ent->svflags & SVF_MONSTER) || G_UnitIsStructure(ent)) &&
            (target >= 0 ? ent->s.player == (uint32_t)target : G_BotIsHostile(player, ent)) &&
            !S_UnitIsHiddenFromPlayer(ent, PLAYER_NUM(player))) {
            float dist = Vector2_distance(&self->s.origin2, &ent->s.origin2);
            if (!best || dist < best_dist) { best = ent; best_dist = dist; }
        }
        return best;
    }
    FOR_LOOP(i, targets->count) {
        edict_t *ent = targets->entities[i];
        float dist;
        if (ent == self) continue;
        dist = Vector2_distance(&self->s.origin2, &ent->s.origin2);
        if (!best || dist < best_dist) { best = ent; best_dist = dist; }
    }
    return best;
}

/* Send one assault member at the enemy, falling back to an attack-move toward
 * the staged point so waves keep moving when no target is visible yet. */
static void G_BotOrderAssaultMember(bot_t *bot, edict_t *unit, int32_t target,
                                    botAssaultTargets_t const *targets) {
    if (!bot || !unit) return;
    edict_t *enemy = G_BotAssaultTarget(bot->player, unit, target, targets);
#ifdef WC3_TRACE_AI
    botTraceAssaultMove_t *trace = unit && unit->s.number < MAX_ENTITIES ? bot_trace_assault_moves + unit->s.number : NULL;
#endif
    if (enemy) {
        order_attack(unit, enemy);
#ifdef WC3_TRACE_AI
        if (trace) {
            trace->unit = unit;
            trace->player = PLAYER_NUM(bot->player);
            trace->last_report = G_Time();
            trace->last_position = trace->start_position = unit->s.origin2;
            trace->terminal_reported = false;
            G_BotTraceAssaultUnit(unit, "assault_order_result",
                "target=%u target_inuse=%d target_alive=%d target_deadflag=%d target_health=%.1f target_type=%d target_flag=0x%x target_cycloned=%d target_hidden=%d can_target=%d attacker_cycloned=%d mine_worker_inside=%d attacker_attack1_type=%d attack1_mask=0x%x attacker_attack2_type=%d attack2_mask=0x%x installed=%d goal_matches=%d attack_move=%d attack1_enabled=%d attack2_enabled=%d",
                enemy->s.number, enemy->inuse, G_BotUnitAlive(enemy), !!(enemy->svflags & SVF_DEADMONSTER),
                enemy->health.value, G_UnitTargetType(enemy), G_TargetFlagForType(G_UnitTargetType(enemy)),
                S_UnitIsCycloned(enemy), S_UnitIsHiddenFromPlayer(enemy, PLAYER_NUM(bot->player)),
                S_AttackCanTarget(unit, enemy),
                S_UnitIsCycloned(unit), S_GoldMineWorkerIsInside(unit),
                unit->unit_state->attack1.type, unit->unit_state->attack1.targetsAllowed,
                unit->unit_state->attack2.type, unit->unit_state->attack2.targetsAllowed,
                unit->goalentity == enemy && unit->currentmove && unit->currentmove->proc == CAbilityAttack,
                unit->goalentity == enemy, unit->currentmove && unit->currentmove->proc == CAbilityAttack,
                S_UnitAttackSlotEnabled(unit, 0), S_UnitAttackSlotEnabled(unit, 1));
        }
#endif
        G_BOT_TRACE(PLAYER_NUM(bot->player), NULL, "assault_member_order",
                    "unit=%u type=%c%c%c%c mode=attack target=%u target_type=%c%c%c%c from=(%.1f,%.1f) to=(%.1f,%.1f)",
                    unit->s.number, (char)(unit->class_id & 255), (char)((unit->class_id >> 8) & 255),
                    (char)((unit->class_id >> 16) & 255), (char)((unit->class_id >> 24) & 255),
                    enemy->s.number, (char)(enemy->class_id & 255), (char)((enemy->class_id >> 8) & 255),
                    (char)((enemy->class_id >> 16) & 255), (char)((enemy->class_id >> 24) & 255),
                    unit->s.origin2.x, unit->s.origin2.y, enemy->s.origin2.x, enemy->s.origin2.y);
        return;
    }
    if (bot && bot->stage_valid) {
        G_BotAttackMove(unit, Waypoint_addShared(&bot->stage));
#ifdef WC3_TRACE_AI
        if (trace) {
            trace->unit = unit;
            trace->player = PLAYER_NUM(bot->player);
            trace->last_report = G_Time();
            trace->last_position = trace->start_position = unit->s.origin2;
            trace->terminal_reported = false;
        }
#endif
        G_BOT_TRACE(PLAYER_NUM(bot->player), NULL, "assault_member_order",
                    "unit=%u type=%c%c%c%c mode=attackmove target_player=%d from=(%.1f,%.1f) stage=(%.1f,%.1f)",
                    unit->s.number, (char)(unit->class_id & 255), (char)((unit->class_id >> 8) & 255),
                    (char)((unit->class_id >> 16) & 255), (char)((unit->class_id >> 24) & 255), target,
                    unit->s.origin2.x, unit->s.origin2.y, bot->stage.x, bot->stage.y);
    } else {
        G_BOT_TRACE(PLAYER_NUM(bot->player), NULL, "assault_member_no_target",
                    "unit=%u type=%c%c%c%c target_player=%d stage_valid=%d",
                    unit->s.number, (char)(unit->class_id & 255), (char)((unit->class_id >> 8) & 255),
                    (char)((unit->class_id >> 16) & 255), (char)((unit->class_id >> 24) & 255),
                    target, bot ? bot->stage_valid : 0);
    }
}

#ifdef WC3_TRACE_AI
static void G_BotTraceAssaultMovement(bot_t *bot) {
    botCaptain_t *captain = bot->captains + BOT_CAPTAIN_ATTACK;
    if (captain->state != BOT_CAPTAIN_ACTIVE) return;
    FOR_EACH_ARRAY(edict_t *, member, captain->units) {
        edict_t *unit = *member;
        botTraceAssaultMove_t *trace;
        uint32_t now;
        float interval_distance, total_distance;
        edict_t *goal;
        if (!unit || unit->s.number >= MAX_ENTITIES) continue;
        trace = bot_trace_assault_moves + unit->s.number;
        if (trace->unit != unit || trace->player != PLAYER_NUM(bot->player)) continue;
        if (!G_BotUnitAlive(unit) && trace->terminal_reported) continue;
        now = G_Time();
        if (now - trace->last_report < BOT_TRACE_ASSAULT_MOVE_INTERVAL_MS) continue;
        interval_distance = Vector2_distance(&trace->last_position, &unit->s.origin2);
        total_distance = Vector2_distance(&trace->start_position, &unit->s.origin2);
        goal = unit->goalentity;
        G_BOT_TRACE(PLAYER_NUM(bot->player), NULL, "assault_member_movement",
                    "unit=%u type=%c%c%c%c alive=%d moved_interval=%d interval_distance=%.1f total_distance=%.1f position=(%.1f,%.1f) goal=%u goal_type=%c%c%c%c goal_position=(%.1f,%.1f)",
                    unit->s.number, (char)(unit->class_id & 255), (char)((unit->class_id >> 8) & 255),
                    (char)((unit->class_id >> 16) & 255), (char)((unit->class_id >> 24) & 255),
                    G_BotUnitAlive(unit), interval_distance >= BOT_TRACE_ASSAULT_MOVE_EPSILON,
                    interval_distance, total_distance, unit->s.origin2.x, unit->s.origin2.y,
                    goal && goal->inuse ? goal->s.number : UINT32_MAX,
                    goal && goal->inuse ? (char)(goal->class_id & 255) : '-',
                    goal && goal->inuse ? (char)((goal->class_id >> 8) & 255) : '-',
                    goal && goal->inuse ? (char)((goal->class_id >> 16) & 255) : '-',
                    goal && goal->inuse ? (char)((goal->class_id >> 24) & 255) : '-',
                    goal && goal->inuse ? goal->s.origin2.x : 0.0f,
                    goal && goal->inuse ? goal->s.origin2.y : 0.0f);
        trace->last_report = now;
        trace->last_position = unit->s.origin2;
        trace->terminal_reported = !G_BotUnitAlive(unit);
    }
}
#endif

/* SuicideUnit/SuicideUnitEx share one backend: fill the assault roster through
 * the ordinary AddAssault path, then send the requested type at the enemy.
 * Retail common.ai declares both natives void; the boolean reports roster
 * acceptance for tests, mirroring AddAssault. */
bool G_BotSuicideUnits(player_t *player, int32_t qty, uint32_t class_id, int32_t target) {
    bot_t *bot = player ? G_BotState(PLAYER_NUM(player)) : NULL;
    botAssaultTargets_t assault_targets = {0};
    bool accepted;
    if (!bot || qty <= 0 || !class_id) return qty <= 0;
    if (bot->captains[BOT_CAPTAIN_ATTACK].state == BOT_CAPTAIN_RETREATING) return false;
    accepted = G_BotAddAssault(player, qty, class_id);
    bool has_matching_unit = false;
    FOR_EACH_ARRAY(edict_t *, member, bot->captains[BOT_CAPTAIN_ATTACK].units)
        if (G_BotUnitAlive(*member) && (*member)->class_id == class_id) { has_matching_unit = true; break; }
    if (has_matching_unit) {
        G_BotAssaultTargetsInit(&assault_targets);
        if (assault_targets.entities) G_BotCollectAssaultTargets(player, target, &assault_targets);
    }
    FOR_EACH_ARRAY(edict_t *, member, bot->captains[BOT_CAPTAIN_ATTACK].units) {
        edict_t *unit = *member;
        if (G_BotUnitAlive(unit) && unit->class_id == class_id)
            G_BotOrderAssaultMember(bot, unit, target, &assault_targets);
    }
    if (assault_targets.entities && gi.MemFree) gi.MemFree(assault_targets.entities);
    return accepted;
}

/* SuicidePlayer launches the formed assault captain at the named player and
 * reports whether the wave left. check_full holds the wave until the roster
 * reaches its requested size; without it an under-strength captain still
 * attacks so campaign scripts never stall on a missing full house.
 * SuicidePlayerUnits is the same launch for common.ai's SuicideOnUnits: CommonSuicideOnPlayer's bldgs argument
 * picks between the two natives, so its wave is sent at the player's units and takes no building as a target.
 * The wave is the captain's and goes as one, AImove for every member (1.29.2, ai-captain-suicide.j): first to the point
 * SetStagePoint named, then to the target, and home once that is dead. Ours gave each member the player's unit nearest
 * to itself and sent it straight there past the stage.
 * TODO: without SetStagePoint 1.29.2 sent a wave from 2057 away by a point of its own 680 short of the target, and one
 * from 1260 straight at it; how it finds that point is not known, and ours goes straight. */
static bool G_BotSuicideWave(player_t *player, uint32_t target, uint32_t flags) {
    bot_t *bot = player ? G_BotState(PLAYER_NUM(player)) : NULL;
    edict_t *best = NULL;
    float nearest = 0.0f;
    if (!bot || !G_BotCaptainGroupSize(player)) return false;
    if ((flags & BOT_SUICIDE_FULL) && !G_BotCaptainIsFull(player)) return false;
    FILTER_EDICTS(ent, ent->s.player == target && G_BotUnitAlive(ent) && (ent->svflags & SVF_MONSTER) &&
        !((flags & BOT_SUICIDE_UNITS) && G_UnitIsStructure(ent)) && !S_UnitIsHiddenFromPlayer(ent, PLAYER_NUM(player))) {
        float const dist = Vector2_distance(&bot->captains[BOT_CAPTAIN_ATTACK].at, &ent->s.origin2);
        if (!best || dist < nearest) best = ent, nearest = dist;
    }
    if (best || bot->stage_valid) G_BotCaptainSend(bot, bot->stage_valid ? &bot->stage : &best->s.origin2, best);
    return true;
}

bool G_BotSuicidePlayer(player_t *player, uint32_t target, bool check_full) {
    return G_BotSuicideWave(player, target, check_full ? BOT_SUICIDE_FULL : 0);
}

bool G_BotSuicidePlayerUnits(player_t *player, uint32_t target, bool check_full) {
    return G_BotSuicideWave(player, target, BOT_SUICIDE_UNITS | (check_full ? BOT_SUICIDE_FULL : 0));
}

/* BZ_COMPAT_GUESS: VsUnits targets enemy units only; VsPlayer also
 * targets buildings. Select ONE visible enemy as captain objective, rather
 * than repeatedly overwriting the shared goal with each soldier's target.
 * G_FowPlayerCanHoverEntity requires CURRENT visibility for structures as
 * well as units (CanSeeEntity deliberately includes explored buildings). */
static void G_BotCaptainVsTarget(player_t *player, player_t *enemy, bool units_only) {
    bot_t *bot = player ? G_BotState(PLAYER_NUM(player)) : NULL;
    botCaptain_t *captain;
    edict_t *best = NULL;
    float best_distance = 0.0f;
    if (!bot || !enemy) return;
    captain = &bot->captains[BOT_CAPTAIN_ATTACK];
    FILTER_EDICTS(candidate, G_BotUnitAlive(candidate) &&
        candidate->s.player == PLAYER_NUM(enemy) &&
        ((candidate->svflags & SVF_MONSTER) || G_UnitIsStructure(candidate)) &&
        (!units_only || !G_UnitIsStructure(candidate)) &&
        !(candidate->svflags & SVF_NOCLIENT) &&
        !S_UnitIsHiddenFromPlayer(candidate, PLAYER_NUM(player)) &&
        G_FowPlayerCanHoverEntity(PLAYER_NUM(player), candidate)) {
        FOR_EACH_ARRAY(edict_t *, member, captain->units) {
            float distance;
            if (!G_BotUnitAlive(*member)) continue;
            distance = Vector2_distance(&(*member)->s.origin2, &candidate->s.origin2);
            if (!best || distance < best_distance) {
                best = candidate;
                best_distance = distance;
            }
        }
    }
    if (!best) return; /* Retain previous orders/goal when no valid target is visible. */
    G_BotCaptainSetOut(captain, &best->s.origin2, best);
    FOR_EACH_ARRAY(edict_t *, member, captain->units) if (G_BotUnitAlive(*member)) order_attack(*member, best);
}

void G_BotCaptainVsPlayer(player_t *player, player_t *enemy) {
    G_BotCaptainVsTarget(player, enemy, false);
}

void G_BotCaptainVsUnits(player_t *player, player_t *enemy) {
    G_BotCaptainVsTarget(player, enemy, true);
}

/* What MergeUnits and ConvertUnits ask of one ability rawcode a unit carries; arg is the caller's own request. */
typedef bool (*botAbilityTest_t)(edict_t *unit, uint32_t code, void const *arg);

/* What MergeUnits needs a couple ability to author: the partner unit type it takes and the unit type it makes. */
typedef struct {
    uint32_t partner, make;
} botMerge_t;

/* The first ability the unit carries that passes the test. A unit's rawcodes come from three places (its type's
 * abilList, abilities added at run time, hero ranks), and the AI's merge and conversion natives find theirs by what
 * the ability's data says, so custom unit types and ability copies work like the stock ones. */
static uint32_t G_BotFindAbility(edict_t *unit, botAbilityTest_t test, void const *arg) {
    if (!unit) return 0;
    if (unit->data.UnitAbilities && unit->data.UnitAbilities->abilList) {
        PARSE_LIST(unit->data.UnitAbilities->abilList, token, parse_segment) {
            uint32_t code = 0;
            if (strlen(token) != 4) continue;
            memcpy(&code, token, 4);
            if (test(unit, code, arg)) return code;
        }
    }
    FOR_LOOP(i, (unit->unit_state ? ARRAY_COUNT(unit->unit_state->overrides.added) : 0)) {
        uint32_t const code = unit->unit_state->overrides.added[i];
        if (code && test(unit, code, arg)) return code;
    }
    FOR_LOOP(i, unit->unit_state ? MAX_HERO_ABILITIES : 0) {
        uint32_t const code = unit->unit_state->ranks[i].code;
        if (code && test(unit, code, arg)) return code;
    }
    return 0;
}

/* A couple ability (Aco2 on a stock Archer, Aco3 on a Hippogryph, the older targeted Acoa and Acoh) whose DataA is
 * the partner type and whose UnitID is the merged type. */
static bool G_BotIsMergeAbility(edict_t *unit, uint32_t code, void const *arg) {
    botMerge_t const *merge = arg;
    abilityitem_t const item = S_AbilityItem(code);
    abilityProc_t const proc = item.ability ? item.ability->proc : NULL;
    uint32_t const level = G_UnitAbilityLevel(unit, code);
    if (proc != CAbilityCoupleInstant && proc != CAbilityCoupleArcher && proc != CAbilityCoupleHippogryph) return false;
    return level && S_SpellDataId(code, level, 1) == merge->partner && S_SpellUnitId(code, level) == merge->make;
}

/* A unit MergeUnits may take: a live, finished unit of the type that is not fighting, not already under a couple
 * order, and not in an attack wave that has left the base (a wave still forming at home may mount). */
static bool G_BotMergeFree(player_t *player, edict_t *unit, uint32_t type) {
    botCaptain_t const *wave = G_BotState(PLAYER_NUM(player))->captains + BOT_CAPTAIN_ATTACK;
    if (!G_BotUnitAlive(unit) || unit->s.player != PLAYER_NUM(player) || unit->class_id != type ||
        G_GetConstruction(unit) || G_UnitHasFlag(unit, UNIT_FLAG_TRAINING) || unit_affectingcombat(unit) ||
        S_CoupleResult(unit)) return false;
    if (wave->state <= BOT_CAPTAIN_GATHERING) return true;
    FOR_EACH_ARRAY(edict_t *, member, wave->units)
        if (*member == unit) return false;
    return true;
}

/* MergeUnits(qty, a, b, make) is how common.ai's Conversions fills a Hippogryph Rider request: it asks for qty riders
 * to stand and calls again on every pass of FormGroup and BuildDefenders, ignoring the result. The native only
 * counted riders, so a computer player never made one: its rider waves left without them after the form-group
 * timeout. Each free a unit is now paired with its nearest free b unit and given the couple order a player's Mount
 * Hippogryph gives (S_CastCoupleWith), until the riders standing plus the pairs already on their way reach qty.
 * The unit whose ability authors DataB ("Move To Partner", set on the Hippogryph's Aco3 only) casts, otherwise the a
 * unit; the casting row's DataB then decides who walks (S_CastCoupleWith), as for a player. Returns whether qty units
 * of the merged type stand. */
bool G_BotMergeUnits(player_t *player, int32_t qty, uint32_t a, uint32_t b, uint32_t make) {
    botMerge_t const from_a = { b, make }, from_b = { a, make };
    int32_t have = 0, need;
    uint32_t owner;
    if (!player || qty <= 0 || !make) return qty <= 0;
    owner = PLAYER_NUM(player);
    FILTER_EDICTS(ent, G_BotUnitAlive(ent) && ent->s.player == owner &&
        ent->class_id == make && !G_GetConstruction(ent) && !G_UnitHasFlag(ent, UNIT_FLAG_TRAINING)) have++;
    need = qty - have;
    FILTER_EDICTS(ent, need > 0 && G_BotUnitAlive(ent) && ent->s.player == owner && ent->class_id == a)
        if (S_CoupleResult(ent) == make) need--;
    FILTER_EDICTS(first, need > 0 && G_BotMergeFree(player, first, a)) {
        uint32_t const code_a = G_BotFindAbility(first, G_BotIsMergeAbility, &from_a);
        uint32_t code_b = 0;
        edict_t *best = NULL;
        float best_dist = FLT_MAX;
        FILTER_EDICTS(second, second != first && G_BotMergeFree(player, second, b)) {
            float const dist = Vector2_distance(&first->s.origin2, &second->s.origin2);
            uint32_t const code = dist < best_dist ? G_BotFindAbility(second, G_BotIsMergeAbility, &from_b) : 0;
            if (dist >= best_dist || (!code_a && !code)) continue;
            best = second; best_dist = dist; code_b = code;
        }
        if (!best) continue;
        if (code_b && (!code_a || S_SpellData(code_b, S_SpellLevel(best, code_b), 2))) {
            if (!S_CastCoupleWith(best, code_b, first)) continue;
        } else if (!S_CastCoupleWith(first, code_a, best)) continue;
        need--;
        if (!first->inuse || M_IsDead(first)) have++; /* the two are spent: the merged unit stands now */
    }
    return have >= qty;
}

/* The no-target morph ability that turns this source unit into its authored alternate unit. Stock common.ai uses
 * ConvertUnits for Obsidian Statue -> Destroyer, whose Aave ability is represented by the shared metamorphosis
 * handler. */
static bool G_BotIsConversionAbility(edict_t *unit, uint32_t code, void const *arg) {
    abilityitem_t const item = S_AbilityItem(code);
    uint32_t const level = G_UnitAbilityLevel(unit, code);
    uint32_t const target = level ? S_SpellUnitId(code, level) : 0;
    (void)arg;
    return level && item.ability && item.ability->proc == CAbilityMetamorphosis &&
        item.ability->target_type == SPELL_TARGET_NONE && target && target != unit->class_id;
}

static uint32_t G_BotConversionAbility(edict_t *unit, uint32_t *target_type) {
    uint32_t const code = G_BotFindAbility(unit, G_BotIsConversionAbility, NULL);
    if (target_type) *target_type = code ? S_SpellUnitId(code, G_UnitAbilityLevel(unit, code)) : 0;
    return code;
}

/* Stock common.ai calls ConvertUnits(desire, OBS_STATUE) while satisfying a
 * desired Destroyer count. BZ_COMPAT_GUESS: interpret qty as the desired final
 * count of the authored conversion target, not simply the number of source
 * units to click. That avoids over-converting when some Destroyers already
 * exist and matches the surrounding Conversions(desire, unitid) helper.
 * Conversion itself uses the ordinary spell path so ability validation,
 * cooldown/mana, events, and in-place handle-preserving morph logic remain
 * authoritative. */
bool G_BotConvertUnits(player_t *player, int32_t qty, uint32_t source_type) {
    uint32_t player_num, ability = 0, target_type = 0;
    int32_t have = 0, needed;

    if (!player || qty <= 0 || !source_type) return qty <= 0;
    player_num = PLAYER_NUM(player);

    FILTER_EDICTS(ent, G_BotUnitAlive(ent) && ent->s.player == player_num && ent->class_id == source_type) {
        ability = G_BotConversionAbility(ent, &target_type);
        if (ability && target_type) break;
    }
    if (!ability || !target_type) return false;

    FILTER_EDICTS(ent, G_BotUnitAlive(ent) && ent->s.player == player_num &&
        ent->class_id == target_type && !G_GetConstruction(ent) && !G_UnitHasFlag(ent, UNIT_FLAG_TRAINING)) have++;
    if (have >= qty) return true;
    needed = qty - have;

    FILTER_EDICTS(ent, needed > 0 && G_BotUnitAlive(ent) && ent->s.player == player_num &&
        ent->class_id == source_type) {
        uint32_t target = 0;
        uint32_t code = G_BotConversionAbility(ent, &target);
        if (!code || target != target_type) continue;
        if (S_CastNoTargetSpell(ent, code)) needed--;
    }

    return needed <= 0;
}

/* CommandAI is a per-player stack: GetLast* observes the newest command until PopLastCommand removes it. */
bool G_BotPushCommand(player_t *player, int32_t command, int32_t data) {
    bot_t *bot = player ? G_BotState(PLAYER_NUM(player)) : NULL;
    botCommand_t *commands;
    uint32_t count;
    if (!bot) return false;
    count = ARRAY_COUNT(bot->commands);
    commands = gi.MemAlloc((count + 1) * sizeof(*commands));
    if (count) memcpy(commands, bot->commands, count * sizeof(*commands));
    if (bot->commands) gi.MemFree(bot->commands);
    bot->commands = commands; ARRAY_COUNT(bot->commands) = count + 1;
    bot->commands[count] = MAKE(botCommand_t, command, data);
    return true;
}

uint32_t G_BotCommandsWaiting(player_t *player) {
    bot_t *bot = player ? G_BotState(PLAYER_NUM(player)) : NULL;
    return bot ? ARRAY_COUNT(bot->commands) : 0;
}

int32_t G_BotLastCommand(player_t *player) {
    bot_t *bot = player ? G_BotState(PLAYER_NUM(player)) : NULL;
    return bot && ARRAY_COUNT(bot->commands) ? bot->commands[ARRAY_COUNT(bot->commands) - 1].command : 0;
}

int32_t G_BotLastData(player_t *player) {
    bot_t *bot = player ? G_BotState(PLAYER_NUM(player)) : NULL;
    return bot && ARRAY_COUNT(bot->commands) ? bot->commands[ARRAY_COUNT(bot->commands) - 1].data : 0;
}

void G_BotPopCommand(player_t *player) {
    bot_t *bot = player ? G_BotState(PLAYER_NUM(player)) : NULL;
    if (bot && ARRAY_COUNT(bot->commands)) ARRAY_COUNT(bot->commands)--;
}

static void G_BotApplyRepairToUnit(bot_t *bot, edict_t *unit) {
    bool enabled, active;
    if (!bot || !bot->player || !unit || !G_BotUnitAlive(unit) || unit->s.player != PLAYER_NUM(bot->player)) return;
    enabled = (bot->flags & BOT_PEONS_REPAIR) != 0;
    active = (unit->aiflags & AI_AUTOCAST_REPAIR) != 0;
    if (active != enabled && (enabled || active)) (void)S_SetRepairAutocast(unit, enabled);
}

static void G_BotApplyRepairPolicy(bot_t *bot) {
    if (!bot || !bot->player || !bot->repair_policy_dirty) return;
    FILTER_EDICTS(unit, G_BotUnitAlive(unit) && unit->s.player == PLAYER_NUM(bot->player))
        G_BotApplyRepairToUnit(bot, unit);
    bot->repair_policy_dirty = false;
}

void G_BotRefreshPeonsRepair(player_t *player) {
    bot_t *bot = player ? G_BotState(PLAYER_NUM(player)) : NULL;
    if (!bot) return;
    bot->repair_policy_dirty = true;
    G_BotApplyRepairPolicy(bot);
}

/* SetUnitsFlee/SetHeroesFlee expose retail engine policy rather than script orders: may `unit` flee under the policy
 * for Heroes (`hero_policy`) or for the other units? Its life decides when (G_BotFleeHit, G_BotUpdateIndividualFlee). */
static bool G_BotIndividualFleeCandidate(edict_t *unit, bool hero_policy) {
    bool is_hero;
    if (!G_BotUnitAlive(unit) || !(unit->svflags & SVF_MONSTER) ||
        G_UnitIsBuilding(unit->class_id) || unit->health.max_value <= 0.0f) return false;
    is_hero = G_UnitIsHero(unit);
    if (is_hero != hero_policy) return false;
    if (!is_hero && (G_ActorHasSkill(unit, "Ahar") ||
        (unit->unit_state->attack1.type == ATK_NONE && unit->unit_state->attack2.type == ATK_NONE))) return false;
    return true;
}

/* Is an enemy within BOT_INDIVIDUAL_FLEE_DANGER_RADIUS of `unit`; with `seen`, one that can see it (not an invisible
 * unit it has not detected)? */
bool G_BotHostileNear(player_t *player, edict_t *unit, bool seen) {
    FILTER_EDICTS(enemy, G_BotUnitAlive(enemy) && (enemy->svflags & SVF_MONSTER) &&
        G_BotIsHostile(player, enemy) &&
        Vector2_distance(&unit->s.origin2, &enemy->s.origin2) <= BOT_INDIVIDUAL_FLEE_DANGER_RADIUS &&
        (!seen || !S_UnitIsInvisibleToPlayer(unit, enemy->s.player)))
        return true;
    return false;
}

/* Uses the item in `slot` as a click on that slot does (G_OrderUseItem, the path of the script natives), so cooldown
 * groups, charges, target rules and the use events are a player's. `target` is a unit-target item's unit, NULL for a
 * self-use. True when the use was taken. */
static bool G_BotUseItem(edict_t *hero, uint32_t slot, edict_t *target) {
    spellTarget_t const aim = target ? MAKE(spellTarget_t, .type = SPELL_TARGET_UNIT, .entity = target) :
        MAKE(spellTarget_t, .type = SPELL_TARGET_NONE);
    return G_OrderUseItem(hero, G_InventoryItem(hero, slot), &aim);
}

/* Uses the point-target item in `slot` on the ground where `target` stands, as a click there does. */
static bool G_BotUseItemAt(edict_t *hero, uint32_t slot, edict_t const *target) {
    spellTarget_t const aim = MAKE(spellTarget_t, .type = SPELL_TARGET_POINT, .point = target->s.origin2);
    return G_OrderUseItem(hero, G_InventoryItem(hero, slot), &aim);
}

/* Is the unit inside a teleport's cast (Scroll of Town Portal, Staff of Teleportation, Mass Teleport)? Neither the
 * flee order nor an item order may break it. */
bool G_BotReadingPortal(edict_t const *unit) {
    channel_t const *cast = G_GetChannel(unit);
    abilityitem_t const item = cast && cast->code ? S_AbilityItem(cast->code) : MAKE(abilityitem_t, 0);
    return item.ability && item.ability->proc == CAbilityMassTeleport;
}

/* The enemy within BOT_INDIVIDUAL_FLEE_DANGER_RADIUS that `unit` flees from: the nearest that attacks it, else the
 * nearest; NULL when none is near. */
static edict_t *G_BotFleeFrom(player_t *player, edict_t *unit) {
    edict_t *best = NULL;
    float best_d = 0.0f;
    bool best_hits = false;
    FILTER_EDICTS(enemy, G_BotUnitAlive(enemy) && (enemy->svflags & SVF_MONSTER) && G_BotIsHostile(player, enemy)) {
        float const d = Vector2_distance(&unit->s.origin2, &enemy->s.origin2);
        bool const hits = enemy->goalentity == unit;
        if (d > BOT_INDIVIDUAL_FLEE_DANGER_RADIUS || best_hits > hits || (best && best_hits == hits && d >= best_d))
            continue;
        best = enemy, best_d = d, best_hits = hits;
    }
    return best;
}

/* Fix (#868): 1.29.2 steps a computer's unit back in the frame of each hit it takes under BOT_FLEE_UNIT_LIFE (its
 * life before the hit), away from the enemy that hit it, and never between hits. The engine stepped every unit under
 * 30% of its maximum life on its flee scan, so a Footman of 420 life stepped at 126 and a Knight of 835 at 250.
 * Fix (#1372): 1.29.2 also stepped from every hit taken in the first BOT_FLEE_BAND_WIDTH above 200, 300, 400, 500 and
 * 600 life, whatever the unit's type or maximum life (fleebandA, fleebandB); why those lives is not known. */
void G_BotFleeHit(edict_t *unit, edict_t *attacker, float life) {
    G_BotCaptainHit(unit, attacker); /* the group's turn home comes before a unit's own step back (#1621) */
    bot_t *bot = unit ? G_BotState(unit->s.player) : NULL;
    float const hundred = floorf(life / 100.0f) * 100.0f;
    bool const flee = life < BOT_FLEE_UNIT_LIFE || (hundred >= BOT_FLEE_BAND_FIRST && hundred <= BOT_FLEE_BAND_LAST &&
        life - hundred < BOT_FLEE_BAND_WIDTH);
    if (!bot || !(bot->flags & BOT_UNITS_FLEE) || !flee || !attacker || !attacker->inuse ||
        !(attacker->svflags & SVF_MONSTER) || !G_BotIsHostile(G_GetPlayerByNumber(unit->s.player), attacker) ||
        !G_BotIndividualFleeCandidate(unit, false)) return;
    G_BotFleeStep(unit, attacker);
}

/* A Hero under BOT_FLEE_HERO_FRACTION of its life with an enemy near flees from it (G_BotFleeFrom); a Hero already
 * walking away from that enemy keeps its move. Other units step back from the hits themselves (G_BotFleeHit). */
void G_BotUpdateIndividualFlee(player_t *player) {
    bot_t *bot = player ? G_BotState(PLAYER_NUM(player)) : NULL;
    uint32_t now;
    if (!bot || !(bot->flags & BOT_HEROES_FLEE)) return;
    now = G_Time();
    if ((uint32_t)(now - bot->flee_policy_last_scan) < BOT_INDIVIDUAL_FLEE_SCAN_MS) return;
    bot->flee_policy_last_scan = now;

    FILTER_EDICTS(unit, unit->s.player == PLAYER_NUM(player) && G_BotIndividualFleeCandidate(unit, true) &&
        unit->health.value < unit->health.max_value * BOT_FLEE_HERO_FRACTION) {
        edict_t *const foe = G_BotFleeFrom(player, unit);
        if (!foe) continue;
        if (unit->currentmove && unit->currentmove->proc == CAbilityMove && unit->goalentity &&
            unit->goalentity->inuse && Vector2_distance(&unit->goalentity->s.origin2, &foe->s.origin2) >
            Vector2_distance(&unit->s.origin2, &foe->s.origin2)) continue;
        G_BotFleeStep(unit, foe);
    }
}

/* The item class of an item ability's rawcode, or NULL. */
static botItemClass_t const *G_BotItemClass(uint32_t code) {
    FOR_LOOP(i, code ? sizeof(bot_item_classes) / sizeof(*bot_item_classes) : 0)
        if (bot_item_classes[i].code == G_AbilityCode(code)) return bot_item_classes + i;
    return NULL;
}

/* Does a status run on `unit` that an item ability of `code`'s class gave it, or, with `code` 0, one that a hit
 * would end (a regeneration item's)? A unit under a regeneration item waits for it to run out instead of being given
 * a second item, and a buff item is not read again while its buff lasts. */
bool G_BotUnderItem(edict_t const *unit, uint32_t code) {
    FOR_LOOP(i, unit->unit_state ? MAX_UNIT_STATUSES : 0) {
        heroabilitystatus_t const *status = unit->unit_state->statuses + i;
        botItemClass_t const *row = status->level ? G_BotItemClass(status->source_ability) : NULL;
        if (row && (code ? row->code == G_AbilityCode(code) : row->dispel != 0)) return true;
    }
    return false;
}

/* What one use gives back to a unit missing a whole life or mana amount. The
 * measured heroes of 1.29.2 waited for the whole amount: a Potion of Healing (250) went at 60% of a Mountain King's
 * 700 life and not at 65%, and at 40% of an Archmage's 450 and not at 45%; Clarity's 200 mana at 25% of 285 and not
 * at 30%. Healing Salve has a separate recipient pass in g_bot_salve.c. */
static float G_BotRestoreGain(edict_t const *unit, botItemClass_t const *row, uint32_t code) {
    float const life = row->life ? S_SpellData(code, 1, row->life) : 0.0f;
    float const mana = row->mana ? S_SpellData(code, 1, row->mana) : 0.0f;
    float const hurt = unit->health.max_value - unit->health.value, dry = unit->mana.max_value - unit->mana.value;
    if (G_BotUnderItem(unit, 0)) return 0.0f;
    return (life > 0.0f && hurt >= life ? life : 0.0f) +
           (mana > 0.0f && dry >= mana ? mana : 0.0f);
}

/* What one use of `item` gives back, 0 for an item of no restore class, one whose cooldown group is running, one
 * whose moment has not come and one that restores nothing wanted. The moments are 1.29.2's (#580): the healing
 * potions, Scroll of Healing and Potion of Restoration go on an enemy's weapon hit (`hit`, G_BotUnitHit), as a
 * Potion of Healing stayed in the pack of a hero at 15% for 70 s with no enemy near; one a hit ends (Healing Salve,
 * the Replenishment potions and scrolls, Scroll of Regeneration) waits out a fight if it heals, while Clarity, which
 * only gives mana, was drunk by an Archmage attacking. An area item restores friends including the hero and is worth
 * something only when BOT_HERO_AREA_ITEM_UNITS of them miss its amount whole: a Scroll of Regeneration was read for
 * a Mountain King and three Footmen, never for the hero alone. A Scroll of Healing was read for the hero alone, and
 * kept by a whole hero while its wounded Footmen beside it were hit (pot5), so it counts the hero only. With `hit`
 * regeneration also checks the carrier alone, before the incoming damage changes its deficit (#1652). */
static float G_BotRestoreValue(edict_t *hero, edict_t const *item, bool quiet, bool hit) {
    uint32_t const code = G_ItemUseCode(item), group = G_ItemCooldownCode(item, code);
    botItemClass_t const *row = G_BotItemClass(code);
    float const area = row ? S_SpellNumber(code, ABILITY_NUMBER_AREA, 1) : 0.0f;
    bool const dispel = row && row->dispel && S_SpellData(code, 1, row->dispel) != 0.0f;
    bool const heals = row && row->life && S_SpellData(code, 1, row->life) > 0.0f;
    float sum = 0.0f;
    uint32_t count = 0;
    if (!row || (group && !S_SpellCooldownReady(hero, group))) return 0.0f;
    if (code == MAKEFOURCC('A','I','r','l')) return 0.0f; /* G_BotUpdateSalves selects its target */
    /* A Potion of Restoration on a hit under BOT_HERO_LAST_LIFE, worth the life the hero misses: its own amounts do
     * not decide, 1.29.2's 450-life Archmage drank its 500 at 90 life (pot5, ri1, ri2). */
    if (row->use == BOT_ITEM_LAST)
        return hit && hero->health.value < BOT_HERO_LAST_LIFE ? hero->health.max_value - hero->health.value : 0.0f;
    if (hit && (row->use == BOT_ITEM_HIT || row->use == BOT_ITEM_RESTORE))
        return G_BotRestoreGain(hero, row, code);
    if (hit || row->use != BOT_ITEM_RESTORE || (dispel ? heals && !quiet : quiet)) return 0.0f;
    if (!(area > 0.0f) || !dispel) return G_BotRestoreGain(hero, row, code);
    FILTER_EDICTS(unit, S_SpellIsAliveTarget(unit) && (unit == hero || S_SharesSpells(hero, unit)) &&
                  Vector2_distance(&unit->s.origin2, &hero->s.origin2) <= area &&
                  S_SpellAllowsAreaTarget(code, hero, unit)) {
        float const gain = G_BotRestoreGain(unit, row, code);
        if (gain > 0.0f) sum += gain, count++;
    }
    return count >= BOT_HERO_AREA_ITEM_UNITS ? sum : 0.0f;
}

bool G_BotWantsHitRestore(edict_t *unit, edict_t const *item) {
    return G_BotRestoreValue(unit, item, false, true) > 0.0f;
}

/* The scheduled scan uses the restore item that gives back most. The lower slot wins a tie.
 * The hit path tries its instant restores in acquisition order. */
static bool G_BotUseRestoreItem(edict_t *hero, bool quiet) {
    float best = 0.0f;
    uint32_t slot = 0;
    FOR_LOOP(i, G_InventoryCapacity(hero)) {
        float const value = G_BotRestoreValue(hero, G_InventoryItem(hero, i), quiet, false);
        if (value > best) best = value, slot = i;
    }
    return best > 0.0f && G_BotUseItem(hero, slot, NULL);
}

/* Fix (#580): a computer hero drank its healing potion on the item scan of once a second, in a fight or with an enemy
 * within 800. 1.29.2's drank it in the frame an enemy's weapon hit landed on it, before that hit's damage (the damage
 * event read the potion's life), the next on the first hit after the 20 s cooldown, a Footman's or a Rifleman's
 * missile alike; never while it only attacked an enemy at half its life, nor after a script's life change
 * (pot1-pot4). A Scroll of Healing and a Potion of Restoration (under 100 life) went the same way, on the first hit,
 * and were kept while it only attacked (pot5). Fix: only a hero did; 1.29.2's Peasants given an inventory used all
 * three on a hit as well (pot6, pot7; docs/games/warcraft-3/ai-hero-potion-hit.md). Called from T_DamageInternal for
 * primary hits, splash, cleave and hostile UnitDamageTarget on computer units. */
void G_BotUnitHit(edict_t *unit, edict_t *attacker) {
    bot_t *bot = unit ? G_BotState(unit->s.player) : NULL;
    if (!bot || !bot->vm || !G_BotUnitAlive(unit) || !G_InventoryCapacity(unit) || !attacker || !attacker->inuse ||
        !(attacker->svflags & SVF_MONSTER) || !G_BotIsHostile(G_GetPlayerByNumber(unit->s.player), attacker) ||
        G_BotReadingPortal(unit)) return;
    if (unit->inventory) G_BotUseHitItems(unit, attacker);
}

/* #1651: the old scan counted the carrier's collision. The first hit counts each neighbour's own edge. */
bool G_BotNeedsSummon(edict_t *carrier) {
    player_t *player = G_GetPlayerByNumber(carrier->s.player);
    uint32_t enemies = 0, friends = 0;
    FILTER_EDICTS(unit, G_BotUnitAlive(unit) && (unit->svflags & SVF_MONSTER) &&
                  Vector2_distance(&carrier->s.origin2, &unit->s.origin2) <= BOT_FIGURINE_RADIUS + unit->collision) {
        if (G_BotIsHostile(player, unit)) enemies++;
        else if (S_SharesSpells(carrier, unit)) friends++;
    }
    return enemies >= BOT_FIGURINE_ENEMIES && enemies >= friends;
}

/* The hero uses the first carried item, in slot order, of a class that restores nothing whose moment has come; one
 * item a scan. Fix: these items stayed in the pack. 1.29.2's computer Paladin read its Scrolls of the Beast,
 * Protection and the Wands of Lightning Shield and the Wind within 0.2 to 9 s of a fight's start, at full
 * life. Escape potions and teleports wait for a hit (g_bot_hit.c, g_bot_teleport.c).
 * It used its Inferno Stone 0.1 s after three Footmen came at it, at full life, on the fight (#580). */
static bool G_BotUseCombatItem(player_t *player, edict_t *hero) {
    bool const danger = G_BotHostileNear(player, hero, false), fight = danger && unit_affectingcombat(hero);
    edict_t *foe = hero->currentmove && hero->currentmove->proc == CAbilityAttack ? hero->goalentity : NULL;
    FOR_LOOP(slot, danger ? G_InventoryCapacity(hero) : 0) {
        uint32_t const code = G_ItemUseCode(G_InventoryItem(hero, slot));
        botItemClass_t const *row = G_BotItemClass(code);
        switch (row ? row->use : BOT_ITEM_RESTORE) {
        case BOT_ITEM_BUFF:
            if (fight && !G_BotUnderItem(hero, code) &&
                (G_BotUseItem(hero, slot, NULL) || G_BotUseItem(hero, slot, hero))) return true;
            break;
        case BOT_ITEM_FOE:
            if (fight && foe && (G_BotUseItem(hero, slot, foe) || G_BotUseItemAt(hero, slot, foe))) return true;
            break;
        case BOT_ITEM_WARD: /* on 1.29.2's 3 s grid instead of this scan's 1 s one (G_BotUpdateHealingWards, #580) */
            break;
        case BOT_ITEM_RESTORE:
        case BOT_ITEM_HIT: /* in the frame of an enemy's weapon hit instead (G_BotUnitHit, #580) */
        case BOT_ITEM_LAST:
            break;
        }
    }
    return false;
}

static edict_t *G_BotNearestGroundItem(edict_t *hero) {
    edict_t *best = NULL;
    int32_t best_priority = INT32_MIN;
    float best_distance = 0.0f;
    bool const full = G_FindFreeInventorySlot(hero) < 0;
    FILTER_EDICTS(item, item->inuse) {
        item_t const *rec = G_ItemState(item);
        if (!rec || !rec->in_world) continue;
        ItemData_t const *data = G_ItemData(item->class_id);
        float distance = Vector2_distance(&hero->s.origin2, &item->s.origin2);
        /* Fix: the reach was 600 from the hero's centre; 1.29.2's idle Mountain King went for an item 1030 away and
         * left one 1050 away, 1000 past his collision of 32 (#869). */
        if (!data || distance > BOT_HERO_ITEM_RADIUS + MAX(0.0f, hero->collision) || !G_CanPickupItem(hero, item))
            continue;
        /* Fix: a full inventory kept the hero from every item. A tome or rune is used up where it is picked up
         * and needs no slot; only an item that would be carried does. */
        if (full && !G_ItemTypeUsedOnAcquire(hero, item->class_id, item->data.ItemData)) continue;
        if (!best || data->prio > best_priority ||
            (data->prio == best_priority && distance < best_distance) ||
            (data->prio == best_priority && distance == best_distance && item->s.number < best->s.number)) {
            best = item; best_priority = data->prio; best_distance = distance;
        }
    }
    return best;
}

static bool G_BotHeroNearShop(edict_t *hero, edict_t *shop) {
    float reach = G_ShopActivationRadius(shop) + MAX(0.0f, shop->collision) + MAX(0.0f, hero->collision);
    return Vector2_distance(&hero->s.origin2, &shop->s.origin2) <= reach;
}

static bool G_BotBuyBestShopItem(player_t *player, edict_t *hero) {
    edict_t *clent = G_GetPlayerEntityByNumber(PLAYER_NUM(player));
    gameClient_t *client = clent ? clent->client : NULL;
    edict_t *best_shop = NULL;
    uint32_t best_item = 0;
    int32_t best_priority = INT32_MIN;
    float best_distance = 0.0f;
    if (!client || G_FindFreeInventorySlot(hero) < 0) return false;

    FILTER_EDICTS(shop, shop->inuse && G_CanUseItemShop(client, shop) && G_BotHeroNearShop(hero, shop)) {
        if (G_FindShopPatron(client, shop) != hero) continue;
        FOR_LOOP(i, G_UpdateShopItemStock(shop)) {
            stock_t const *wares = G_GetStock(shop);
            uint32_t item_id = wares->items[i].id;
            ItemData_t const *data = G_ItemData(item_id);
            float distance;
            if (wares->items[i].current <= 0 || !data || !data->file ||
                !G_ShopItemUnlocked(client, shop, item_id, NULL, 0)) continue;
            if (client->ps.stats[PLAYERSTATE_RESOURCE_GOLD] < (uint32_t)MAX(0, data->goldcost) ||
                client->ps.stats[PLAYERSTATE_RESOURCE_LUMBER] < (uint32_t)MAX(0, data->lumbercost)) continue;
            distance = Vector2_distance(&hero->s.origin2, &shop->s.origin2);
            if (!best_shop || data->prio > best_priority ||
                (data->prio == best_priority && distance < best_distance) ||
                (data->prio == best_priority && distance == best_distance && item_id < best_item)) {
                best_shop = shop; best_item = item_id; best_priority = data->prio; best_distance = distance;
            }
        }
    }
    return best_shop && best_item && G_ShopPurchaseItem(clent, best_shop, best_item);
}

/* A hero uses a restore item whenever it needs one, in a fight above all; taking and buying do not interrupt
 * combat. Ground items are looked for each second within BOT_HERO_ITEM_RADIUS of the hero's edge (measured, #869);
 * BZ_COMPAT_GUESS: purchases every two seconds. ItemData.prio ranks candidates. */
void G_BotUpdateHeroItems(player_t *player) {
    bot_t *bot = player ? G_BotState(PLAYER_NUM(player)) : NULL;
    uint32_t now;
    bool buy_due;
    if (!bot) return;
    now = G_Time();
    if ((uint32_t)(now - bot->item_policy_last_scan) < BOT_HERO_ITEM_SCAN_MS) return;
    bot->item_policy_last_scan = now;
    buy_due = (bot->flags & BOT_HEROES_BUY_ITEMS) &&
        (uint32_t)(now - bot->hero_buy_last_scan) >= BOT_HERO_BUY_SCAN_MS;
    FILTER_EDICTS(hero, G_BotUnitAlive(hero) && hero->s.player == PLAYER_NUM(player) && G_UnitIsHero(hero)) {
        edict_t *item;
        bool quiet;
        /* Fix: a computer hero only took and bought items and died with its potions unused. Using one is no
         * script setting (common.ai has no call for it), so it runs whatever SetHeroesTakeItems and
         * SetHeroesBuyItems say. */
        /* Quiet is no fight and no enemy in the flee policy's danger radius: the regeneration items, which a hit
         * interrupts, wait for it, and the potions wait for its end (G_BotRestoreValue). While a regeneration item
         * runs (G_BotUnderItem) nothing is spent on top of it. */
        quiet = !unit_affectingcombat(hero) && !G_BotHostileNear(player, hero, false);
        if (G_BotReadingPortal(hero) || G_BotUseCombatItem(player, hero) ||
            G_BotUseRestoreItem(hero, quiet) || unit_affectingcombat(hero)) continue;
        if ((bot->flags & BOT_HEROES_TAKE_ITEM) && (item = G_BotNearestGroundItem(hero))) {
            if (hero->currentmove && hero->currentmove->proc == CAbilityInventory && hero->goalentity == item)
                continue;
            if (G_OrderPickupItem(hero, item)) continue;
        }
        if (buy_due && G_BotBuyBestShopItem(player, hero)) break;
    }
    if (buy_due) bot->hero_buy_last_scan = now;
    /* #1654: usable inventories share the restore scan, independently of Hero pickups and shopping. */
    FILTER_EDICTS(unit, unit->inventory && unit->s.player == PLAYER_NUM(player) && G_BotUnitAlive(unit) &&
                  !G_UnitIsHero(unit) && G_InventoryCanUseItems(unit) && !G_BotReadingPortal(unit))
        G_BotUseRestoreItem(unit, !unit_affectingcombat(unit) && !G_BotHostileNear(player, unit, false));
}

static edict_t *G_BotAlliedThreat(player_t *player) {
    uint32_t self = PLAYER_NUM(player);
    FILTER_EDICTS(attacker, G_BotUnitAlive(attacker) && attacker->currentmove &&
        attacker->currentmove->proc == CAbilityAttack && G_BotUnitAlive(attacker->goalentity) &&
        attacker->goalentity->s.player < MAX_PLAYERS) {
        uint32_t ally = attacker->goalentity->s.player;
        player_t *ally_player;
        if (ally == self || ally == attacker->s.player) continue;
        ally_player = G_GetPlayerByNumber(ally);
        if (!ally_player || !G_GetPlayerAlliance(player, ally_player, ALLIANCE_PASSIVE) ||
            !G_GetPlayerAlliance(ally_player, player, ALLIANCE_PASSIVE)) continue;
        if (!G_BotIsHostile(player, attacker) || !G_BotIsHostile(ally_player, attacker)) continue;
        return attacker->goalentity;
    }
    return NULL;
}

/* BZ_COMPAT_GUESS: redirect only the defense captain to the first actively attacked,
 * mutually allied player's position, then return it to its authored home. */
void G_BotUpdateDefendPlayer(player_t *player) {
    bot_t *bot = player ? G_BotState(PLAYER_NUM(player)) : NULL;
    botCaptain_t *captain;
    edict_t *threat;
    uint32_t now;
    if (!bot) return;
    now = G_Time();
    if ((uint32_t)(now - bot->defend_policy_last_scan) < BOT_DEFEND_PLAYER_SCAN_MS) return;
    bot->defend_policy_last_scan = now;
    captain = bot->captains + BOT_CAPTAIN_DEFENSE;
    threat = (bot->flags & BOT_DEFEND_PLAYER) ? G_BotAlliedThreat(player) : NULL;
    if (threat) {
        bool any = false;
        edict_t *waypoint = Waypoint_addShared(&threat->s.origin2);
        FOR_EACH_ARRAY(edict_t *, member, captain->units) if (G_BotUnitAlive(*member)) {
            any = true; G_BotAttackMove(*member, waypoint);
        }
        if (any) {
            captain->goal = threat->s.origin2;
            captain->state = BOT_CAPTAIN_ACTIVE;
            bot->defend_player_active = true;
        }
        return;
    }
    if (bot->defend_player_active) {
        edict_t *waypoint = Waypoint_addShared(&captain->home);
        FOR_EACH_ARRAY(edict_t *, member, captain->units)
            if (G_BotUnitAlive(*member)) { unit_leavecombat(*member); order_move(*member, waypoint); }
        captain->goal = captain->home;
        captain->state = BOT_CAPTAIN_IDLE;
        bot->defend_player_active = false;
    }
}

void G_BotUnitReady(edict_t *unit) {
    bot_t *bot = unit && unit->s.player < MAX_PLAYERS ? G_BotState(unit->s.player) : NULL;
    G_BotApplyRepairToUnit(bot, unit);
    if (G_UnitIsHero(unit)) G_BotHeroSkills(unit);
    G_BotSendHome(unit);
}

/* AI script paths are normally basenames; preserve an explicit archive path when a map supplies one.
 * 1.29 moved the RoC race AI out of Scripts\ into the game-data-set folders (Melee_V0\Scripts and
 * Custom_V0\Scripts in War3Local.mpq/War3x.mpq). Retail 1.29 RoC runs that copy, but a map's own
 * Scripts\<name> still wins. This used to build Scripts\<name> only, so no RoC melee AI loaded on 1.29 data.
 * TFT (Melee_V1/Custom_V1) and 1.27 have no such folders and keep Scripts\<name>. */
static bool G_BotScriptPath(cstring_t script, string_t path, size_t size) {
    char alt[MAX_PATHLEN];
    handle_t own = NULL;
    uint32_t bytes;
    bool named;
    int len;
    if (!script || !*script) return false;
    named = strchr(script, '\\') || strchr(script, '/');
    len = named ? snprintf(path, size, "%s", script) : snprintf(path, size, "Scripts\\%s", script);
    if (len < 0 || (size_t)len >= size) return false;
    if (named || !game.data_prefix[0]) return true;
    if ((own = Game_ReadMapFile(path, &bytes))) {
        gi.MemFree(own);
        return true;
    }
    len = snprintf(alt, sizeof(alt), "%s\\Scripts\\%s", game.data_prefix, script);
    if (len < 0 || (size_t)len >= MIN(size, sizeof(alt))) return true;
    /* Retail reads the data-set path from the stock archives only and ignored a map's own Melee_V0 copy;
     * the FS would open that map copy first, so such a map keeps Scripts\<name> as before. An empty map
     * entry is a placeholder, not a copy: FileExists reports it but ReadFile skips it, so probe by reading. */
    if ((own = Game_ReadMapFile(alt, &bytes))) {
        gi.MemFree(own);
        return true;
    }
    if ((own = Game_ReadFile(alt, &bytes))) {
        gi.MemFree(own);
        strlcpy(path, alt, size);
    }
    return true;
}

void G_BotStop(uint32_t player) {
    bot_t *bot = G_BotState(player);
    if (!bot) return;
    G_BotTraceClearWaits(player);
    if (bot->vm) jass_close(bot->vm);
    G_BotClearCaptains(bot);
    if (bot->commands) gi.MemFree(bot->commands);
    if (bot->harvesters) gi.MemFree(bot->harvesters);
    if (bot->guards) gi.MemFree(bot->guards);
    if (bot->towns) gi.MemFree(bot->towns);
    if (bot->homing) gi.MemFree(bot->homing);
    if (bot->enemies.left) gi.MemFree(bot->enemies.left);
    G_BotClearRemovedGuards(bot);
    memset(bot, 0, sizeof(*bot));
}

/* Removal can originate inside the player's AI coroutine, so teardown waits until that resume returns. */
void G_BotRequestStop(uint32_t player) {
    bot_t *bot = G_BotState(player);
    if (bot && bot->vm) { bot->stop_requested = true; jass_haltevents(bot->vm); }
}

void G_BotShutdown(void) {
    FOR_LOOP(player, MAX_PLAYERS) G_BotStop(player);
    G_BotForgetWalks(), G_BotUnitsReset();
}

/* Each bot gets a private JASS root because common.ai stores all policy state in globals. */
bool G_BotStart(player_t *player, cstring_t script, botMode_t mode) {
    bot_t *bot;
    char path[MAX_PATHLEN];
    uint32_t playernum;

    if (!player || !G_BotScriptPath(script, path, sizeof(path))) {
        fprintf(stderr, "WC3 AI: invalid player or script\n");
        return false;
    }
    playernum = PLAYER_NUM(player);
    bot = G_BotState(playernum);
    if (!bot) {
        fprintf(stderr, "WC3 AI: player %u is out of range\n", playernum);
        return false;
    }
    if (bot->vm && jass_isrunning(bot->vm)) {
        bot->restart_requested = true;
        bot->pending_mode = mode;
        strlcpy(bot->pending_script, path, sizeof(bot->pending_script));
        jass_haltevents(bot->vm);
        return true;
    }

    G_BotStop(playernum);
    bot->player = player;
    bot->mode = mode;
    bot->replacement_count = BOT_DEFAULT_REPLACEMENT_COUNT;
    bot->flags = BOT_NEW_HEROES; /* stored for SetNewHeroes; 1.29.2's SetProduce trains a Hero with it off too (#2905) */
    strlcpy(bot->script, path, sizeof(bot->script));
    if (!G_BotLoadProgram(bot, false)) {
        G_BotStop(playernum);
        return false;
    }
    if (!jass_startcoroutinebynameforplayer(bot->vm, "main", player)) {
        fprintf(stderr, "WC3 AI: player %u script %s has no main\n", playernum, path);
        G_BotStop(playernum);
        return false;
    }
    G_BOT_TRACE(playernum, NULL, "script_main_started", "entry=main");
    fprintf(stderr, "WC3 AI: player %u started %s\n", playernum, path);
    G_BotTownHome(bot);
    return true;
}

void G_BotPause(uint32_t player, bool paused) {
    bot_t *bot = G_BotState(player);
    if (bot && bot->vm) bot->paused = paused;
}

/* Runs the player's script up to its next wait and the triggers of the orders it gave, then a stop, replacement or
 * error it asked for. False when the bot is gone or replaced. */
static bool G_BotStep(uint32_t player) {
    bot_t *bot = level.bots + player;
    jass_runevents(bot->vm);
    G_RunEventsNow(); /* the script's orders reach their triggers in the frame it gave them, as in 1.29.2 (#1230) */
#ifdef WC3_TRACE_AI
    G_BotTraceAssaultMovement(bot);
#endif
    G_BOT_TRACE_WAITS(player);
    if (bot->stop_requested) { G_BotStop(player); return false; }
    if (bot->restart_requested) {
        player_t *owner = bot->player;
        botMode_t mode = bot->pending_mode;
        char script[MAX_PATHLEN];
        strlcpy(script, bot->pending_script, sizeof(script));
        G_BotStop(player);
        G_BotStart(owner, script, mode);
        return false;
    }
    if (jass_rterror_pending(bot->vm)) {
        fprintf(stderr, "WC3 AI: player %u script %s stopped: %s\n", player, bot->script, jass_rterror_message(bot->vm));
        G_BotStop(player);
        return false;
    }
    return true;
}

/* StartMeleeAI and StartCampaignAI: 1.29.2 ran the new script's main inside the native up to its first wait, the
 * triggers of its orders too; the first harvest pass logged before the map script's next line, and a Sleep(1.0) loop
 * came back at whole seconds after it. Ours ran main on the next frame and the triggers on the one after (#1230). */
void G_BotRunNow(player_t *player) {
    bot_t *bot = player ? G_BotState(PLAYER_NUM(player)) : NULL;
    if (bot && bot->vm && !bot->paused && !bot->restart_requested && !jass_isrunning(bot->vm)) G_BotStep(PLAYER_NUM(player));
}

void G_BotRunFrame(void) {
    G_BotFinishProduction();
    FOR_LOOP(player, MAX_PLAYERS) {
        bot_t *bot = level.bots + player;
        if (!bot->vm && ARRAY_COUNT(bot->homing)) G_BotReturnToSpawn(bot);
        if (!bot->vm) continue;
        if (bot->stop_requested) { G_BotStop(player); continue; }
        G_BotCaptainPrune(bot);
        if (bot->paused) continue;
        G_BotThreatTick(bot);
        G_BotEnemyTick(bot);
        G_BotApplyRepairPolicy(bot);
        G_BotCaptainWalk(bot);
        if (!G_BotStep(player)) continue;
        G_BotUpdateDefendPlayer(bot->player);
        G_BotUpdateIndividualFlee(bot->player);
        G_BotUpdateHeroItems(bot->player);
        G_BotUpdateSalves(bot->player);
        G_BotUpdateHealingWards(bot->player);
        G_BotGatherHome(bot);
        G_RunEventsNow(); /* AImove at the whole second reached its triggers then in 1.29.2 (5.008 s), ours at 5.1 (#1006) */
    }
}
