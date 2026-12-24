/*
 * s_move_crowd.c — O(1) cascading crowd-arrival propagation, arrival hysteresis, and detour backoff (#2829).
 *
 * Large armies (64-500+ units) ordered to a single point outgrow the 64-body MOVE_LOCAL_IDLE_BLOCKERS BFS
 * and the 512-unit MOVE_CROWD_REACH ceiling in s_move.c. Recording each arrived unit's destination in a
 * transient per-entity table lets incoming allies heading to the same destination detect already-settled
 * inward neighbors via a tiny local BoxEdicts query in O(1), scaling cleanly to arbitrary army sizes without
 * changing network wire format or save layout.
 */
#include <math.h>
#include <string.h>

#include "s_move_crowd.h"
#include "../units/moving_building.h"

#define MOVE_CROWD_SLOT_MARGIN 8.0f // world units; matches MOVE_SLOT_MARGIN in s_move.c
#define MOVE_CROWD_ORBIT_SLACK 24.0f // world units; catches 90-120 deg slide-chord lift-off once already in contact
#define MOVE_CROWD_MAX_NEIGHBORS 64u // local immediate neighbors inspected around the mover
#define MOVE_CROWD_MAX_BACKOFF 2u // doublings; 500 -> 1000 -> 2000 ms

typedef enum {
    MOVE_CROWD_NONE = 0,
    MOVE_CROWD_SETTLED, // plain Move (or Attack-Move lead) arrived and returned to idle stand
    MOVE_CROWD_PARKED,  // Attack-Move outer unit holding at ease while staying alert for enemies
} moveCrowdMode_t;

/* Transient per-entity arrival record indexed by s.number; guarded by serial, spawn_time, and origin drift. */
typedef struct {
    uint32_t serial, spawn_time;
    uint32_t settled_time, next_recheck;
    vec2_t goal, settled_pos;
    uint8_t player, mode, detour_backoff;
} moveCrowdState_t;

static moveCrowdState_t move_crowd_state[MAX_ENTITIES];
static edict_t const *crowd_query_self = NULL;
static edict_t *crowd_neighbors[MOVE_CROWD_MAX_NEIGHBORS];

#ifdef BZ_TESTS
static uint32_t move_crowd_detour_searches = 0;
void S_MoveCrowdResetStats(void) { move_crowd_detour_searches = 0; }
void S_MoveCrowdCountDetourSearch(void) { move_crowd_detour_searches++; }
uint32_t S_MoveCrowdDetourSearches(void) { return move_crowd_detour_searches; }
#endif

void S_MoveCrowdReset(void) {
    memset(move_crowd_state, 0, sizeof(move_crowd_state));
#ifdef BZ_TESTS
    move_crowd_detour_searches = 0;
#endif
}

void S_MoveCrowdClear(edict_t const *ent) {
    if (!ent || ent->s.number >= MAX_ENTITIES) return;
    move_crowd_state[ent->s.number].mode = MOVE_CROWD_NONE;
    move_crowd_state[ent->s.number].detour_backoff = 0;
}

static bool move_crowd_same_team(edict_t const *a, edict_t const *b) {
    return a->s.player == b->s.player || G_PlayerTreatsPlayerAsAlly(a->s.player, b->s.player);
}

/* Self-validating check so reused slots, teleports, combat transitions, and map resets never read stale stamps. */
static moveCrowdState_t const *move_crowd_valid_state(edict_t const *body) {
    if (!body || !body->inuse || body->s.number >= MAX_ENTITIES ||
        (body->s.renderfx & RF_HIDDEN) || M_IsDead((edict_t *)body) ||
        !(body->svflags & SVF_MONSTER))
        return NULL;
    moveCrowdState_t const *st = &move_crowd_state[body->s.number];
    if (st->mode == MOVE_CROWD_NONE || st->serial != body->serial ||
        st->spawn_time != body->spawn_time || st->player != body->s.player ||
        level.time < st->settled_time)
        return NULL;
    if (Vector2_distance(&body->s.origin2, &st->settled_pos) > MOVE_CROWD_HYSTERESIS)
        return NULL;
    if (st->mode == MOVE_CROWD_PARKED)
        return S_AttackMoveWalking(body) ? st : NULL;
    /* Settled Move units must still be standing idle (neither travelling nor swinging in combat). */
    if (body->currentmove && (body->currentmove->travel || body->currentmove->proc == CAbilityAttack))
        return NULL;
    return st;
}

static void move_crowd_stamp(edict_t const *ent, vec2_t const *goal, moveCrowdMode_t mode) {
    if (!ent || !goal || ent->s.number >= MAX_ENTITIES || G_UnitHasFlag(ent, UNIT_FLAG_NO_PATHING))
        return;
    moveCrowdState_t *st = &move_crowd_state[ent->s.number];
    st->serial = ent->serial;
    st->spawn_time = ent->spawn_time;
    st->settled_time = level.time;
    /* Deterministic per-entity phase stagger spreads periodic gap checks across ticks. */
    st->next_recheck = level.time + MOVE_CROWD_RECHECK_MS + (ent->s.number & 3u) * FRAMETIME;
    st->goal = *goal;
    st->settled_pos = ent->s.origin2;
    st->player = (uint8_t)ent->s.player;
    st->mode = (uint8_t)mode;
    st->detour_backoff = 0;
}

void S_MoveCrowdMarkSettled(edict_t const *ent, vec2_t const *goal) {
    move_crowd_stamp(ent, goal, MOVE_CROWD_SETTLED);
}

void S_MoveCrowdMarkParked(edict_t const *ent, vec2_t const *goal) {
    move_crowd_stamp(ent, goal, MOVE_CROWD_PARKED);
}

