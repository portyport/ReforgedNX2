/*
 * creep_camp.c - which creeps belong together, and whom a fight calls (#2267).
 *
 * 1.29.2 puts every creep into a camp as it is made or given to Neutral Hostile, a building of the creeps too: into that
 * of the nearest camp leader within CreepCampPathingCellDistance, else into one of its own, which it leads. The leader is
 * a camp's first creep, and once that one is dead the next. A creep that takes an enemy on by itself, or that is hit,
 * calls its whole camp, however wide that is, and who comes calls the strangers beside it. Measured in
 * docs/games/warcraft-3/neutral-creep-guard.md#camp-assistance-and-target-eligibility (creep-camp.j, ai-creep-camps.j).
 * The engine compared each creep's home with the caller's, so half of a wide camp stayed behind.
 */
#include "creep_camp.h"
#include "skills/s_skills.h"
#include "skills/s_ai_cast.h"
#include "games/warcraft-3/common/w3_pathing.h"

#define CREEP_ANSWER_RANGE 2000.0f // units between the edges of creep and enemy; at a Footman a Gnoll came from 2060, not 2070
#define CREEP_NEAR_MAX 256 // creeps one caller can have within CreepCallForHelp; a 1200 square holds fewer of size 32
#define CREEP_CAMP_PLACES 12 // creeps in one camp; 1.29.2's thirteenth at one spot began the next (ai-creep-camps.j)

/* A creep that counts in its camp. One that is dead or was given to a player is out of it. */
bool G_CreepInCamp(edict_t const *creep) {
    return creep->inuse && creep->creep_camp && creep->s.player == PLAYER_NEUTRAL_AGGRESSIVE && !M_IsDead((edict_t *)creep);
}

static bool creep_mates(edict_t const *a, edict_t const *b) { return a->creep_camp && a->creep_camp == b->creep_camp; }

/* The places taken in `camp`, a bit each, without the creep that is about to join. */
static uint32_t creep_camp_places(uint32_t camp, edict_t const *joins) {
    uint32_t taken = 0;
    FILTER_EDICTS(mate, mate != joins && mate->creep_camp == camp && G_CreepInCamp(mate)) taken |= 1u << mate->camp_slot;
    return taken;
}

/* edict_t.creep_camp is the serial of the creep that began the camp, so it stays a name of its own once that one is
 * gone. camp_slot is the creep's place there: it takes the first free one, a dead creep's too, and who has the first of
 * the living leads. Fix (#2139): once the creep that had begun it was dead, a camp took in nobody any more, and buildings
 * were in none, though a map makes them first and the creeps round one are its camp. A creep removed this frame still
 * counts, as in 1.29.2: maps clear an area and fill it again in one go. Wards and summoned units belong to no camp. */
void G_CreepCampJoin(edict_t *creep) {
    float best = G_CreepGuardMisc("CreepCampPathingCellDistance", 26) * W3_PATH_CELL;
    uint32_t camp = 0, places = 0;
    creep->creep_camp = creep->camp_slot = 0;
    if (creep->targtype == TARG_WARD || S_UnitIsSummoned(creep)) return;
    FILTER_EDICTS(leader, leader != creep && G_CreepInCamp(leader)) {
        float const gap = Vector2_distance(&leader->s.origin2, &creep->s.origin2);
        /* As near to two leaders, the creep goes to the older camp. */
        if (gap > best || (gap == best && (!camp || leader->creep_camp >= camp))) continue;
        uint32_t const taken = creep_camp_places(leader->creep_camp, creep);
        if (taken & ((1u << leader->camp_slot) - 1) || taken == (1u << CREEP_CAMP_PLACES) - 1) continue;
        camp = leader->creep_camp, places = taken, best = gap;
    }
    creep->creep_camp = camp ? camp : creep->serial;
    while (places & (1u << creep->camp_slot)) creep->camp_slot++;
}

static float creep_call_radius(void) { return G_CreepGuardMisc("CreepCallForHelp", 600.0f); }

/* Does `caller` reach `creep` whatever camp it is of? BZ_COMPAT_GUESS: their homes must be as near, so that a creep
 * chasing far from its own does not raise the camps on its way. */
static bool creep_hears(edict_t const *creep, edict_t const *caller, float radius) {
    float const reach = radius + MAX(0.0f, creep->collision);
    return Vector2_distance(&creep->s.origin2, &caller->s.origin2) <= reach &&
        Vector2_distance(&creep->orders->creep_guard_origin, &caller->orders->creep_guard_origin) <= reach;
}

/* Would a hit on `other` call `creep`? */
bool G_CreepsStandTogether(edict_t const *creep, edict_t const *other) {
    return creep->s.player == other->s.player && other->orders && other->orders->creep_guard_enabled &&
        (creep_mates(creep, other) || creep_hears(creep, other, creep_call_radius()));
}

