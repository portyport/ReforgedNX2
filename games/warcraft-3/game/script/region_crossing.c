#include "region_walk.h"
#include "jass/jass.h"
#include "skills/s_skills.h"

/* A movement update can enter a region before the accepted step ends. Commit only
 * up to that update. The remaining distance belongs to this frame and this order. */
typedef struct walkPart_s {
    struct walkPart_s *next;
    edict_t *unit, *goal;
    uint32_t spawn, generation;
    vec2_t point, end;
    walkTiming_t timing;
} walkPart_t;

typedef struct { walkPart_t *head; } walkBatch_t; /* in the order of walk_compare */

static walkBatch_t *collecting;

/* How many waypoints were handed out since the one `unit` walks to: the fewer, the later its order came. A walk to
 * anything else (a unit, an item) counts as the oldest; who comes first there is not measured. */
static uint32_t walk_age(edict_t const *unit) {
    uint32_t const count = level.waypoints.count;
    uint32_t const slot = unit->goalentity ? (uint32_t)(unit->goalentity - g_edicts) - level.waypoints.base : count;
    return slot < count ? (level.waypoints.cursor + count - 1 - slot) % count : UINT32_MAX;
}

/* Which of two units that cross in one tick comes first. Fix (#3196): 1.29.2 takes the one that was ordered last
 * (region-moment-order.j); ours went by entity. Units sent to one point share its waypoint, and the newer one counts as
 * the one ordered later. */
static int walk_compare(edict_t const *a, edict_t const *b) {
    uint32_t const left = walk_age(a), right = walk_age(b);
    if (left != right) return left < right ? -1 : 1;
    return (a->serial < b->serial) - (a->serial > b->serial);
}

static int compare_walkers(void const *a, void const *b) {
    return walk_compare(*(edict_t *const *)a, *(edict_t *const *)b);
}

/* The region triggers of the units that moved in this frame's entity pass. A filter can move or remove a later one. */
void G_TouchWalkers(edict_t **walkers, uint32_t count) {
    qsort(walkers, count, sizeof(*walkers), compare_walkers);
    FOR_LOOP(i, count) {
        edict_t *ent = walkers[i];
        if (ent->inuse && G_UnitIsWorldActive(ent) && memcmp(&ent->old_origin, &ent->s.origin2, sizeof(vec2_t)))
            G_TouchRegions(ent, &ent->old_origin);
    }
}

static bool walk_crosses(vec2_t const *from, vec2_t const *to) {
    if (floorf(from->x / REGION_CELL_SIZE) == floorf(to->x / REGION_CELL_SIZE) &&
        floorf(from->y / REGION_CELL_SIZE) == floorf(to->y / REGION_CELL_SIZE)) return false;
    uint32_t const words = (G_EventRegistryHighWater() + 63) / 64;
    FOR_LOOP(i, words) {
        uint64_t bits = level.events.touch_trigger_mask[i];
        while (bits) {
            event_t const *event = &level.events.handlers[64 * i + __builtin_ctzll(bits)];
            bits &= bits - 1;
            if (!event->inuse || (event->type != EVENT_GAME_ENTER_REGION && event->type != EVENT_GAME_LEAVE_REGION))
                continue;
            region_t const *region = G_RegionFromHandle(event->region);
            bool const enter = event->type == EVENT_GAME_ENTER_REGION;
            if (region && G_RegionContains(region, from) != enter && G_RegionContains(region, to) == enter)
                return true;
        }
    }
    return false;
}

vec2_t G_WalkCrossing(edict_t *unit, vec2_t end, walkTiming_t timing) {
    if (!collecting || timing.stride <= 0) return end;
    vec2_t const from = unit->s.origin2, delta = Vector2_sub(&end, &from);
    float const distance = Vector2_len(&delta);
    for (float d = timing.first; d < distance; d += timing.stride) {
        vec2_t const at = Vector2_mad(&from, d / distance, &delta);
        if (!walk_crosses(&from, &at) || !M_MoveIsValid(unit, &at)) continue;
        walkPart_t *part = gi.MemAlloc(sizeof(*part));
        if (!part) {
            fprintf(stderr, "Region walk: cannot retain the rest of the step, stopping at crossing\n");
            return at;
        }
        *part = (walkPart_t){ .unit = unit, .goal = unit->goalentity, .spawn = unit->spawn_time,
            .generation = move_goal_generation(unit->goalentity), .point = at, .end = end,
            .timing = { timing.stride, timing.stride } };
        walkPart_t **link = &collecting->head;
        while (*link && walk_compare(unit, (*link)->unit) >= 0) link = &(*link)->next;
        part->next = *link, *link = part;
        return at;
    }
    return end;
}

/* Filters and actions can both replace the order, move the unit, or remove it. */
static bool walk_continues(walkPart_t const *part) {
    edict_t *u = part->unit;
    return G_UnitIsWorldActive(u) && u->spawn_time == part->spawn && !G_IsDeferredFree(u) && !M_IsDead(u) &&
        !G_UnitHasFlag(u, UNIT_FLAG_PAUSED) && S_UnitCanTranslate(u) && u->movement &&
        (move_is_active_order_walk(u) || S_AttackMoveWalking(u)) &&
        u->goalentity == part->goal && part->goal->inuse && move_goal_generation(part->goal) == part->generation &&
        !memcmp(&u->s.origin2, &part->point, sizeof(vec2_t)) && M_MoveIsValid(u, &part->end);
}

static void walk_resume(walkBatch_t *batch) {
    walkPart_t *part = batch->head;
    *batch = (walkBatch_t){0};
    while (part) {
        walkPart_t *next = part->next;
        if (walk_continues(part)) {
            edict_t *u = part->unit;
            u->old_origin = part->point;
            collecting = batch;
            u->s.origin2 = G_WalkCrossing(u, part->end, part->timing);
            collecting = NULL;
            u->s.origin.x = u->s.origin2.x;
            u->s.origin.y = u->s.origin2.y;
            M_CheckGround(u);
            gi.LinkEntity(u);
            G_TouchRegions(u, &u->old_origin);
        }
        gi.MemFree(part);
        part = next;
    }
}

void G_RunEntityFrame(void) {
    walkBatch_t batch = {0};
    walkBatch_t *outer = collecting;
    collecting = &batch;
    G_RunEntities();
    collecting = NULL;
    /* #1848, #1732: drain the entity pass in this frame, including swings, damage and deaths.
     * Only a split walk can need another pass. Each split consumes at least one movement update. */
    G_RunEvents();
    jass_runevents(level.vm);
    while (batch.head) {
        uint32_t const before = level.events.write;
        walk_resume(&batch);
        if (level.events.write != before) {
            G_RunEvents();
            jass_runevents(level.vm);
        }
    }
    collecting = outer;
}
