/*
 * s_move.c — Move ability: movement orders for units.
 *
 * When a player right-clicks on empty ground, move_selectlocation() is called
 * on the server.  It creates a waypoint entity at the target position and
 * calls order_move() for each selected unit.
 *
 * order_move() sets the unit's goalentity to the waypoint and switches to the
 * movement state.  Each game frame, ai_move_walk() checks the remaining distance: if
 * the unit has arrived it switches to the stand (idle) state; otherwise it
 * rotates toward the goal and advances by one frame's worth of movement.
 *
 * Steering, collision-aware steps, route goals, and support heights are owned here.
 */
#include "s_skills.h"
#include "s_move_budget.h"
#include "s_move_cells.h"
#include "s_move_crowd.h"
#include "s_move_idle.h"
#include "../core/g_footprint.h"
#include "../script/region_walk.h"
#include "../units/bare_order.h"
#include "../units/moving_building.h"
#include "../units/point_order.h"
#include "../units/script_order.h"
#include "../units/stock.h"

/* With move-time collision (block-and-slide), "blocked" now means the unit
 * could not take a step this frame because it was boxed in — common and
 * transient while a group slides around obstacles.  These thresholds are
 * raised from the old free-move-plus-push values so units keep trying to
 * thread through instead of giving up the instant they are briefly packed. */
#define MOVE_BLOCKED_FRAMES 24
#define MOVE_SETTLE_FRAMES 8
#define MOVE_SLOT_MARGIN 8.0f
#define MOVE_GROUP_SIDE_SCALE 4.0f // per unit of the largest collision; 1.29.2's group move, GroupPointOrder's (#682) and a player's right-click (#753) alike, sets columns 4c + 64 apart across the travel: Peasant (16) 128, Footman (31) 188, Knight (32) 193, Tauren and Abomination (48) 257
#define MOVE_GROUP_SIDE_BASE 64.0f // world units; that spacing's constant
#define MOVE_GROUP_DEPTH_SCALE 2.0f // per unit of the formation rank's largest collision (#793); and rows 2c + 80 apart along it: Peasant 112, Footman 142, Knight 145, Tauren 176
#define MOVE_GROUP_DEPTH_BASE 80.0f // world units; that spacing's constant
#define MOVE_GROUP_RANK_GAP 176.0f // world units; the next formation rank (UnitData formation) stands this far behind the last row of the one before, whatever the collisions: 1.29.2 measured 171 to 179 for Sorceresses and Peasants (16), Footmen and Riflemen (32), Tauren and Headhunters (48) (#793)
#define MOVE_GROUP_ROW_MAX 3u // units; 1.29.2 stands two or three units of a group move in one row across the travel, four in two rows
#define MOVE_GROUP_REACH 320.0f // world units; no unit of a group move's row stands farther from the group's centre line than this, its radius included: 1.29.2 stood four Headhunters (32) 192 apart, out to 288 + 32, and never more than three Tauren (48) to a row, even ten alone (#856); any reach from 320 to 431 fits, and within it only creeps of collision 47 and 64 would stand otherwise (not measured)
#define MOVE_GROUP_RANK_ROW 4u // units; in a group of several formation ranks, a rank of up to this many stands one row and a larger one the fewest columns that hold it in two rows, at most this many: 1.29.2's 5 or 6 stood three across, 7 to 10 four (#855)
#define MOVE_YIELD_TIME 600 // ms; a walker another one steps round stands this long: 1.29.2's stood 0.5 to 0.7 s (#718)
#define MOVE_YIELD_REST 300 // ms; it walks at least this long before it stands again, so a walker boxed in behind it cannot hold it for good
#define MOVE_YIELD_AHEAD 64.0f // units; a zero-collision walker overtaken at 200 stands 59..64 ahead in 1.29.2 (#969)
#define MOVE_CLOSE_UP_PINNED 20 // ticks; a zero-collision walker closes up only on an ally blocked fewer ticks than this: followers packed behind a leader pinned against Wintermaul's lane edge held it there for good; after 2 s they step round it as before (#969); HACK: native anti-stall threshold, not measured in 1.29.2
#define MOVE_REGROUP_AFTER 3500 // ms; a group's leg walks this long before a member waits: 1.29.2's first stood 3.5 s after the order, whatever the gap (#718)
#define MOVE_REGROUP_GAP 490.0f // world units; a member waits while a groupmate is this much farther from its slot: 1.29.2's walked on at 482 to 494 in seven scenes (#718)
#define MOVE_REGROUP_REACH 1300.0f // world units; a groupmate farther off is not waited for: 1.29.2's waited at 1201, not at 1431 (#718)
#define MOVE_REGROUP_HOLD 100 // ms; one group refresh: a waiting walker's own step refreshes its group (unit_movedistance) before it reads the stand, so the wait ends on the first refresh that finds no laggard; 200 stood a tick too long, 54 units of gap short of 1.29.2's
#define MOVE_REGROUP_STUCK 10 // ticks of 100 ms; not measured: a laggard blocked this long is not waited for, so a member that cannot get on does not hold the group for good
#define MOVE_ARRIVE_TOLERANCE 4.0f
#define MOVE_CONTACT_GRAZE 0.75f  /* contact-boundary slack so packed units can slide, not freeze */
#define MOVE_ZERO_COLLISION_WALK 13.0f // world units; the radius a walking unit of collision 0 meets other walkers with: of 1.29.2's Shades of collision 0 walking head-on, one stood on lines up to 24 apart and neither on lines 28 apart, so a pair meets within 24 to 28 (#969)
#define EARTHQUAKE_MIN_MOVE_SPEED 140.0f
#define MOVE_TURN_STEP 30 // ms; retail's movement update period ("0.03" s, Warcraft III.exe 0x40d030): one global timer turns every mover by at most its turnRate once per update, 3 or 4 updates a 100 ms tick
#define MOVE_TURN_EPOCH 3000 // ms; a common multiple of FRAMETIME and MOVE_TURN_STEP added to game time, so counting the updates of a tick that starts before time 0 needs no negative division
#define BZ_MOVE_FALLBACK_RETRY_MS 500 // milliseconds; bounds repeated unreachable floods; used as the retry interval
#define FOLLOW_LOOK_MSEC 500 // ms; a follow looks at its unit this often from its order: 1.29.2's walked again 0.5, 1.0 s after the order or one given 0.12 s later (follow-restart.j, #1571)
#define FOLLOW_SQUARE 64.0f // world units; a look takes the unit's place only if it stands in another square of this side (world grid) than at the last: 1.29.2's came for mates put 4 to 64 off across a multiple of 64, not 16 to 56 off inside one (#1571)

typedef struct {
    vec2_t point;
    float radius;
} moveSlot_t;

/* Group formation frame: centered on the clicked point, oriented along travel. spacing is the group's widest column
 * spacing, which the slot search rings by; extent is how far the widest rank's rows reach across from the centre line
 * to their outer units' edge (#856); front is how far ahead of the point the front row stands, set once the units are
 * sorted (move_sort_formation). */
typedef struct {
    vec2_t loc, fwd, right;
    float spacing, extent, front;
    uint32_t count, cols;
} moveFormation_t;

/* One row of a sorted formation: its first slot index, how many stand in it, how far behind the front row, and its
 * rank's largest collision, which its outer units stand inside the formation's extent by. */
typedef struct {
    uint32_t start, len;
    float back, coll;
} moveFormationRow_t;

#define MOVE_SLIDE_STEP BZ_ROUTE_SLIDE_STEP
#define MOVE_SLIDE_RINGS BZ_ROUTE_SLIDE_RINGS
#define MOVE_SLIDE_RINGS_YIELD 2                               /* +/- 30 deg: faster unit holds its line */
#define MOVE_SIDE_DEADZONE (MOVE_SLIDE_STEP * 0.5f) // radians; a facing this near the goal took no side
#define MOVE_WORKER_QUEUE_TICKS 4                              /* same-stream blocker: queue before passing */
#define MOVE_WORKER_ESCAPE_TICKS 8                             /* widen bounded escape corridor after this */
#define MOVE_WORKER_CORRIDOR_RESET (30.0f * (float)M_PI / 180.0f)
#define MOVE_WORKER_MAX_DEVIATION 5.0f                         /* collision radii */
#define MOVE_WORKER_ESCAPE_DEVIATION 6.0f                      /* collision radii */
#define MOVE_WORKER_MAX_RETREAT 4.0f                           /* collision radii behind the corridor origin */
#define MAX_MOVE_COLLIDERS     256
#define MOVE_CROWD_REACH 512.0f // world units; how far from its point a unit looks for the crowd standing on it: 64 Footmen packed round the point reach 320, and 1.29.2's 12 stop within 300; bounds the query
#define MOVE_DETOUR_RETRY_MS 500u
#define MOVE_DETOUR_REACH_CELLS 20.0f

typedef enum {
    MOVE_AVOID_GENERIC,
    MOVE_AVOID_RESOURCE_WORKER,
    MOVE_AVOID_STATIC_ONLY,
} moveAvoidPolicy_t;

typedef enum {
    MOVE_COLLIDE_UNITS,
    MOVE_IGNORE_UNITS,
} moveCollisionPolicy_t;

typedef enum {
    WC3_MOVE_GROUND,
    WC3_MOVE_AIR,
    WC3_MOVE_SEA,
    WC3_MOVE_AMPHIBIOUS,
    WC3_MOVE_DISABLED,
} wc3MovementClass_t;

typedef struct { cstring_t name; wc3MovementClass_t movement_class; } wc3MovementTypeMap_t;
/* UnitData movetp values; unknown authored values (retail uses "_") are disabled. */
static wc3MovementTypeMap_t const movement_types[] = {
    { "foot", WC3_MOVE_GROUND }, { "horse", WC3_MOVE_GROUND },
    { "hover", WC3_MOVE_GROUND }, { "fly", WC3_MOVE_AIR },
    { "float", WC3_MOVE_SEA }, { "amph", WC3_MOVE_AMPHIBIOUS },
};
static edict_t *trymove_self = NULL;
static edict_t *trymove_blocker = NULL;  /* unit that rejected the last candidate (NULL = clear or terrain) */
static edict_t *trymove_colliders[MAX_MOVE_COLLIDERS];

/* At most one side step per grant. The request stays live until the walker takes
 * the step, so an order replacing it in the same tick cannot inherit the step. */
static struct {
    uint32_t request;
    vec2_t step;
    bool held;
} move_departure[MAX_ENTITIES];

static void unit_apply_heading(edict_t *self, vec2_t const *dir, moveAvoidPolicy_t policy);
static bool move_fallback_steer(edict_t *self, moveAvoidPolicy_t policy);
static bool move_displacement_steer(edict_t *self, moveAvoidPolicy_t policy);
static bool move_cell_walker(edict_t const *unit);
static bool move_point_walk(edict_t *ent);
static float move_update_travel(uint32_t phase, float dist, float step);
static bool move_leg_queue(edict_t const *self, edict_t *b, float angle);
static bool move_chase_hold(edict_t *self);
static bool move_path_granted(edict_t *self);
static bool move_goal_is_waypoint(edict_t const *goal);
static void move_local_route_clear(edict_t *self);
static bool move_idle_detour_steer(edict_t *self, vec2_t const *target, float radius, uint8_t flags, moveAvoidPolicy_t policy);

#define MOVE_ROUTE_RESUME_MS 500u

static void move_route_resume_save(edict_t *self, edict_t *goal, float radius,
                                  uint8_t blocked_flags, vec2_t const *direction) {
    if (!self || !goal || !direction || Vector2_len(direction) <= 0.001f) return;
    self->movement->route_resume_direction = *direction;
    self->movement->route_resume_goal = goal;
    self->movement->route_resume_goal_origin = goal->s.origin2;
    self->movement->route_resume_goal_spawn = goal->spawn_time;
    self->movement->route_resume_time = level.time;
    self->movement->route_resume_revision = CM_GetPathRevision();
    self->movement->route_resume_radius = radius;
    self->movement->route_resume_flags = blocked_flags;
    self->movement->route_resume_valid = true;
}

static bool move_route_resume(edict_t *self, edict_t *goal, float radius,
                              uint8_t blocked_flags, vec2_t *direction) {
    if (!self || !self->movement || !goal || !direction || !self->movement->route_resume_valid ||
        self->movement->route_resume_goal != goal ||
        self->movement->route_resume_goal_spawn != goal->spawn_time ||
        Vector2_distance(&self->movement->route_resume_goal_origin, &goal->s.origin2) > 128.0f ||
        fabsf(self->movement->route_resume_radius - radius) >= 0.01f ||
        self->movement->route_resume_flags != blocked_flags ||
        self->movement->route_resume_revision != CM_GetPathRevision() ||
        (uint32_t)(level.time - self->movement->route_resume_time) > MOVE_ROUTE_RESUME_MS)
        return false;
    *direction = self->movement->route_resume_direction;
    if (Vector2_len(direction) <= 0.001f) return false;
    vec2_t const next = Vector2_mad(&self->s.origin2,
                                     MIN(1.0f, 8.0f / Vector2_len(direction)), direction);
    return CM_LineIsPathableForRadiusFlags(&self->s.origin2, &next,
                                            radius, blocked_flags);
}

#ifdef WC3_DEBUG_ROUTING
static bool move_route_wait_debug_enabled(void) {
    cstring_t value = gi.CvarString ? gi.CvarString("wc3_route_wait_debug", "0") : "0";
    return value && atoi(value) != 0;
}

static cstring_t move_diag_state_name(moveDiagState_t state) {
    return state == MOVE_DIAG_ROUTE_WAIT ? "route_wait" : "none";
}

static void move_route_wait_diag(edict_t *self, bool waiting, moveDiagState_t resume_state) {
    cmPathJobStatus_t job;
    edict_t *goal;
    if (!self) return;
    goal = self->goalentity && self->goalentity->inuse ? self->goalentity : NULL;
    if (waiting) {
        if (self->movement->path_wait_active) return;
        self->movement->path_wait_active = true;
        self->movement->path_wait_start = level.time;
        self->movement->path_wait_goal_number = goal ? goal->s.number : 0;
        self->movement->path_wait_goal_spawn = goal ? goal->spawn_time : 0;
        self->movement->path_wait_origin = self->s.origin2;
        if (!move_route_wait_debug_enabled()) return;
        CM_GetPathJobStatus(&job);
        fprintf(stderr,
            "WC3_ROUTE_WAIT begin t=%u unit=%u rawcode=%08x owner=%u pos=%.1f,%.1f goal=%u@%u goal_rawcode=%08x goal_owner=%u goalpos=%.1f,%.1f collision=%.1f active=%u requester=%u jobgoal=%u target=%d,%d pending=%u queued=%u work=%u\n",
            (unsigned)level.time, (unsigned)self->s.number, (unsigned)self->class_id,
            (unsigned)self->s.player, self->s.origin2.x, self->s.origin2.y,
            (unsigned)(goal ? goal->s.number : 0), (unsigned)(goal ? goal->spawn_time : 0),
            (unsigned)(goal ? goal->class_id : 0), (unsigned)(goal ? goal->s.player : 0),
            goal ? goal->s.origin2.x : 0.0f, goal ? goal->s.origin2.y : 0.0f,
            self->collision, job.active, job.requester_number,
            job.goal_number, job.target_cell_x, job.target_cell_y,
            (unsigned)job.pending_cells, (unsigned)job.pending_jobs, (unsigned)job.work_done);
        return;
    }
    if (!self->movement->path_wait_active) return;
    self->movement->path_wait_active = false;
    if (!move_route_wait_debug_enabled()) return;
    CM_GetPathJobStatus(&job);
    fprintf(stderr,
        "WC3_ROUTE_WAIT end t=%u unit=%u rawcode=%08x duration=%u start_goal=%u@%u goal=%u@%u pos=%.1f,%.1f dpos=%.1f,%.1f result=%s flow=%u direct=%u route=%u active=%u requester=%u jobgoal=%u target=%d,%d pending=%u queued=%u work=%u\n",
        (unsigned)level.time, (unsigned)self->s.number, (unsigned)self->class_id,
        (unsigned)(level.time - self->movement->path_wait_start),
        (unsigned)self->movement->path_wait_goal_number, (unsigned)self->movement->path_wait_goal_spawn,
        (unsigned)(goal ? goal->s.number : 0), (unsigned)(goal ? goal->spawn_time : 0),
        self->s.origin2.x, self->s.origin2.y,
        self->s.origin2.x - self->movement->path_wait_origin.x,
        self->s.origin2.y - self->movement->path_wait_origin.y,
        move_diag_state_name(resume_state), (unsigned)self->movement->flow_generation,
        self->movement->flow_direct, self->movement->path.valid,
        job.active, job.requester_number,
        job.goal_number, job.target_cell_x, job.target_cell_y,
        (unsigned)job.pending_cells, (unsigned)job.pending_jobs, (unsigned)job.work_done);
}
#else
#define move_route_wait_diag(self, waiting, resume_state) ((void)0)
#endif

/* Keep a failed exceptional route search from monopolizing the frame while
 * the same goal remains unreachable; order changes clear this state below. */
static bool move_fallback_throttled(edict_t *self, vec2_t const *target, float radius) {
    if (self->movement->flow_fallback_state == MOVE_FALLBACK_APPLIED &&
        self->movement->flow_fallback_goal == self->goalentity &&
        self->movement->flow_fallback_goal_spawn ==
            (self->goalentity ? self->goalentity->spawn_time : 0) &&
        self->movement->flow_fallback_revision == CM_GetPathRevision() &&
        Vector2_distance(&self->movement->flow_fallback_target, target) < 0.01f) {
        self->movement->flow_unreachable = true;
        return true;
    }
    if (self->movement->flow_fallback_state != MOVE_FALLBACK_RETRY)
        return false;
    if (self->movement->flow_fallback_goal != self->goalentity ||
        fabsf(self->movement->flow_fallback_target.x - target->x) >= 0.01f ||
        fabsf(self->movement->flow_fallback_target.y - target->y) >= 0.01f ||
        fabsf(self->movement->flow_fallback_radius - radius) >= 0.01f ||
        self->movement->flow_fallback_goal_spawn !=
            (self->goalentity ? self->goalentity->spawn_time : 0) ||
        self->movement->flow_fallback_revision != CM_GetPathRevision() ||
        (uint32_t)(level.time - self->movement->flow_fallback_time) >= BZ_MOVE_FALLBACK_RETRY_MS) {
        self->movement->flow_fallback_state = MOVE_FALLBACK_NONE;
        return false;
    }
    self->movement->flow_unreachable = true;
    return true;
}

/* Wrap an angle delta into [-PI, PI]. */
static float angle_wrap(float a) {
    while (a > (float)M_PI)  a -= 2.0f * (float)M_PI;
    while (a < -(float)M_PI) a += 2.0f * (float)M_PI;
    return a;
}

/* unit_changeangle is defined lower down — it needs the move-validity test and
 * the give-way helpers, which are declared below. */

/* A unit is actively executing a ground move order (right-click move). */
bool unit_is_walking(edict_t const *ent) {
    return G_UnitIsMoving(ent) && ent->currentmove && ent->currentmove->proc == CAbilityMove;
}

/* Location orders own a legal ground endpoint; interaction orders route to an
 * entity centre and let their behavior-specific range decide arrival. */
static bool unit_routes_to_location(edict_t const *ent) {
    if (!ent->currentmove)
        return false;
    /* A building walked to is blocked ground, as an attack's target is: the route runs up to its near side (#3009). */
    if (ent->currentmove->proc == CAbilityMove && ent->goalentity && ent->goalentity == ent->orders->follow_target &&
        G_BuildingStays(ent->goalentity))
        return false;
    if (ent->currentmove->proc == CAbilityMove || ent->currentmove->proc == CAbilityPatrol)
        return true;
    return ent->currentmove->proc == CAbilityAttack && ent->goalentity == ent->orders->attackmove_waypoint;
}

/* An attack walking to the unit it will hit: the chase that move_chase_blocked feeds (crowd-melee.md). */
static bool move_chasing(edict_t const *ent) {
    return ent->currentmove && ent->currentmove->proc == CAbilityAttack && ent->goalentity &&
           ent->goalentity != ent->orders->attackmove_waypoint;
}

/* Construction can temporarily split a location order's route. Keep the
 * mover standing at its best reachable endpoint until the footprint changes. */
static bool move_has_active_construction(void) {
    FOR_LOOP(i, globals.num_edicts) {
        edict_t *ent = &g_edicts[i];
        if (ent->inuse && !(ent->s.flags & EF_NOT_SELECTABLE) &&
            G_UnitIsStructure(ent) && G_GetConstruction(ent))
            return true;
    }
    return false;
}

static float unit_effective_speed(edict_t *ent);

/* Unit's effective current move speed.  Group moves travel at the slowest
 * member's speed so the selection stays a cohesive formation instead of
 * stringing out (WC3); the cap is gated on the move state so it never leaks
 * into a later attack/harvest order that reuses this.  Using the *capped*
 * speed means members of one group compare equal (no give-way within a group). */
static float unit_apply_earthquake_speed(edict_t const *unit, float speed) {
    float reduction = S_EarthquakeMoveReduction(unit);
    if (reduction <= 0.0f) return speed;
    /* Stock Earthquake cannot force a normally faster unit below 140, and it
     * must never speed up a custom unit whose authored speed is already lower. */
    return MIN(speed, MAX(EARTHQUAKE_MIN_MOVE_SPEED, speed * (1.0f - reduction)));
}

/* A unit on its group's leg: walking a move, or an attack-move toward its point, since 1.29.2 keeps formation on a
 * player's attack-move too (#792, docs/games/warcraft-3/formation-movement.md). A member that stops to fight leaves it. */
static bool move_on_group_leg(edict_t const *ent) { return move_is_active_order_walk(ent) || S_AttackMoveWalking(ent); }

/* How far a unit on a leg is from its own goal: its slot, so formation ranks do not count as lagging. */
static float move_leg_left(edict_t const *ent) {
    return ent->goalentity ? Vector2_distance(&ent->s.origin2, &ent->goalentity->s.origin2) : 0.0f;
}

/* 1.29.2 (#718, docs/games/warcraft-3/formation-movement.md#waiting-for-a-straggler): once a group's leg has walked
 * MOVE_REGROUP_AFTER, a member stands while a groupmate within MOVE_REGROUP_REACH of it is more than MOVE_REGROUP_GAP
 * farther from its slot, and walks on once that one has closed to the gap. Four Footmen with a fifth 1000 behind stood
 * 0.7 to 1.9 s 3.5 s into the walk; with it 1500 behind they never waited. Open Work Work's group never waited. The
 * stand is the walker's yield stand (move_step_round), renewed by every group refresh that still finds a laggard. */
static void move_regroup(edict_t *const *members, uint32_t n, uint32_t now) {
    FOR_LOOP(a, n) {
        float lag = 0.0f;
        if (now - members[a]->movement->leg_started < MOVE_REGROUP_AFTER)
            continue;
        FOR_LOOP(b, n)
            if (members[b]->movement->blocked_frames < MOVE_REGROUP_STUCK &&
                Vector2_distance(&members[a]->s.origin2, &members[b]->s.origin2) <= MOVE_REGROUP_REACH)
                lag = MAX(lag, move_leg_left(members[b]) - move_leg_left(members[a]));
        if (lag > MOVE_REGROUP_GAP)
            members[a]->movement->yield_until = MAX(members[a]->movement->yield_until, now + MOVE_REGROUP_HOLD);
    }
}

/* Group-cap refresh uses the live Move leg rather than original selection.
 * A member that finished, died, or started another order stops contributing.
 * Refresh the entire group together at most once per 100 simulation ms;
 * do not retain a second physical-group registry or scan every move tick. */
static void move_refresh_group_speed(edict_t *self) {
    movement_t *movement = self->movement;
    uint32_t count = 0, n = 0;
    float slowest = 0;
    uint32_t const now = G_Time();
    edict_t *members[MAX_SELECTED_ENTITIES];
    if (!movement || !movement->group_move_id || !move_on_group_leg(self)) return;
    if (movement->group_speed_checked &&
        (uint32_t)(now - movement->group_speed_checked_at) < 100u) return;

    FOR_LOOP(i, globals.num_edicts) {
        edict_t *member = globals.edicts + i;
        if (!member->inuse || !member->movement || M_IsDead(member) ||
            !move_on_group_leg(member) ||
            member->movement->group_move_id != movement->group_move_id) continue;
        float const speed = unit_effective_speed(member);
        if (speed <= 0) continue;
        if (!count || speed < slowest) slowest = speed;
        count++;
    }
    /* All current members share the same cap and refresh stamp, so a speed
     * modifier cannot give one selected unit a different formation cap. */
    FOR_LOOP(i, globals.num_edicts) {
        edict_t *member = globals.edicts + i;
        if (!member->inuse || !member->movement ||
            member->movement->group_move_id != movement->group_move_id ||
            !move_on_group_leg(member)) continue;
        member->movement->group_speed = count > 1 ? slowest : 0;
        member->movement->group_last_effective_speed = unit_effective_speed(member);
        member->movement->group_speed_checked_at = now;
        member->movement->group_speed_checked = true;
        if (n < MAX_SELECTED_ENTITIES)
            members[n++] = member;
    }
    move_regroup(members, n, now);
}

static float unit_current_speed(edict_t const *self) {
    float speed = unit_effective_speed((edict_t *)self);
    if (self->movement && self->movement->group_move_id) {
        /* A member's speed modifier can change between scheduled 100 ms
         * group refreshes. Immediately resample its active leg on any actual
         * effective-speed change, including a slow expiring; all unchanged
         * members still use the bounded refresh cadence. */
        if (self->movement->group_speed_checked &&
            fabsf(speed - self->movement->group_last_effective_speed) > 0.001f)
            self->movement->group_speed_checked = false;
        move_refresh_group_speed((edict_t *)self);
    }
    /* #792: an attack-moving member walks at the group's pace too; only a move's walk took the cap. */
    if (self->movement && self->movement->group_speed > 0 && self->movement->group_speed < speed &&
        (unit_is_walking(self) || S_AttackMoveWalking(self)))
        speed = self->movement->group_speed;
    /* #1674: a harvesting worker's gold walks are paced after the Min/MaxUnitSpeed clamp: 1.29.2 measured 130.8. */
    return MAX(0.0f, speed) * S_GoldTripPace(self);
}

float unit_movedistance(edict_t *self) {
    return 10 * unit_current_speed(self) / FRAMETIME;
}

/* --- Collision-aware movement (block-and-slide) ---------------------------
 *
 * A unit only commits a step into a position that is valid for its movement class
 * and of other units' collision circles.  When the steered heading is blocked
 * it tries progressively larger left/right deflections ("sliding"), so units
 * flow around obstacles instead of plowing through them.  Idle units are hard,
 * immovable obstacles: walking into one never displaces it (the WC3 invariant
 * that the old post-move push solver violated). */

static bool unit_is_flying(edict_t const *ent) {
    return ent && (ent->aiflags & AI_FLYING) != 0;
}

static cstring_t unit_movement_type_name(edict_t const *ent) {
    return ent && ent->data.UnitData ? ent->data.UnitData->moveTypeName : NULL;
}

static wc3MovementClass_t move_type_class(cstring_t movetp) {
    /* A map clearing umvt supplies "" (none), like the stock "_". Only an absent cell defaults to foot. */
    if (!movetp) return WC3_MOVE_GROUND;
    /* 1.29.2 matches umvt/movetp case-insensitively ("Fly", "FLY"); exact strcmp
     * misclassified capitalized custom values as WC3_MOVE_DISABLED (issue #2759). */
    FOR_LOOP(i, sizeof(movement_types) / sizeof(*movement_types))
        if (!strcasecmp(movetp, movement_types[i].name)) return movement_types[i].movement_class;
    return WC3_MOVE_DISABLED;
}

static wc3MovementClass_t unit_movement_class(edict_t const *ent) {
    return unit_is_flying(ent) ? WC3_MOVE_AIR : move_type_class(unit_movement_type_name(ent));
}

bool M_MoveTypeIsNone(cstring_t movetp) { return move_type_class(movetp) == WC3_MOVE_DISABLED; }

uint8_t M_UnitStaticPathingFlags(edict_t const *ent) {
    switch (unit_movement_class(ent)) {
    case WC3_MOVE_AIR: return CM_PATHING_UNFLYABLE;
    case WC3_MOVE_SEA: return CM_PATHING_UNSWIMMABLE;
    case WC3_MOVE_AMPHIBIOUS:
        return CM_PATHING_REQUIRE_ALL | CM_PATHING_UNWALKABLE | CM_PATHING_UNSWIMMABLE;
    default: return CM_PATHING_UNWALKABLE;
    }
}

typedef enum {
    MOVE_DOMAIN_NONE   = 0,
    MOVE_DOMAIN_GROUND = 1 << 0,
    MOVE_DOMAIN_SEA    = 1 << 1,
    MOVE_DOMAIN_AIR    = 1 << 2,
} moveCollisionDomain_t;

static uint8_t unit_collision_domains(edict_t const *ent) {
    if (!ent) return MOVE_DOMAIN_NONE;
    /* Structures remain precise ground/sea blockers in addition to their
     * authored footprint, avoiding leakage through coarse 32u pathing cells. One that walks off its footprint through
     * everything meets nobody, and one without a footprint is met as a unit of its movement type (#3245). */
    if (G_BlocksByFootprint(ent) && (ent->pathtex || !S_UnitWalksFreely(ent))) return MOVE_DOMAIN_GROUND | MOVE_DOMAIN_SEA;
    switch (unit_movement_class(ent)) {
    case WC3_MOVE_AIR: return MOVE_DOMAIN_AIR;
    case WC3_MOVE_SEA: return MOVE_DOMAIN_SEA;
    case WC3_MOVE_AMPHIBIOUS: return MOVE_DOMAIN_GROUND | MOVE_DOMAIN_SEA;
    case WC3_MOVE_DISABLED: return MOVE_DOMAIN_NONE;
    default: return MOVE_DOMAIN_GROUND;
    }
}

static uint8_t pathing_collision_domains(uint8_t mover_flags) {
    uint8_t domains = 0;
    if (mover_flags & CM_PATHING_UNWALKABLE) domains |= MOVE_DOMAIN_GROUND;
    if (mover_flags & CM_PATHING_UNSWIMMABLE) domains |= MOVE_DOMAIN_SEA;
    if (mover_flags & CM_PATHING_UNFLYABLE) domains |= MOVE_DOMAIN_AIR;
    return domains ? domains : MOVE_DOMAIN_GROUND;
}

bool M_UnitsShareCollisionDomain(edict_t const *a, edict_t const *b) {
    return (unit_collision_domains(a) & unit_collision_domains(b)) != 0;
}

/* Command-time obstacle stamping is game-owned: the shared router asks which
 * pathing channels this blocker occupies for the requesting mover policy. */
uint8_t M_UnitDynamicPathingFlags(edict_t const *ent, uint8_t mover_flags) {
    uint8_t const overlap = unit_collision_domains(ent) & pathing_collision_domains(mover_flags);

    if (!overlap) return 0;
    if (mover_flags & CM_PATHING_REQUIRE_ALL)
        return mover_flags & (CM_PATHING_UNWALKABLE | CM_PATHING_UNFLYABLE | CM_PATHING_UNSWIMMABLE);
    if (overlap & MOVE_DOMAIN_AIR) return CM_PATHING_UNFLYABLE;
    if (overlap & MOVE_DOMAIN_SEA) return CM_PATHING_UNSWIMMABLE;
    return CM_PATHING_UNWALKABLE;
}

/* Warsmash MovementType.DISABLED: a unit row whose movetp names no movement type is pathable anywhere and
 * collides with nothing. Retail UnitData authors "_" on every building and scenery unit, so this is the
 * class that keeps a scripted pedestal or structure exactly where CreateUnit/SetUnitPosition put it.
 * One with a speed walks straight through everything (S_MoveFreeWalker).
 * A row with no movetp cell at all stays mobile: retail always authors the column, so absence is a
 * partial row rather than a statement about movement. */