static bool creep_can_answer(edict_t const *creep) {
    return creep->inuse && creep->orders && creep->orders->creep_guard_enabled &&
        creep->s.player == PLAYER_NEUTRAL_AGGRESSIVE && !M_IsDead((edict_t *)creep) &&
        creep->orders->creep_guard_phase != CREEP_GUARD_RETURNING && !(creep->aiflags & AI_IMMOBILE) &&
        !G_UnitQueuedOrderCount(creep) && creep->currentmove && unit_has_attack(creep);
}

/* One creep hears of `enemy`. An idle or sleeping one goes for it, and one at war may throw its spell at it; a creep
 * under an order does neither. Nor does anyone for an invulnerable enemy (creep-flee.j, #2139): ours struck it for
 * nothing. True when it came. */
static bool creep_answer(edict_t *creep, edict_t *enemy) {
    float const reach = CREEP_ANSWER_RANGE + MAX(0.0f, creep->collision) + MAX(0.0f, enemy->collision);
    bool const idle = creep->currentmove->think == ai_stand || G_UnitIsSleeping(creep);
    if (!idle && creep->orders->creep_guard_phase != CREEP_GUARD_COMBAT) return false;
    if (Vector2_distance(&creep->s.origin2, &enemy->s.origin2) > reach || S_UnitInvulnerable(enemy) ||
        !S_SpellIsEnemy(creep, enemy) || !S_AttackCanTarget(creep, enemy)) return false;
    if (idle) G_CreepGuardProvoke(creep, enemy);
    bool const came = idle && S_UnitAttackTarget(creep) == enemy;
    if (came || !idle) S_TryCreepOpener(creep, enemy);
    return came;
}

/* The creeps beside `caller` that are of other camps. They call nobody in turn. */
static void creep_call_near(edict_t *caller, edict_t *enemy) {
    float const radius = creep_call_radius();
    vec2_t const at = caller->s.origin2;
    box2_t const box = { { at.x - radius, at.y - radius }, { at.x + radius, at.y + radius } };
    edict_t *near[CREEP_NEAR_MAX]; /* on the stack: a trigger on a creep's order can start another call */
    uint32_t const count = gi.BoxEdicts(&box, near, CREEP_NEAR_MAX, creep_can_answer);
    FOR_LOOP(i, count) {
        if (!caller->inuse || !enemy->inuse || M_IsDead(enemy)) return;
        if (near[i] != caller && !creep_mates(near[i], caller) && creep_can_answer(near[i]) &&
            creep_hears(near[i], caller, radius)) creep_answer(near[i], enemy);
    }
}

/* The whole camp of `caller`. A trigger that runs on the way may remove anybody. */
static void creep_call_camp(edict_t *caller, edict_t *enemy) {
    uint32_t const camp = caller->creep_camp;
    if (!camp) return;
    FILTER_EDICTS(creep, creep != caller && creep->creep_camp == camp && creep_can_answer(creep)) {
        if (!enemy->inuse || M_IsDead(enemy)) return;
        if (creep_answer(creep, enemy)) creep_call_near(creep, enemy);
    }
}

static bool creep_can_call(edict_t const *caller, edict_t const *enemy) {
    return caller && enemy && caller->inuse && caller->orders && caller->orders->creep_guard_enabled &&
        caller->s.player == PLAYER_NEUTRAL_AGGRESSIVE && !M_IsDead((edict_t *)caller) && enemy->inuse &&
        !M_IsDead((edict_t *)enemy) && S_SpellIsEnemy((edict_t *)caller, (edict_t *)enemy);
}

/* Does another creep of its camp stand by `creep`? 1.29.2 counted one that was paused, unarmed or sent elsewhere too. */
static bool creep_in_company(edict_t const *creep) {
    float const reach = creep_call_radius() + MAX(0.0f, creep->collision);
    FILTER_EDICTS(mate, mate != creep && creep_mates(mate, creep) && G_CreepInCamp(mate) &&
                  Vector2_distance(&mate->s.origin2, &creep->s.origin2) <= reach) return true;
    return false;
}

/* A creep took `enemy` on by itself: its camp rises before any hit (#1114). Who sees an enemy calls no strangers, and
 * throws its own spell only at a Hero and only in company, after those it called had their chance (#1125). */
void G_CreepSawEnemy(edict_t *finder, edict_t *enemy) {
    if (!creep_can_call(finder, enemy)) return;
    creep_call_camp(finder, enemy);
    if (creep_can_call(finder, enemy) && G_UnitIsHero(enemy) && creep_in_company(finder)) S_TryCreepOpener(finder, enemy);
}

/* A hit, the last one too, calls the camp and everybody beside the creep. The victim throws its own spell first:
 * 1.29.2's two priests of a camp never swapped, whichever was hit (creep-opener.j). */
void G_CreepGuardCallForHelp(edict_t *victim, edict_t *attacker, bool dies) {
    if (!creep_can_call(victim, attacker)) return;
    if (!dies) S_TryCreepOpener(victim, attacker);
    creep_call_camp(victim, attacker);
    if (creep_can_call(victim, attacker)) creep_call_near(victim, attacker);
}
