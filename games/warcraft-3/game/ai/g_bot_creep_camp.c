/*
 * g_bot_creep_camp.c -- which creep camp a computer's script is sent at by GetCreepCamp (#2139).
 *
 * Measured in 1.29.2 with tools/parity/probes/ai-creep-camps.j and read in its code (0xac5b80);
 * docs/games/warcraft-3/player-ai-creep-camps.md has the rows. Ours put creeps up to 600 from each other into one camp and
 * gave the one nearest to the main hall as the crow flies. On Twisted Meadows and Lost Temple nobody can walk to that
 * one, and the computer's army stood before it for good.
 */
#include "ai/bot_enemy.h"
#include "ai/bot_route.h"
#include "skills/s_skills.h"
#include "units/creep_camp.h"

#define BCAMP_FARTHEST 999999 // half path cells, 1.29.2's longest way before any camp is found (0xac5b93)
#define BCAMP_BEHIND 200 // half path cells: a camp this much farther than one that will not do is out as well (0xac5cd2)

/* The nearest camp of a kind so far: its leader and the way to it, in half path cells. */
typedef struct {
    edict_t *leader;
    int32_t way;
} bcampNearest_t;

/* Scratch. The game runs on one thread at a time and no script runs while it is in use. */
static edict_t *bcamp_creeps[MAX_ENTITIES];

/* Camp by camp in the order they were begun, and in each by the creeps' places. */
static int bcamp_order(void const *a, void const *b) {
    edict_t const *x = *(edict_t *const *)a, *y = *(edict_t *const *)b;
    if (x->creep_camp != y->creep_camp) return x->creep_camp < y->creep_camp ? -1 : 1;
    return (int)x->camp_slot - (int)y->camp_slot;
}

static int32_t bcamp_level(edict_t const *creep) {
    return G_UnitIsHero(creep) ? (int32_t)creep->unit_state->hero.level : G_UnitLevel(creep);
}

static void bcamp_nearer(bcampNearest_t *it, edict_t *leader, int32_t way) {
    if (way < it->way) *it = MAKE(bcampNearest_t, leader, way);
}

static void bcamp_bar(bcampNearest_t *it, int32_t limit) {
    if (it->way > limit) *it = MAKE(bcampNearest_t, NULL, BCAMP_FARTHEST);
}

/* The leader of the camp nearest to the attack captain on foot whose levels add up to `least` to `most`, a flyer's
 * counted twice, else of the nearest weaker one. One that is stronger, or has a flyer when `flyers` will not do, bars
 * those far behind it. A camp with nobody in it this player can see is passed over. */
edict_t *G_BotGetCreepCamp(player_t *player, int32_t least, int32_t most, bool flyers) {
    bot_t const *bot = player ? G_BotState(PLAYER_NUM(player)) : NULL;
    bcampNearest_t fit = { NULL, BCAMP_FARTHEST }, weak = fit;
    int32_t limit = BCAMP_FARTHEST;
    uint32_t count = 0, next = 0;
    if (!bot || !bot->threat.captains) return NULL;
    FILTER_EDICTS(creep, G_CreepInCamp(creep)) bcamp_creeps[count++] = creep;
    qsort(bcamp_creeps, count, sizeof(*bcamp_creeps), bcamp_order);
    botWalk_t walk = { .from = bot->captains[BOT_CAPTAIN_ATTACK].at, .limit = BOT_WALK_POPS };
    while (next < count) {
        edict_t *leader = bcamp_creeps[next];
        int32_t power = 0;
        bool airborne = false, seen = false;
        for (; next < count && bcamp_creeps[next]->creep_camp == leader->creep_camp; next++) {
            edict_t const *creep = bcamp_creeps[next];
            bool const flies = creep->aiflags & AI_FLYING;
            power += bcamp_level(creep) * (flies ? 2 : 1);
            airborne |= flies;
            seen |= !S_UnitIsInvisibleToPlayer(creep, PLAYER_NUM(player));
        }
        if (!seen) continue;
        walk.to = leader;
        int32_t const way = G_BotWalk(&walk);
        if (way < 0 || way > limit) continue;
        if (power > most || (airborne && !flyers)) {
            limit = MIN(limit, way + BCAMP_BEHIND);
            bcamp_bar(&fit, limit);
            bcamp_bar(&weak, limit);
        } else bcamp_nearer(power < least ? &weak : &fit, leader, way);
    }
    return fit.leader ? fit.leader : weak.leader;
}