bool M_UnitMoveDisabled(edict_t const *ent) {
    return unit_movement_class(ent) == WC3_MOVE_DISABLED;
}

/* The radius a unit meets a walker with. A unit of collision 0 and no Ghost is no obstacle while it stands, but a
 * walking one meets other walkers as one of collision MOVE_ZERO_COLLISION_WALK does: in 1.29.2 a Shade of collision 0
 * walked straight through an idle one, yet of two walking head-on one stood 0.7 s while the other stepped round it, and
 * an overtaken one stood 0.6 s (#969, unit-placement-cells.md). They walked through each other here, so Wintermaul's
 * waves never crowded in their lanes. */
static float move_walker_radius(edict_t const *ent) {
    return ent->collision > 0.0f ? ent->collision :
        (unit_is_walking(ent) || S_AttackMoveWalking(ent)) ? MOVE_ZERO_COLLISION_WALK : 0.0f;
}

/* BoxEdicts predicate: solid units/buildings sharing this mover's collision
 * layer.  Excludes self, hollow entities, zero-collision entities that are not
 * walking (waypoints, effects, missiles, an idle unit of collision 0), and the
 * opposite air/ground layer (flyers and ground units pass through each other). */
static bool filter_blockers(edict_t const *ent) {
    destructable_t const *dstr;
    if (ent == trymove_self || IS_HOLLOW(ent) || move_walker_radius(ent) <= 0.0f)
        return false;
    /* Ghost (Agho) and Ghost (Visible) (Aeth) holders let other units walk straight
     * through them in 1.29.2 while still colliding as movers themselves (issue #2759). */
    if (ent->runtime.flags & (UNIT_BALANCE_GHOST_VISIBLE | UNIT_BALANCE_GHOST_INVISIBLE))
        return false;
    /* In 1.29.2 structures block movement strictly through their baked pathing texture,
     * never their ucol circle: a Footman walks through a 64-unit gap between Ziggurats
     * (ucol 120) and straight across a building whose pathTex was cleared (issue #2759).
     * Counting structures here used to block those gaps before footprints were baked.
     * Those buildings name no movement type; one on foot without a footprint is walked around as a unit (#3245). */
    if (G_BlocksByFootprint(ent))
        return false;
    /* An alive walkable destructable is a ground surface, not a circle-shaped
     * obstacle. Its authored path texture remains responsible for deck edges.
     * Every spawned destructable carries its record, so one lookup classifies it. */
    dstr = G_GetDestructable(ent);
    if (dstr && !dstr->dead &&
        dstr->placement_solid && ent->pathtex &&
        ent->data.DestructableData && ent->data.DestructableData->walkable) return false;
    /* Trees have collisionSize 0 (they block only via their baked footprint) so
     * they are already excluded above; buildings keep a real collision circle
     * and ARE counted here — relying on the terrain footprint alone lets units
     * leak through coarse 32u cells. Ground, sea and air movers otherwise only
     * collide when their Warsmash-style movement domains overlap. */
    return M_UnitsShareCollisionDomain(ent, trymove_self);
}

/* Distance from point p to the segment [a,b]. */
static float point_segment_distance(vec2_t const *a, vec2_t const *b, vec2_t const *p) {
    vec2_t const ab = Vector2_sub(b, a);
    vec2_t const ap = Vector2_sub(p, a);
    float const ab2 = ab.x * ab.x + ab.y * ab.y;
    float t = ab2 > 0.0001f ? (ap.x * ab.x + ap.y * ab.y) / ab2 : 0.0f;
    if (t < 0.0f) t = 0.0f;
    else if (t > 1.0f) t = 1.0f;
    vec2_t const closest = { a->x + t * ab.x, a->y + t * ab.y };
    return Vector2_distance(&closest, p);
}

static bool move_wisp_egress_tree_valid(edict_t const *self) {
    edict_t const *tree;
    return self && self->orders && self->orders->wisp_egress_active &&
        (tree = self->orders->wisp_egress_tree) && tree->inuse &&
        tree->spawn_time == self->orders->wisp_egress_tree_spawn_time && tree->pathtex;
}

/* Test a short egress corridor. Static pathing is a combined map, so permit a
 * blocked sample only where the harvested tree's own authored footprint covers
 * it. Terrain and any other tree/building remain authoritative blockers. */
static bool move_wisp_egress_corridor_clear(edict_t const *self, edict_t const *tree,
                                             vec2_t const *target, uint8_t flags) {
    float const step = MAX(2.0f, CM_PathCellWorldSize() * 0.25f);
    float const length = Vector2_distance(&self->s.origin2, target);
    int const samples = MAX(1, (int)ceilf(length / step));
    FOR_LOOP(i, samples + 1) {
        float const t = (float)i / (float)samples;
        vec2_t const p = { self->s.origin2.x + (target->x - self->s.origin2.x) * t,
                            self->s.origin2.y + (target->y - self->s.origin2.y) * t };
        if (CM_PointIsPathableForRadiusFlags(&p, self->collision, flags)) continue;
        float const tree_dist = CM_DistanceToPathingFootprintFlags(tree, &p, flags);
        if (!CM_TerrainPointIsWalkable(&p) || tree_dist > self->collision + CM_PathCellWorldSize())
            return false;
        FOR_LOOP(n, globals.num_edicts) {
            edict_t const *other = g_edicts + n;
            if (other == tree || !other->inuse || !other->pathtex ||
                (other->s.renderfx & RF_HIDDEN)) continue;
            float const other_dist = CM_DistanceToPathingFootprintFlags(other, &p, flags);
            /* Adjacent tree footprints may touch the spawn point. They do not
             * own that overlapping sample while it is still inside the
             * harvested tree, but become blockers as the corridor approaches
             * their footprint more closely than the harvested one. */
            if (other_dist + 1.0f < tree_dist && other_dist <= self->collision + CM_PathCellWorldSize())
                return false;
        }
    }
    return true;
}

static bool move_wisp_egress_choose_target(edict_t *self, uint8_t flags) {
    edict_t *tree = self->orders->wisp_egress_tree;
    float const cell = MAX(4.0f, CM_PathCellWorldSize() * 0.5f);
    float const radius = (float)MAX(tree->pathtex->width, tree->pathtex->height) * CM_PathCellWorldSize() * 0.5f +
        self->collision + CM_PathCellWorldSize() * 2.0f;
    float best = FLT_MAX;
    vec2_t chosen = {0, 0};
    bool found = false;
    for (float y = tree->s.origin2.y - radius; y <= tree->s.origin2.y + radius; y += cell) {
        for (float x = tree->s.origin2.x - radius; x <= tree->s.origin2.x + radius; x += cell) {
            vec2_t const p = {x, y};
            float const d = Vector2_distance(&self->s.origin2, &p);
            if (d >= best || !CM_PointIsPathableForRadiusFlags(&p, self->collision, flags)) continue;
            if (!move_wisp_egress_corridor_clear(self, tree, &p, flags)) continue;
            best = d;
            chosen = p;
            found = true;
        }
    }
    self->orders->wisp_egress_target_valid = found;
    if (found) self->orders->wisp_egress_target = chosen;
    return found;
}

void M_StartWispTreeEgress(edict_t *self, edict_t *tree) {
    if (!self || !tree || !tree->inuse || !tree->pathtex || !G_ActorHasSkill(self, "Awha")) return;
    self->orders->wisp_egress_tree = tree;
    self->orders->wisp_egress_tree_spawn_time = tree->spawn_time;
    self->orders->wisp_egress_active = true;
    self->orders->wisp_egress_target_valid = false;
}

/* A mover can legally end up inside a baked static footprint: the primary
 * builder stands on the site it just started, and scripted/teleported units may
 * be inside a structure.  Static routing has no legal node there, so route
 * fields cannot help.  Instead the mover walks out to the nearest pathable
 * point; ordinary route logic resumes as soon as it clears the footprint. */
static bool move_origin_static_blocked(edict_t const *self) {
    if (!self || G_UnitHasFlag(self, UNIT_FLAG_NO_PATHING)) return false;
    return !CM_PointIsPathableForRadiusFlags(&self->s.origin2, self->collision,
                                             M_UnitStaticPathingFlags(self));
}

static bool move_egress_begin(edict_t *self) {
    vec2_t target;

    if (!self || !self->movement) return false;
    if (!move_origin_static_blocked(self)) {
        self->movement->egress_valid = false;
        return false;
    }
    if (self->movement->egress_valid) return true;
    if (!CM_ClosestPathablePointForRadiusFlags(&self->s.origin2, self->collision,
                                               M_UnitStaticPathingFlags(self), &target))
        return false;
    self->movement->egress_target = target;
    self->movement->egress_valid = true;
    return true;
}

/* While egressing, only steps that do not move away from the legal exit point
 * are accepted; this keeps the escape local instead of letting the mover slip
 * through unrelated walls. */
static bool move_egress_step(edict_t const *self, vec2_t const *cand) {
    float const current = Vector2_distance(&self->s.origin2, &self->movement->egress_target);
    float const next = Vector2_distance(cand, &self->movement->egress_target);
    return next <= current + 0.01f;
}

/* Is the position 'cand' free for 'self' (static world + other units)?  On a
 * unit rejection, records the blocking unit in trymove_blocker (NULL otherwise)
 * so the slide can apply speed-priority give-way.
 *
 * 'allow_egress' is set by movement stepping: a mover standing inside a blocked
 * static footprint may leave it even though the origin/intermediate cells fail
 * the radius query.  Placement and arrival queries pass false so a point still
 * has to be legal ground on its own. */
static bool move_is_valid_policy(edict_t *self, vec2_t const *cand,
                                 moveCollisionPolicy_t collision_policy,
                                 bool allow_egress) {
    uint8_t const blocked_flags = M_UnitStaticPathingFlags(self);
    trymove_blocker = NULL;
    /* Pathing-disabled units (SetUnitPathing(false), scripted moves) ignore
     * all collision, matching the old unconditional translate. */
    if (G_UnitHasFlag(self, UNIT_FLAG_NO_PATHING))
        return true;

    /* Static world: terrain + baked building footprints (pathmap.original). */
    bool const egress = allow_egress && self->movement && self->movement->egress_valid &&
        move_egress_step(self, cand);
    bool const wisp_egress = !egress && move_wisp_egress_tree_valid(self) &&
        !CM_PointIsPathableForRadiusFlags(&self->s.origin2, self->collision, blocked_flags);
    if (egress) {
        /* Leaving blocked static pathing: neither the origin nor intermediate
         * cells can pass the radius query, so only live units constrain it. */
    } else if (wisp_egress) {
        if (!move_wisp_egress_corridor_clear(self, self->orders->wisp_egress_tree, cand, blocked_flags)) {
            return false;
        }
    } else if (!CM_PointIsPathableForRadiusFlags(cand, self->collision, blocked_flags)) {
        return false;
    }
    /* WC3's pathing grid rejects a swept step that cuts a diagonal corner. Keep
     * the escape case for units spawned inside stale/changed pathing, where the
     * endpoint remains the authoritative legal position. */
    if (!egress &&
        CM_PointIsPathableForRadiusFlags(&self->s.origin2, self->collision, blocked_flags) &&
        !CM_LineIsPathableForRadiusFlags(&self->s.origin2, cand, self->collision, blocked_flags))
        return false;

    if (collision_policy == MOVE_IGNORE_UNITS)
        return true;

    /* Dynamic units: precise circle test.  The "don't deepen penetration" rule
     * ignores a neighbour the unit already overlaps unless the candidate moves
     * closer to it, so units that start overlapped (spawn / blink / a building
     * dropped on them) can still slide apart instead of dead-locking. */
    /* Broad-phase box must cover the whole swept segment (origin -> cand), not
     * just the endpoint: a fast unit's step spans many units, and a box centred
     * on cand would miss a blocker sitting near the START of the path — letting
     * the unit jump clean over it.  BoxEdicts tests each entity's bounds (which
     * already extend by its own collision radius), so inflating by self's radius
     * is enough to catch any blocker within rr of the corridor. */
    float const reach = move_walker_radius(self) + MOVE_ZERO_COLLISION_WALK + 1.0f;  /* a walker of collision 0 links
                                                                                    * as a point but meets this wide */
    float const ox = self->s.origin2.x, oy = self->s.origin2.y;
    box2_t const box = {
        { (ox < cand->x ? ox : cand->x) - reach, (oy < cand->y ? oy : cand->y) - reach },
        { (ox > cand->x ? ox : cand->x) + reach, (oy > cand->y ? oy : cand->y) + reach },
    };
    trymove_self = self;
    uint32_t const num = gi.BoxEdicts(&box, trymove_colliders, MAX_MOVE_COLLIDERS, filter_blockers);
    FOR_LOOP(i, num) {
        edict_t *const b = trymove_colliders[i];
        float const rr = move_walker_radius(self) + move_walker_radius(b);
        /* Swept test: the unit's whole PATH this tick (origin -> cand) must
         * clear b, not just the endpoint — otherwise a fast unit (step ~one
         * cell) jumps clean over a smaller unit between ticks.  Mirrors WC3's
         * swept-circle collision. */
        float const seg_d = point_segment_distance(&self->s.origin2, cand, &b->s.origin2);
        if (seg_d >= rr || (allow_egress && S_MoveSeparateColumns(self, b)))
            continue;  /* the swept path clears b */
        float const cur_d = Vector2_distance(&self->s.origin2, &b->s.origin2);
        if (cur_d < rr && seg_d >= cur_d - 0.5f)
            continue;  /* already overlapping b: allow only a step whose path does
                        * not go deeper into b — lets it separate, never slide
                        * tangentially or jump THROUGH it. */
        /* A unit resting exactly on another unit's collision boundary has no
         * 15-degree step that clears the circle: every chord cuts inside, so
         * generic slide and the worker pass both report "no candidate" and the
         * unit freezes in the Walk cycle.  Allow a grazing step that never
         * comes closer than the contact tolerance; it may shave at most that
         * much overlap and lets packed units slide along each other instead of
         * locking up.  The tolerance scales with the pair radius: a fixed
         * world-unit slack would be a whole collision diameter for tiny
         * test/creep units and would let a step land on the blocker's centre. */
        float const graze = MIN(MOVE_CONTACT_GRAZE, rr * 0.02f + 0.01f);
        if (cur_d <= rr + graze && seg_d >= rr - graze)
            continue;
        trymove_blocker = b;
        return false;
    }
    return true;
}

static bool move_is_valid(edict_t *self, vec2_t const *cand) {
    return move_is_valid_policy(self, cand, MOVE_COLLIDE_UNITS, true);
}

/* Shared steering uses the same static-only policy as resource interaction movement. */
static bool move_static_is_valid(edict_t *self, vec2_t const *cand) {
    return move_is_valid_policy(self, cand, MOVE_IGNORE_UNITS, true);
}

/* Public: would 'pos' be a free standing spot for 'self' (terrain + units)?
 * Used by the move arrival to avoid snapping a unit onto an occupied goal. */
bool M_MoveIsValid(edict_t *self, vec2_t const *pos) {
    /* A placement/arrival query never inherits the egress bypass: the point
     * must be legal ground for the unit on its own. */
    return move_is_valid_policy(self, pos, MOVE_COLLIDE_UNITS, false);
}

/* Only Move with an authored turn rate advances on the turn clock. Attack Move
 * owns its own start and a row without turnRate still turns by the server tick. */
static bool move_timed_point(edict_t *ent) {
    return ent->movement->leg_started && ent->unitinfo.TurnSpeed > 0 && move_is_active_order_walk(ent) &&
        ent->goalentity && !ent->orders->wisp_egress_active && !move_cell_walker(ent) && move_point_walk(ent);
}

/* A standing point walker starts on the global 30 ms grid. The first fraction starts
 * on an update itself, later frames start partway between two updates. */
static uint32_t move_step_phase(edict_t *ent) {
    uint32_t const elapsed = level.time - ent->movement->leg_started;
    if (elapsed <= FRAMETIME) return 0;
    if (move_timed_point(ent) || (ent->unitinfo.TurnSpeed > 0 && move_cell_walker(ent) &&
        ent->goalentity && move_point_walk(ent)))
        return (level.time + MOVE_TURN_EPOCH - FRAMETIME) % MOVE_TURN_STEP;
    return (elapsed - FRAMETIME) % MOVE_TURN_STEP;
}

static void unit_commit_step(edict_t *self, vec2_t const *cand) {
    if (self->s.flags & EF_FOW_BLOCKER) G_FowMarkBlockersDirty();
    if (self->s.flags & EF_BUILDING) G_BuildingSteps(self);
    vec2_t to = *cand;
    if (level.vm && move_on_group_leg(self) && self->goalentity && G_EventRegistryHighWater()) {
        uint32_t const phase = move_step_phase(self);
        float const speed = unit_movedistance(self) / FRAMETIME;
        walkTiming_t const timing = { speed * (MOVE_TURN_STEP - phase), speed * MOVE_TURN_STEP };
        to = G_WalkCrossing(self, to, timing);
    }
    self->s.origin2 = to;
    self->s.origin.x = to.x;
    self->s.origin.y = to.y;
    gi.LinkEntity(self);
    /* Reaching legal ground ends a footprint egress; the next think resumes
     * ordinary direct/flow routing. */
    if (self->movement && self->movement->egress_valid &&
        !move_origin_static_blocked(self))
        self->movement->egress_valid = false;
    if (self->movement->route_resume_active && self->movement->route_resume_goal &&
        self->movement->route_resume_goal->inuse) {
        self->movement->route_resume_time = level.time;
        self->movement->route_resume_goal_origin = self->movement->route_resume_goal->s.origin2;
    }
}

/* Walking is a translation pose, not a request pose. Preserve the
 * existing Stand clip while a route is pending or movement speed is zero. */
static void move_stand_without_translation(edict_t *self) {
    /* An already requested Stand may not have become the current sequence
     * yet. Do not restart the request while the model catches up. */
    if (self->animation_request && !strcasecmp(self->animation_request, "stand"))
        return;
    if (!G_AnimationHasPrimary(self->animation, "stand") || self->animation_request)
        unit_setanimation(self, "stand");
}

/* A unit that is held where it is (s_bind.c) turns towards its way and stands, and its walk goes on once it is free, as
 * 1.29.2's does (hold-keeps-order.j, #2139). The walk ended with the hold here, or went on marching on the spot. */
bool S_WalkWaits(edict_t *self) {
    if (S_UnitCanTranslate(self)) return false;
    if (S_UnitIsBound(self) && self->goalentity) unit_changeangle(self);
    move_route_wait_diag(self, false, MOVE_DIAG_NONE);
    move_stand_without_translation(self);
    return true;
}

/* Advance the unit one tick.  Avoidance is decided ONCE per tick in
 * unit_changeangle (which picks a free heading via unit_desired_heading and
 * turns the facing toward it); this function only commits the step.  WC3 moves a
 * unit ALONG ITS FACING, so we try the facing first; if the facing momentarily
 * lags into an obstacle while it is still turning toward the chosen heading, we
 * fall back to that already-validated heading so the unit keeps progressing
 * around the obstacle instead of stalling.
 *
 * We deliberately do NOT run a second deflection search here.  The previous
 * version searched +/- slide rings off the (turn-rate-lagged) facing, which
 * disagreed with the heading unit_changeangle had already chosen and re-decided
 * a different direction every tick — that disagreement is what made units
 * visibly rotate/wobble and crab sideways past each other and trees. */
/* A lumber worker which has made no approach progress for a prolonged
 * interval waits instead of repeatedly stepping away from its tree. A newly
 * opened forward step is retried each frame and resumes the existing order. */
static bool move_lumber_reverses_step(edict_t const *self, vec2_t const *point, float step) {
    (void)step;
    if (!self->orders || !self->goalentity || self->orders->resource_goal != self->goalentity ||
        self->goalentity->targtype != TARG_TREE || !self->movement ||
        self->movement->blocked_frames < 20) return false;
    return Vector2_distance(point, &self->goalentity->s.origin2) >=
        Vector2_distance(&self->s.origin2, &self->goalentity->s.origin2) - 0.01f;
}

/* #969: a zero-collision walker that walks into another one of collision 0 walks up to it instead of standing the
 * whole tick. 1.29.2's centred wave of 35 Shades took a short step on 24% of its walking ticks and stood one to four
 * ticks far more often than for a yield. Halve the interval between the free and the blocked length five times. */
static bool move_partial_step(edict_t *self, float dist, moveCollisionPolicy_t policy) {
    vec2_t const dir = { cosf(self->movement->heading), sinf(self->movement->heading) };
    float lo = 0, hi = dist;
    FOR_LOOP(i, 5) {
        float const mid = (lo + hi) * 0.5f;
        vec2_t const at = Vector2_mad(&self->s.origin2, mid, &dir);
        if (move_is_valid_policy(self, &at, policy, true)) lo = mid;
        else hi = mid;
    }
    if (lo < 1.0f) return false;
    vec2_t const to = Vector2_mad(&self->s.origin2, lo, &dir);
    unit_commit_step(self, &to);
    return true;
}

static void unit_moveindirection_policy(edict_t *self, moveCollisionPolicy_t collision_policy, float share) {
    if (self->aiflags & AI_IMMOBILE) return;
    if (S_UnitIsBound(self)) {
        move_stand_without_translation(self);
        return;
    }
    G_BeginMovement(self);
    uint8_t const blocked_flags = M_UnitStaticPathingFlags(self);
    bool const wisp_egress = move_wisp_egress_tree_valid(self) &&
        !CM_PointIsPathableForRadiusFlags(&self->s.origin2, self->collision, blocked_flags);

    if (self->aiflags & AI_IMMOBILE) {
        move_route_wait_diag(self, false, MOVE_DIAG_NONE);
        return;
    }

    /* unit_changeangle* clears both routing fields before resolving this
     * tick's heading.  A resumable cache miss deliberately leaves both clear;
     * in that state there is no valid movement decision yet.  Never commit a
     * step using the unit's previous facing/heading while the requested route
     * is still being built.  This is the common safety net for Move, Harvest,
     * Patrol, Attack, Build, Repair, and resource-return walkers. */
    if (!wisp_egress && !self->movement->flow_direct && !self->movement->path.valid && self->movement->flow_generation == 0 &&
        !self->movement->route_resume_active) {
        move_route_wait_diag(self, true, MOVE_DIAG_ROUTE_WAIT);
        move_stand_without_translation(self);
        return;
    }

    /* A field handle only identifies cached routing state. The current cell
     * may have no descending direction yet (or may be blocked), so it is not
     * proof that this tick has a valid heading. Keep the authored order and
     * wait for a fresh steering decision instead of translating on old facing. */
    if (!wisp_egress && !self->movement->displacement_active &&
        (self->movement->nav_state == MOVE_NAV_WAITING ||
         self->movement->nav_state == MOVE_NAV_BLOCKED_RETRY) &&
        !self->movement->flow_direct && !self->movement->path.valid &&
        !self->movement->route_resume_active) {
        move_stand_without_translation(self);
        return;
    }

    /* The router cannot produce a legal starting node from inside a harvested
     * tree. Egress to a nearby globally pathable point, then resume the order. */
    if (wisp_egress) {
        if (!self->orders->wisp_egress_target_valid ||
            !CM_PointIsPathableForRadiusFlags(&self->orders->wisp_egress_target, self->collision, blocked_flags))
            move_wisp_egress_choose_target(self, blocked_flags);
        if (!self->orders->wisp_egress_target_valid) return;
        vec2_t const delta = Vector2_sub(&self->orders->wisp_egress_target, &self->s.origin2);
        self->movement->heading = atan2f(delta.y, delta.x);
    } else if (self->orders->wisp_egress_active) {
        self->orders->wisp_egress_tree = NULL;
        self->orders->wisp_egress_active = false;
        self->orders->wisp_egress_target_valid = false;
    }

    /* Runtime PropWindow follows SetUnitPropWindow's native radians contract;
     * spawn converts authored UnitData degrees once at the boundary. */
    float const window = self->unitinfo.PropWindow;
    float const delta = fabsf(angle_wrap(self->movement->heading - self->facing));
    if (delta >= window) {
        move_route_wait_diag(self, false, MOVE_DIAG_NONE);
        move_stand_without_translation(self);
        return;
    }

    /* Only an admitted, positive-speed translation gets a Walk pose. Speed
     * modifiers are sampled here on every tick, not captured at route setup. */
    float dist = unit_movedistance(self) * share;
    /* Walkers using the leg-relative arrival clock start with whole updates. */
    if (self->movement->leg_started == level.time && self->goalentity &&
        !move_timed_point(self) && !move_cell_walker(self) && move_point_walk(self))
        dist *= (FRAMETIME / MOVE_TURN_STEP * MOVE_TURN_STEP) / (float)FRAMETIME;
    if (dist <= 0.0f) {
        move_stand_without_translation(self);
        return;
    }

    vec2_t const facing_dir = MAKE(vec2_t, cosf(self->facing), sinf(self->facing));
    vec2_t const heading_dir = MAKE(vec2_t, cosf(self->movement->heading), sinf(self->movement->heading));
    vec2_t const origin = self->s.origin2;
    vec2_t const progress_goal = self->orders->wisp_egress_active && self->orders->wisp_egress_target_valid ?
        self->orders->wisp_egress_target : self->movement->displacement_active ? self->movement->displacement_target :
        self->movement->path.valid ? self->movement->path.waypoint :
        self->movement->flow_fallback_state == MOVE_FALLBACK_APPLIED ?
            self->movement->flow_fallback_approach :
        self->goalentity ? self->goalentity->s.origin2 : self->s.origin2;
    /* Never stride beyond the current retained turn or temporary approach.
     * Heading deflection remains legal, and the swept collision check still
     * chooses the accepted candidate. On the next tick the route cursor can
     * advance only after the committed position actually reached this turn. */
    /* A direct column turns on the first update within point range, as at its final click. */
    if (self->movement->flow_direct && self->movement->path.valid) {
        float const left = Vector2_distance(&origin, &progress_goal);
        if (left <= dist + MOVE_POINT_RANGE)
            dist = MIN(dist, move_update_travel(level.time % MOVE_TURN_STEP, left, unit_movedistance(self)));
    } else if (wisp_egress || self->movement->displacement_active || self->movement->path.valid ||
        self->movement->flow_fallback_state == MOVE_FALLBACK_APPLIED)
        dist = MIN(dist, Vector2_distance(&origin, &progress_goal));
    if (dist <= 0.001f) {
        move_stand_without_translation(self);
        return;
    }
    if (!G_AnimationHasPrimary(self->animation, "walk"))
        unit_setanimation(self, "walk");

    vec2_t const by_facing = Vector2_mad(&self->s.origin2, dist,
                                          &facing_dir);
    bool const facing_progress = !self->goalentity ||
        Vector2_distance(&by_facing, &progress_goal) <=
        Vector2_distance(&origin, &progress_goal) + 0.001f;
    /* A lagging facing is useful while turning around an obstacle, but it must
     * not carry a unit away from the heading selected by the route solver. */
    if (Vector2_dot(&facing_dir, &heading_dir) >= 0.0f && facing_progress &&
        !move_lumber_reverses_step(self, &by_facing, dist) &&
        move_is_valid_policy(self, &by_facing, collision_policy, true)) {
        unit_commit_step(self, &by_facing);
        move_route_wait_diag(self, false, MOVE_DIAG_NONE);
        return;
    }
    vec2_t const by_heading = Vector2_mad(&self->s.origin2, dist,
                                           &MAKE(vec2_t, cosf(self->movement->heading), sinf(self->movement->heading)));
    if (!move_lumber_reverses_step(self, &by_heading, dist) &&
        move_is_valid_policy(self, &by_heading, collision_policy, true)) {
        unit_commit_step(self, &by_heading);
        move_route_wait_diag(self, false, MOVE_DIAG_NONE);
    } else if (((move_cell_walker(self) && trymove_blocker && move_cell_walker(trymove_blocker)) ||
                move_leg_queue(self, trymove_blocker, self->movement->heading)) &&
               self->movement->yield_until <= level.time && move_partial_step(self, dist, collision_policy)) {
        move_route_wait_diag(self, false, MOVE_DIAG_NONE);
    } else {
        /* The resolved heading is blocked by the crowd or the contact boundary
         * this tick.  Hold the stand pose instead of restarting the walk cycle
         * in place; the next tick re-evaluates and switches back to Walk on the
         * first accepted step.  This is the common no-marching guarantee for
         * Move, Attack, Harvest, Repair, Patrol and resource walkers. */
        if (!G_AnimationHasPrimary(self->animation, "stand"))
            unit_setanimation(self, "stand");
        move_route_wait_diag(self, false, MOVE_DIAG_NONE);
    }
}

static void move_step_share(edict_t *self, float share) {
    unit_moveindirection_policy(self,
        S_UnitStatusAbilityEvent(self, A_MOVE_COLLISION_QUERY, NULL) ?
        MOVE_IGNORE_UNITS : MOVE_COLLIDE_UNITS, share);
}

void unit_moveindirection(edict_t *self) { move_step_share(self, 1.0f); }

void unit_moveindirection_ignore_units(edict_t *self) {
    unit_moveindirection_policy(self, MOVE_IGNORE_UNITS, 1.0f);
}

/* Interaction routing may finish at a collision-safe staging point rather
 * than at the blocked building centre.  When that endpoint is within this
 * tick's movement budget, land exactly on it instead of stepping past it and
 * selecting it again from the opposite side next think. Only Mine/drop-off
 * legs ignore live units. Both policies retain static pathing. */
static bool move_snap_to_point(edict_t *self, vec2_t const *point, moveCollisionPolicy_t policy) {
    if (!self || !point || (self->aiflags & AI_IMMOBILE) || S_UnitIsBound(self))
        return false;
    if (Vector2_distance(&self->s.origin2, point) > unit_movedistance(self) + 0.001f)
        return false;
    if (!move_is_valid_policy(self, point, policy, true))
        return false;
    unit_commit_step(self, point);
    return true;
}

bool unit_snap_to_point_ignore_units(edict_t *self, vec2_t const *point) {
    return move_snap_to_point(self, point, MOVE_IGNORE_UNITS);
}

/* A full stride can enter the tree and turn the worker aside even when
 * the last few units to attachment range are clear. Keep live collision. */
void S_MoveToTreeEdge(edict_t *self, vec2_t const *edge) {
    if (move_snap_to_point(self, edge, MOVE_COLLIDE_UNITS)) return;
    float const before = self->facing;
    unit_changeangle_towards_point_worker(self, edge);
    S_MoveWorkerStep(self, before, false);
}

/* Retail's global movement updates fall at whole multiples of MOVE_TURN_STEP of game time, and the tick ending at
 * level.time holds those in (level.time - FRAMETIME, level.time]: the count of updates before them since the epoch,
 * or before `from` when a turn starts later inside the tick (an order's moment; 0 for none, which a tick ending
 * before FRAMETIME must not read as a moment after its start), and how many fall in the tick (3 or 4). */
static uint32_t move_turn_base(uint32_t from) {
    uint32_t const at = from ? MIN(from, level.time) + MOVE_TURN_EPOCH : 0;
    return MAX(level.time + MOVE_TURN_EPOCH - FRAMETIME, at) / MOVE_TURN_STEP;
}
uint32_t move_turn_count(uint32_t from) { return (level.time + MOVE_TURN_EPOCH) / MOVE_TURN_STEP - move_turn_base(from); }
uint32_t move_turn_updates(void) { return move_turn_count(0); }
uint32_t S_NextMoveUpdate(uint32_t from) { return from + MOVE_TURN_STEP - from % MOVE_TURN_STEP; }

/* Turn the facing vector toward a target heading by at most what the unit's
 * turn rate ('umvr') allows in one simulation tick.  Pure 2-D vector math (cross =
 * signed sin of the angle to turn, dot = cos); atan2 only writes the gameplay
 * facing; m_facing.c turns the drawn s.angle after it. */