bool S_MoveCrowdBodyIsParked(edict_t const *body) {
    moveCrowdState_t const *st = move_crowd_valid_state(body);
    return st && st->mode == MOVE_CROWD_PARKED;
}

bool S_MoveCrowdBodyMatchesGoal(edict_t const *self, edict_t const *body, vec2_t const *goal) {
    if (!self || !body || !goal || body == self) return false;
    moveCrowdState_t const *st = move_crowd_valid_state(body);
    if (!st || !move_crowd_same_team(self, body) || !M_UnitsShareCollisionDomain(self, body))
        return false;
    return Vector2_distance(&st->goal, goal) <= MOVE_CROWD_GOAL_TOLERANCE;
}

static bool crowd_neighbor_filter(edict_t const *ent) {
    if (ent == crowd_query_self || IS_HOLLOW(ent) || ent->collision <= 0.0f || G_BlocksByFootprint(ent))
        return false;
    if (ent->runtime.flags & (UNIT_BALANCE_GHOST_VISIBLE | UNIT_BALANCE_GHOST_INVISIBLE))
        return false;
    return move_crowd_valid_state(ent) != NULL &&
        move_crowd_same_team(crowd_query_self, ent) &&
        M_UnitsShareCollisionDomain(crowd_query_self, ent);
}

/* O(1) local neighbor check: true when self touches or hovers within one slide step of an inward
 * already-settled (or parked) ally for the same destination. The inward distance bound forms a
 * goal-rooted DAG so detached outer cycles cannot form. */
bool S_MoveCrowdTouchesSettled(edict_t const *self, vec2_t const *goal, float step) {
    if (!self || !goal || self->collision <= 0.0f || G_UnitHasFlag(self, UNIT_FLAG_NO_PATHING))
        return false;
    /* Require tight contact before starting the settle stall counter so incoming units close gaps
     * and wrap around the crowd; once stalled in contact, allow slide-chord lift-off slack. */
    bool const in_stall = self->movement && self->movement->blocked_frames > 0;
    float const slack = in_stall ? MAX(MOVE_CROWD_ORBIT_SLACK, MIN(step, self->collision)) : MOVE_CROWD_SLOT_MARGIN;
    float const reach = self->collision + slack + MOVE_CROWD_NEIGHBOR_PAD;
    vec2_t const at = self->s.origin2;
    box2_t const box = { { at.x - reach, at.y - reach }, { at.x + reach, at.y + reach } };
    float const self_dist = Vector2_distance(&at, goal);
    float const watermark = self->movement && self->movement->last_distance >= 0.0f
        ? MAX(self_dist, self->movement->last_distance) : self_dist;

    crowd_query_self = self;
    uint32_t const n = gi.BoxEdicts(&box, crowd_neighbors, MOVE_CROWD_MAX_NEIGHBORS, crowd_neighbor_filter);
    FOR_LOOP(i, n) {
        edict_t const *body = crowd_neighbors[i];
        moveCrowdState_t const *st = move_crowd_valid_state(body);
        if (!st || Vector2_distance(&st->goal, goal) > MOVE_CROWD_GOAL_TOLERANCE)
            continue;
        /* Only chain from allies at or nearer the goal than self (within slot margin). */
        if (Vector2_distance(&body->s.origin2, goal) > watermark + MOVE_CROWD_SLOT_MARGIN)
            continue;
        if (Vector2_distance(&at, &body->s.origin2) <= self->collision + body->collision + slack)
            return true;
    }
    return false;
}

bool S_MoveCrowdParkedDue(edict_t const *ent, vec2_t const *goal, bool *due) {
    moveCrowdState_t const *st = move_crowd_valid_state(ent);
    if (!st || st->mode != MOVE_CROWD_PARKED || !goal ||
        Vector2_distance(&st->goal, goal) > MOVE_CROWD_GOAL_TOLERANCE)
        return false;
    *due = level.time >= st->next_recheck;
    return true;
}

void S_MoveCrowdScheduleRecheck(edict_t const *ent) {
    if (!ent || ent->s.number >= MAX_ENTITIES) return;
    move_crowd_state[ent->s.number].next_recheck = level.time + MOVE_CROWD_RECHECK_MS;
}

uint32_t S_MoveCrowdDetourRetryMs(edict_t const *self) {
    if (!self || self->s.number >= MAX_ENTITIES) return MOVE_CROWD_DETOUR_BASE_MS;
    moveCrowdState_t const *st = &move_crowd_state[self->s.number];
    if (st->serial != self->serial || st->spawn_time != self->spawn_time || !st->detour_backoff)
        return MOVE_CROWD_DETOUR_BASE_MS;
    uint32_t const scaled = MOVE_CROWD_DETOUR_BASE_MS << MIN(st->detour_backoff, MOVE_CROWD_MAX_BACKOFF);
    return MIN(scaled, MOVE_CROWD_DETOUR_MAX_MS) + (self->s.number & 3u) * FRAMETIME;
}

void S_MoveCrowdNoteDetour(edict_t const *self, bool stalled_on_crowd) {
    if (!self || self->s.number >= MAX_ENTITIES) return;
    moveCrowdState_t *st = &move_crowd_state[self->s.number];
    if (st->serial != self->serial || st->spawn_time != self->spawn_time) {
        st->serial = self->serial;
        st->spawn_time = self->spawn_time;
        st->detour_backoff = 0;
    }
    if (!stalled_on_crowd) st->detour_backoff = 0;
    else if (st->detour_backoff < MOVE_CROWD_MAX_BACKOFF) st->detour_backoff++;
}

void S_MoveCrowdNoteProgress(edict_t const *self) {
    if (!self || self->s.number >= MAX_ENTITIES) return;
    move_crowd_state[self->s.number].detour_backoff = 0;
}