static void unit_turn_toward(edict_t *self, float target, uint32_t updates) {
    vec2_t const facing = { cosf(self->facing), sinf(self->facing) };
    vec2_t const goal   = { cosf(target), sinf(target) };
    float const cross = facing.x * goal.y - facing.y * goal.x;
    float const dot   = facing.x * goal.x + facing.y * goal.y;
    float turn = self->unitinfo.TurnSpeed;
    self->facestep = 0.0f; /* the unit's own turn ends a SetUnitFacingTimed turn (m_facing.c) */
    /* The unit's turn speed: its UnitData turnRate from spawn, or what SetUnitTurnSpeed stored (it read the row,
     * so the native changed nothing). It is radians per retail movement update of 0.03 s (Warcraft III.exe 1.29.2:
     * 0x8b00c0 adds at most the mover's turn speed to its facing, once per update of the timer started at
     * 0x4ee0c0). A tick turns the updates that fall in it, so a turn ends on the update that completes it
     * (unit_turn_lag); it turned 100/30 of a turnRate every tick, which ended every turn on a tick boundary.
     * 0 is a row without the cell (unit_turn_rate). Types without speed (structures, wards) never turn (unit_canface). */
    turn = turn > 0.0f ? turn * updates : 0.5f;

    /* Past half a circle a tick every heading is in reach; cos() would stop saying so. */
    if (turn >= (float)M_PI || dot >= cosf(turn)) {
        self->facing = target;  /* within one tick's turn: snap */
    } else {
        float const st = cross >= 0.0f ? sinf(turn) : -sinf(turn);
        float const ct = cosf(turn);
        vec2_t const nf = { facing.x * ct - facing.y * st,
                             facing.x * st + facing.y * ct };
        self->facing = atan2f(nf.y, nf.x);
    }
}

/* How long ago (ms) the update fell, in the tick that just turned `self`, on which a swing waiting for `off` radians
 * of turn to come within `tol` starts: the update after the one that turned it there, as 1.29.2 checks the facing
 * before it turns (t_attack_turn_gate.c, #1560); 0 when it was within already, or turns by the tick (a row without
 * turnRate); below 0 when that update falls after this tick. Fix (#1560): it was the update that turned it within
 * `tol`, one update before 1.29.2's swing. The updates count from `from`, as unit_facefrom turned. */
int32_t unit_turn_lag(edict_t const *self, float off, float tol, uint32_t from) {
    float const rate = self->unitinfo.TurnSpeed;
    uint32_t steps;

    if (off <= tol || rate <= 0.0f) return 0;
    steps = (uint32_t)ceilf((off - tol) / rate) + 1;
    return (int32_t)(level.time + MOVE_TURN_EPOCH) - (int32_t)((move_turn_base(from) + steps) * MOVE_TURN_STEP);
}

/* A structure keeps its facing; a rooted Ancient follows a target only when its Root ability says so. The attack's
 * facing gate asks the same question, so a unit that cannot turn is never made to wait for a turn. */
bool unit_canface(edict_t const *self) {
    return !(self->aiflags & AI_IMMOBILE) || S_AncientTurnsRooted(self);
}

/* Stationary attacks/work can face their target without owning route scratch, turning on this tick's updates after
 * `from` only: an order given inside the tick (a script timer's moment) or acting after its ReactionDelay draw does not
 * turn on the updates before it (#1560). */
void unit_facefrom(edict_t *self, uint32_t from) {
    if (!self || !self->goalentity || !unit_canface(self)) return;
    vec2_t delta = Vector2_sub(&self->goalentity->s.origin2, &self->s.origin2);
    if (Vector2_len(&delta) > 0.001f) unit_turn_toward(self, atan2f(delta.y, delta.x), move_turn_count(from));
}
void unit_facegoal(edict_t *self) { unit_facefrom(self, 0); }

/* A timer can replace a new point order before the entity pass. Keep the turns already
 * spent on the old heading, excluding an update tied with the replacing timer. */
void S_FinishPointTurn(edict_t *self) {
    if (!level.timer_at || !move_is_active_order_walk(self) || !self->goalentity || !unit_canface(self)) return;
    uint32_t const start = self->movement->leg_started;
    if (level.time - start >= FRAMETIME || start >= level.timer_at) return;
    uint32_t const steps = move_turn_count(start) - move_turn_count(level.timer_at - 1);
    vec2_t const dir = Vector2_sub(&self->goalentity->s.origin2, &self->s.origin2);
    if (steps && Vector2_len(&dir) > 0.001f) unit_turn_toward(self, atan2f(dir.y, dir.x), steps);
}

/* Walk straight out of a blocked footprint before requesting any route.  The
 * nearest legal point is cached on the mover so the escape stays local and the
 * ordinary direct/flow steering resumes once the unit clears the footprint. */
static bool move_steer_egress(edict_t *self) {
    vec2_t dir;

    /* A building its own footprint holds turns to the order's point and stays in 1.29.2 (moving-building.j, #3245). No
     * route means no step. */
    if (G_FootprintHolds(self)) {
        move_local_route_clear(self);
        self->movement->flow_direct = self->movement->route_resume_active = false;
        self->movement->flow_generation = 0;
        unit_facegoal(self);
        return true;
    }
    if (!move_egress_begin(self)) return false;
    dir = Vector2_sub(&self->movement->egress_target, &self->s.origin2);
    if (Vector2_len(&dir) <= 0.001f) {
        self->movement->egress_valid = false;
        return false;
    }
    self->movement->heading = atan2f(dir.y, dir.x);
    self->movement->flow_direct = true;
    self->movement->flow_generation = 0;
    self->movement->flow_goal_reached = false;
    self->movement->flow_unreachable = false;
    unit_turn_toward(self, self->movement->heading, move_turn_updates());
    return true;
}

/* Resource workers need a different local crowd rule from ordinary combat
 * movement.  A same-direction worker is a queue, not an obstacle to weave
 * around; crossing traffic may pass immediately.  This is the minimal policy
 * that stayed close to the direct Human02 resource corridor in the 30-worker
 * simulation while still breaking counterflow deadlocks. */
static bool unit_worker_same_stream(edict_t const *blocker, float goal_angle) {
    vec2_t dir, goal;
    float len;

    if (!blocker || !blocker->currentmove || !blocker->goalentity ||
        (blocker->aiflags & AI_IMMOBILE))
        return false;
    dir = Vector2_sub(&blocker->goalentity->s.origin2, &blocker->s.origin2);
    len = Vector2_len(&dir);
    if (len <= 0.001f)
        return false;
    goal = MAKE(vec2_t, cosf(goal_angle), sinf(goal_angle));
    return Vector2_dot(&goal, &dir) / len > 0.25f;
}

static float unit_worker_lateral_deviation(edict_t const *self, vec2_t const *point) {
    vec2_t const delta = Vector2_sub(point, &self->movement->worker_avoid_origin);
    vec2_t const direct = { cosf(self->movement->worker_avoid_heading),
                             sinf(self->movement->worker_avoid_heading) };
    return fabsf(direct.x * delta.y - direct.y * delta.x);
}

static float unit_worker_desired_heading(edict_t *self, float goal_angle, float dist) {
    vec2_t const straight = Vector2_mad(&self->s.origin2, dist,
                                         &MAKE(vec2_t, cosf(goal_angle), sinf(goal_angle)));
    edict_t *blocker;
    float max_deviation;

    if (move_is_valid(self, &straight) && !move_lumber_reverses_step(self, &straight, dist)) {
        self->movement->worker_avoid_blocked_frames = 0;
        self->movement->worker_avoid_active = false;
        return goal_angle;
    }

    blocker = trymove_blocker;
    if (!self->movement->worker_avoid_active ||
        fabsf(angle_wrap(goal_angle - self->movement->worker_avoid_heading)) >
            MOVE_WORKER_CORRIDOR_RESET) {
        self->movement->worker_avoid_origin = self->s.origin2;
        self->movement->worker_avoid_heading = goal_angle;
        self->movement->worker_avoid_blocked_frames = 0;
        self->movement->worker_avoid_active = true;
    }
    self->movement->worker_avoid_blocked_frames++;

    /* Do not turn a short pause in a resource stream into overtaking.  Four
     * blocked decisions let the queue advance naturally; a genuinely pinned
     * queue then gets the same bounded escape used for crossing traffic. */
    if (unit_worker_same_stream(blocker, goal_angle) &&
        self->movement->worker_avoid_blocked_frames <= MOVE_WORKER_QUEUE_TICKS)
        return goal_angle;

    max_deviation = self->collision *
        (self->movement->worker_avoid_blocked_frames <= MOVE_WORKER_ESCAPE_TICKS
            ? MOVE_WORKER_MAX_DEVIATION : MOVE_WORKER_ESCAPE_DEVIATION);

    /* Deterministic right-hand passing avoids the +/- re-decision that made
     * packed Peasants dance.  Retry the exact direct heading next think; no
     * passing lane is cached. */
    for (int sign = -1; sign <= 1; sign += 2) {
        for (int ring = 1; ring <= MOVE_SLIDE_RINGS; ring++) {
            float const angle = angle_wrap(goal_angle + sign * ring * MOVE_SLIDE_STEP);
            vec2_t const cand = Vector2_mad(&self->s.origin2, dist,
                                             &MAKE(vec2_t, cosf(angle), sinf(angle)));
            if (unit_worker_lateral_deviation(self, &cand) > max_deviation)
                continue;
            if (!move_lumber_reverses_step(self, &cand, dist) && move_is_valid(self, &cand)) {
                self->movement->worker_avoid_blocked_frames = 0;
                return angle;
            }
        }
    }
    /* Every forward and side step is blocked: the worker is wedged in a pocket
     * (for example between two neighbours chopping the same tree).  Allow a
     * bounded backward detour out of the pocket up to 180 degrees; backward
     * candidates stay close to the corridor line, so the same deviation limit
     * still applies and the worker re-approaches on the following ticks.
     *
     * The perpendicular deviation bound does not constrain travel *behind* the
     * corridor origin, so an explicit retreat cap prevents a worker from backing
     * up indefinitely instead of re-approaching once a gap opens. */
    {
        vec2_t const corridor = { cosf(self->movement->worker_avoid_heading),
                                  sinf(self->movement->worker_avoid_heading) };
        float const retreat_cap = MAX(self->collision, 8.0f) * MOVE_WORKER_MAX_RETREAT;
        for (int sign = -1; sign <= 1; sign += 2) {
            for (int ring = MOVE_SLIDE_RINGS + 1; ring <= MOVE_SLIDE_RINGS * 2; ring++) {
                float const angle = angle_wrap(goal_angle + sign * ring * MOVE_SLIDE_STEP);
                vec2_t const cand = Vector2_mad(&self->s.origin2, dist,
                                                 &MAKE(vec2_t, cosf(angle), sinf(angle)));
                vec2_t const delta = Vector2_sub(&cand, &self->movement->worker_avoid_origin);
                float const parallel = corridor.x * delta.x + corridor.y * delta.y;
                if (unit_worker_lateral_deviation(self, &cand) > max_deviation)
                    continue;
                if (parallel < -retreat_cap)
                    continue;
                if (!move_lumber_reverses_step(self, &cand, dist) && move_is_valid(self, &cand)) {
                    self->movement->worker_avoid_blocked_frames = 0;
                    return angle;
                }
            }
        }
    }
    return goal_angle;
}

/* The side away from a walker crossing this one's way, +1 (left of the goal heading) or -1 (right), or 0 when the
 * blocker is not a walker bound the other way (issue #686). Two Footmen of groups crossing head-on each kept the side
 * its facing held: one turned left, the other right, which is the same way across the map, so they walked side by
 * side for up to 1400 units, each standing in the other's straight step. Passing on the side away from each other
 * parts them, and the rule agrees for both. */
static int move_crossing_side(edict_t const *self, edict_t const *b, float goal_angle) {
    if (!b || !b->goalentity || !(unit_is_walking(b) || S_AttackMoveWalking(b)))
        return 0;
    vec2_t const fwd = { cosf(goal_angle), sinf(goal_angle) };
    vec2_t const theirs = Vector2_sub(&b->goalentity->s.origin2, &b->s.origin2);
    vec2_t const off = Vector2_sub(&b->s.origin2, &self->s.origin2);
    if (Vector2_dot(&fwd, &theirs) >= 0.0f)
        return 0;
    return fwd.x * off.y - fwd.y * off.x > 0.0f ? -1 : 1;
}

/* The walker being passed keeps turning while it stands. Both a point walk
 * and a worker crossing a detour use the measured pass and recovery times. */
static void move_ask_yield(edict_t const *self, edict_t *b) {
    /* A walker still waiting on its route cannot be overtaken yet.
     * A pass used to postpone its grant for another full stand (#1228). */
    if (move_on_group_leg(b) && (b->movement->path_request || b->movement->nav_state == MOVE_NAV_WAITING))
        return;
    /* Formation attack moves already queue by rank. Stopping a neighbour in the same row
     * as well made both files reverse while detouring around their standing front. */
    if (S_AttackMoveWalking(b) && b->movement->group_move_id && self->movement &&
        b->movement->group_move_id == self->movement->group_move_id) return;
    if (unit_current_speed(b) <= unit_current_speed(self) && level.time >= b->movement->yield_until + MOVE_YIELD_REST)
        b->movement->yield_until = level.time + MOVE_YIELD_TIME;
}

/* 1.29.2 (#718, docs/games/warcraft-3/move-yield.md): a walker whose step is blocked by another of its owner's walkers
 * and that steps round it makes that one stand still for MOVE_YIELD_TIME while it passes. A Peasant a Footman
 * overtakes stands 0.6 s, so does a Footman a Knight overtakes and the first of two Footmen at a crossing; a 4 x 3
 * block filing into a column stood 22 times on the way. Open Work Work's walkers never stood, so the block arrived
 * 3.7 s before 1.29.2's. A faster walker never stands for a slower one: the overtaken Peasant stepping back round
 * the Footman passing it did not stop the Footman. Returns the heading the stepping walker took. */
static float move_step_round(edict_t const *self, edict_t *b, float angle) {
    if (b && b->movement && b->s.player == self->s.player && move_on_group_leg(b))
        move_ask_yield(self, b);
    return angle;
}

/* Ghost, Locust and flyers don't hold a ground cell. Keep them out of both column and arrival tests. */
static bool move_cell_walker(edict_t const *unit) {
    return !unit->collision && !unit_is_flying(unit) && !G_UnitHasFlag(unit, UNIT_FLAG_NO_PATHING) &&
           !(unit->runtime.flags & (UNIT_BALANCE_GHOST_INVISIBLE | UNIT_BALANCE_GHOST_VISIBLE)) &&
           !G_ActorHasSkill(unit, "Aloc");
}

/* A walker on a leg queues behind a mate of the same leg in its way instead of stepping round it: the mate is ahead
 * along angle, walks that way itself (its own heading: an outer Footman going round its block's standing front walks
 * across the leg's line, as the inner one behind it wants to), no slower, and not pinned. The leg is a group's
 * (group_move_id) or, for GroupPointOrder's attack, issued unit by unit, the point all of them attack-move to.
 * 1.29.2's block of 12 Footmen ordered out from behind its own standing front filed out row by row, each Footman
 * standing until the one ahead had moved off (0.2 to 1.3 s), and reversed once in the first 2.5 s; Open Work Work's
 * all set off at once and swerved round the groupmate in front, left, then right, 10 times
 * (docs/games/warcraft-3/crowd-melee.md#the-march).
 * Fix (#2888): an attack-moving mate that has come to the crowd on its point walks no further. A parked one still
 * counted as walking, and one stalled there does so for MOVE_SETTLE_FRAMES before it parks: the next arrival queued
 * behind it until its own stall ran out, parked too, and a barracks' stream stood in a single file away from the
 * fight. Go round it, as a Move does, and the stream packs round the point (crowd-stream.md). */
static bool move_leg_queue(edict_t const *self, edict_t *b, float angle) {
    if (!b || !b->movement || !self->movement || b->s.player != self->s.player || !self->goalentity ||
        !b->goalentity || b->movement->blocked_frames >= MOVE_CLOSE_UP_PINNED ||
        unit_current_speed(b) < unit_current_speed(self))
        return false;
    vec2_t const fwd = { cosf(angle), sinf(angle) }, ahead = Vector2_sub(&b->s.origin2, &self->s.origin2);
    vec2_t const theirs = { cosf(b->movement->heading), sinf(b->movement->heading) };
    if (Vector2_dot(&fwd, &ahead) <= 0 || Vector2_dot(&fwd, &theirs) <= 0 || !G_UnitIsMoving(b))
        return false;
    if (S_AttackMoveWalking(b) && (S_MoveCrowdBodyIsParked(b) || (b->movement->blocked_frames &&
        S_MoveCrowdTouchesSettled(b, &b->goalentity->s.origin2, unit_movedistance(b)))))
        return false;
    if (self->movement->group_move_id)
        return b->movement->group_move_id == self->movement->group_move_id && move_on_group_leg(self) &&
               move_on_group_leg(b);
    return S_AttackMoveWalking(self) && S_AttackMoveWalking(b) &&
           Vector2_distance(&self->goalentity->s.origin2, &b->goalentity->s.origin2) < 1.0f;
}

/* A paused unit can retain a chase move when its neighbour is hit. It cannot
 * advance or accumulate blocked frames, so nobody should queue behind it.
 * Neither behind one that a stun or a net holds on its way.
 * Parked Attack-Move outer-ring units also stand still at ease (#2829). */
static bool move_body_travelling(edict_t const *body) {
    return body->currentmove && body->currentmove->travel &&
        !G_UnitHasFlag(body, UNIT_FLAG_PAUSED) && S_UnitCanTranslate(body) && !S_MoveCrowdBodyIsParked(body);
}

/* How a walker with a body waits at a unit in its way, before it slides round it (crowd-melee.md#the-clash). In
 * 1.29.2's clash of two blocks of 24 Footmen a blocked Footman stood, then walked one way round; Open Work Work's slid
 * round at once, a tick aside and the next back: 75 reversals where 1.29.2's made 35 (crowd-melee-all.j).
 * - At a standing unit it stands and asks for a new path, served from the shared budget (move_path_granted, which
 *   unit_changeangle_policy waits on), as 1.29.2's walker did at a paused Footman (path-requeue.j,
 *   unit-placement-cells.md#path-requests); served, the detour search round the standing bodies is due at once
 *   (move_idle_detour_steer). One request per MOVE_DETOUR_RETRY_MS: blocked again on its new way, it slides.
 *   A walker counts the window from its request, as 1.29.2's went round the end of a U of paused units
 *   (move-u-pocket.j); an attack from the detour search the request makes due.
 * - A chaser stands behind a walker going its way (headings less than 90 degrees apart) while that one moves and is
 *   not pinned: the Footman behind its block's front rank, which stops to fight, steps on as the rank does.
 * Zero-collision walkers keep #969's lanes. */
static bool move_wait_at_blocker(edict_t *self, edict_t const *b) {
    movement_t *m = self->movement;
    if (!b || !self->collision || !(b->svflags & SVF_MONSTER) || !self->goalentity) return false;
    if (move_body_travelling(b))
        return move_chasing(self) && b->movement && G_UnitIsMoving(b) &&
               b->movement->blocked_frames < MOVE_CLOSE_UP_PINNED &&
               cosf(angle_wrap(b->movement->heading - m->heading)) > 0 && move_chase_hold(self);
    if (m->path_request) return !move_path_granted(self) && move_chase_hold(self);
    /* The crowd standing on a walker's own point settles it instead (move_at_goal_crowd, #681).
     * Beyond MOVE_CROWD_REACH, hitting an ally already settled for the same destination also
     * settles via O(1) propagation rather than queuing detour A* storms (#2829). */
    if (!move_chasing(self) &&
        (Vector2_distance(&self->s.origin2, &self->goalentity->s.origin2) <= MOVE_CROWD_REACH ||
         (move_goal_is_waypoint(self->goalentity) &&
          S_MoveCrowdBodyMatchesGoal(self, b, &self->goalentity->s.origin2))))
        return false;
    /* Fix (#1828): a walker's request starts the window too. Only a detour search started it, and a walker following
     * its detour route (move_idle_detour_steer steers it here before it searches again) asked every tick and stood:
     * 2.4 s at the end unit of move-u-pocket.j's U, where 1.29.2's walked round it. An attack, chasing or
     * attack-moving, still asks again each tick until a search has run, as 1.29.2's blocks queued behind their
     * fighting fronts; with the walker's window the clash's Footmen paced behind them, 64 to 70 reversals against
     * 1.29.2's 35, and fewer joined the fight (crowd-melee-all.j). */
    bool const walker = !(self->currentmove && self->currentmove->proc == CAbilityAttack);
    if ((m->dynamic_retry_valid || (walker && m->dynamic_retry_time)) &&
        (uint32_t)(level.time - m->dynamic_retry_time) < MOVE_DETOUR_RETRY_MS)
        return false;
    S_MoveRequestPath(self);
    m->dynamic_retry_valid = false;
    if (walker) m->dynamic_retry_time = level.time;
    return move_chase_hold(self);
}

/* #969: look along the clear step's continuation. Equal-speed walkers used to stay exactly in line.
 * The follower changes lanes even at 64 apart, drifting by 12 to 16 degrees in 1.29.2's centred wave (the
 * lane over at twice the yield reach; it swung 27 to 45 degrees here). Only a walker of the current lane is
 * the one passed, and it stands only when the lane the follower moves into has traffic ahead or beside it:
 * counting the passed walker as traffic stood the 35 Shades 142 times on the way, 1.29.2's 56 times. */
static float move_yield_ahead(edict_t *self, vec2_t const *step, float angle) {
    float const reach = MOVE_YIELD_AHEAD + 2 * MOVE_ZERO_COLLISION_WALK;
    box2_t const box = { { step->x - reach, step->y - reach }, { step->x + reach, step->y + reach } };
    vec2_t const dir = { cosf(angle), sinf(angle) };
    edict_t *first = NULL;
    float const lane_width = 2 * MOVE_ZERO_COLLISION_WALK;
    float best = MIN(reach, Vector2_distance(step, &self->goalentity->s.origin2));
    int left = 0, right = 0;
    float side = 0;
    trymove_self = self;
    uint32_t const count = gi.BoxEdicts(&box, trymove_colliders, MAX_MOVE_COLLIDERS, filter_blockers);
    FOR_LOOP(i, count) {
        edict_t *b = trymove_colliders[i];
        if (b->s.player != self->s.player || !move_on_group_leg(b) || !b->goalentity || !move_cell_walker(b) ||
            !b->movement)
            continue;
        vec2_t const off = Vector2_sub(&b->s.origin2, step);
        float const ahead = Vector2_dot(&dir, &off);
        float const across = dir.x * off.y - dir.y * off.x;
        vec2_t const path = Vector2_sub(&b->goalentity->s.origin2, &b->s.origin2);
        if (Vector2_dot(&dir, &path) <= 0 || fabsf(across) >= lane_width + CM_PathCellWorldSize())
            continue;
        if (!CM_LineIsPathableForRadiusFlags(step, &b->s.origin2, self->collision, M_UnitStaticPathingFlags(self)))
            continue;
        if (across > MOVE_ZERO_COLLISION_WALK) left++;
        if (across < -MOVE_ZERO_COLLISION_WALK) right++;
        /* A pending neighbour still occupies the side a pass could use. */
        if (b->movement->path_request || b->movement->nav_state == MOVE_NAV_WAITING) continue;
        /* #1608. Once a side hop entered the next row, walkers still in
         * the old row pulled it sideways again. Count the nearest lane
         * for level-speed steering, keeping swept contact at full width. */
        if (fabsf(across) >= lane_width || S_MoveSeparateColumns(self, b)) continue;
        bool const level_speed = unit_current_speed(b) == unit_current_speed(self);
        if (level_speed && fabsf(across) >= CM_PathCellWorldSize() * 0.5f) continue;
        float const gap = level_speed ? ahead + unit_movedistance(self) : ahead;
        if (gap > 0 && gap <= best && unit_current_speed(b) <= unit_current_speed(self))
            first = b, best = gap, side = across;
    }
    if (!first) return angle;
    /* Sample the gap halfway through the tick. Testing the end alone starts a fast pass a tick early. */
    float const gain = unit_movedistance(self) - unit_movedistance(first);
    if (gain > 0)
        return best + gain * 0.5f <= MOVE_YIELD_AHEAD ? move_step_round(self, first, angle) : angle;
    float const turn = atan2f(CM_PathCellWorldSize(), 2 * MOVE_YIELD_AHEAD);
    float const lane = angle + (side > 0 ? -turn : turn);
    vec2_t const next = Vector2_mad(&self->s.origin2, unit_movedistance(self), &MAKE(vec2_t, cosf(lane), sinf(lane)));
    if (!move_is_valid(self, &next)) return angle;
    return (side > 0 ? right : left) > 0 ? move_step_round(self, first, lane) : lane;
}

/* Pick the heading the unit actually wants to move along this tick.  Generic
 * units retain speed-priority block-and-slide; resource workers use the
 * queue/pass-right policy above. */
static float unit_desired_heading(edict_t *self, float goal_angle, float dist,
                                  moveAvoidPolicy_t policy) {
    moveCollisionPolicy_t const collision_policy =
        (policy == MOVE_AVOID_STATIC_ONLY ||
         S_UnitStatusAbilityEvent(self, A_MOVE_COLLISION_QUERY, NULL)) ?
        MOVE_IGNORE_UNITS : MOVE_COLLIDE_UNITS;
    vec2_t const straight = Vector2_mad(&self->s.origin2, dist,
                                         &MAKE(vec2_t, cosf(goal_angle), sinf(goal_angle)));
    if (policy == MOVE_AVOID_RESOURCE_WORKER)
        return unit_worker_desired_heading(self, goal_angle, dist);
    if (move_is_valid_policy(self, &straight, collision_policy, true)) {
        if (self->goalentity && collision_policy == MOVE_COLLIDE_UNITS && move_on_group_leg(self) &&
            move_cell_walker(self))
            return move_yield_ahead(self, &straight, goal_angle);
        return goal_angle;
    }

    int max_rings = MOVE_SLIDE_RINGS;
    edict_t *const b = trymove_blocker;
    /* #969: behind a zero-collision ally walking the same way and no slower, close up on it along the line
     * (move_partial_step). A faster walker still steps round a slower one. Only an ally ahead, and not one pinned
     * for MOVE_CLOSE_UP_PINNED: packed up behind a leader stuck against the lane's edge at Wintermaul's first turn,
     * the followers filled its slide ring and the whole lane stood there for good.
     * At a pile release the walking radii can already overlap across neighbouring
     * cells. With separate goals slide apart there, as closing up cannot gain space. */
    vec2_t const fwd = { cosf(goal_angle), sinf(goal_angle) };
    vec2_t const along = b && b->goalentity ? Vector2_sub(&b->goalentity->s.origin2, &b->s.origin2) : (vec2_t){ 0 };
    vec2_t const ahead = b ? Vector2_sub(&b->s.origin2, &self->s.origin2) : (vec2_t){ 0 };
    /* #1608, ally-boxed-side.j X. At a perpendicular crossing one walker holds its line for
     * 0.15 s. Closing the gap with a partial step would force the other to slide off its line. */
    if (b && b->movement && b->s.player == self->s.player && move_cell_walker(self) && move_cell_walker(b) &&
        move_on_group_leg(self) && move_on_group_leg(b) && b->movement->yield_until <= level.time &&
        Vector2_dot(&fwd, &ahead) > 0 && Vector2_dot(&ahead, &along) < 0 &&
        fabsf(Vector2_dot(&fwd, &along)) < EPSILON * Vector2_len(&along)) {
        self->movement->yield_until = level.time + 5 * MOVE_TURN_STEP;
        return goal_angle;
    }
    if (b && move_cell_walker(self) && move_cell_walker(b) && move_on_group_leg(b) &&
        b->movement->blocked_frames < MOVE_CLOSE_UP_PINNED && unit_current_speed(b) >= unit_current_speed(self) &&
        Vector2_dot(&fwd, &along) > 0 && Vector2_dot(&fwd, &ahead) > 0 &&
        (self->movement->yield_until <= self->movement->leg_started ||
         Vector2_len(&ahead) >= move_walker_radius(self) + move_walker_radius(b) ||
         Vector2_distance(&self->goalentity->s.origin2, &b->goalentity->s.origin2) <= EPSILON))
        return goal_angle;
    if (move_leg_queue(self, b, goal_angle))
        return goal_angle;
    if (policy == MOVE_AVOID_GENERIC && collision_policy == MOVE_COLLIDE_UNITS && move_wait_at_blocker(self, b))
        return self->facing;
    /* A walker standing aside for this one (move_step_round) is passed as a standing unit is, not waited behind. */
    if (b && (unit_is_walking(self) || S_AttackMoveWalking(self)) &&
        (unit_is_walking(b) || S_AttackMoveWalking(b)) && !(b->movement && b->movement->yield_until > level.time) &&
        unit_current_speed(self) > unit_current_speed(b)) {
        max_rings = MOVE_SLIDE_RINGS_YIELD;
    }
    int const wide = max_rings == MOVE_SLIDE_RINGS ? MOVE_SLIDE_RINGS * 2 : max_rings;
    float const turned = angle_wrap(self->facing - goal_angle);
    int const facing = fabsf(turned) < MOVE_SIDE_DEADZONE ? 0 : turned > 0.0f ? 1 : -1;
    int const away = move_crossing_side(self, b, goal_angle);
    routeSlide_t slide = { .ent = self, .angle = goal_angle, .dist = dist, .rings = wide,
        .side = away ? away : facing, .valid = collision_policy == MOVE_IGNORE_UNITS ? move_static_is_valid : move_is_valid };
    /* Keep the side the unit is already turned to. The search used to start over each tick with +15, -15,
     * +30, ...: against a line of standing allies the left fan was blocked to +90 while -90 (back and to
     * the right) was free, and from there the left was free again, so the walker stepped left, right, left
     * instead of going round, and its constant motion kept the stall counter (and the detour round idle
     * bodies) from ever starting. Its facing is where the last tick's avoidance sent it, so search that
     * side through the whole half turn first and change sides only when that half is boxed in.
     * The search on that side starts one ring nearer the goal than the facing: taking the smallest free
     * deflection each tick swung a walker along a staggered column between 60 and 120 degrees every tick,
     * as each step took it away from the bodies and the next one back. Easing back a ring a tick follows
     * the column instead; the straight step above still wins the moment it is free. The side stops one
     * ring short of straight back: that step only undoes the last one, the straight step is free again
     * from there, and a walker whose facing lagged the 180-degree swings rocked back and forth on its side
     * for good; straight back is left to the search on both sides below. */
    if (slide.side) {
        int const last = MIN(wide, MOVE_SLIDE_RINGS * 2 - 1);
        /* A walker crossing on the facing's side turns the search to the other side, from straight ahead (#686). */
        int const held = slide.side != facing ? 0 : MIN(MAX((int)(fabsf(turned) / MOVE_SLIDE_STEP + 0.5f) - 2, 0), last - 1);
        slide.angle = goal_angle + slide.side * held * MOVE_SLIDE_STEP;
        slide.rings = last - held;
        float const angle = CM_SlideRoute(&slide);
        if (angle != slide.angle)
            return move_step_round(self, b, angle);
        slide.angle = goal_angle;
        slide.side = 0;
    }
    slide.rings = max_rings;
    float angle = CM_SlideRoute(&slide);
    /* No forward or side step clears the crowd/contact ring: try the
     * bounded backward detour (up to 180 degrees) so a wedged unit can
     * leave the pocket instead of standing in the walk cycle.  A faster
     * unit holding its line against a slower one keeps the narrow yield
     * search: swinging wide there would break the speed-priority give-way
     * contract, so it waits instead. */
    if (angle == goal_angle && wide != max_rings) {
        slide.rings = wide;
        angle = CM_SlideRoute(&slide);
    }
    return angle == goal_angle ? angle : move_step_round(self, b, angle);
}

/* A standing scan hands its reaction time to the new chase leg. Later ticks get a full step. */
static bool move_idle_start(edict_t *self) {
    uint32_t const start = self->movement->leg_started;
    return start && level.time - S_NextMoveUpdate(start) < FRAMETIME && move_chasing(self) && !self->orders->attack_ordered &&
        !self->orders->attackmove_waypoint && start == self->orders->react_end && self->unitinfo.TurnSpeed > 0;
}

static void unit_apply_heading(edict_t *self, vec2_t const *dir, moveAvoidPolicy_t policy) {
    float const dirlen = Vector2_len(dir);
    if (dirlen <= 0.001f)
        return;  /* no meaningful heading this tick: hold current facing */

    /* Local avoidance resolves into ONE heading; the facing turns toward it and
     * the move step (unit_moveindirection) follows it, keeping facing and motion
     * aligned (no second, disagreeing search). */
    /* A previously pending field becomes actionable only when a real
     * direction was selected. Do not leave WAITING set after a successful
     * shared-field lookup; the translation gate consumes that distinction. */
    if (self->movement->nav_state == MOVE_NAV_WAITING ||
        self->movement->nav_state == MOVE_NAV_BLOCKED_RETRY)
        self->movement->nav_state = MOVE_NAV_MOVING;
    float const goal_angle = atan2f(dir->y, dir->x);
    float const desired = unit_desired_heading(self, goal_angle,
                                                unit_movedistance(self), policy);
    self->movement->heading = desired;
    uint32_t const from = move_timed_point(self) || move_idle_start(self) ? self->movement->leg_started : 0;
    unit_turn_toward(self, desired, move_turn_count(from));
}

static bool move_displacement_steer(edict_t *self, moveAvoidPolicy_t policy) {
    vec2_t dir;

    if (!self || !self->movement || !self->movement->displacement_active) return false;
    if (move_displacement_reached(self)) return false;
    dir = Vector2_sub(&self->movement->displacement_target, &self->s.origin2);
    self->movement->flow_direct = true;
    unit_apply_heading(self, &dir, policy);
    return true;
}

static void unit_changeangle_towards_point_policy(edict_t *self, vec2_t const *point,
                                                   moveAvoidPolicy_t policy) {
    if (!self || !point || (self->aiflags & AI_IMMOBILE)) return;
    G_BeginMovement(self);
    vec2_t dir;
    if (move_displacement_steer(self, policy)) return;
    if (move_steer_egress(self)) return;
    self->movement->heading = self->facing;
    self->movement->flow_goal_reached = false;
    /* Fix (#1871): a worker's walk to its tree goes round standing units as a move does: 1.29.2's Wisp ordered to
     * harvest past four idle Wisps took the same way round them as one ordered to move (wisp-tree-route.j). Ours
     * steered straight at the approach point and slid through the gap between them. The detour aims at the tree
     * itself, which stays put while the worker's approach point turns with its bearing. */
    if (policy == MOVE_AVOID_RESOURCE_WORKER && self->goalentity &&
        move_idle_detour_steer(self, &self->goalentity->s.origin2, self->collision, M_UnitStaticPathingFlags(self), policy))
        return;
    self->movement->flow_generation = 0;
    self->movement->flow_unreachable = false;
    self->movement->flow_direct = true;
    move_local_route_clear(self);
    dir = Vector2_sub(point, &self->s.origin2);
    unit_apply_heading(self, &dir, policy);
}

/* A WC3 mover keeps a complete sequence of turns. The generic bounded A*
 * owns only the search; movement owns task identity, progress and invalidation.
 * Keep path.waypoint as a compatibility view (some movement tests inspect it).
 * No pointers or search-generation handles from this state are serialized. */
static void move_local_route_clear(edict_t *self) {
    if (!self || !self->movement) return;
    self->movement->local_route.valid = false;
    self->movement->local_route.dynamic_detour = false;
    self->movement->path.valid = false;
}

static bool move_local_route_matches(edict_t *self, vec2_t const *target,
                                      float radius, uint8_t flags) {
    wc3LocalRoute_t const *route = &self->movement->local_route;
    edict_t const *goal = self->goalentity;
    return route->valid && route->goal == goal &&
        route->goal_spawn_time == (goal ? goal->spawn_time : 0) &&
        route->map_revision == CM_GetPathRevision() &&
        route->blocked_flags == flags &&
        fabsf(route->radius - radius) < 0.01f &&
        /* Moving targets need a new path after changing grid neighbourhood;
         * sub-cell movement should not rebuild A* every frame. */
        Vector2_distance(&route->requested_goal, target) <
            MAX(1.0f, CM_PathCellWorldSize() * 0.5f);
}

static bool move_local_route_direction(edict_t *self, vec2_t const *target,
                                        float radius, uint8_t flags, vec2_t *dir) {
    wc3LocalRoute_t *route = &self->movement->local_route;
    if (!move_local_route_matches(self, target, radius, flags)) {
        move_local_route_clear(self);
        return false;
    }
    /* Do not advance on facing changes or slide attempts: only actual unit
     * position within the current waypoint's reach can advance the cursor. */
    while (route->cursor < route->count &&
           Vector2_distance(&self->s.origin2, &route->points[route->cursor]) <=
               MIN(8.0f, CM_PathCellWorldSize() * 0.25f))
        route->cursor++;
    if (route->cursor >= route->count ||
        !CM_LineIsPathableForRadiusFlags(&self->s.origin2,
             &route->points[route->cursor], radius, flags)) {
        move_local_route_clear(self);
        return false;
    }
    self->movement->path.waypoint = route->points[route->cursor];
    self->movement->path.target = *target;
    self->movement->path.radius = radius;
    self->movement->path.valid = true;
    self->movement->nav_state = route->status == CM_ROUTE_PARTIAL ?
        MOVE_NAV_PARTIAL : MOVE_NAV_MOVING;
    *dir = Vector2_sub(&route->points[route->cursor], &self->s.origin2);
    return Vector2_len(dir) > 0.001f;
}

/* Keep the search result for steering. The path service can use its
 * first turn to price a blocked walk before the unit gets to move. */
static bool move_search_route(edict_t *self, vec2_t const *target, float radius, vec2_t const *end) {
    wc3LocalRoute_t *route = &self->movement->local_route;
    cmRoutePath_t result;
    uint8_t const flags = M_UnitStaticPathingFlags(self);
    /* A cell walker's long route needs the field's equal-cost straight step to keep its column (#1430). */
    pathAccelParams_t const params = { .from = &self->s.origin2, .target = end, .radius = radius,
                                       .blocked_flags = flags, .detour = end != target && !move_cell_walker(self) };
    if (!CM_FindBoundedPath(&params, route->points, WC3_LOCAL_ROUTE_CAPACITY, &result) ||
        result.status == CM_ROUTE_NONE || !result.count) return false;
    if (end != target) {
        /* An incomplete prefix can lead into a dead end (#1119). Check the final leg even when all
         * slots hold turns (#2732). Direct steering takes over as soon as the goal comes into sight. */
        if (result.status != CM_ROUTE_COMPLETE ||
            !CM_LineIsPathableForRadiusFlags(&result.endpoint, target, radius, flags)) return false;
        if (result.count < WC3_LOCAL_ROUTE_CAPACITY) route->points[result.count++] = *target;
        result.navigation_goal = *target;
    }
    route->requested_goal = *target;
    route->navigation_goal = result.navigation_goal;
    route->goal = self->goalentity;
    route->goal_spawn_time = self->goalentity ? self->goalentity->spawn_time : 0;
    route->map_revision = result.map_revision;
    route->radius = radius;
    route->blocked_flags = flags;
    route->count = (uint8_t)result.count;
    route->cursor = 0;
    route->status = result.status; /* PARTIAL is movement progress, never arrival */
    route->valid = true;
    return true;
}

static bool unit_accel_direction_to_point(edict_t *self, vec2_t const *target, float radius, vec2_t *dir) {
    if (!self || !self->movement || !target || !dir) return false;
    uint8_t const flags = M_UnitStaticPathingFlags(self);
    if (move_local_route_direction(self, target, radius, flags, dir)) return true;
    if (!move_search_route(self, target, radius, target)) return false;
    return move_local_route_direction(self, target, radius, flags, dir);
}

static bool unit_accel_direction(edict_t *self, float radius, vec2_t *dir) {
    return unit_accel_direction_to_point(self, &self->goalentity->s.origin2,
                                         radius, dir);
}

void unit_changeangle_towards_point(edict_t *self, vec2_t const *point) {
    unit_changeangle_towards_point_policy(self, point, MOVE_AVOID_GENERIC);
}

void unit_changeangle_towards_point_worker(edict_t *self, vec2_t const *point) {
    unit_changeangle_towards_point_policy(self, point, MOVE_AVOID_RESOURCE_WORKER);
}

bool unit_changeangle_towards_point_ignore_units(edict_t *self, vec2_t const *point) {
    if (!self || !point || (self->aiflags & AI_IMMOBILE)) return false;
    G_BeginMovement(self);
    vec2_t dir;

    self->movement->heading = self->facing;
    self->movement->flow_generation = 0;
    self->movement->flow_goal_reached = false;
    self->movement->flow_unreachable = false;
    self->movement->flow_direct = false;

    /* Resource-return behaviors keep the building as their authoritative goal,
     * but navigation may target a worker-relative footprint edge.  Prefer that
     * exact point when it is directly reachable; otherwise use the same
     * collision-sized mover-owned A* accelerator used while shared fields are
     * pending.  Live units remain ignored by the steering/move policy. */
    if (CM_LineIsPathableForRadiusFlags(&self->s.origin2, point, self->collision, M_UnitStaticPathingFlags(self))) {
        move_local_route_clear(self);
        self->movement->flow_direct = true;
        dir = Vector2_sub(point, &self->s.origin2);
    } else if (!unit_accel_direction_to_point(self, point, self->collision, &dir)) {
        return false;
    }

    unit_apply_heading(self, &dir, MOVE_AVOID_STATIC_ONLY);
    return true;
}

/* Local detour constraints. Standing walkers can also exclude a half-open
 * box of mover positions, shared by the direct test and bounded search. */
/* Expand the held square by the mover's cells on the opposite side of its anchor.
 * Two cells extend west and south (#1871), three extend both ways (#2259). */
static void move_idle_cells(moveIdleSnapshot_t *snapshot, edict_t const *body, vec2_t const *start) {
    if (G_BlocksByFootprint(body) || !(body->svflags & SVF_MONSTER) || M_UnitMoveDisabled(body) ||
        (body->runtime.flags & UNIT_BALANCE_GHOST_INVISIBLE) || G_ActorHasSkill(body, "Aloc"))
        return;
    box2_t box = G_FootprintBox(&body->s.origin2, body->collision);
    float const cell = CM_PathCellWorldSize();
    /* A crossing worker holds the sweep into its next cell. Without it
     * the first path can cut through the lane it is about to enter. */
    if (move_body_travelling(body) && body->goalentity) {
        vec2_t const dir = Vector2_sub(&body->goalentity->s.origin2, &body->s.origin2);
        vec2_t const next = Vector2_mad(&body->s.origin2, cell / MAX(cell, Vector2_len(&dir)), &dir);
        box2_t const b = G_FootprintBox(&next, body->collision);
        box.min.x = MIN(box.min.x, b.min.x);
        box.min.y = MIN(box.min.y, b.min.y);
        box.max.x = MAX(box.max.x, b.max.x);
        box.max.y = MAX(box.max.y, b.max.y);
    }
    float const low = (snapshot->width - 1) / 2 * cell;
    float const high = snapshot->width / 2 * cell;
    box.min.x -= low;
    box.min.y -= low;
    box.max.x += high;
    box.max.y += high;
    if (!Box2_containsPoint(&box, start))
        snapshot->cells[snapshot->boxes++] = box;
}

/* #1680, #1871. Two resource approaches can meet at the edge of their
 * starting squares. Same-stream workers keep their own queue/pass policy. */
static bool move_worker_crossing(edict_t *self, edict_t *body, vec2_t const *delta) {
    if (!body->goalentity || !body->movement || !body->orders || !body->orders->resource_goal ||
        body->s.player != self->s.player || unit_is_flying(body) || G_UnitHasFlag(body, UNIT_FLAG_NO_PATHING) ||
        (body->runtime.flags & UNIT_BALANCE_GHOST_INVISIBLE) || G_ActorHasSkill(body, "Aloc")) return false;
    vec2_t const dir = Vector2_sub(&body->goalentity->s.origin2, &body->s.origin2);
    vec2_t const gap = Vector2_sub(&body->s.origin2, &self->s.origin2);
    float const reach = CM_PathCellWorldSize() + self->collision + body->collision;
    return fabsf(gap.x) <= reach && fabsf(gap.y) <= reach &&
        Vector2_dot(delta, &dir) < 0 && Vector2_dot(&gap, delta) > 0 && Vector2_dot(&gap, &dir) < 0;
}

/* goal, the body at the line's end, is left out: the walker steps up to it, never round it. */
static void move_idle_snapshot(edict_t *self, edict_t const *goal, vec2_t const *target, float radius,
                               moveIdleSnapshot_t *snapshot) {
    float const reach = MOVE_DETOUR_REACH_CELLS * CM_PathCellWorldSize();
    /* Fix (#1307): half the reach on each side of the line, not 64: the narrower box held only the five units of a
     * wall straight ahead, so the search went round those into the rest of the wall. */
    float const padding = radius + reach * 0.5f;
    vec2_t delta = Vector2_sub(target, &self->s.origin2);
    float const dist = Vector2_len(&delta);
    vec2_t const end = dist > reach ?
        Vector2_mad(&self->s.origin2, reach / dist, &delta) : *target;
    box2_t const box = {
        { MIN(self->s.origin2.x, end.x) - padding, MIN(self->s.origin2.y, end.y) - padding },
        { MAX(self->s.origin2.x, end.x) + padding, MAX(self->s.origin2.y, end.y) + padding }
    };
    snapshot->count = snapshot->boxes = 0;
    snapshot->crossing = NULL;
    snapshot->indexed = false;
    snapshot->width = CM_FootprintCells(radius);
    /* #1775: a chaser using only circles cuts through the corner of a standing Hero's square. */
    bool const carrier = G_PawnItemOrderActive(self);
    bool const walk = move_is_active_order_walk(self) || move_chasing(self) || (goal && goal->targtype == TARG_TREE);
    bool const cells = !unit_is_flying(self) && ((walk && snapshot->width == 2) || carrier);
    trymove_self = self;
    uint32_t const count = gi.BoxEdicts(&box, trymove_colliders,
                                        MAX_MOVE_COLLIDERS, filter_blockers);
    FOR_LOOP(i, count) {
        edict_t *body = trymove_colliders[i];
        if (!body->inuse || (body->s.renderfx & RF_HIDDEN) ||
            (!(body->svflags & SVF_MONSTER) && !G_UnitIsStructure(body)) ||
            M_IsDead(body) || body == goal)
            continue;
        bool const moving = move_body_travelling(body);
        /* A seller ahead can stop across the handoff line. Recheck when it settles
         * instead of caching a clear lane for the entire approach (#2259). */
        bool const ahead = moving && carrier && body->goalentity == goal && G_PawnItemOrderActive(body) &&
            Vector2_distance(&body->s.origin2, target) < dist &&
            point_segment_distance(&self->s.origin2, target, &body->s.origin2) < radius + body->collision;
        if (moving && !ahead && (!cells || !goal || goal->targtype != TARG_TREE || !move_worker_crossing(self, body, &delta)))
            continue;
        float const separation = radius + body->collision;
        /* Already overlapping bodies are resolved by move-time separation;
         * a local cell veto must not trap the mover inside its start node. */
        if (Vector2_distance(&self->s.origin2, &body->s.origin2) < separation)
            continue;
        if (snapshot->count == MOVE_LOCAL_IDLE_BLOCKERS) break;
        if (moving && (!snapshot->crossing || Vector2_distance(&self->s.origin2, &body->s.origin2) <
            Vector2_distance(&self->s.origin2, &snapshot->crossing->s.origin2))) snapshot->crossing = body;
        if (ahead) continue;
        uint32_t const at = snapshot->count++;
        snapshot->positions[at] = body->s.origin2;
        snapshot->radii[at] = separation;
        if (cells) move_idle_cells(snapshot, body, &self->s.origin2);
    }
}

static bool move_idle_segment_blocked(vec2_t const *start, vec2_t const *goal,
                                      moveIdleSnapshot_t const *snapshot) {
    line3_t const line = { { start->x, start->y, 0 }, { goal->x, goal->y, 0 } };
    FOR_LOOP(i, snapshot->boxes) {
        box2_t const b = snapshot->cells[i];
        /* Line3 includes both edges. A path on the upper edge is free. */
        vec3_t const max = { nextafterf(b.max.x, b.min.x), nextafterf(b.max.y, b.min.y), 1 };
        box3_t const box = { { b.min.x, b.min.y, -1 }, max };
        if (Line3_intersect_box3(&line, &box, NULL)) return true;
    }
    FOR_LOOP(i, snapshot->count) {
        if (point_segment_distance(start, goal, &snapshot->positions[i]) < snapshot->radii[i])
            return true;
    }
    return false;
}

/* Whether standing bodies (fighters, idle units, structures) shut this walker's straight way to the enemy, the
 * enemy itself left out: a chase stalled behind such a crowd turns to an enemy whose way is open (crowd-melee.md). */
bool M_ChaseCrowded(edict_t *self, edict_t *enemy) {
    moveIdleSnapshot_t snapshot;
    move_idle_snapshot(self, enemy, &enemy->s.origin2, self->collision, &snapshot);
    return move_idle_segment_blocked(&self->s.origin2, &enemy->s.origin2, &snapshot);
}

static bool move_pile_blocker(edict_t const *other) {
    return other != trymove_self && (other->svflags & SVF_MONSTER) && !IS_HOLLOW(other) &&
        !G_BlocksByFootprint(other) && M_UnitsShareCollisionDomain(other, trymove_self) &&
        !(other->runtime.flags & (UNIT_BALANCE_GHOST_VISIBLE | UNIT_BALANCE_GHOST_INVISIBLE)) &&
        !G_ActorHasSkill(other, "Aloc");
}

/* Include the placement squares' overhang beyond the linked collision circles
 * (G_CanRepositionUnitAt) and one cell for the proposed translation. */
static uint32_t move_pile_neighbours(edict_t *self) {
    float const reach = self->collision + 4 * CM_PathCellWorldSize();
    vec2_t const p = self->s.origin2;
    box2_t const area = { { p.x - reach, p.y - reach }, { p.x + reach, p.y + reach } };
    trymove_self = self;
    return gi.BoxEdicts(&area, trymove_colliders, MAX_MOVE_COLLIDERS, move_pile_blocker);
}

/* #2024. Test the next diagonal cell on departure and the whole square when
 * turning back into the lane. Workers on the same resource route pass through. */
bool S_MoveWorkerCrossing(edict_t *self, vec2_t const *goal) {
    vec2_t const p = self->s.origin2, dir = Vector2_sub(goal, &p);
    float const width = CM_FootprintCells(self->collision) * CM_PathCellWorldSize();
    float const look = self->movement->worker_avoid_active ? width : CM_PathCellWorldSize();
    if (MIN(fabsf(dir.x), fabsf(dir.y)) < look) return false;
    vec2_t const end = { p.x + copysignf(look, dir.x), p.y + copysignf(look, dir.y) };
    box2_t const want = G_FootprintBox(&end, self->collision);
    box2_t const area = { { end.x - width, end.y - width }, { end.x + width, end.y + width } };
    trymove_self = self;
    uint32_t const n = gi.BoxEdicts(&area, trymove_colliders, MAX_MOVE_COLLIDERS, move_pile_blocker);
    FOR_LOOP(i, n) {
        edict_t const *b = trymove_colliders[i];
        if (!move_body_travelling(b) || !b->movement || b->movement->blocked_frames >= MOVE_CLOSE_UP_PINNED ||
            b->currentmove->proc == self->currentmove->proc || b->movement->worker_avoid_active) continue;
        box2_t const held = G_FootprintBox(&b->s.origin2, b->collision);
        if (Box2_intersects(&want, &held)) return true;
    }
    return false;
}

/* On the first update inside PropWindow the walker has turned once
 * more. It then heads for the neighbour's centre. At speed 350 a right
 * angle gives offsets (3,9), (2,20) in the 30 ms reads of the north hop. */
static vec2_t move_hop_target(edict_t const *unit, vec2_t side, float update, float travel) {
    float const cell = CM_PathCellWorldSize();
    float const diff = angle_wrap(atan2f(side.y, side.x) - unit->facing);
    float const rate = unit->unitinfo.TurnSpeed;
    if (rate <= 0 || fabsf(diff) <= unit->unitinfo.PropWindow)
        return Vector2_mad(&unit->s.origin2, travel, &side);
    float const steps = ceilf((fabsf(diff) - unit->unitinfo.PropWindow) / rate) + 1;
    float const first = unit->facing + copysignf(MIN(fabsf(diff), steps * rate), diff);
    vec2_t const at = Vector2_mad(&unit->s.origin2, update, &MAKE(vec2_t, cosf(first), sinf(first)));
    vec2_t const next = Vector2_mad(&unit->s.origin2, cell, &side);
    box2_t const box = G_FootprintBox(&next, 0);
    vec2_t const center = Box2_center(&box);
    vec2_t dir = Vector2_sub(&center, &at);
    Vector2_normalize(&dir);
    return Vector2_mad(&at, travel - update, &dir);
}

/* #1608. Check the four translations of the placement square together, before anyone
 * takes this tick's step. Overlapping placements have no square to release. */
static bool move_boxed_start(edict_t *self) {
    if (!self->goalentity || !self->goalentity->route || move_displacement_active(self) ||
        self->movement->group_move_id || self->movement->dynamic_retry_time || unit_is_flying(self) ||
        G_UnitHasFlag(self, UNIT_FLAG_NO_PATHING) || G_ActorHasSkill(self, "Aloc") ||
        (self->runtime.flags & (UNIT_BALANCE_GHOST_VISIBLE | UNIT_BALANCE_GHOST_INVISIBLE)) ||
        S_UnitStatusAbilityEvent(self, A_MOVE_COLLISION_QUERY, NULL)) return false;
    box2_t const home = G_FootprintBox(&self->s.origin2, self->collision);
    vec2_t const p = self->s.origin2;
    uint32_t const n = move_pile_neighbours(self);
    if (n < 2) return false;
    bool east = false, west = false, north = false, south = false, walking = false, queued = false;
    vec2_t const goal = Vector2_sub(&self->goalentity->s.origin2, &p);
    FOR_LOOP(i, n) {
        edict_t const *other = trymove_colliders[i];
        box2_t const b = G_FootprintBox(&other->s.origin2, other->collision);
        if (Box2_intersects(&home, &b)) return false;
        if (b.min.y < home.max.y && b.max.y > home.min.y &&
            (b.min.x == home.max.x || b.max.x == home.min.x)) {
            east |= b.min.x == home.max.x;
            west |= b.max.x == home.min.x;
        } else if (b.min.x < home.max.x && b.max.x > home.min.x &&
                   (b.min.y == home.max.y || b.max.y == home.min.y)) {
            north |= b.min.y == home.max.y;
            south |= b.max.y == home.min.y;
        } else continue;
        /* #1608. The same side is held whether the orders share a point
         * or spread out. The destination only chooses among free sides. */
        if (move_is_active_order_walk(other) && other->goalentity &&
            other->movement && other->movement->blocked_frames < MOVE_CLOSE_UP_PINNED) {
            vec2_t const delta = Vector2_sub(&other->s.origin2, &p);
            /* A spaced block can round to adjacent squares without
             * being packed. Keep the normal walk across a real gap. */
            float const width = (home.max.x - home.min.x + b.max.x - b.min.x) * 0.5f;
            walking |= Vector2_len(&delta) <= width;
            if (other->movement->yield_until > other->movement->leg_started && Vector2_dot(&delta, &goal) > 0)
                queued = true;
        }
    }
    if (!walking || east + west + north + south < 2) return false;
    bool const held[] = { east, west, north, south };
    static vec2_t const side[] = { {1, 0}, {-1, 0}, {0, 1}, {0, -1} };
    int pick = -1;
    float best = -FLT_MAX;
    FOR_LOOP(i, 4) {
        float const dot = Vector2_dot(&side[i], &goal);
        if (held[i] || dot <= best) continue;
        best = dot;
        pick = i;
    }
    if (pick < 0) {
        /* #1608. Four movement updates was the common held-square wait in both
         * footprint classes. Six updates also fell in the same server tick. */
        self->movement->yield_until = level.time + 4 * MOVE_TURN_STEP;
        return true;
    }
    /* #1608. The boxed centre turns toward its goal while the row ahead
     * clears. A rear opening alone does not send it back through the pile. */
    if (best < 0 && queued && self->movement->yield_until > self->movement->leg_started) return true;
    if (best < MAX(fabsf(goal.x), fabsf(goal.y))) {
        float const update = unit_current_speed(self) * MOVE_TURN_STEP / 1000.0f;
        if (update <= 0) return false;
        /* The first complete movement update across half a cell, 18 at speed 200. */
        float const travel = ceilf(CM_PathCellWorldSize() * 0.5f / update) * update;
        vec2_t const target = move_hop_target(self, side[pick], update, travel);
        if (!G_CanRepositionUnitAt(self, &target) ||
            !CM_LineIsPathableForRadiusFlags(&p, &target, self->collision, M_UnitStaticPathingFlags(self))) return false;
        move_departure[self->s.number].request = self->movement->path_request;
        move_departure[self->s.number].step = Vector2_sub(&target, &p);
        level.paths.left--;
        return true;
    }
    return false;
}

/* Use the first verified turn of a detour for both work and steering.
 * The clear leg beyond a wall can put the goal outside the search box. */
static void move_grant_path(edict_t *unit) {
    if (move_is_active_order_walk(unit) && unit->goalentity && unit->goalentity->route &&
        !unit->movement->local_route.valid && !unit->movement->dynamic_retry_time &&
        !unit_is_flying(unit) && !G_UnitHasFlag(unit, UNIT_FLAG_NO_PATHING)) {
        vec2_t const *goal = &unit->goalentity->s.origin2;
        vec2_t end;
        uint8_t const flags = M_UnitStaticPathingFlags(unit);
        if (!CM_TracePathableLine(goal, &unit->s.origin2, unit->collision, flags, &end) &&
            Vector2_distance(&end, goal) > EPSILON)
            move_search_route(unit, goal, unit->collision, &end);
    }
    S_MoveChargePath(unit);
}

static bool move_departure_held(edict_t *self);
static bool move_ensure_goal(edict_t *ent);

static void move_serve_paths(void) {
    static edict_t *wait[MAX_ENTITIES];
    uint32_t const t = level.time + MOVE_TURN_EPOCH;
    uint32_t n = 0;
    if (level.paths.served == level.time + 1) return;
    level.paths.served = level.time + 1;
    FOR_LOOP(i, globals.num_edicts) {
        edict_t *ent = &g_edicts[i];
        if (!ent->inuse || !ent->movement || G_IsDeferredFree(ent)) continue;
        move_departure[i].request = 0;
        if (move_is_active_order_walk(ent) && !move_ensure_goal(ent)) continue;
        if (ent->movement->path_request) wait[n++] = ent;
        /* Look at the whole row before the first walker moves. Otherwise
         * a row ordered front to back can vacate every square in one tick. */
        if (ent->movement->nav_state == MOVE_NAV_SIDE_HOP && ent->goalentity)
            move_departure[i].held = move_departure_held(ent);
    }
    S_MoveBeginPathService(wait, n, t);
    for (uint32_t i = 0; i < n && level.paths.left; i++) {
        if (!S_MovePathReady(wait[i], t)) break;
        if (move_is_active_order_walk(wait[i]) &&
            (wait[i]->movement->yield_until > level.time || move_boxed_start(wait[i]))) continue;
        move_grant_path(wait[i]);
    }
}

/* #1608. After stepping out, wait for the next square along the route.
 * The walking circles can already be clear while the squares still touch.
 * A pinned walker needs ordinary steering around it. */
static bool move_departure_held(edict_t *self) {
    vec2_t const goal = Vector2_sub(&self->goalentity->s.origin2, &self->s.origin2);
    vec2_t step = self->s.origin2;
    float const cell = CM_PathCellWorldSize();
    if (fabsf(goal.x) > fabsf(goal.y)) step.x += copysignf(cell, goal.x);
    else step.y += copysignf(cell, goal.y);
    box2_t const next = G_FootprintBox(&step, self->collision);
    uint32_t const n = move_pile_neighbours(self);
    FOR_LOOP(i, n) {
        edict_t *b = trymove_colliders[i];
        if (!move_on_group_leg(b) || !b->movement || !b->goalentity ||
            b->movement->blocked_frames >= MOVE_CLOSE_UP_PINNED) continue;
        box2_t const held = G_FootprintBox(&b->s.origin2, b->collision);
        vec2_t const along = Vector2_sub(&b->goalentity->s.origin2, &b->s.origin2);
        if (Vector2_dot(&along, &goal) <= 0 || !Box2_intersects(&next, &held)) continue;
        /* A two-cell hop can catch a corner of the walker being passed.
         * A follower directly behind it waits without stopping the leader. */
        if ((next.min.x != held.min.x && next.min.y != held.min.y) && b->s.player == self->s.player)
            move_ask_yield(self, b);
        return true;
    }
    return false;
}

/* A second blocked look keeps the hop's heading. Stop on the first
 * movement update inside the next cell and test the forward row anew. */
static bool move_continue_hop(edict_t *ent) {
    float const angle = ent->movement->heading;
    vec2_t const dir = { cosf(angle), sinf(angle) };
    float const cell = CM_PathCellWorldSize();
    float const update = unit_current_speed(ent) * MOVE_TURN_STEP / 1000.0f;
    float const distance = unit_movedistance(ent);
    if (update <= 0 || distance <= 0) return false;
    vec2_t const p = ent->s.origin2;
    float const pos = fabsf(dir.x) > fabsf(dir.y) ? p.x : p.y;
    float const offset = pos - floorf(pos / cell) * cell;
    float const gap = (CM_FootprintCells(ent->collision) - 1) * cell + (dir.x + dir.y > 0 ? cell - offset : offset);
    float const travel = MAX(1, ceilf(gap / update)) * update;
    vec2_t const target = move_hop_target(ent, dir, update, travel);
    vec2_t const hop = Vector2_sub(&target, &p);
    if (!G_CanRepositionUnitAt(ent, &target)) return false;
    unit_apply_heading(ent, &hop, MOVE_AVOID_STATIC_ONLY);
    move_step_share(ent, MIN(1.0f, Vector2_len(&hop) / distance));
    ent->movement->heading = angle;
    if (Vector2_distance(&ent->s.origin2, &p) >= Vector2_len(&hop) - EPSILON) ent->movement->yield_until = 0;
    return true;
}

/* A rear opening gets the walker out of the pile, but its own vacated
 * cell is no way round the walker ahead. Turn along the free edge. */
static bool move_round_rear(edict_t *ent) {
    float const angle = ent->movement->heading;
    vec2_t const dir = { roundf(cosf(angle)), roundf(sinf(angle)) };
    vec2_t const goal = Vector2_sub(&ent->goalentity->s.origin2, &ent->s.origin2);
    float const cell = CM_PathCellWorldSize();
    float const across = dir.x * goal.y - dir.y * goal.x;
    if (fabsf(Vector2_dot(&dir, &goal)) < fabsf(across)) {
        /* Along the side, a walker just ahead in the next lane would
         * cut off the turn. Continue beside its square until clear. */
        vec2_t const fwd = across > 0 ? MAKE(vec2_t, -dir.y, dir.x) : MAKE(vec2_t, dir.y, -dir.x);
        vec2_t const next = Vector2_mad(&ent->s.origin2, cell, &fwd);
        vec2_t const corner = Vector2_mad(&next, cell, &dir);
        if (move_departure[ent->s.number].held || G_CanRepositionUnitAt(ent, &corner)) return false;
        if (fabsf(sinf(angle) * cosf(angle)) < EPSILON) return false;
        return move_continue_hop(ent);
    }
    if (Vector2_dot(&dir, &goal) >= 0) return false;
    vec2_t const ahead = Vector2_mad(&ent->s.origin2, -2 * cell, &dir);
    if (G_CanRepositionUnitAt(ent, &ahead)) return false;
    FOR_LOOP(i, 2) {
        vec2_t const side = i ? MAKE(vec2_t, -dir.y, dir.x) : MAKE(vec2_t, dir.y, -dir.x);
        vec2_t const target = Vector2_mad(&ent->s.origin2, cell, &side);
        if (!G_CanRepositionUnitAt(ent, &target)) continue;
        box2_t const box = G_FootprintBox(&target, 0);
        vec2_t const center = Box2_center(&box);
        vec2_t const turn = Vector2_sub(&center, &ent->s.origin2);
        unit_apply_heading(ent, &turn, MOVE_AVOID_STATIC_ONLY);
        unit_moveindirection(ent);
        return true;
    }
    return false;
}

static bool move_open_column(edict_t *ent, vec2_t const *goal, vec2_t *dir) {
    return !ent->movement->local_route.valid && move_on_group_leg(ent) && ent->goalentity &&
        ent->goalentity->route && !ent->movement->group_move_id && move_cell_walker(ent) &&
        !unit_is_flying(ent) && S_MoveColumnDirection(ent, goal, dir);
}

static bool move_take_departure(edict_t *ent) {
    if (!ent->movement->path_request && ent->movement->nav_state != MOVE_NAV_SIDE_HOP) return false;
    move_serve_paths();
    uint32_t const i = ent->s.number;
    if (ent->movement->path_request && move_departure[i].request == ent->movement->path_request) {
        vec2_t const hop = move_departure[i].step;
        vec2_t const start = ent->s.origin2;
        float const distance = unit_movedistance(ent);
        if (distance <= 0) return false;
        ent->movement->flow_direct = true;
        /* Choose the route from the requested row. A side hop out of a pile can
         * itself cross the next row boundary before the first forward step. */
        vec2_t dir;
        if (ent->goalentity && !ent->movement->path.valid)
            move_open_column(ent, &ent->goalentity->s.origin2, &dir);
        unit_apply_heading(ent, &hop, MOVE_AVOID_STATIC_ONLY);
        /* A turn outside PropWindow spends the tick without taking the hop.
         * Keep the request so the side is checked again before stepping. */
        if (fabsf(angle_wrap(ent->movement->heading - ent->facing)) < ent->unitinfo.PropWindow)
            ent->movement->path_request = 0;
        move_step_share(ent, MIN(1.0f, Vector2_len(&hop) / distance));
        if (Vector2_distance(&start, &ent->s.origin2) <= EPSILON)
            ent->movement->flow_direct = false;
        else {
            /* A wait in the old square is not a retry in the new one. */
            ent->movement->yield_until = 0;
            ent->movement->heading = roundf(atan2f(hop.y, hop.x) / DEG2RAD(90)) * DEG2RAD(90);
            ent->movement->nav_state = MOVE_NAV_SIDE_HOP;
        }
        return true;
    }
    if (ent->movement->path_request && ent->movement->yield_until > ent->movement->leg_started) {
        unit_facefrom(ent, ent->movement->leg_started);
        move_stand_without_translation(ent);
        return true;
    }
    return false;
}

/* True once this walker's path request has been served; one asked after the tick's pass takes what budget is left,
 * after earlier requests. A leg's first path asks, and so does a walker with a body stopped by a standing unit
 * (move_wait_at_blocker, path-requeue.j). */
static bool move_path_granted(edict_t *self) {
    move_serve_paths();
    if (!self->movement->path_request) return true;
    if (!level.paths.left || (move_on_group_leg(self) && self->movement->yield_until > level.time)) return false;
    move_grant_path(self);
    return true;
}

/* A stalled chaser with no way round the standing bodies before its target stands until the next detour retry
 * (MOVE_DETOUR_RETRY_MS) instead of sliding, keeping its order: unit_moveindirection's route wait stands it, facing
 * as it was. 1.29.2's crowd behind a fighting front stood and stepped on as gaps opened; Open Work Work's paced
 * (crowd-melee.md). Always true, so the caller can return it. */
static bool move_chase_hold(edict_t *self) {
    self->movement->heading = self->facing, self->movement->flow_generation = 0;
    self->movement->flow_direct = false, self->movement->path.valid = false;
    self->movement->route_resume_active = false, self->movement->nav_state = MOVE_NAV_WAITING;
    return true;
}

/* Only normal live-unit collision uses this recovery. Worker resource return
 * and the authored worker queue policy deliberately keep their own rules. */
static bool move_idle_detour_steer(edict_t *self, vec2_t const *target, float radius,
                                   uint8_t flags, moveAvoidPolicy_t policy) {
    wc3LocalRoute_t *route = &self->movement->local_route;
    moveIdleSnapshot_t snapshot;
    vec2_t direction;
    if ((policy != MOVE_AVOID_GENERIC && policy != MOVE_AVOID_RESOURCE_WORKER) ||
        G_UnitHasFlag(self, UNIT_FLAG_NO_PATHING))
        return false;
    float const step = unit_movedistance(self);
    float const settle_distance = step + radius + MOVE_SLOT_MARGIN;
    bool const chase = move_chasing(self);
    bool const carrier = G_PawnItemOrderActive(self);
    /* Outer-ring point walkers already touching a settled crowd for their own destination settle via
     * O(1) propagation and local gap-packing instead of launching repeated 4096-node A* detours (#2829). */
    if (!chase && !carrier && self->goalentity && move_goal_is_waypoint(self->goalentity) &&
        S_MoveCrowdTouchesSettled(self, target, step)) {
        if (route->valid && route->dynamic_detour) move_local_route_clear(self);
        return false;
    }
    /* A chaser's counter only runs within MOVE_CROWD_REACH of its target (move_chase_blocked), so it retries after
     * the settle window: 2.4 s of pacing before the first retry was most of what the measured crowd did. */
    uint32_t const stuck_threshold = chase || (self->movement->last_distance >= 0 &&
        self->movement->last_distance <= settle_distance) ? MOVE_SETTLE_FRAMES : MOVE_BLOCKED_FRAMES;
    uint32_t const retry_ms = !chase && self->goalentity && move_goal_is_waypoint(self->goalentity)
        ? S_MoveCrowdDetourRetryMs(self) : MOVE_DETOUR_RETRY_MS;
    bool const retry_due = !self->movement->dynamic_retry_valid ||
        (uint32_t)(level.time - self->movement->dynamic_retry_time) >= retry_ms;
    bool const stalled = self->movement->dynamic_retry_valid && self->movement->blocked_frames >= stuck_threshold;

    if (route->valid && route->dynamic_detour) {
        /* A later idle body can obstruct the retained segment. Re-search only
         * after a real movement stall and the bounded retry window. */
        if (self->movement->blocked_frames >= stuck_threshold && retry_due) {
            move_local_route_clear(self);
        } else {
            move_idle_snapshot(self, self->goalentity, target, radius, &snapshot);
            if (!move_idle_segment_blocked(&self->s.origin2, target, &snapshot) &&
                CM_LineIsPathableForRadiusFlags(&self->s.origin2, target, radius, flags)) {
                move_local_route_clear(self); /* blocker left: recover the authored goal */
            /* The handoff point rotates around the same shop as the carrier steps aside.
             * Keep the original detour until the new line clears the seller. */
            } else if (move_local_route_direction(self, carrier ? &route->requested_goal : target, radius, flags, &direction)) {
                if (snapshot.crossing && policy == MOVE_AVOID_RESOURCE_WORKER)
                    move_ask_yield(self, snapshot.crossing);
                self->movement->flow_generation = 0;
                self->movement->flow_direct = false;
                self->movement->flow_unreachable = false;
                self->movement->route_resume_active = false;
                unit_apply_heading(self, &direction, policy);
                return true;
            }
        }
    }
    /* A stalled chaser standing between retries stands while the standing bodies still shut its way. */
    if (chase && stalled && !retry_due) {
        move_idle_snapshot(self, self->goalentity, target, radius, &snapshot);
        return move_idle_segment_blocked(&self->s.origin2, target, &snapshot) && move_chase_hold(self);
    }
    /* Fix (#1307): a leg's first route counts the idle bodies at once, as 1.29.2's does: its walker inside a U of
     * paused units heads for the opening from its first step. Only a stall started the search before, and a walker
     * sliding along the U's wall never stalls, so it stayed inside. Later searches still wait for a stall. */
    if ((self->movement->dynamic_retry_valid && self->movement->blocked_frames < stuck_threshold) || !retry_due)
        return false;
    self->movement->dynamic_retry_valid = true;
    self->movement->dynamic_retry_time = level.time;
    move_idle_snapshot(self, self->goalentity, target, radius, &snapshot);
    if (snapshot.crossing && carrier) {
        self->movement->dynamic_retry_valid = false;
        vec2_t const line = Vector2_sub(target, &self->s.origin2);
        float const step = unit_movedistance(self);
        vec2_t const next = Vector2_mad(&self->s.origin2, step / MAX(step, Vector2_len(&line)), &line);
        box2_t const want = G_FootprintBox(&next, radius);
        box2_t const held = G_FootprintBox(&snapshot.crossing->s.origin2, snapshot.crossing->collision);
        return Box2_intersects(&want, &held) && move_chase_hold(self);
    }
    if (!snapshot.count || !move_idle_segment_blocked(&self->s.origin2, target, &snapshot))
        return false;
    vec2_t delta = Vector2_sub(target, &self->s.origin2);
    float const distance = Vector2_len(&delta);
    if (distance <= 0.001f) return false;
    float const max_leg = MOVE_DETOUR_REACH_CELLS * CM_PathCellWorldSize();
    vec2_t const local_target = distance > max_leg ?
        Vector2_mad(&self->s.origin2, max_leg / distance, &delta) : *target;
    pathAccelParams_t const params = { .from = &self->s.origin2, .target = &local_target,
                                       .radius = radius, .blocked_flags = flags };
    cmRoutePath_t result;
    S_MoveIdleBuildIndex(&snapshot);
#ifdef BZ_TESTS
    S_MoveCrowdCountDetourSearch();
#endif
    bool const found_detour = CM_FindBoundedPathWithBlockers(&params, route->points,
                                                             WC3_LOCAL_ROUTE_CAPACITY, &result,
                                                             S_MoveIdleBlocked, &snapshot) && result.count;
    if (!chase && self->goalentity && move_goal_is_waypoint(self->goalentity)) {
        bool const near_settled = S_MoveCrowdTouchesSettled(self, target, step * 2.0f);
        S_MoveCrowdNoteDetour(self, (!found_detour || result.status != CM_ROUTE_COMPLETE) && near_settled);
    }
    if (!found_detour)
        return chase && stalled && move_chase_hold(self);
    route->requested_goal = *target;
    route->navigation_goal = result.navigation_goal;
    route->goal = self->goalentity;
    route->goal_spawn_time = self->goalentity ? self->goalentity->spawn_time : 0;
    route->map_revision = result.map_revision;
    route->radius = radius;
    route->blocked_flags = flags;
    route->count = (uint8_t)result.count;
    route->cursor = 0;
    /* The local target may be a staging point, never task completion. */
    route->status = distance > max_leg ? CM_ROUTE_PARTIAL : result.status;
    route->valid = true;
    route->dynamic_detour = true;
    if (!move_local_route_direction(self, target, radius, flags, &direction))
        return chase && stalled && move_chase_hold(self);
    self->movement->flow_generation = 0;
    self->movement->flow_direct = false;
    self->movement->flow_unreachable = false;
    self->movement->route_resume_active = false;
    unit_apply_heading(self, &direction, policy);
    return true;
}

/* No way leads to the goal's field: walk to `approach`, or with none given to the reachable point nearest the goal
 * (move_fallback_steer). That point is a route end of this mover alone, never the goal, so the waypoint or entity and
 * its shared field stay. */
static void move_fallback_begin(edict_t *self, float radius, uint8_t flags, vec2_t const *approach) {
    edict_t *goal = self->goalentity;
    vec2_t closest;
    if (move_fallback_throttled(self, &goal->s.origin2, radius)) return;
    if (approach) closest = *approach;
    bool const found = approach ||
        CM_ClosestReachablePointForRadiusFlags(&self->s.origin2, &goal->s.origin2, radius, flags, &closest);
    if (found) {
        if (goal->route) goal->route->field = 0, goal->route->shared_goal = NULL;
        move_reset_progress(self);
        self->movement->flow_fallback_approach = closest;
        self->movement->nav_state = MOVE_NAV_BLOCKED_RETRY;
    }
    self->movement->flow_fallback_target = goal->s.origin2;
    self->movement->flow_fallback_radius = radius;
    self->movement->flow_fallback_time = level.time;
    self->movement->flow_fallback_goal = goal;
    self->movement->flow_fallback_goal_spawn = goal->spawn_time;
    self->movement->flow_fallback_revision = CM_GetPathRevision();
    self->movement->flow_fallback_state = found ? MOVE_FALLBACK_APPLIED : MOVE_FALLBACK_RETRY;
}

/* Fix (#3139): a building's field is rooted at the free cell nearest its middle. Beside a Farm on (4)LostTemple rocks
 * shut that cell in, so the field reached nobody outside: an attacker stood half way for good and a Move went round the
 * rocks to the Farm's far side. 1.29.2's walkers go to the free cell beside the building nearest to themselves
 * (chase-pocket.j, building-face.j); a mover that the field cannot reach now takes that cell. Region labels know
 * walking only, so other movers keep the field. */
static bool move_pocket_approach(edict_t *self, float radius, uint8_t flags, vec2_t *out) {
    edict_t const *goal = self->goalentity;
    if (!goal->pathtex || !G_UnitIsStructure(goal) || flags != CM_PATHING_UNWALKABLE) return false;
    uint32_t const here = CM_StaticRegionForRadius(&self->s.origin2, radius);
    return here && CM_StaticRegionForRadius(&goal->s.origin2, radius) != here &&
        CM_FindInnerApproachPointToFootprintForRadius(goal, &self->s.origin2, radius + CM_PathCellWorldSize(), radius, out) &&
        CM_StaticRegionForRadius(out, radius) == here;
}

/* Steers to that cell, and onto it once it is within a step: the order's own reach ends the walk there. */
static bool move_pocket_steer(edict_t *self, float radius, uint8_t flags, moveAvoidPolicy_t policy) {
    vec2_t at;
    if (!move_pocket_approach(self, radius, flags, &at)) return false;
    move_fallback_begin(self, radius, flags, &at);
    if (move_fallback_steer(self, policy)) return true;
    vec2_t const dir = Vector2_sub(&at, &self->s.origin2);
    self->movement->flow_direct = true;
    self->movement->nav_state = MOVE_NAV_MOVING;
    unit_apply_heading(self, &dir, policy);
    return true;
}

static void unit_changeangle_policy(edict_t *self, moveAvoidPolicy_t policy, vec2_t const *look) {
    if (!self) return;
    if (self->aiflags & AI_IMMOBILE) { unit_facegoal(self); return; }
    G_BeginMovement(self);
    if (move_displacement_steer(self, policy))
        return;
    if (move_wisp_egress_tree_valid(self)) {
        uint8_t const flags = M_UnitStaticPathingFlags(self);
        if (CM_PointIsPathableForRadiusFlags(&self->s.origin2, self->collision, flags)) {
            self->orders->wisp_egress_tree = NULL;
            self->orders->wisp_egress_active = false;
            self->orders->wisp_egress_target_valid = false;
        } else {
            if (!self->orders->wisp_egress_target_valid ||
                !CM_PointIsPathableForRadiusFlags(&self->orders->wisp_egress_target,
                                                   self->collision, flags))
                move_wisp_egress_choose_target(self, flags);
            if (self->orders->wisp_egress_target_valid) {
                move_local_route_clear(self);
                vec2_t const dir = Vector2_sub(&self->orders->wisp_egress_target, &self->s.origin2);
                self->movement->flow_direct = true;
                self->movement->flow_generation = 0;
                self->movement->flow_unreachable = false;
                unit_apply_heading(self, &dir, policy);
            }
            return;
        }
    } else if (self->orders->wisp_egress_active) {
        self->orders->wisp_egress_tree = NULL;
        self->orders->wisp_egress_active = false;
        self->orders->wisp_egress_target_valid = false;
    }
    if (G_UnitHasFlag(self, UNIT_FLAG_NO_PATHING)) {
        /* SetUnitPathing(u, false) ignores static footprints on Patrol/Attack/Follow too. */
        vec2_t const *target = look ? look : (self->goalentity ? &self->goalentity->s.origin2 : NULL);
        if (!target) return;
        vec2_t const direct = Vector2_sub(target, &self->s.origin2);
        move_local_route_clear(self);
        self->movement->flow_generation = 0;
        self->movement->flow_goal_reached = false;
        self->movement->flow_unreachable = false;
        self->movement->flow_direct = true;
        self->movement->route_resume_active = false;
        unit_apply_heading(self, &direct, policy);
        return;
    }

    if (move_steer_egress(self))
        return;
    if (move_fallback_steer(self, policy))
        return;
    if (!move_path_granted(self)) {
        /* #1228: no route yet, so unit_moveindirection's route wait stands it in place, facing as it was. */
        self->movement->heading = self->facing;
        self->movement->flow_generation = 0, self->movement->flow_direct = false, self->movement->path.valid = false;
        self->movement->route_resume_active = false, self->movement->nav_state = MOVE_NAV_WAITING;
        return;
    }
    self->movement->route_resume_active = false;
    vec2_t dir;
    /* Attack retains an entity/range goal, but its route must still fit the
     * attacker's footprint. A point-only field can thread a tower gap that
     * move-time collision rejects, leaving local slide to stall at the obstacle.
     * flow_goal_reached below still hands the real target to the attack behavior
     * for its authored interaction-range check. */
    float const radius = (unit_routes_to_location(self) || G_PawnItemOrderActive(self) ||
        (self->currentmove && (self->currentmove->proc == CAbilityAttack || self->currentmove->proc == CAbilityMove)))
        ? self->collision : 0.0f;
    uint8_t const blocked_flags = M_UnitStaticPathingFlags(self);

    /* #1635: the direct walk and its idle-body detour aim at the last look. Steering to the live unit
     * turned a follower east before the first look in follow-cross.j. Blocked terrain still needs the
     * entity's shared field and closest-reachable approach. */
    vec2_t const *goal = look ? look : &self->goalentity->s.origin2;
    vec2_t const to_goal = Vector2_sub(goal, &self->s.origin2);
    if (move_idle_detour_steer(self, goal, radius, blocked_flags, policy))
        return;
    self->movement->heading = self->facing;  /* default if no heading is resolved this tick */
    self->movement->flow_generation = 0;
    self->movement->flow_goal_reached = false;
    self->movement->flow_unreachable = false;
    self->movement->flow_direct = false;
    self->movement->nav_state = MOVE_NAV_WAITING;

    /* Interaction range remains owned by the behavior. Routing can use a
     * collision-sized approach field without completing an attack at that
     * field's adjusted endpoint; it continues toward the real target and the
     * attack range check decides when to engage. */
    if (CM_LineIsPathableForRadiusFlags(&self->s.origin2, goal, radius, blocked_flags)) {
        self->movement->flow_direct = true;
        self->movement->nav_state = MOVE_NAV_MOVING;
        if (!move_open_column(self, goal, &dir)) {
            move_local_route_clear(self);
            dir = to_goal;
        }
    } else {
        if (move_pocket_steer(self, radius, blocked_flags, policy)) return;
        wc3LocalRoute_t const *local = &self->movement->local_route;
        if (!local->valid) self->movement->path.valid = false; /* a blocked column needs a new turn */
        uint32_t heatmap = M_RefreshHeatmapForMover(self, self->goalentity, radius);
        self->movement->flow_generation = heatmap;
        if (!heatmap) {
            if (!unit_accel_direction(self, radius, &dir)) {
                if (!move_route_resume(self, self->goalentity, radius, blocked_flags, &dir))
                    return; /* long incremental route is still building; keep the order */
                self->movement->route_resume_active = true;
            } else if (local->status == CM_ROUTE_PARTIAL && unit_routes_to_location(self) &&
                       Vector2_distance(&local->navigation_goal, &local->requested_goal) > 0.01f) {
                /* The search ran out before finding the goal. Keep its result for a disconnected
                 * field, but don't start toward a possible dead end while the field builds (#1119). */
                self->movement->path.valid = false;
                self->movement->nav_state = MOVE_NAV_WAITING;
                return;
            }
            /* path_valid resolves the heading while the shared field builds;
             * this is not a direct line to the requested destination. */
            unit_apply_heading(self, &dir, policy);
            if (!self->movement->route_resume_active)
                move_route_resume_save(self, self->goalentity, radius, blocked_flags, &dir);
            return;
        }
        /* A partial search can head into a dead end (#1119). Once the field reaches this walker,
         * following that prefix to its last turn only makes it double back. Keep complete local routes. */
        if (local->valid && local->status == CM_ROUTE_PARTIAL && !local->dynamic_detour &&
            unit_routes_to_location(self) && CM_FlowCanReach(heatmap, self->s.origin.x, self->s.origin.y))
            move_local_route_clear(self);
        if (move_local_route_direction(self, &self->goalentity->s.origin2,
                                       radius, blocked_flags, &dir)) {
            unit_apply_heading(self, &dir, policy);
            return;
        }
        if (CM_FlowReachedGoal(heatmap, self->s.origin.x, self->s.origin.y)) {
            /* Location orders stop at their collision-safe route endpoint in
             * the owning behavior. Interaction goals may be blocked or have
             * their own range boundary; once the adjusted route end is reached
             * they steer toward the real entity target so the behavior's
             * range check can complete. */
            self->movement->flow_goal_reached = true;
            /* The flow destination is a navigation result, not an ability
             * arrival. A point order may settle here; interactions decide
             * completion using their own authored range. */
            self->movement->nav_state = MOVE_NAV_APPROACH_REACHED;
            dir = to_goal;
        } else {
            /* #1430. Cell walkers keep their columns on long point orders.
             * Applying this to body routes lengthened the Lost Temple approaches. */
            if (!move_on_group_leg(self) || !self->goalentity->route || !move_cell_walker(self) ||
                !CM_FlowStraightStep(heatmap, &self->s.origin2, &dir))
                dir = get_flow_direction(heatmap, self->s.origin.x, self->s.origin.y);
            if (Vector2_len(&dir) <= 0.001f) {
                self->movement->flow_unreachable = !CM_FlowCanReach(heatmap, self->s.origin.x, self->s.origin.y);
                self->movement->nav_state = self->movement->flow_unreachable ?
                    MOVE_NAV_BLOCKED_RETRY : MOVE_NAV_WAITING;
                /* Keep the authoritative waypoint/entity at its authored
                 * position. A disconnected component needs a temporary legal
                 * approach stored only in this mover's navigation state. */
                if (radius > 0.0f && self->movement->flow_unreachable)
                    move_fallback_begin(self, radius, blocked_flags, NULL);
                return;
            }
        }
    }

    self->movement->route_resume_active = false;
    unit_apply_heading(self, &dir, policy);
    move_route_resume_save(self, self->goalentity, radius, blocked_flags, &dir);
}

void unit_changeangle(edict_t *self) {
    unit_changeangle_policy(self, MOVE_AVOID_GENERIC, NULL);
}

/* #2180: a flying transport used the entire step even when it spent most of it turning.
 * The first update inside PropWindow starts flight (zeppelin-load.j). Keep the pre-turn
 * facing local to this approach so another mover cannot inherit its timing. */
static float move_turn_share(edict_t *self, float before) {
    float const window = self->unitinfo.PropWindow;
    float const off = fabsf(angle_wrap(self->movement->heading - before));
    int32_t const ms = unit_turn_lag(self, off, window, self->movement->leg_started);
    return off <= window || self->unitinfo.TurnSpeed <= 0 ? 1.0f : MAX(ms, 0) / (float)FRAMETIME;
}

/* Finish on the transport's reach line. Even the final short step must fit after the turn. */
bool S_MoveToLoadRange(edict_t *self, float reach) {
    vec2_t const dir = Vector2_sub(&self->goalentity->s.origin2, &self->s.origin2);
    float const distance = Vector2_len(&dir);
    if (distance <= reach) return true;
    if (!self->movement) move_reset_progress(self);
    float share = 1.0f;
    if (unit_is_flying(self)) {
        float const before = self->facing;
        if (self->movement->leg_started == level.time) return false;
        unit_changeangle(self);
        share = move_turn_share(self, before);
    }
    if (distance - reach <= unit_movedistance(self) * share) {
        vec2_t const to = Vector2_mad(&self->s.origin2, (distance - reach) / distance, &dir);
        if (unit_snap_to_point_ignore_units(self, &to)) return true;
    }
    if (!unit_is_flying(self)) unit_changeangle(self);
    move_step_share(self, share);
    return false;
}

void unit_changeangle_worker(edict_t *self) {
    unit_changeangle_policy(self, MOVE_AVOID_RESOURCE_WORKER, NULL);
}

/* Behaviors that route around authored blocked geometry may request a
 * collision-sized field. Lumber uses its route-end state to retarget an
 * unreachable tree. Build and Repair instead route toward behavior-owned legal
 * approach points, so reaching the adjusted flow goal never changes their
 * gameplay target. Generic point movement continues through unit_changeangle(). */
static void unit_changeangle_for_radius_policy(edict_t *self, float radius,
                                               moveAvoidPolicy_t policy,
                                               bool continue_to_target) {
    if (!self) return;
    if (self->aiflags & AI_IMMOBILE) { unit_facegoal(self); return; }
    G_BeginMovement(self);
    vec2_t to_goal = Vector2_sub(&self->goalentity->s.origin2, &self->s.origin2);
    vec2_t dir;
    uint8_t const blocked_flags = M_UnitStaticPathingFlags(self);

    self->movement->heading = self->facing;
    self->movement->route_resume_active = false;
    self->movement->flow_generation = 0;
    self->movement->flow_goal_reached = false;
    self->movement->flow_unreachable = false;
    self->movement->flow_direct = false;

    if (G_UnitHasFlag(self, UNIT_FLAG_NO_PATHING)) {
        /* SetUnitPathing(u, false) ignores static footprints on interaction walks
         * (build, repair, unsummon) as well as Move, matching 1.29.2 (issue #2759). */
        move_local_route_clear(self);
        self->movement->flow_direct = true;
        dir = to_goal;
        self->movement->route_resume_active = false;
        unit_apply_heading(self, &dir, policy);
        move_route_resume_save(self, self->goalentity, radius, blocked_flags, &dir);
        return;
    }

    if (move_steer_egress(self))
        return;
    bool const building = move_chasing(self) && G_UnitIsStructure(self->goalentity);
    if (building && move_fallback_steer(self, policy))
        return;
    if (move_idle_detour_steer(self, &self->goalentity->s.origin2, radius, blocked_flags, policy))
        return;

    /* A building blocks its own centre. If the open part of the line reaches attack range, steering to a
     * flow-field seed instead pulled an attacker off its approach and around to a corner (#1865). */
    vec2_t last;
    if (CM_TracePathableLine(&self->s.origin2, &self->goalentity->s.origin2, radius, blocked_flags, building ? &last : NULL) ||
        (building && S_AttackCanReachFrom(self, &last))) {
        move_local_route_clear(self);
        self->movement->flow_direct = true;
        dir = to_goal;
    } else {
        if (building && move_pocket_steer(self, radius, blocked_flags, policy)) return;
        uint32_t heatmap = M_RefreshHeatmapForMover(self, self->goalentity, radius);
        self->movement->flow_generation = heatmap;
        if (!heatmap) {
            if (!unit_accel_direction(self, radius, &dir)) {
                if (!move_route_resume(self, self->goalentity, radius, blocked_flags, &dir))
                    return; /* long incremental route is still building */
                self->movement->route_resume_active = true;
            }
            unit_apply_heading(self, &dir, policy);
            if (!self->movement->route_resume_active)
                move_route_resume_save(self, self->goalentity, radius, blocked_flags, &dir);
            return;
        }
        if (move_local_route_direction(self, &self->goalentity->s.origin2,
                                       radius, blocked_flags, &dir)) {
            unit_apply_heading(self, &dir, policy);
            return;
        }

        if (CM_FlowReachedGoal(heatmap, self->s.origin.x, self->s.origin.y)) {
            self->movement->flow_goal_reached = true;
            if (!continue_to_target)
                return;
            /* Ranged interactions target a blocked unit/building centre.  A
             * collision-sized route deliberately ends at the nearest legal
             * cell around that footprint; from there keep steering at the real
             * target and let the behavior's precise range check complete the
             * interaction before a step would enter static pathing. */
            dir = to_goal;
        } else {
            dir = get_flow_direction(heatmap, self->s.origin.x, self->s.origin.y);
        }
        if (!self->movement->flow_goal_reached && Vector2_len(&dir) <= 0.001f) {
            self->movement->flow_unreachable =
                !CM_FlowCanReach(heatmap, self->s.origin.x, self->s.origin.y);
            return;
        }
    }

    self->movement->route_resume_active = false;
    unit_apply_heading(self, &dir, policy);
    move_route_resume_save(self, self->goalentity, radius, blocked_flags, &dir);
}

void unit_changeangle_for_radius(edict_t *self, float radius) {
    unit_changeangle_for_radius_policy(self, radius, MOVE_AVOID_GENERIC, false);
}

void unit_changeangle_for_radius_worker(edict_t *self, float radius) {
    unit_changeangle_for_radius_policy(self, radius, MOVE_AVOID_RESOURCE_WORKER, false);
}

void unit_changeangle_interaction_ignore_units(edict_t *self) {
    /* Warsmash's mover owns a collision-sized path even when the ranged
     * behavior disables unit collision.  Use the worker radius for static
     * routing, but keep mobile-unit collision disabled at steering/move time. */
    unit_changeangle_for_radius_policy(self, self ? self->collision : 0.0f,
                                       MOVE_AVOID_STATIC_ONLY, true);
}

/* Reserve a body-queue-style ring in g_edicts so ordinary F_EDICT relocation owns every waypoint pointer. */
void G_InitWaypoints(void) {
    uint32_t base;
    if (level.waypoints.count) return;
    base = level.waypoints.base = globals.num_edicts;
    /* G_SpawnFresh, not G_Spawn: a freed slot below num_edicts broke the ring when it was built lazily (Waypoint_add
     * after edicts were freed); gi.error reported it 1024 times and returned, and now it would end the session. */
    FOR_LOOP(i, MAX_WAYPOINTS) {
        edict_t *waypoint = G_SpawnFresh();
        if (waypoint != g_edicts + base + i) gi.error("G_InitWaypoints: waypoint ring is not contiguous\n");
        waypoint->svflags |= SVF_NOCLIENT;
    }
    level.waypoints.count = MAX_WAYPOINTS;
}

/* Recycle one real edict from the fixed ring, matching Quake II's TRAIL/body queue ownership model. */
edict_t *Waypoint_add(vec2_t const *spot) {
    edict_t *waypoint;
    G_InitWaypoints();
    waypoint = g_edicts + level.waypoints.base + level.waypoints.cursor;
    /* A recycled waypoint must never be mistaken for an older Wander order. */
    if (!waypoint->route) waypoint->route = G_AllocRoute();
    waypoint->route->serial++;
    if (!waypoint->route->serial) waypoint->route->serial = 1;
    level.waypoints.cursor = (level.waypoints.cursor + 1) % level.waypoints.count;
    waypoint->s.origin.x = spot->x;
    waypoint->s.origin.y = spot->y;
    waypoint->route->field = 0;
    waypoint->route->radius = 0;
    waypoint->route->shared_goal = NULL;
    waypoint->collision = 0;
    M_CheckGround(waypoint);
    return waypoint;
}

/* Spawn maps order whole waves to one point every few seconds; private waypoints for each unit wrapped the ring
 * within one wave, and recycled slots sent attack-moving units to another order's destination. A waypoint at the
 * identical spot shares its flow field anyway. Slots within the last quarter before recycling are not reused, so
 * a shared waypoint always has most of the ring's lifetime ahead of it. Group moves keep private slot waypoints
 * (their shared_goal is set), and those are never handed out here. */
edict_t *Waypoint_addShared(vec2_t const *spot) {
    G_InitWaypoints();
    for (uint32_t age = 1; age <= level.waypoints.count * 3 / 4; age++) {
        uint32_t const slot = (level.waypoints.cursor + level.waypoints.count - age) % level.waypoints.count;
        edict_t *waypoint = g_edicts + level.waypoints.base + slot;
        if (waypoint->route && !waypoint->route->shared_goal && waypoint->route->serial &&
            waypoint->s.origin.x == spot->x && waypoint->s.origin.y == spot->y)
            return waypoint;
    }
    return Waypoint_add(spot);
}

static int move_harvest_path_debug_level(void) {
    cstring_t value;
    value = gi.CvarString("wc3_harvest_path_debug", "0");
    return value ? atoi(value) : 0;
}

uint32_t M_RefreshHeatmapForMover(edict_t const *mover, edict_t *self, float radius) {
    edict_t *route = self && self->route && self->route->shared_goal ? self->route->shared_goal : self;
    uint8_t const blocked_flags = M_UnitStaticPathingFlags(mover);
    bool radius_matches;
    bool cached = false;
    uint32_t generation;

    if (!route)
        return 0;

    if (!route->route) route->route = G_AllocRoute();
    radius_matches = fabsf(route->route->radius - radius) < 0.01f;
    if (radius_matches && route->route->field)
        cached = CM_ActivateCachedFlowForFlags(route->route->field, blocked_flags);

    /* Fixed waypoints never move, so a still-cached field remains valid until
     * static pathing invalidates the routing cache. */
    if (cached && !(route->svflags & SVF_MONSTER))
        return route->route->field;

    if (cached && (route->svflags & SVF_MONSTER)) {
        float const target_movement = Vector2_distance(&route->s.origin2, &route->route->origin);
        float const refresh_distance = mover
            ? Vector2_distance(&mover->s.origin2, &route->s.origin2) * 0.1f
            : 64.0f;
        bool const moved = target_movement > refresh_distance;
        bool const stale = (uint32_t)(level.time - route->route->time) >= 400;
        if (!moved || !stale)
            return route->route->field;
    }

    /* Cache misses are resumable in common/routing.c.  Return the old field for
     * a moving target while its replacement is being built; fixed goals with
     * no field simply wait until a later tick instead of steering straight into
     * the obstacle that caused routing to be needed. */
    generation = CM_RequestHeatmapForMoverFlags((edict_t *)mover, route, radius, blocked_flags);
    if (!generation)
        return cached ? route->route->field : 0;

    route->route->field = generation;
    route->route->origin = route->s.origin2;
    route->route->time = level.time;
    route->route->radius = radius;

    if (move_harvest_path_debug_level() >= 2 && route->targtype == TARG_TREE) {
        fprintf(stderr,
                "WC3_HARVEST_PATH heatmap target=%d reason=ready generation=%u radius=%.1f\n",
                route->s.number, route->route->field, radius);
    }
    return route->route->field;
}

uint32_t M_RefreshHeatmap(edict_t *self, float radius) {
    return M_RefreshHeatmapForMover(NULL, self, radius);
}

static cstring_t M_UnitMoveTypeName(edict_t const *self) {
    return self && self->data.UnitData ? self->data.UnitData->moveTypeName : NULL;
}

static bool move_fallback_steer(edict_t *self, moveAvoidPolicy_t policy) {
    vec2_t dir;

    if (!self || self->movement->flow_fallback_state != MOVE_FALLBACK_APPLIED ||
        self->movement->flow_fallback_goal != self->goalentity)
        return false;
    self->movement->flow_generation = 0;
    self->movement->flow_direct = false;
    self->movement->route_resume_active = false;
    if (!self->goalentity ||
        self->movement->flow_fallback_goal_spawn != self->goalentity->spawn_time ||
        self->movement->flow_fallback_revision != CM_GetPathRevision() ||
        Vector2_distance(&self->movement->flow_fallback_target,
                         &self->goalentity->s.origin2) >= 0.01f) {
        self->movement->flow_fallback_state = MOVE_FALLBACK_NONE;
        move_local_route_clear(self);
        return false;
    }
    if (Vector2_distance(&self->s.origin2, &self->movement->flow_fallback_approach) <=
        unit_movedistance(self) + MOVE_ARRIVE_TOLERANCE &&
        CM_LineIsPathableForRadiusFlags(&self->s.origin2,
            &self->movement->flow_fallback_approach, self->collision,
            M_UnitStaticPathingFlags(self))) {
        /* Only an ordinary point Move may settle at this endpoint. Follow,
         * Attack, Harvest and Repair must consult their own target/range. */
        if (unit_is_walking(self) && !self->orders->follow_target) {
            self->movement->nav_state = MOVE_NAV_APPROACH_REACHED;
            return true;
        }
        self->movement->flow_fallback_state = MOVE_FALLBACK_NONE;
        self->movement->flow_fallback_goal = NULL;
        return false;
    }
    /* Route towards the legal approach, not through the blocked original goal.
     * Failed/partial accelerator searches leave the owning order pending. */
    if (CM_LineIsPathableForRadiusFlags(&self->s.origin2,
            &self->movement->flow_fallback_approach, self->collision,
            M_UnitStaticPathingFlags(self))) {
        move_local_route_clear(self);
        dir = Vector2_sub(&self->movement->flow_fallback_approach, &self->s.origin2);
        self->movement->flow_direct = true;
        self->movement->nav_state = MOVE_NAV_MOVING;
    } else if (!unit_accel_direction_to_point(self, &self->movement->flow_fallback_approach,
                                               self->collision, &dir)) {
        /* The accelerator only sees 48 cells; beyond that the approach needs a field of its own. Waiting here used
         * to be for good: a Peasant clicked onto an enclosed Tranquil Paths ramp never left its base. */
        uint32_t const field = CM_RequestHeatmapForPointFlags(self, &self->movement->flow_fallback_approach,
                                                              self->collision, M_UnitStaticPathingFlags(self));
        if (field)
            dir = get_flow_direction(field, self->s.origin.x, self->s.origin.y);
        if (!field || Vector2_len(&dir) <= 0.001f) {
            self->movement->nav_state = MOVE_NAV_WAITING;
            return true;
        }
        self->movement->flow_generation = field; /* the walk's route gate holds a unit that has no route */
        self->movement->nav_state = MOVE_NAV_MOVING;
    }
    unit_apply_heading(self, &dir, policy);
    return true;
}

/* Highest authoritative walkable destructable/elevator support height at `point`
 * (`overlap` extends animated elevator support for unit collision footprints). */
static float M_WalkableSurfaceHeight(vec2_t const *point, float overlap, float base) {
    float const cell = CM_PathCellWorldSize();
    float height = base;
    for (edict_t *surface = level.ground_surfaces; surface; surface = surface->ground_next) {
        pathTex_t const *pathtex = surface->pathtex;
        pathTexTransform_t const transform = CM_GetPathTexTransform(surface);
        destructable_t const *dstr = G_GetDestructable(surface);
        if (!surface->inuse || dstr->dead || !dstr->placement_solid || !pathtex) continue;
        bool const elevator = surface->class_id == MAKEFOURCC('D','T','r','x') ||
            surface->class_id == MAKEFOURCC('D','T','r','f');
        /* Only animated elevators extend support to the unit collision
         * footprint; existing bridge entry semantics remain unchanged. */
        float const pad = elevator ? MAX(0.0f, overlap) : 0.0f;
        if (fabsf(point->x - surface->s.origin.x) > transform.width * cell * 0.5f + pad ||
            fabsf(point->y - surface->s.origin.y) > transform.height * cell * 0.5f + pad) continue;
        /* Blizzard.j synchronously changes the logical elevator level.
         * Other walkable bridges retain their authored world-space Z. */
        height = MAX(height, surface->s.origin.z + (elevator ? dstr->occluder_height : 0.0f));
    }
    return height;
}

float M_GroundSupportHeight(vec2_t const *point) {
    return point ? M_WalkableSurfaceHeight(point, 0.0f, CM_GetHeightAtPoint(point->x, point->y)) : 0.0f;
}

/* Resolve the visual/support surface, then apply the unit's mutable fly height.
 * FOOT/HORSE stay terrain-based, also when a script lifts them; FLY units clear every hill near them, HOVER units stand
 * where a location does, on the water from half a tile off the shore (both measured, #3118); floats and swimming AMPH
 * units use max(terrain, water).  Walkable destructables can raise every movement type
 * except float, matching Warsmash's "boats can't go on bridges" rule. */
void M_CheckGround(edict_t *self) {
    cstring_t const movetp = M_UnitMoveTypeName(self);
    bool const floating = movetp && !strcasecmp(movetp, "float");
    bool const swimming = self && movetp && !strcasecmp(movetp, "amph") &&
        CM_TerrainPointIsSwimmable(&self->s.origin2) &&
        !CM_TerrainPointIsWalkable(&self->s.origin2);
    float height = CM_GetHeightAtPoint(self->s.origin.x, self->s.origin.y);

    /* Amphibious units use their authored Swim animation family on water for
     * both locomotion and idle. Keep this tag synchronized with the support
     * surface so crossing the shoreline restores ordinary land animations. */
    if (self && self->inuse) G_AddUnitAnimationProperties(self, "swim", swimming);

    if (movetp && !strcasecmp(movetp, "fly"))
        height = CM_W3FlyerHeight(&self->s.origin2);
    else if (movetp && !strcasecmp(movetp, "hover"))
        height = CM_W3LocationHeight(&self->s.origin2);
    else if (floating || swimming)
        height = MAX(height, CM_GetWaterHeightAtPoint(self->s.origin.x, self->s.origin.y));

    if (!floating)
        height = M_WalkableSurfaceHeight(&self->s.origin2, self->collision, height);
    /* Impale owns a separate temporary lift offset. In particular, do not
     * overwrite FlyHeight, which is already owned by flight/Ensnare/Cyclone. */
    self->s.ground_offset = self->unitinfo.FlyHeight + S_ImpaleLiftOffset(self);
    self->s.origin.z = height + self->s.ground_offset;
}

float M_DistanceToGoal(edict_t *ent) {
    if (ent->goalentity) {
        return Vector2_distance(&ent->goalentity->s.origin2, &ent->s.origin2);
    } else {
        return 0;
    }
}

static bool move_slot_overlaps(vec2_t const *point,
                               float radius,
                               moveSlot_t const *reserved,
                               uint32_t num_reserved) {
    FOR_LOOP(i, num_reserved) {
        float min_distance = radius + reserved[i].radius + MOVE_SLOT_MARGIN;
        if (Vector2_distance(point, &reserved[i].point) < min_distance) {
            return true;
        }
    }
    return false;
}

static bool move_try_slot(vec2_t const *point,
                          float radius,
                          uint8_t blocked_flags,
                          moveSlot_t const *reserved,
                          uint32_t num_reserved,
                          vec2_t *out) {
    vec2_t pathable = *point;
    if (!CM_ClosestPathablePointForRadiusFlags(point, radius, blocked_flags, &pathable)) {
        return false;
    }
    if (move_slot_overlaps(&pathable, radius, reserved, num_reserved)) {
        return false;
    }
    *out = pathable;
    return true;
}

static bool move_find_reserved_slot(vec2_t const *location,
                                    vec2_t const *preferred,
                                    float radius,
                                    uint8_t blocked_flags,
                                    float spacing,
                                    uint32_t unit_count,
                                    moveSlot_t const *reserved,
                                    uint32_t num_reserved,
                                    vec2_t *out) {
    float best_distance = 0;
    bool found = false;
    vec2_t best = *location;
    int max_ring = (int)ceilf(sqrtf(MAX(1, unit_count))) + 8;

    if (move_try_slot(preferred, radius, blocked_flags, reserved, num_reserved, out)) {
        return true;
    }

    for (int ring = 0; ring <= max_ring; ring++) {
        int min = -ring;
        int max = ring;
        for (int y = min; y <= max; y++) {
            for (int x = min; x <= max; x++) {
                if (ring > 0 && x != min && x != max && y != min && y != max) {
                    continue;
                }
                vec2_t candidate = {
                    location->x + x * spacing,
                    location->y + y * spacing,
                };
                vec2_t pathable;
                float distance;

                if (!move_try_slot(&candidate, radius, blocked_flags, reserved, num_reserved, &pathable)) {
                    continue;
                }

                distance = Vector2_distance(&pathable, preferred);
                if (!found || distance < best_distance) {
                    best_distance = distance;
                    best = pathable;
                    found = true;
                }
            }
        }
        if (found) {
            *out = best;
            return true;
        }
    }
    return false;
}

static int32_t move_unit_formation_rank(edict_t const *ent) {
    return ent && ent->data.UnitData ? ent->data.UnitData->formationRank : 0;
}

static float move_unit_lateral(edict_t const *ent, vec2_t const *center, vec2_t const *right) {
    vec2_t rel = Vector2_sub(&ent->s.origin2, center);
    return Vector2_dot(&rel, right);
}

/* The columns one formation rank of n units wants in a group of several ranks (#855, 1.29.2 measured): one row up to
 * MOVE_GROUP_RANK_ROW, else the fewest columns that hold it in two rows, at most MOVE_GROUP_RANK_ROW. */
static uint32_t move_rank_cols(uint32_t n) { return n <= MOVE_GROUP_RANK_ROW ? n : MIN(MOVE_GROUP_RANK_ROW, (n + 1) / 2); }

/* How many units of a rank of n, largest collision c, stand in one of its rows: the group's columns for a group of
 * one rank, the rank's own (move_rank_cols) among several, and never more than reach MOVE_GROUP_REACH at the rank's
 * own spacing (#856): 1.29.2 stands Tauren three to a row where four Headhunters stand. */
static uint32_t move_rank_width(moveFormation_t const *form, uint32_t n, float c, bool alone) {
    float const fit = 1.0f + floorf(2.0f * (MOVE_GROUP_REACH - c) / (MOVE_GROUP_SIDE_SCALE * c + MOVE_GROUP_SIDE_BASE));
    return MAX(1u, MIN(alone ? form->cols : MIN(form->cols, move_rank_cols(n)), (uint32_t)MAX(1.0f, fit)));
}

/* The row of slot index in a formation sorted front rank first (#793, 1.29.2 measured): each formation rank starts
 * rows of its own; a rank's rows stand 2c + 80 apart for that rank's largest collision c (Headhunters 141 behind
 * Tauren), and the next rank MOVE_GROUP_RANK_GAP behind its last row. Ranks shared rows before, so 9 Footmen and 3
 * Riflemen put a Rifleman beside the ninth Footman. A group of one rank fills form->cols; a rank among several fills
 * rows as wide as it wants (move_rank_cols, #855): 5 Footmen before 4 Riflemen stood rows of 3 and 2 across the
 * Riflemen's four. */
static moveFormationRow_t move_formation_row(moveFormation_t const *form, edict_t *const *units, uint32_t index) {
    moveFormationRow_t row = { 0 };
    for (uint32_t s = 0, e; s < form->count; s = e) {
        int32_t const rank = move_unit_formation_rank(units[s]);
        float c = 0;
        for (e = s; e < form->count && move_unit_formation_rank(units[e]) == rank; e++) c = MAX(c, units[e]->collision);
        uint32_t const width = move_rank_width(form, e - s, c, !s && e == form->count);
        for (uint32_t r = s; r < e; r += width) {
            if (r) row.back += r == s ? MOVE_GROUP_RANK_GAP : MOVE_GROUP_DEPTH_SCALE * c + MOVE_GROUP_DEPTH_BASE;
            row.start = r, row.len = MIN(width, e - r), row.coll = c;
            if (index < r + row.len) return row;
        }
    }
    return row;
}

/* Order frontline ranks ahead of backline ranks, then sort each row left to right along the formation axis so
 * parallel movers do not cross paths. Then put the point on the slots' mean, as 1.29.2 does (#793): 7 Footmen in rows
 * of 3, 3 and 1 stood 89, -53 and -198 along from the click, about 12 short of slots at 101, -41 and -183; rows
 * centred on the click would be 142, 0 and -142. */
static void move_sort_formation(edict_t **units, moveFormation_t *form, vec2_t const *center) {
    for (uint32_t i = 1; i < form->count; i++) {
        edict_t *key = units[i];
        int32_t rank = move_unit_formation_rank(key);
        uint32_t j = i;
        while (j > 0) {
            int32_t prev = move_unit_formation_rank(units[j - 1]);
            if (prev < rank || (prev == rank && units[j - 1]->s.number < key->s.number)) break;
            units[j] = units[j - 1];
            j--;
        }
        units[j] = key;
    }
    form->front = 0;
    for (uint32_t start = 0, end; start < form->count; start = end) {
        moveFormationRow_t const row = move_formation_row(form, units, start);
        end = start + row.len;
        form->front += row.back * (float)row.len / (float)form->count;
        for (uint32_t i = start + 1; i < end; i++) {
            edict_t *key = units[i];
            float lat = move_unit_lateral(key, center, &form->right);
            uint32_t j = i;
            while (j > start) {
                float prev = move_unit_lateral(units[j - 1], center, &form->right);
                if (prev < lat || (prev == lat && units[j - 1]->s.number < key->s.number)) break;
                units[j] = units[j - 1];
                j--;
            }
            units[j] = key;
        }
    }
}

/* The columns of a group of several formation ranks, its widest rank's (move_rank_cols); 0 for a group of one rank. */
static uint32_t move_ranks_cols(edict_t *const *units, uint32_t count) {
    uint32_t cols = 0;
    bool mixed = false;
    FOR_LOOP(i, count) {
        uint32_t same = 0;
        FOR_LOOP(j, count) same += move_unit_formation_rank(units[j]) == move_unit_formation_rank(units[i]);
        mixed |= same < count, cols = MAX(cols, move_rank_cols(same));
    }
    return mixed ? cols : 0;
}

/* 1.29.2's group move stands the group in a grid round the point whatever shape it started in, the same for
 * GroupPointOrder (#682) and a player's right-click (#753; docs/games/warcraft-3/group-order-spread.md): up to three
 * in one row across the travel and then ceil(sqrt(n)) columns, 4c + 64 apart across and 2c + 80 along for the
 * group's largest collision c. A player's move used compact slots 2c + 8 apart, so 12 Footmen stood about 70 apart
 * where 1.29.2 stands them 188 by 142. A group of several formation ranks takes its widest rank's columns (#793,
 * #855): 4 Footmen and 4 Riflemen stand two rows of four, 5 Footmen and 5 Riflemen four rows of three and two. */
static moveFormation_t move_setup_formation(edict_t *const *units, uint32_t count, vec2_t const *loc) {
    moveFormation_t form = { .loc = *loc, .count = count };
    float radius = 0;
    FOR_LOOP(i, count) radius = MAX(radius, units[i]->collision);
    form.spacing = MOVE_GROUP_SIDE_SCALE * radius + MOVE_GROUP_SIDE_BASE;
    /* #855: a group of several ranks took ceil(sqrt(n)) columns and one more while its rows outnumbered them, so 5
     * Footmen and 5 Riflemen stood four columns where 1.29.2 stands three, and 3 Footmen and 4 Riflemen three where
     * it stands four. Its widest rank's columns fit every scene measured (formation-ranks.md). */
    form.cols = move_ranks_cols(units, count);
    if (!form.cols)
        form.cols = count <= MOVE_GROUP_ROW_MAX ? MAX(count, 1u) : (uint32_t)ceilf(sqrtf((float)count));
    /* #856: the group is as wide as its widest rank's rows, each at its own spacing. Every row was spaced at the
     * group's largest collision, so 4 Tauren and 4 Headhunters stood two rows of four 256 apart. */
    FOR_LOOP(i, count) {
        int32_t const rank = move_unit_formation_rank(units[i]);
        uint32_t n = 0, w;
        float c = 0;
        bool first = true;
        FOR_LOOP(j, count) {
            bool const same = move_unit_formation_rank(units[j]) == rank;
            first &= !(same && j < i), n += same, c = same ? MAX(c, units[j]->collision) : c;
        }
        if (!first)
            continue;
        w = move_rank_width(&form, n, c, n == count);
        form.extent = MAX(form.extent, (float)(w - 1) * 0.5f * (MOVE_GROUP_SIDE_SCALE * c + MOVE_GROUP_SIDE_BASE) + c);
    }
    return form;
}

static void move_orient_formation(moveFormation_t *form, edict_t *const *units, vec2_t const *center) {
    vec2_t delta = Vector2_sub(&form->loc, center);
    if (Vector2_len(&delta) > 0.001f) {
        Vector2_normalize(&delta);
        form->fwd = delta;
    } else if (form->count > 0) {
        form->fwd = MAKE(vec2_t, cosf(units[0]->facing), sinf(units[0]->facing));
    } else {
        form->fwd = MAKE(vec2_t, 1.0f, 0.0f);
    }
    form->right = MAKE(vec2_t, form->fwd.y, -form->fwd.x);
}

/* Slot index of a sorted formation (move_sort_formation). */
static vec2_t move_formation_slot(moveFormation_t const *form, edict_t *const *units, uint32_t index) {
    if (form->count <= 1) return form->loc;
    moveFormationRow_t const row = move_formation_row(form, units, index);
    uint32_t const col = index - row.start;
    /* A row's outer units stand their rank's collision inside the formation's extent, a short row's too, as 1.29.2's
     * do (#856): Headhunters behind three Tauren 272 out, Peasants 288, Tauren behind four Headhunters 272. */
    float const half = form->extent - row.coll;
    float const side = row.len > 1 ? half * (2.0f * (float)col / (float)(row.len - 1) - 1.0f) : 0.0f;
    float const depth = form->front - row.back;
    return MAKE(vec2_t, form->loc.x + form->fwd.x * depth + form->right.x * side,
                        form->loc.y + form->fwd.y * depth + form->right.y * side);
}

/* A unit that walks with its group: it can move, now or once its hold ends, and is not locked in a spell. Fix (#3314):
 * one inside a gold mine goes too, once it is out; it was left out here, so a player's right-click never reached it. */
static bool move_group_member(edict_t *ent) {
    return S_UnitTakesWalk(ent) && ent->data.UnitBalance->speed > 0 && !S_SpellOrdersLocked(ent);
}

static uint32_t move_collect_selected(gameClient_t *client,
                                   edict_t * *units,
                                   uint32_t max_units,
                                   vec2_t *center) {
    uint32_t count = 0;
    *center = MAKE(vec2_t, 0, 0);

    FOR_CONTROLLABLE_SELECTED_UNITS(client, ent) {
        if (count >= max_units) {
            break;
        }
        if (!move_group_member(ent)) {
            continue;
        }
        units[count++] = ent;
        center->x += ent->s.origin2.x;
        center->y += ent->s.origin2.y;
    }

    if (count > 0) {
        center->x /= count;
        center->y /= count;
    }
    return count;
}

/* Enter travel explicitly: queries never allocate, and Stop/arrival release this record. */
void G_BeginMovement(edict_t *ent) {
    assert(ent);
    G_InitUnitOrders(ent);
    if (!ent->movement) {
        ent->movement = G_AllocMovement();
        ent->movement->last_origin = ent->s.origin2;
        ent->movement->last_distance = -1.0f;
        ent->movement->heading = ent->facing;
    }
}

void move_reset_progress(edict_t *self) {
    G_BeginMovement(self);
    S_MoveCrowdClear(self);
    self->movement->last_origin = self->s.origin2;
    self->movement->last_distance = -1;
    move_local_route_clear(self);
    self->movement->route_resume_valid = false;
    self->movement->route_resume_active = false;
    self->movement->blocked_frames = 0;
    self->movement->dynamic_retry_valid = false;
    self->movement->dynamic_retry_time = 0;
    self->movement->flow_generation = 0;
    self->movement->flow_goal_reached = false;
    self->movement->flow_unreachable = false;
    self->movement->flow_direct = false;
    self->movement->nav_state = MOVE_NAV_NONE;
    self->movement->flow_fallback_goal = NULL;
    self->movement->flow_fallback_state = MOVE_FALLBACK_NONE;
    self->movement->worker_avoid_origin = self->s.origin2;
    self->movement->worker_avoid_heading = self->facing;
    self->movement->worker_avoid_blocked_frames = 0;
    self->movement->worker_avoid_active = false;
    self->movement->egress_valid = false;
    self->movement->group_speed = 0;  /* single-unit/default: travel at own speed */
    self->movement->group_move_id = 0;
    self->movement->leg_started = level.time;
    S_MoveRequestPath(self);
    self->movement->group_goal = (vec2_t){ 0, 0 };
    self->movement->group_speed_checked_at = 0;
    self->movement->group_last_effective_speed = 0;
    self->movement->group_speed_checked = false;
}

void move_cancel_displacement(edict_t *self) {
    if (!self || !self->movement) return;
    self->movement->displacement_active = false;
}

bool move_displacement_active(edict_t const *self) {
    return self && self->movement && self->movement->displacement_active;
}

bool move_displacement_reached(edict_t *self) {
    if (!self || !self->movement || !self->movement->displacement_active) return false;
    if (Vector2_distance(&self->s.origin2, &self->movement->displacement_target) >
        unit_movedistance(self) + MOVE_ARRIVE_TOLERANCE)
        return false;
    if (M_MoveIsValid(self, &self->movement->displacement_target)) {
        self->s.origin2 = self->movement->displacement_target;
        self->s.origin.x = self->s.origin2.x;
        self->s.origin.y = self->s.origin2.y;
        self->s.origin.z = CM_GetHeightAtPoint(self->s.origin2.x, self->s.origin2.y);
        gi.LinkEntity(self);
    }
    move_cancel_displacement(self);
    return true;
}

void move_start_displacement(edict_t *self, vec2_t const *target) {
    if (!self || !target) return;
    move_reset_progress(self);
    self->movement->displacement_target = *target;
    self->movement->displacement_active = true;
    unit_setanimation(self, "walk");
}

/* Holds a speed to the limits retail holds it to: MiscGame's MinUnitSpeed..MaxUnitSpeed, MinBldgSpeed..MaxBldgSpeed
 * for a building type (an uprooted Ancient walks at 40), and the unit type's own UnitBalance minSpd/maxSpd where it
 * sets them (critters keep their 100, the Naga Sea Witch may reach 522). MiscGame.txt's note that maps saved by a
 * Reign of Chaos editor use 25 does not hold in 1.29.2: a slowed Footman on (4)LostTemple.w3m stops at 150 (#1681).
 * Fix (#3245): the maximum wins where the two cross. The minimum did, and LegoWars' Siege Tower (umas=10) ran at 25. */
static float unit_clamp_speed(edict_t const *ent, float speed) {
    UnitBalance_t const *row = ent->data.UnitBalance;
    bool const bldg = row->isBuilding || (ent->data.UnitUI && ent->data.UnitUI->isBuilding);
    float lo = bldg ? game.constants.minBldgSpeed : game.constants.minUnitSpeed;
    float hi = bldg ? game.constants.maxBldgSpeed : game.constants.maxUnitSpeed;
    if (row->minSpeed > 0) lo = row->minSpeed;
    if (row->maxSpeed > 0) hi = row->maxSpeed;
    return MIN(hi, MAX(lo, speed));
}

/* Effective current move speed of a unit (runtime override, else data table). */
static float unit_effective_speed(edict_t *ent) {
    float const base = ent->unitinfo.MoveSpeed > 0 ? ent->unitinfo.MoveSpeed : ent->data.UnitBalance->speed;
    float const human = S_HumanMoveFactor(ent);
    float speed = base, pct;
    /* MiscGame.txt `AgiMoveBonus`: flat movement speed per point of Hero Agility (stock 0; custom maps set >0). */
    if (G_UnitIsHero(ent) && ent->unit_state && game.constants.agiMoveBonus != 0.0f)
        speed += (float)ent->unit_state->hero.agi * game.constants.agiMoveBonus;
    /* Flat bonuses (Boots of Speed) add to the base before the percentage modifiers scale it. */
    speed += unit_status_modifier_total(ent, WC3_STATUS_MOD_MOVE_SPEED_FLAT);
    /* Fix (#1713): the percentages add into one factor, as 1.29.2's do: a Footman (270) under Bloodlust (+25%) and Slow
     * (-60%) walked at 175, not the 135 their product made, and 364 with Endurance Aura's +10%, not 371. Wind Walk's
     * DataB and a speed item's DataA are percentages too: Wind Walk read DataA (a time) times 0.01, and a speed item
     * returned MaxUnitSpeed here whatever the unit's other modifiers. Slow Poison is in the shared status total. */
    pct = unit_status_modifier_total(ent, WC3_STATUS_MOD_MOVE_SPEED_PERCENT) + S_WindWalkMoveBonus(ent) +
          S_ItemSpeedBonus(ent) + S_TinkerEngineeringMoveBonus(ent) + S_UnholyMoveBonus(ent) +
          S_EnduranceMoveBonus(ent) - S_PurgeMoveReduction(ent);
    /* Retail Banish slows movement by authored DataA (stock 50%); other ethereal sources need not. */
    {
        heroabilitystatus_t const *banish = unit_findstatus(ent, MAKEFOURCC('B','H','b','n'));
        if (banish && (!banish->timestamp || banish->timestamp > G_Time())) {
            uint32_t const code = banish->source_ability ? banish->source_ability : MAKEFOURCC('A','H','b','n');
            float const slow = S_SpellData(code, banish->level ? banish->level : 1, 1);
            pct -= slow > 0.0f ? MIN(1.0f, slow) : 0.5f;
        }
    }
    /* Aerial Shackles (a human factor of 0) and Purge's pause hold the unit whatever else it carries. */
    speed *= human > 0.0f && !S_PurgeIsImmobilized(ent) ? MAX(0.0f, human + pct) : 0.0f;
    speed = unit_apply_earthquake_speed(ent, speed);
    /* The product used to be returned as it came: a Slowed Footman walked at 108 and a Blademaster under Endurance
     * Aura ran at 416, where retail stops at 150 and 400. The limits are for a unit that can move: one without a
     * speed keeps 0, and so does one an effect holds through its speed (Aerial Shackles, Purge's pause). */
    if (base <= 0 || (speed <= 0 && !S_UnitCanTranslate(ent))) return 0;
    return unit_clamp_speed(ent, speed);
}

/* 0 once a script took the unit's Move, whatever SetUnitMoveSpeed stored (remove-move.j, #2939). */
float S_UnitMoveSpeed(edict_t *unit) { return G_ActorSkillRemoved(unit, BZ_AMOV) ? 0.0f : unit_effective_speed(unit); }

/* The base speed SetUnitMoveSpeed stores (#900): held to the unit's limits. It stored the
 * number as it came, so a Footman set to 0 read 0 and walked on at its type's 270, and one set to 50 read 50, where
 * 1.29.2's read and walked 150, also on (4)LostTemple.w3m, a Reign of Chaos map; 450 and 600 read 400. A type that
 * does not move (spd 0) keeps the number: not measured. */
float S_UnitSetMoveSpeed(edict_t const *unit, float speed) {
    return unit->data.UnitBalance->speed > 0 ? unit_clamp_speed(unit, speed) : speed;
}

/* Slowest move speed across a group, so the whole group travels at it. */
static float move_group_speed(edict_t *const *units, uint32_t count) {
    float slowest = 0;
    FOR_LOOP(i, count) {
        float const s = unit_effective_speed(units[i]);
        if (s > 0 && (slowest == 0 || s < slowest)) {
            slowest = s;
        }
    }
    return slowest;
}

/* Near-goal band where a Move settles when its exact goal is occupied; creep
 * guard arrival uses the same rule so a creep parked beside a filled anchor
 * counts as home. */
float move_settle_distance(edict_t *ent) {
    return unit_movedistance(ent) + ent->collision + MOVE_SLOT_MARGIN;
}

bool move_should_arrive(edict_t *ent, float move_distance) {
    vec2_t to_goal = Vector2_sub(&ent->goalentity->s.origin2, &ent->s.origin2);
    float const distance = Vector2_len(&to_goal);
    bool near = distance <= move_distance;

    if (!near) {
        /* A near-forward endpoint may be reached without a final turn, but
         * an arbitrary point behind the unit may not be snapped to. */
        vec2_t const direction = { cosf(ent->facing), sinf(ent->facing) };
        float const projected = Vector2_dot(&to_goal, &direction);
        float const lateral = fabsf(to_goal.x * direction.y - to_goal.y * direction.x);
        near = projected >= 0.0f && projected <= move_distance + MOVE_ARRIVE_TOLERANCE &&
               lateral <= MAX(MOVE_ARRIVE_TOLERANCE, ent->collision + MOVE_SLOT_MARGIN);
    }
    if (!near) return false;

    /* Near in Euclidean distance is not necessarily reachable: the final
     * segment must obey the same footprint-aware static legality as routing. */
    return G_UnitHasFlag(ent, UNIT_FLAG_NO_PATHING) ||
        CM_LineIsPathableForRadiusFlags(&ent->s.origin2,
            &ent->goalentity->s.origin2, ent->collision,
            M_UnitStaticPathingFlags(ent));
}

/* move_is_blocked's counter; crowd says the unit is at the crowd standing on its goal (move_at_goal_crowd),
 * which counts as near the goal: a unit sliding round that crowd without gaining ground settles as one beside the
 * goal does. A bound unit waits and is not blocked. */
static bool move_count_blocked(edict_t *ent, float distance, float move_distance, bool crowd) {
    if (!ent->movement || S_UnitIsBound(ent)) return false;
    float const settle_distance = move_distance + ent->collision + MOVE_SLOT_MARGIN;
    if (ent->movement->last_distance >= 0) {
        /* move_last_distance is the *closest* the unit has come to its goal (a
         * watermark), not just the previous frame's distance.  With move-time
         * block-and-slide a unit boxed in near its goal orbits it: distance
         * oscillates but never beats the watermark.  Measuring progress against
         * the best-so-far (instead of frame-to-frame) lets the stuck counter
         * accumulate through the orbit so the unit settles, instead of the
         * lateral motion resetting it every frame and walking forever. */
        float const improvement = ent->movement->last_distance - distance;
        float const moved = Vector2_distance(&ent->s.origin2, &ent->movement->last_origin);
        float const min_progress = MAX(1.0f, move_distance * 0.05f);
        float const min_moved = MAX(1.0f, move_distance * 0.25f);

        /* "Near goal" is judged by the watermark (the closest the unit has
         * ever come), not the current position: once a unit has reached its
         * best distance and can no longer improve on it, it is stuck even if
         * its orbit around the blocked goal momentarily flings it back out
         * past settle_distance. */
        if (improvement >= min_progress) {
            ent->movement->blocked_frames = 0;
            ent->movement->last_distance = distance;     /* advance the watermark */
            S_MoveCrowdNoteProgress(ent);
        } else if (ent->movement->last_distance <= settle_distance || moved < min_moved || crowd) {
            ent->movement->blocked_frames++;             /* near goal, barely moving, or against the goal's crowd */
        } else {
            ent->movement->blocked_frames = 0;           /* far away but still making way */
        }
    } else {
        ent->movement->last_distance = distance;
    }

    ent->movement->last_origin = ent->s.origin2;
    return ent->movement->last_distance <= settle_distance || crowd
        ? ent->movement->blocked_frames >= MOVE_SETTLE_FRAMES
        : ent->movement->blocked_frames >= MOVE_BLOCKED_FRAMES;
}

bool move_is_blocked(edict_t *ent, float distance, float move_distance) { return move_count_blocked(ent, distance, move_distance, false); }
bool S_MoveCountBlocked(edict_t *ent, float distance, float move_distance, bool crowd) { return move_count_blocked(ent, distance, move_distance, crowd); }

/* An attack chase's stall counter (docs/games/warcraft-3/crowd-melee.md). A Footman whose target stood behind its own
 * fighting front line paced along that line, 110 one way and 110 back every 0.5 s, for the whole fight: each tick it
 * moved, so nothing counted it stuck and the detour round standing bodies never ran. Within MOVE_CROWD_REACH of its
 * target a chaser that does not beat its closest distance counts as stalled whether it walks or not, as a Move at
 * the crowd on its point does; move_idle_detour_steer then routes it round the line or stands it. True on each
 * MOVE_SETTLE_FRAMES-th tick of a stall: when the chase may look for another target (attack_retarget_in_crowd). */
bool move_chase_blocked(edict_t *ent) {
    float const dist = Vector2_distance(&ent->s.origin2, &ent->goalentity->s.origin2);
    return move_count_blocked(ent, dist, unit_movedistance(ent), dist <= MOVE_CROWD_REACH) &&
           ent->movement->blocked_frames % MOVE_SETTLE_FRAMES == 0;
}

/* Interaction walkers sometimes stop just outside a blocked building because
 * another worker occupies the final approach lane.  Reuse Move's established
 * near-goal settle window instead of duplicating its margin/frame constants in
 * each behavior.  This only reports true when the unit has both stopped making
 * progress and reached the same near-goal band where an ordinary Move would
 * settle; a wall or disconnected route farther away is not an arrival. */
bool move_is_settled_near_goal(edict_t *ent, float distance, float move_distance) {
    float const settle_distance = move_distance + ent->collision + MOVE_SLOT_MARGIN;
    bool const blocked = move_is_blocked(ent, distance, move_distance);
    return blocked && ent->movement->last_distance <= settle_distance;
}

/* A standing body a mover may count as part of the crowd on its goal: alive, shown, not walking.
 * For Attack-Move crowds, exclude actively fighting units and live enemies so back-line units keep
 * pressing into combat instead of parking behind a fighting front line (#2829). */
static bool move_crowd_body_ex(edict_t const *self, edict_t const *body, bool attack_move) {
    if (!body->inuse || (body->s.renderfx & RF_HIDDEN) || M_IsDead((edict_t *)body) ||
        !((body->svflags & SVF_MONSTER) || G_UnitIsStructure(body)) || move_body_travelling(body))
        return false;
    if (attack_move) {
        if (body->currentmove && body->currentmove->proc == CAbilityAttack && !S_MoveCrowdBodyIsParked(body))
            return false;
        if (S_UnitWeaponsOn(self) && S_CargoAttacksEnabled(self) && S_SpellIsEnemy((edict_t *)self, (edict_t *)body))
            return false;
    }
    return true;
}

/* Whether a body of radius `radius` at `at` touches `body`, within the slot margin Move settles by. */
static bool move_touches(vec2_t const *at, float radius, edict_t const *body) {
    return Vector2_distance(at, &body->s.origin2) <= radius + body->collision + MOVE_SLOT_MARGIN;
}

/* The standing bodies of the crowd query in `box` (filter_blockers for self), at most MOVE_LOCAL_IDLE_BLOCKERS. */
static uint32_t move_crowd_query_ex(edict_t *self, box2_t const *box, edict_t **crowd, bool attack_move) {
    uint32_t count = 0;
    trymove_self = self;
    uint32_t const found = gi.BoxEdicts(box, trymove_colliders, MAX_MOVE_COLLIDERS, filter_blockers);
    FOR_LOOP(i, found)
        if (count < MOVE_LOCAL_IDLE_BLOCKERS && move_crowd_body_ex(self, trymove_colliders[i], attack_move))
            crowd[count++] = trymove_colliders[i];
    return count;
}

/* The body covering a walker's point, once the walker has reached it. A bystander along the route does not count. */
edict_t *S_MoveTouchedOccupant(edict_t *self) {
    edict_t *bodies[MOVE_LOCAL_IDLE_BLOCKERS];
    vec2_t const *goal = &self->goalentity->s.origin2;
    if (G_UnitHasFlag(self, UNIT_FLAG_NO_PATHING) || M_DistanceToGoal(self) > MOVE_CROWD_REACH) return NULL;
    uint32_t const n = move_crowd_query_ex(self, &MAKE(box2_t, *goal, *goal), bodies, false);
    FOR_LOOP(i, n)
        if (Vector2_distance(goal, &bodies[i]->s.origin2) <= bodies[i]->collision &&
            move_touches(&self->s.origin2, self->collision, bodies[i])) return bodies[i];
    return NULL;
}

/* 1.29.2 ends a point move when the unit reaches the crowd already standing on the point: 12 Footmen ordered to one
 * point stop within 4 s of coming within 300 of it, in a cluster of mean radius 86, their orders done
 * (docs/games/warcraft-3/move-crowd-arrival.md). For large armies (64-500+ units, #2829), O(1) settled-neighbor
 * propagation scales past the 64-body MOVE_LOCAL_IDLE_BLOCKERS BFS cap and 512u MOVE_CROWD_REACH ceiling while
 * keeping the inner-core BFS untouched for exact 1-35 unit 1.29.2 parity and non-stamped goal bystanders. */
static bool move_at_goal_crowd_ex(edict_t *self, float distance, float step, bool attack_move) {
    edict_t *crowd[MOVE_LOCAL_IDLE_BLOCKERS];
    bool member[MOVE_LOCAL_IDLE_BLOCKERS] = { false };
    uint32_t queue[MOVE_LOCAL_IDLE_BLOCKERS], head = 0, tail = 0, count;
    vec2_t const *goal = &self->goalentity->s.origin2, *at = &self->s.origin2;
    float const near = self->collision + MOVE_SLOT_MARGIN, reach = distance + near;
    float edge = 0.0f;

    if (S_MoveCrowdTouchesSettled(self, goal, step)) return true;
    if (distance > MOVE_CROWD_REACH) return false;
    count = move_crowd_query_ex(self, &MAKE(box2_t, { goal->x - reach, goal->y - reach },
                                                    { goal->x + reach, goal->y + reach }), crowd, attack_move);
    FOR_LOOP(i, count)
        if (move_touches(goal, self->collision, crowd[i]))
            member[i] = true, queue[tail++] = i;
    while (head < tail) {
        edict_t const *body = crowd[queue[head++]];
        if (move_touches(at, self->collision, body))
            return true;
        edge = MAX(edge, Vector2_distance(&body->s.origin2, goal) + body->collision);
        FOR_LOOP(i, count)
            if (!member[i] && move_touches(&body->s.origin2, body->collision, crowd[i]))
                member[i] = true, queue[tail++] = i;
    }
    return tail && self->movement->last_distance <= edge + self->collision * 2.0f + MOVE_SLOT_MARGIN;
}

static bool move_at_goal_crowd(edict_t *self, float distance, float step) {
    return move_at_goal_crowd_ex(self, distance, step, false);
}

bool S_MoveAttackMoveAtCrowd(edict_t *ent, float distance, float move_distance) {
    if (!ent || !ent->movement || !ent->goalentity || G_UnitHasFlag(ent, UNIT_FLAG_NO_PATHING) ||
        !move_goal_is_waypoint(ent->goalentity) || ent->movement->last_distance < 0.0f)
        return false;
    if (distance <= ent->movement->last_distance - MAX(1.0f, move_distance * 0.05f))
        return false;
    return move_at_goal_crowd_ex(ent, distance, move_distance, true);
}

void S_MoveAttackMovePark(edict_t *ent, vec2_t const *goal) {
    if (!ent || !ent->movement || !goal) return;
    S_MoveCrowdMarkParked(ent, goal);
    ent->movement->blocked_frames = 0;
    ent->movement->path_request = 0;
    move_local_route_clear(ent);
    move_stand_without_translation(ent);
}

/* Parked Attack-Move outer units hold at ease with zero pathing/A* work and periodically probe for a
 * full body-width forward opening (hysteresis band) so minor neighbor nudges never re-wake them (#2829). */
bool S_MoveAttackMoveParkedHold(edict_t *ent, float distance, float move_distance) {
    bool due = false;
    if (!ent || !ent->movement || !ent->goalentity) return false;
    vec2_t const *goal = &ent->goalentity->s.origin2;
    if (!S_MoveCrowdParkedDue(ent, goal, &due)) return false;
    if (!due) {
        move_stand_without_translation(ent);
        return true;
    }
    S_MoveCrowdScheduleRecheck(ent);
    if (distance > 0.001f) {
        vec2_t const dir = Vector2_sub(goal, &ent->s.origin2);
        float const probe_dist = MIN(distance, MAX(move_distance, ent->collision * 2.0f));
        vec2_t const probe = Vector2_mad(&ent->s.origin2, probe_dist / distance, &dir);
        if (M_MoveIsValid(ent, &probe)) {
            S_MoveCrowdClear(ent);
            ent->movement->last_distance = distance;
            ent->movement->blocked_frames = 0;
            return false;
        }
    }
    if (!S_MoveCrowdTouchesSettled(ent, goal, move_distance) &&
        (distance > MOVE_CROWD_REACH || !move_at_goal_crowd_ex(ent, distance, move_distance, true))) {
        S_MoveCrowdClear(ent);
        ent->movement->last_distance = distance;
        ent->movement->blocked_frames = 0;
        return false;
    }
    move_stand_without_translation(ent);
    return true;
}

/* Unit-target Move/Smart is a persistent follow order rather than a snapshot
 * point move. Keep the target entity authoritative so a moving ally can be
 * tracked and the retained goal can be resumed after opportunistic combat. */
static bool follow_target_is_valid(edict_t const *self, edict_t const *target) {
    /* #1626: Move follows even a hostile unit. Smart chooses attack or follow at dispatch.
     * Fix (#3041): the units of a slot nobody plays are followed like any other (1.29.2, unlisted-owner.j). */
    return self && target && target->inuse && (target->svflags & SVF_MONSTER) && !M_IsDead((edict_t *)target) &&
        self->s.player < MAX_PLAYERS && target->s.player < MAX_PLAYERS;
}

static bool follow_can_auto_attack(edict_t const *self) {
    if (!self || !S_CargoAttacksEnabled(self) || self->unit_state->attack1.cooldown <= 0.0f ||
        (self->unit_state->attack1.damageBase <= 0 && self->unit_state->attack1.numberOfDice <= 0)) {
        return false;
    }
    return !level.mapinfo || level.mapinfo->players[self->s.player].playerType != kPlayerTypeNeutral;
}

float G_FollowStopRange(edict_t const *follower, edict_t const *target) {
    if (!follower || !target) return 0.0f;
    /* Fix (#1571, #1595): a follow of a unit stops on a gap between the two collision edges, set as it begins
     * (order_follow_resume); a unit not following this one gets FollowRange. It stopped at FollowRange between centres:
     * 292 from a paused Footman where 1.29.2's stood 359. */
    if (!G_BuildingStays(target))
        return follower->collision + target->collision + (follower->orders && follower->orders->follow_target == target
            ? follower->orders->follow_gap : game.constants.followRange);
    /* Fix (#3009): a building is reached where the two collision circles touch, its authored ucol as a melee attack
     * measures it: 1.29.2's Footman (31) stood 98 to 102 from a Farm (72) and 171 to 175 from a Barracks (144). Its
     * StructureFollowRange changes nothing (follow-building-stop.j with 100 and 200); ours stopped that far out. */
    return follower->collision + G_UnitRowsCollision(target->data.UnitBalance, target->data.UnitData);
}

static bool follow_building_reached(edict_t const *ent, edict_t const *target) {
    return Vector2_distance(&ent->s.origin2, &target->s.origin2) <= G_FollowStopRange(ent, target) ||
        G_FootprintTouches(target, &ent->s.origin2, ent->collision);
}

/* How far from the building's middle the unit arrives on the straight way there, so that a clear way is walked straight:
 * the route to blocked ground ends at any of its sides, and took a Footman round the corner of a Goblin Merchant. */
static float follow_building_stop(edict_t const *ent, edict_t const *target) {
    float const cell = CM_PathCellWorldSize(), circle = G_FollowStopRange(ent, target);
    vec2_t const from = Vector2_sub(&ent->s.origin2, &target->s.origin2);
    float const len = Vector2_len(&from);
    if (!target->pathtex) return circle;
    float const far = MAX(circle, cell * (hypotf(target->pathtex->width, target->pathtex->height) / 2 + 2) + ent->collision);
    if (len > far) return far;
    for (float at = len; at > circle; at -= cell / 4) {
        vec2_t const point = Vector2_mad(&target->s.origin2, at / len, &from);
        if (G_FootprintTouches(target, &point, ent->collision)) return at;
    }
    return circle;
}

/* The walk to a building: up to the touching circles, or to the footprint where its corner or its size keeps the unit
 * off them, as a sale's carrier walks (S_MoveToPawnRange). A building goes nowhere: 1.29.2's order to it is over on
 * arrival (input-order-targets.txt, #3004). So is the order of a unit that others standing there keep away. */
static void follow_building(edict_t *ent, edict_t *target) {
    if (!ent->movement) move_reset_progress(ent);
    if (!follow_building_reached(ent, target) && !move_is_blocked(ent, M_DistanceToGoal(ent), unit_movedistance(ent))) {
        S_MoveToPawnRange(ent, follow_building_stop(ent, target));
        if (!follow_building_reached(ent, target)) return;
    }
    G_FreeMovement(ent);
    ent->orders->follow_target = NULL;
    ent->orders->follow_target_spawn_time = 0;
    ent->goalentity = NULL;
    unit_stand(ent);
}

static void ai_follow_walk(edict_t *ent) {
    edict_t *target = ent->orders->follow_target;
    float distance;
    float follow_range;
    bool standing;

    if (!follow_target_is_valid(ent, target) ||
        ent->orders->follow_target_spawn_time != (target ? target->spawn_time : 0)) {
        ent->orders->follow_target = NULL;
        ent->orders->follow_target_spawn_time = 0;
        if (ent->goalentity == target) ent->goalentity = NULL;
        unit_stand(ent);
        return;
    }

    if (S_AttackFollowStrikes(ent, target)) return; /* a clicked attack on one that can be hit by now (#3082) */
    ent->goalentity = target;
    if (G_BuildingStays(target)) {
        follow_building(ent, target);
        return;
    }
    /* Fix (#1571): a follow of a unit walks to where the unit stood at its last look, not to where it is. Looks come
     * every FOLLOW_LOOK_MSEC from the order and take the unit's place only when it stands
     * in another FOLLOW_SQUARE than at the last one. The follower trailed every frame at its line, 362 from a walking
     * Footman where 1.29.2's trailed at 499 and stood short until its next look (follow-trail.j, follow-restart.j). */
    if (!((level.time - ent->orders->follow_since) % FOLLOW_LOOK_MSEC) &&
        (floorf(target->s.origin2.x / FOLLOW_SQUARE) != floorf(ent->orders->follow_goal.x / FOLLOW_SQUARE) ||
         floorf(target->s.origin2.y / FOLLOW_SQUARE) != floorf(ent->orders->follow_goal.y / FOLLOW_SQUARE))) {
        /* #1635: only a settled follower restarts at FollowRange. Resetting mid-walk stopped the slow
         * Footman at 75 instead of 211 when its mate walked off (follow-cross.j f3). */
        if (Vector2_distance(&ent->orders->follow_goal, &ent->s.origin2) <= G_FollowStopRange(ent, target))
            ent->orders->follow_gap = game.constants.followRange;
        ent->orders->follow_goal = target->s.origin2;
    }
    distance = Vector2_distance(&ent->orders->follow_goal, &ent->s.origin2);
    follow_range = G_FollowStopRange(ent, target);
    standing = G_AnimationHasPrimary(ent->animation, "stand");
    if (distance <= follow_range) {
        G_FreeMovement(ent);
        if (!standing) unit_setanimation(ent, "stand");
        /* Fix (#2982): only beside its leader. 1.29.2's Footman on its way to one walked past the enemy that hit it
         * from 150 behind; standing there it struck back (hit-on-errand.j). It left its way for any enemy in range. */
        if (follow_can_auto_attack(ent) && G_ShouldAcquireThisFrame(ent)) {
            edict_t *enemy = G_FindNearestEnemy(ent, G_AcquisitionRange(ent));
            /* follow-enemy.j: an armed Footman keeps Move on its enemy even inside acquisition range. */
            if (enemy && enemy != target) order_attack(ent, enemy);
        }
        return;
    }

    /* Fix (#1620): a walk starts afresh only when the follow has no movement record, as after it stood on its line.
     * It also restarted on every tick its unit played stand, which since the walk stopped setting its animation
     * here (7b47f3303) is every tick it waits for its route: each reset dropped the route and the closest-reachable
     * approach worked out the tick before, so a follower of a unit it cannot reach stood in its pocket, 481 from
     * the mate where 1.29.2's walked out to 358 (follow-stop.j f450). */
    if (!ent->movement) move_reset_progress(ent);
    if (S_WalkWaits(ent)) return;
    unit_changeangle_policy(ent, MOVE_AVOID_GENERIC, &ent->orders->follow_goal);
    if (ent->movement->flow_unreachable) {
        unit_setanimation(ent, "stand");
        return;
    }
    /* The step that would cross the line lands on it (#1571): 1.29.2's 0.03 s updates stopped its follower within
     * one of them, 356 to 362 from a paused Footman, where a whole 100 ms step stood 346. */
    if (distance - unit_movedistance(ent) < follow_range) {
        vec2_t const dir = Vector2_sub(&ent->orders->follow_goal, &ent->s.origin2);
        vec2_t const to = Vector2_mad(&ent->s.origin2, (distance - follow_range) / distance, &dir);
        if (move_is_valid_policy(ent, &to, MOVE_COLLIDE_UNITS, true)) {
            unit_commit_step(ent, &to);
            return;
        }
    }
    unit_moveindirection(ent);
}

static umove_t follow_move_walk = { "walk", ai_follow_walk, NULL, CAbilityMove, .travel = true };

void order_follow_resume(edict_t *self) {
    edict_t *target;

    if (!self || S_GoldMineWorkerIsInside(self) || G_UnitStandsFast(self)) {
        return;
    }
    target = self->orders->follow_target;
    if (!follow_target_is_valid(self, target) ||
        self->orders->follow_target_spawn_time != (target ? target->spawn_time : 0)) {
        self->orders->follow_target = NULL;
        self->orders->follow_target_spawn_time = 0;
        if (self->goalentity == target) self->goalentity = NULL;
        unit_stand(self);
        return;
    }
    self->goalentity = target;
    self->orders->holding_position = false;
    /* Where the follow stops is set as it begins (G_FollowStopRange, #1595). 1.29.2, follow-near.j with FollowRange
     * 200, 300 and 450 (a war3mapMisc.txt): from beyond FollowRange, edge to edge, the follower stopped on it (255,
     * 360 and 506 between Footman centres, collisions 31); from inside, it walked half the gap, whatever FollowRange,
     * its speed or a move or smart order (Footman 320 -> 190, 200 -> 128; Peasant 320 -> 183).
     * Its looks begin here (ai_follow_walk, #1571). */
    {
        float const gap = Vector2_distance(&self->s.origin2, &target->s.origin2) - self->collision - target->collision;
        self->orders->follow_gap = gap > game.constants.followRange ? game.constants.followRange : MAX(gap, 0.0f) / 2;
        self->orders->follow_goal = target->s.origin2;
        self->orders->follow_since = level.time;
    }
    move_reset_progress(self);
    unit_setmove(self, &follow_move_walk);
}

void order_follow(edict_t *self, edict_t *target) {
    if (!self || G_UnitStandsFast(self) || S_GoldMineWorkerIsInside(self) ||
        !follow_target_is_valid(self, target)) {
        return;
    }
    if (!G_CutChannelForOrder(self)) return; /* #3278 */
    S_SpellCancelChannel(self);
    self->orders->attackmove_waypoint = NULL;
    self->orders->patrol_a = NULL;
    self->orders->patrol_b = NULL;
    self->orders->patrol_target = NULL;
    self->orders->follow_target = target;
    self->orders->follow_target_spawn_time = target->spawn_time;
    self->orders->holding_position = false;
    order_follow_resume(self);
}

static umove_t move_move_hold = { "stand", NULL, NULL, CAbilityMove };

bool move_is_terminal_hold(edict_t const *ent) {
    return ent && ent->currentmove == &move_move_hold;
}

static void move_hold(edict_t *ent) {
    if (ent->orders->guard_state == GUARD_RETURNING) {
        /* Treat the normal near-goal blocked settle as completion of the
         * internal guard return; do not strand the unit in an active Move pose. */
        ent->orders->guard_state = GUARD_NONE;
        ent->goalentity = NULL;
        unit_stand(ent);
        return;
    }
    /* A terminal blocked/unreachable Move is complete for queue purposes.
     * Continue a Shift chain instead of stranding pending commands behind the
     * legacy hold pose. */
    if (G_UnitStartNextQueuedOrder(ent)) return;
    /* Before switching to the terminal Hold state (and A_MOVE_LEAVE),
     * let an internal Wander Move return to idle. Ordinary orders retain
     * their existing Hold behaviour. */
    if (S_UnitAbilityEvent(ent, A_MOVE_BLOCKED)) return;
    ent->build = NULL;
    ent->s.renderfx &= ~RF_NO_UBERSPLAT;
    ent->s.ability = 0;
    ent->movement->last_distance = 0;
    ent->movement->blocked_frames = 0;
    G_EndCurrentOrder(ent); /* 1.29.2 reads 0 for a unit stopped short of an unreachable point (#683) */
    unit_setmove(ent, &move_move_hold);
}

/* Even a one-step Move must respect PropWindow. Arrival may snap a short
 * legal segment, but may not translate that segment while facing away. */
static bool move_arrival_turn_pending(edict_t *ent, vec2_t const *endpoint) {
    vec2_t const delta = Vector2_sub(endpoint, &ent->s.origin2);
    if (Vector2_len(&delta) <= 0.001f) return false; /* already there */
    return fabsf(angle_wrap(atan2f(delta.y, delta.x) - ent->facing)) >=
        ent->unitinfo.PropWindow;
}

/* A point order's private waypoint, not a unit or a building the Move walks to. */
static bool move_goal_is_waypoint(edict_t const *goal) {
    return goal->route && goal->s.number >= level.waypoints.base && goal->s.number - level.waypoints.base < level.waypoints.count;
}

uint32_t move_goal_generation(edict_t const *goal) { return move_goal_is_waypoint(goal) ? goal->route->serial : goal->spawn_time; }

/* A flood of other orders can wrap the waypoint ring while a detour
 * waits. Recover the issued point before costing or walking the leg,
 * without issuing a new order or losing the request's place. */
static bool move_ensure_goal(edict_t *ent) {
    if (!ent->goalentity || !ent->goalentity->inuse) return false;
    if (ent->movement->active_move_goal_generation == move_goal_generation(ent->goalentity)) return true;
    if (!move_goal_is_waypoint(ent->goalentity) || ent->movement->group_move_id) return false;
    uint32_t const id = G_GetCurrentOrderId(ent);
    vec2_t point;
    if ((id != G_OrderId("move") && id != G_OrderId("smart")) || !G_GetIssuedOrderPoint(ent, &point)) return false;
    vec2_t target = point;
    if (!G_UnitHasFlag(ent, UNIT_FLAG_NO_PATHING)) M_MoveStandPoint(ent, &point, &target);
    ent->goalentity = Waypoint_addShared(&target);
    if (!ent->goalentity) return false;
    ent->movement->active_move_goal_generation = move_goal_generation(ent->goalentity);
    return true;
}

/* Only an issued ground walk to the click. Guard returns, ability staging points, formation
 * slots and pathing-disabled scripted moves still need their own exact destinations. */
static bool move_point_walk(edict_t *ent) {
    vec2_t point;
    uint32_t const id = G_GetCurrentOrderId(ent);
    return (id == G_OrderId("move") || id == G_OrderId("smart") || S_OrderIdAttacks(id)) &&
        G_GetIssuedOrderPoint(ent, &point) && Vector2_distance(&point, &ent->goalentity->s.origin2) < EPSILON &&
        move_goal_is_waypoint(ent->goalentity) && !G_UnitHasFlag(ent, UNIT_FLAG_NO_PATHING) &&
        !unit_is_flying(ent);
}

/* #1601, #2024. The last update of a walk can end short of the target cell centre. */
static float move_update_travel(uint32_t phase, float dist, float step) {
    if (dist <= MOVE_POINT_RANGE) return 0;
    float const ms = (dist - MOVE_POINT_RANGE) * FRAMETIME / step;
    return (ceilf((phase + ms) / MOVE_TURN_STEP) * MOVE_TURN_STEP - phase) * step / FRAMETIME;
}

/* Intermediate points use the forward step starting on this frame. The final arrival
 * check accounts for the step since the previous frame. */
static float move_point_travel(edict_t *ent, float dist, float step) {
    return move_update_travel(move_step_phase(ent), dist, step);
}

static float move_item_share(edict_t *ent, float before);

/* Finish a clear resource approach within point range, keeping static collision on the whole line. */
bool S_MoveWorkerArrival(edict_t *ent, vec2_t const *goal, float before) {
    vec2_t const dir = Vector2_sub(goal, &ent->s.origin2);
    float const dist = Vector2_len(&dir), step = unit_movedistance(ent);
    if (!ent->movement->flow_direct || step <= 0 || dist > step + MOVE_POINT_RANGE) return false;
    if (dist <= MOVE_POINT_RANGE) return true;
    float const travel = move_point_travel(ent, dist, step);
    if (travel > step || (ent->unitinfo.TurnSpeed > 0 && ent->movement->leg_started &&
        travel > step * move_item_share(ent, before))) return false;
    vec2_t const at = Vector2_mad(&ent->s.origin2, MIN(travel / dist, 1.0f), &dir);
    return unit_snap_to_point_ignore_units(ent, &at);
}

/* Count from the start of the leg so the final fraction of a tick depends on the walk length. */
bool S_MovePointArrival(edict_t *ent, float step) {
    vec2_t const *goal = &ent->goalentity->s.origin2;
    vec2_t const dir = Vector2_sub(goal, &ent->s.origin2);
    float const dist = Vector2_len(&dir);
    if (step <= 0 || dist > step + MOVE_POINT_RANGE || !ent->movement ||
        (move_cell_walker(ent) && ent->movement->leg_started == level.time) ||
        !move_point_walk(ent) || move_arrival_turn_pending(ent, goal) ||
        !move_should_arrive(ent, step + MOVE_POINT_RANGE) || !M_MoveIsValid(ent, goal))
        return false;
    float const travel = move_point_travel(ent, dist, step);
    if (travel > step) return false;
    /* A cell walker also stops short on a free approach (td-wave.j). It can walk through
     * an idle unit on the way, but the last update must leave it a free cell of its own. */
    vec2_t const at = dist > 0 ? Vector2_mad(&ent->s.origin2, MIN(travel / dist, 1.0f), &dir) : ent->s.origin2;
    if (move_cell_walker(ent) && !G_CanRepositionUnitAt(ent, &at)) return false;
    if (travel > 0 && dist > 0) {
        if (!M_MoveIsValid(ent, &at)) return false;
        unit_commit_step(ent, &at);
    }
    return true;
}

/* A Move that reached its goal, or the crowd on it: the ability may take the arrival over, a creep walking back to its
 * guard post is home, and stand starts any queued Shift order. Stamp the arrived point for O(1) crowd propagation. */
static void move_finish_arrival(edict_t *ent) {
    vec2_t const goal = ent->goalentity ? ent->goalentity->s.origin2 : ent->s.origin2;
    bool const waypoint = ent->goalentity && move_goal_is_waypoint(ent->goalentity);
    if (S_UnitAbilityMoveArrive(ent)) return;
    if (ent->orders->guard_state == GUARD_RETURNING)
        ent->orders->guard_state = GUARD_NONE, ent->goalentity = NULL;
    else if (waypoint && !G_UnitQueuedOrderCount(ent))
        S_MoveCrowdMarkSettled(ent, &goal);
    ent->stand(ent);
}

/* A collision-zero walker can pass straight through an idle one, but cannot end its point order in
 * the same cell (#969). Keep the shared waypoint intact. Stop on the approach in a free cell of the
 * nearest available ring. In a deep crowd a walker already inside the ring keeps going out to a
 * free spot. It still yields on the way and turns back towards the click before standing. */
static bool move_cell_arrival(edict_t *ent, float distance, float step) {
    vec2_t const *goal = &ent->goalentity->s.origin2, *at = &ent->s.origin2;
    vec2_t spot;
    if (distance > MOVE_CROWD_REACH || !move_goal_is_waypoint(ent->goalentity) || !move_cell_walker(ent))
        return false;
    moveCellGoal_t const action = S_MoveCellGoal(ent, step, &spot);
    if (action == MOVE_CELL_NONE) return false;
    if (action == MOVE_CELL_STOP) {
        float const facing = atan2f(goal->y - spot.y, goal->x - spot.x);
        unit_turn_toward(ent, facing, move_turn_count(0));
        if (fabsf(angle_wrap(facing - ent->facing)) > EPSILON)
            move_stand_without_translation(ent);
        else {
            if (Vector2_distance(at, &spot) > EPSILON) unit_commit_step(ent, &spot);
            move_finish_arrival(ent);
        }
        return true;
    }
    if (ent->movement->yield_until > level.time) {
        move_stand_without_translation(ent);
        return true;
    }
    unit_changeangle_towards_point(ent, &spot);
    /* A full step can skip over the free cell and make the next update turn back.
     * The outside corner is only a steering point, so keep going past it. */
    float const left = Vector2_distance(at, &spot);
    if (action == MOVE_CELL_APPROACH && step > 0 && left > MOVE_POINT_RANGE && left < step + MOVE_POINT_RANGE)
        move_step_share(ent, MIN(1.0f, move_point_travel(ent, left, step) / step));
    else
        unit_moveindirection(ent);
    return true;
}

/* #1491, #1563: a point walk or item approach starts on the first movement update after the order or the
 * turn into PropWindow. The old whole step on the order frame fired the item a tick early.
 * At 1.00 s the first update is 1.02, or 1.05 after one turn (item-use-order.j). */
static float move_item_share(edict_t *ent, float before) {
    uint32_t const start = ent->movement->leg_started;
    float const share = move_turn_share(ent, before);
    uint32_t const first = S_NextMoveUpdate(start);
    if (first >= level.time) return 0;
    return MIN(share, (level.time - first) / (float)FRAMETIME);
}

void S_MoveChaseStep(edict_t *self, float before) {
    move_step_share(self, move_idle_start(self) ? move_item_share(self, before) : 1.0f);
}

/* Attack-move shares the yield stand with plain Move so crossing and overtaken walkers hold their line (#2738). */
bool S_MoveYieldStand(edict_t *self) {
    if (!self || !self->movement || self->movement->yield_until <= level.time) return false;
    if (self->movement->path_request) unit_facefrom(self, self->movement->leg_started);
    move_stand_without_translation(self);
    return true;
}

/* Resource approaches use the same first movement update as a point walk.
 * The mine and drop-off still allow workers to share the approach. */
void S_MoveWorkerStep(edict_t *self, float before, bool ignore_units) {
    if (!ignore_units && self->movement->yield_until > level.time) {
        move_stand_without_translation(self);
        return;
    }
    bool const timed = self->unitinfo.TurnSpeed > 0 && self->movement->leg_started;
    float const share = timed ? move_item_share(self, before) : 1;
    if (ignore_units) unit_moveindirection_policy(self, MOVE_IGNORE_UNITS, share);
    else move_step_share(self, share);
}

/* End a spell or sale approach on the first movement update in reach. Each order supplies
 * its available share of the frame after turning and owns the transition out of the walk. */
static float move_limit_reach(edict_t *ent, float reach, float share) {
    float const step = unit_movedistance(ent) * MOVE_TURN_STEP / FRAMETIME;
    float const gap = Vector2_distance(&ent->s.origin2, &ent->goalentity->s.origin2) - reach;
    if (gap <= 0 || step <= 0) return 0;
    return MIN(ceilf(gap / step) * MOVE_TURN_STEP / FRAMETIME, share);
}

/* The movement update after entering the adjacent cell ends a corner approach.
 * Spending the whole frame carried mirrored walkers past the measured stop (#2259).
 * This only caps the proposed stride. The sale checks the actual position after avoidance. */
static float move_contact_share(edict_t *unit, float share) {
    if (!unit->goalentity->pathtex || share <= 0) return share;
    vec2_t const dir = { cosf(unit->facing), sinf(unit->facing) };
    float const step = unit_movedistance(unit);
    uint32_t const start = level.time - (uint32_t)roundf(share * FRAMETIME);
    for (uint32_t at = S_NextMoveUpdate(start); at < level.time; at += MOVE_TURN_STEP) {
        float const part = (at - start) / (float)FRAMETIME;
        vec2_t const point = Vector2_mad(&unit->s.origin2, step * part, &dir);
        if (G_FootprintTouches(unit->goalentity, &point, unit->collision))
            return MIN(share, (at + MOVE_TURN_STEP - start) / (float)FRAMETIME);
    }
    return share;
}

/* #2259: routing to a merchant's blocked centre pulled even a clear south approach sideways.
 * Aim at the handoff if the carrier fits all the way there. Keep the shop as the route goal
 * around obstacles and use ordinary idle-unit avoidance on the open approach. */
void S_MoveToPawnRange(edict_t *self, float reach) {
    if (self->movement->leg_started == level.time) return;
    float const before = self->facing;
    vec2_t const *shop = &self->goalentity->s.origin2;
    vec2_t const from = Vector2_sub(&self->s.origin2, shop);
    vec2_t const end = Vector2_mad(shop, reach / Vector2_len(&from), &from);
    uint8_t const flags = M_UnitStaticPathingFlags(self);
    bool const clear = CM_LineIsPathableForRadiusFlags(&self->s.origin2, &end, self->collision, flags);
    unit_changeangle_policy(self, MOVE_AVOID_GENERIC, clear ? &end : NULL);
    float const share = move_contact_share(self, move_item_share(self, before));
    move_step_share(self, clear ? move_limit_reach(self, reach, share) : share);
}

/* #2249: corpse spells get the movement updates since this leg started. */
static float move_reach_share(edict_t *ent, float reach) {
    float const updates = move_turn_count(ent->movement->leg_started);
    return move_limit_reach(ent, reach, updates * MOVE_TURN_STEP / FRAMETIME);
}

/* The walk on to where an ordered attack lost its target (s_attack_lost.c) is a Move under the attack's order. Its
 * waypoint's collision is the distance at which the order is done, from whichever side the unit gets there. */
static float move_lost_reach(edict_t const *ent) {
    return S_OrderIdAttacks(G_GetCurrentOrderId(ent)) ? ent->goalentity->collision : 0;
}

static void ai_move_walk(edict_t *ent) {
    /* RemoveUnit retires the handle after the frame. Its last pass
     * must not stop a walker just created in the same lane (#1608). */
    if (G_IsDeferredFree(ent) || G_GuardReturnScan(ent)) return;
    /* Move's destination may be a private waypoint or an interaction entity.
     * Reused edict slots must not silently become this order's destination. */
    if (!ent->movement || !move_ensure_goal(ent)) {
        ent->stand(ent); /* includes FIFO handoff */
        return;
    }
    float distance = M_DistanceToGoal(ent);
    float move_distance = unit_movedistance(ent);
    float const settle_distance = move_distance + ent->collision + MOVE_SLOT_MARGIN;
    float const lost = move_lost_reach(ent);
    bool blocked;

    if ((lost > 0 && distance <= lost) || G_HeldOrderIsOver(ent)) {
        ent->stand(ent);
        return;
    }
    if (S_WalkWaits(ent)) return;

    bool const item = S_SpellIsItemApproach(ent->goalentity);
    bool const first = ent->movement->last_distance < 0 && level.time - ent->movement->leg_started <= FRAMETIME;
    bool const at_turn = ent->movement->flow_direct && ent->movement->path.valid &&
        Vector2_distance(&ent->s.origin2, &ent->movement->path.waypoint) <= MOVE_POINT_RANGE;
    bool const starting = move_timed_point(ent) &&
        !memcmp(&ent->movement->last_origin, &ent->s.origin2, sizeof(vec2_t));
    if (starting && !move_turn_count(ent->movement->leg_started)) return;
    if (item && ent->movement->leg_started == level.time) return;
    if (move_displacement_active(ent) && !move_displacement_reached(ent)) {
        unit_changeangle(ent);
        unit_moveindirection(ent);
        return;
    }

    if (ent->movement && ent->movement->flow_fallback_state == MOVE_FALLBACK_APPLIED &&
        ent->movement->flow_fallback_goal == ent->goalentity &&
        ent->movement->flow_fallback_goal_spawn == ent->goalentity->spawn_time &&
        ent->movement->flow_fallback_revision == CM_GetPathRevision() &&
        Vector2_distance(&ent->movement->flow_fallback_target,
                         &ent->goalentity->s.origin2) < 0.01f &&
        Vector2_distance(&ent->s.origin2, &ent->movement->flow_fallback_approach) <=
            move_distance + MOVE_ARRIVE_TOLERANCE &&
        CM_LineIsPathableForRadiusFlags(&ent->s.origin2,
            &ent->movement->flow_fallback_approach, ent->collision,
            M_UnitStaticPathingFlags(ent))) {
        /* A construction detour is staging, so the authored destination
         * remains active until the footprint changes. */
        bool const staging = move_has_active_construction();
        if (move_arrival_turn_pending(ent, &ent->movement->flow_fallback_approach)) {
            vec2_t const direction = Vector2_sub(&ent->movement->flow_fallback_approach, &ent->s.origin2);
            unit_apply_heading(ent, &direction, MOVE_AVOID_GENERIC);
            move_stand_without_translation(ent);
            return;
        }
        if (!M_MoveIsValid(ent, &ent->movement->flow_fallback_approach)) {
            move_stand_without_translation(ent);
            return;
        }
        if (Vector2_distance(&ent->s.origin2, &ent->movement->flow_fallback_approach) <= move_distance)
            unit_commit_step(ent, &ent->movement->flow_fallback_approach);
        if (staging) {
            move_stand_without_translation(ent);
            return;
        }
        if (S_UnitAbilityMoveArrive(ent)) return;
        if (ent->goalentity && move_goal_is_waypoint(ent->goalentity) && !G_UnitQueuedOrderCount(ent))
            S_MoveCrowdMarkSettled(ent, &ent->goalentity->s.origin2);
        ent->stand(ent);
        return;
    }

    if (move_cell_arrival(ent, distance, move_distance)) return;
    if (S_MovePointArrival(ent, move_distance)) {
        move_finish_arrival(ent);
        return;
    }
    if (move_should_arrive(ent, move_distance)) {
        if (move_arrival_turn_pending(ent, &ent->goalentity->s.origin2)) {
            if (G_UnitHasFlag(ent, UNIT_FLAG_NO_PATHING))
                unit_changeangle_towards_point(ent, &ent->goalentity->s.origin2);
            else
                unit_changeangle(ent);
            move_stand_without_translation(ent);
            return;
        }
#ifdef WC3_DEBUG_BUILD
        if (ent->class_id == MAKEFOURCC('h','p','e','a'))
            fprintf(stderr, "WC3_BUILD move-arrive unit=%ld origin=(%.1f,%.1f) target=(%.1f,%.1f) distance=%.1f goal=%ld\n",
                    (long)(ent - g_edicts), ent->s.origin2.x, ent->s.origin2.y,
                    ent->goalentity ? ent->goalentity->s.origin2.x : 0.0f,
                    ent->goalentity ? ent->goalentity->s.origin2.y : 0.0f,
                    distance, ent->goalentity ? (long)(ent->goalentity - g_edicts) : -1L);
#endif
        /* Snap exactly onto the goal only if that spot is actually free; if the
         * goal is occupied (e.g. ordered onto another unit, or an attack target)
         * stop where we are rather than overlapping it. */
        if (M_MoveIsValid(ent, &ent->goalentity->s.origin2))
            unit_commit_step(ent, &ent->goalentity->s.origin2);
        move_finish_arrival(ent);
    } else {
        /* Fix (#3099): Kaboom!'s walk to a place a unit stands on ends as it touches that unit. 1.29.2's Goblin gave up
         * beside it, alive (spell-order-rest.j); ours kept its order there for good. */
        bool const onto = S_SpellWalksOntoPoint(ent->goalentity);
        if (onto && S_MoveTouchedOccupant(ent)) {
            move_finish_arrival(ent);
            return;
        }
        /* Only a point order ends at the goal's crowd, and only a unit that gained no ground this frame asks. */
        bool const crowd = !G_UnitHasFlag(ent, UNIT_FLAG_NO_PATHING) && (move_goal_is_waypoint(ent->goalentity) || onto) &&
            ent->movement->last_distance >= 0 && distance > ent->movement->last_distance - MAX(1.0f, move_distance * 0.05f) &&
            move_at_goal_crowd(ent, distance, move_distance);
        blocked = move_count_blocked(ent, distance, move_distance, crowd);
        /* Another walker is stepping round this one (move_step_round): stand and keep the order. The stand counts as
         * a stalled step does, so one standing at the crowd on its goal settles there as a blocked one would. */
        if (S_MoveYieldStand(ent)) {
            if (blocked && crowd) move_finish_arrival(ent);
            return;
        }

        /* Plain Move owns a private destination, so location-aware steering
         * uses the mover footprint and retargets a disconnected click before
         * this behavior treats an unresolved route as terminal. */
        if (G_UnitHasFlag(ent, UNIT_FLAG_NO_PATHING)) {
            /* Scripted pathing-disabled units must keep their authored point
             * order. Static route fields can redirect them away from the
             * trigger even though movement itself ignores those blockers. */
            unit_changeangle_towards_point(ent, &ent->goalentity->s.origin2);
            move_route_wait_diag(ent, false, MOVE_DIAG_NONE);
            unit_moveindirection(ent);
            return;
        }
        if (move_take_departure(ent)) return;
        /* A side step is direct, before the leg has a route. Charge the turn back to
         * the route to this step or a rear walker immediately refills its old cell. */
        bool const hop = ent->movement->nav_state == MOVE_NAV_SIDE_HOP;
        bool const departing = hop || (ent->movement->flow_direct && ent->movement->nav_state == MOVE_NAV_NONE);
        if (hop && move_round_rear(ent)) return;
        if (hop && move_departure[ent->s.number].held) {
            if (ent->movement->yield_until > ent->movement->leg_started && move_continue_hop(ent)) return;
            /* A follower checks again after the held-cell wait. Checking
             * every frame sent it round the leader a full step too early. */
            ent->movement->yield_until = level.time + 4 * MOVE_TURN_STEP;
            unit_facefrom(ent, ent->movement->leg_started);
            move_stand_without_translation(ent);
            return;
        }
        if (hop) ent->movement->nav_state = MOVE_NAV_NONE;
        float const before = ent->facing;
        vec2_t end;
        unit_changeangle_policy(ent, MOVE_AVOID_GENERIC, S_SpellStraightApproach(ent, &end) ? &end : NULL);

        if (ent->movement->flow_unreachable &&
            ent->movement->flow_fallback_state == MOVE_FALLBACK_APPLIED) {
            /* The correction was just selected; navigate towards it on the
             * next tick rather than overriding it with a raw-click heading. */
            return;
        }

        if (ent->movement->flow_unreachable) {
            vec2_t approach;
            vec2_t direction;
            /* A map edit may disconnect the authored point. Keep the order
             * and use a legal approach if the bounded search can provide it. */
            if (CM_ClosestReachablePointForRadiusFlags(&ent->s.origin2,
                                                       &ent->goalentity->s.origin2,
                                                       ent->collision,
                                                       M_UnitStaticPathingFlags(ent),
                                                       &approach)) {
#ifdef WC3_DEBUG_BUILD
                if (ent->class_id == MAKEFOURCC('h','p','e','a'))
                    fprintf(stderr, "WC3_BUILD move-approach unit=%ld from=(%.1f,%.1f) approach=(%.1f,%.1f) target=(%.1f,%.1f) goal=%ld\n",
                            (long)(ent - g_edicts), ent->s.origin2.x, ent->s.origin2.y,
                            approach.x, approach.y, ent->goalentity->s.origin2.x,
                            ent->goalentity->s.origin2.y, (long)(ent->goalentity - g_edicts));
#endif
                /* unit_changeangle() normally owns this fallback. Keep the
                 * original waypoint authoritative if it could not install a
                 * temporary approach route for this tick. */
            }
            /* The closest-cell query can return the original point even when
             * the flow interpolation has no descending neighbour. Use the
             * persistent A* accelerator for the actual detour before falling
             * back to local steering; a cinematic move must not be cancelled. */
            if (unit_accel_direction_to_point(ent, &ent->goalentity->s.origin2,
                                              ent->collision, &direction)) {
                ent->movement->flow_unreachable = false;
                ent->movement->flow_direct = false;
                unit_apply_heading(ent, &direction, MOVE_AVOID_GENERIC);
                unit_moveindirection(ent);
                return;
            }
            /* Disconnected or search-exhausted: never charge at the blocked
             * click along the old heading. A subsequent revision/retry may
             * produce a legal approach; the original order remains intact. */
            ent->movement->nav_state = MOVE_NAV_BLOCKED_RETRY;
            return;
        }
        if (!ent->movement->flow_direct && !ent->movement->path.valid && !ent->movement->flow_generation &&
            !ent->movement->route_resume_active) {
            move_route_wait_diag(ent, true, MOVE_DIAG_ROUTE_WAIT);
            move_stand_without_translation(ent);
            return; /* resumable route field is still being built */
        }
        move_route_wait_diag(ent, false, MOVE_DIAG_NONE);
        if (ent->movement->flow_goal_reached) {
            /* A location order whose private waypoint is unreachable ends at
             * the closest legal cell.  Wait there in the stand pose; the order
             * stays alive (nothing is consumed) and resumes when the route
             * becomes reachable again.  Reachable waypoints always settle inside
             * `settle_distance` first, so this branch only covers offset route
             * ends such as a destination inside blocked pathing. */
            if (move_has_active_construction()) {
                if (!G_AnimationHasPrimary(ent->animation, "stand"))
                    unit_setanimation(ent, "stand");
            } else {
                /* The point Move owns its legal adjusted raster endpoint. Its
                 * ability callback/queue, not the routing system, completes it. */
                if (S_UnitAbilityMoveArrive(ent)) return;
                if (ent->goalentity && move_goal_is_waypoint(ent->goalentity) && !G_UnitQueuedOrderCount(ent))
                    S_MoveCrowdMarkSettled(ent, &ent->goalentity->s.origin2);
                ent->stand(ent);
            }
            return;
        }

        /* Retail move orders keep trying when another unit temporarily blocks
         * the path.  Preserve the old near-goal settle behavior so an occupied
         * final slot does not orbit forever, but do not cancel a distant move
         * merely because local avoidance failed for a short period. */
        if (blocked && crowd) {
            /* At the crowd on its goal for MOVE_SETTLE_FRAMES without gaining ground: the point move is done, as in
             * 1.29.2 (move_at_goal_crowd). It used to keep trying while that crowd stood in its final lane, circling
             * it until something else stopped the unit. */
            move_finish_arrival(ent);
            return;
        }
        if (blocked && ent->movement->last_distance <= settle_distance &&
            ent->movement->flow_fallback_state != MOVE_FALLBACK_APPLIED &&
            !(ent->movement->local_route.valid &&
              (ent->movement->local_route.status == CM_ROUTE_PARTIAL ||
               ent->movement->local_route.dynamic_detour))) {
            moveIdleSnapshot_t stationary;
            move_idle_snapshot(ent, ent->goalentity, &ent->goalentity->s.origin2, ent->collision, &stationary);
            /* A temporarily occupied final lane must not turn the order into
             * permanent Hold: retry after the body leaves or find a detour. */
            if (move_idle_segment_blocked(&ent->s.origin2,
                                           &ent->goalentity->s.origin2, &stationary))
                return;
            /* A partial/local approach or explicit corrected endpoint is
             * still in progress, even when near the authored click. */
            move_hold(ent);
            return;
        }
        if (blocked)
            ent->movement->blocked_frames = 0;
        float const reach = S_SpellCorpseReach(ent);
        float share = reach > 0 ? move_reach_share(ent, reach) : item || starting ? move_item_share(ent, before) :
                      departing ? move_turn_share(ent, before) : 1.0f;
        /* Starting a sector search takes until the next movement update. The td-wave.j
         * walkers first moved at 1.02 and left the next sector turn at 3.51. */
        if ((first || at_turn) && ent->movement->flow_direct && ent->movement->path.valid) {
            uint32_t const at = first ? ent->movement->leg_started : level.time;
            share = MIN(share, (FRAMETIME - (S_NextMoveUpdate(at) - at)) / (float)FRAMETIME);
        }
        move_step_share(ent, lost > 0 ? move_limit_reach(ent, lost, share) : share);
    }
}

static umove_t move_move_walk = { "walk", ai_move_walk, NULL, CAbilityMove, .travel = true };

/* Identify the ordinary walk move so spell approach orders can detect replacement. */
bool move_is_active_order_walk(edict_t const *ent) {
    return ent && ent->currentmove == &move_move_walk;
}

/* Set the unit's move target and begin walking, or wait to while the unit is bound (s_bind.c).
 * goalentity must be a waypoint or any entity whose origin is the destination. */
void order_move(edict_t *self, edict_t *target) {
    if (S_GoldMineWorkerIsInside(self))
        return;
    if (G_UnitStandsFast(self) || S_UnitIsCycloned(self))
        return;
    S_SpellCancelChannel(self);
    move_cancel_displacement(self);
    {
        abilityCall_t call = MAKE(abilityCall_t, .entity = target);
        S_UnitAbilityEventWithCall(self, A_MOVE_START, &call);
    }
    self->goalentity = target;
    self->unit_state->attack_target_spawn_time = 0;
    self->orders->attackmove_waypoint = NULL;
    self->orders->patrol_a = NULL;
    self->orders->patrol_b = NULL;
    self->orders->patrol_target = NULL;
    self->orders->follow_target = NULL;
    self->orders->holding_position = false;
#ifdef WC3_DEBUG_BUILD
    if (self->class_id == MAKEFOURCC('h','p','e','a'))
        fprintf(stderr, "WC3_BUILD move-order unit=%ld origin=(%.1f,%.1f) target=(%.1f,%.1f) goal=%ld\n",
                (long)(self - g_edicts), self->s.origin2.x, self->s.origin2.y,
                target->s.origin2.x, target->s.origin2.y, (long)(target - g_edicts));
#endif
    /* A replacement point order during a stride keeps moving. Preserve the last
     * position until move_count_blocked takes the next sample. */
    vec2_t const last = move_is_active_order_walk(self) && self->movement ?
        self->movement->last_origin : self->s.origin2;
    move_reset_progress(self);
    self->movement->last_origin = last;
    if (level.timer_at) self->movement->leg_started = level.timer_at;
    self->movement->active_move_goal_generation = move_goal_generation(target);
    unit_setmove(self, &move_move_walk);
    /* No route heading exists at submission time. Hold the stand pose instead
     * of showing a walking unit facing its previous, often opposite, heading. */
    unit_setanimation(self, "stand");
}

/* A player's group move or attack-move ("smart", "move" or "attack") to a point: every selected unit that can walk gets
 * its slot round the point, and the group walks in formation while the player's preference says so. 1.29.2 treats both
 * orders alike (#792): an attack-moving group walked at its slowest member's speed and ended in the move's slots. A
 * group's move shares one route field to the point.
 * Fix (#3004): a move that did not wait behind Shift walked the unit here and skipped the point order, so it raised no
 * issued-order event, GetUnitCurrentOrder read 0 on the way and a transforming unit set off at once. 1.29.2 issues
 * every player's walk as an order with the click as its point (input-order-events.j). */
bool S_MovePlayerGroupOrder(edict_t *clent, vec2_t const *location, cstring_t order) {
    edict_t *units[MAX_SELECTED_ENTITIES];
    moveSlot_t reserved[MAX_SELECTED_ENTITIES];
    vec2_t center;
    bool issued = false;
    uint32_t num_units = move_collect_selected(clent->client, units, MAX_SELECTED_ENTITIES, &center);
    bool const queued = clent->client->menu.order_queued;
    edict_t *route_waypoint;

    if (num_units == 0) {
        return false;
    }
    moveFormation_t form = move_setup_formation(units, num_units, location);
    if (num_units > 1) {
        move_orient_formation(&form, units, &center);
        move_sort_formation(units, &form, &center);
    }
    /* A multi-unit move travels at the slowest member's speed so the group stays together (WC3), while the player's
     * formation preference, flipped by Alt, is on (g_formation.c); off, and for a lone unit, each keeps its own speed
     * (cap 0) and no group. The slots stay: the units still spread round the point. */
    bool const formation = num_units > 1 && G_OrderKeepsFormation(clent->client);
    float const group_speed = formation ? move_group_speed(units, num_units) : 0;
    /* Per-map monotonic IDs are saved with queued legs; no pointer-based group
     * registry survives unit removal or save/load. A single unit needs no ID. */
    uint32_t group_id = 0;
    if (formation) {
        group_id = ++level.next_group_move_id;
        if (!group_id) group_id = ++level.next_group_move_id;
    }
    route_waypoint = num_units > 1 && !queued && strcmp(order, "attack") ? Waypoint_add(location) : NULL;

    /* All spots before the first order, so that the searches share one map with the units on it and their answers
     * (sv_routing_nearby.h). Each of a unit's hundreds of candidates had a map of its own: a click deep in a wood
     * stopped the game for 1.5 s on a PC. An order may start triggers, which may move units; hence not within. */
    CM_BeginPathingBatch();
    FOR_LOOP(i, num_units) {
        edict_t *ent = units[i];
        vec2_t preferred = move_formation_slot(&form, units, i);
        vec2_t target;

        if (num_units == 1) {
            M_MoveStandPoint(ent, location, &target); /* #685: a lone unit resolves an unreachable click from itself */
        } else if (G_UnitHasFlag(ent, UNIT_FLAG_NO_PATHING)) {
            /* Fix (#2814): 1.29.2 keeps group formation slots over building footprints for
             * SetUnitPathing(u, false), matching flyers instead of snapping slots off towers. */
            target = preferred;
        } else if (!move_find_reserved_slot(location,
                                     &preferred,
                                     ent->collision,
                                     M_UnitStaticPathingFlags(ent),
                                     form.spacing,
                                     num_units,
                                     reserved,
                                     i,
                                     &target)) {
            target = *location;
            CM_ClosestPathablePointForRadiusFlags(location, ent->collision, M_UnitStaticPathingFlags(ent), &target);
        }
        reserved[i] = (moveSlot_t){ target, ent->collision };
    }
    CM_EndPathingBatch();
    FOR_LOOP(i, num_units) {
        /* Queued units may reach this leg at different times, so retain the
         * resolved per-unit slot and speed in the unit's own FIFO. */
        issued |= unit_issue_point_order(units[i], order, &MAKE(pointOrderParams_t, .point = &reserved[i].point, .queue = queued,
            .issuer_player = clent->client->ps.number, .group_speed = group_speed, .group_move_id = group_id,
            .group_goal = location, .shared_route = route_waypoint));
    }
    return issued;
}

/* A player's walk to a point: the group's move, and a move-confirmation effect back to the commanding client
 * (svc_temp_entity / TE_MOVE_CONFIRMATION). */
static bool move_player_walk(edict_t *clent, vec2_t const *location, cstring_t order) {
    bool const issued = S_MovePlayerGroupOrder(clent, location, order);
    if (issued) G_SendPointConfirmation(clent, location, false);
    return issued;
}

/* The Move button's click issues "move", a right click on the ground or the minimap "smart", as 1.29.2's do (#3004). */
bool move_selectlocation(edict_t *clent, vec2_t const *location) { return move_player_walk(clent, location, "move"); }

bool S_MoveSmartClick(edict_t *clent, vec2_t const *location) { return move_player_walk(clent, location, "smart"); }

/* GroupPointOrder's move and attack (1.29.2 measured on a flat map, docs/games/warcraft-3/group-order-spread.md, #682):
 * the group stands in move_setup_formation's grid, walks at its slowest member's speed, and every unit's issued point,
 * as triggers read it, is the group's. A unit that cannot walk with the group (immobile, inside a gold mine, past
 * MAX_SELECTED_ENTITIES), and every other order, is issued to the point unit by unit as before. Fix: the attack went
 * unit by unit to the bare point, so 12 Footmen ended packed 102 from it on Lost Temple, 192 across; 1.29.2's stood in
 * the move's grid, 224 from it and 571 across (tools/parity/probes/group-attack-spread.j), and two attack-moved
 * blocks met on a front that narrow (docs/games/warcraft-3/crowd-melee.md#the-front). "AImove", the order of a
 * computer's captain, is such a move too, and the native answers false to it (aimove-group.j, #2139). */
bool S_MoveScriptGroupOrder(edict_t *const *group, uint32_t count, uint32_t order, vec2_t const *point) {
    edict_t *units[MAX_SELECTED_ENTITIES];
    moveSlot_t reserved[MAX_SELECTED_ENTITIES];
    bool member[MAX_SELECTED_ENTITIES] = { false };
    vec2_t center = { 0, 0 };
    uint32_t n = 0, group_id;
    moveFormation_t form;
    float speed;
    bool any = false;
    bool const captains = order == ORDER_ID_AI_MOVE;
    cstring_t const name = captains || order == G_StringOrderId("move") ? "move" : order == G_StringOrderId("attack") ? "attack" : NULL;

    FOR_LOOP(i, name ? MIN(count, MAX_SELECTED_ENTITIES) : 0)
        member[i] = group[i] && !M_IsDead(group[i]) && move_group_member(group[i]) && !S_GoldMineWorkerIsInside(group[i]);
    FOR_LOOP(i, MIN(count, MAX_SELECTED_ENTITIES)) {
        if (!member[i]) continue;
        units[n++] = group[i];
        center = Vector2_add(&center, &group[i]->s.origin2);
    }
    FOR_LOOP(i, count)
        if (n < 2 || i >= MAX_SELECTED_ENTITIES || !member[i]) any |= G_IssuePointOrderById(group[i], order, point);
    if (n < 2) return any;
    center = Vector2_scale(&center, 1.0f / (float)n);
    form = move_setup_formation(units, n, point);
    move_orient_formation(&form, units, &center);
    move_sort_formation(units, &form, &center);
    speed = move_group_speed(units, n);
    group_id = ++level.next_group_move_id;
    if (!group_id) group_id = ++level.next_group_move_id;
    CM_BeginPathingBatch(); /* as in S_MovePlayerGroupOrder */
    FOR_LOOP(i, n) {
        vec2_t const preferred = move_formation_slot(&form, units, i);
        uint8_t const flags = M_UnitStaticPathingFlags(units[i]);
        vec2_t target = *point;
        if (G_UnitHasFlag(units[i], UNIT_FLAG_NO_PATHING)) {
            target = preferred;
        } else if (!move_find_reserved_slot(point, &preferred, units[i]->collision, flags, form.spacing, n, reserved, i, &target)) {
            CM_ClosestPathablePointForRadiusFlags(point, units[i]->collision, flags, &target);
        }
        reserved[i] = (moveSlot_t){ target, units[i]->collision };
    }
    CM_EndPathingBatch();
    FOR_LOOP(i, n) {
        any |= unit_issue_point_order(units[i], name, &MAKE(pointOrderParams_t, .point = &reserved[i].point, .issuer_player = units[i]->s.player,
            .group_speed = speed, .group_move_id = group_id, .group_goal = point, .movement_event_id = captains ? order : 0)) && !captains;
    }
    return any;
}

static bool move_selecttarget(edict_t *clent, edict_t *target) { return S_FollowClick(clent, target, "move"); }

void S_MoveCommand(edict_t *clent) {
    UI_AddCancelButton(clent);
    clent->client->menu.on_entity_selected = move_selecttarget;
    clent->client->menu.on_location_selected = move_selectlocation;
    clent->client->menu.supports_order_queue = true;
}
