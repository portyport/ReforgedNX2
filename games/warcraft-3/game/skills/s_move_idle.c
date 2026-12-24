/* Spatial bitmask index for local stationary-body detour predicates (#2775).
 * move_idle_blocked used to scan up to 64 boxes (through libshared's Box2_containsPoint PLT) and 64 circles
 * on every A* edge sample, consuming ~33% of server CPU in sustained Footman Frenzy melee combat.
 * A 16x16 grid of uint64_t masks over the snapshot's union AABB gives identical half-open box and circle answers
 * in O(1) while rejecting points outside the local crowd immediately. */
#include <float.h>

#include "s_move_idle.h"

#define MOVE_IDLE_GRID_PAD 0.01f // world units; pads bucket extents so float rounding never misses a boundary blocker

static inline bool move_idle_box_contains(box2_t const *box, vec2_t const *point) {
    return point->x >= box->min.x && point->y >= box->min.y &&
        point->x < box->max.x && point->y < box->max.y;
}

static inline int move_idle_grid_clamp(float v) {
    int const i = (int)floorf(v);
    if (i < 0) return 0;
    return i >= (int)MOVE_IDLE_GRID_DIM ? (int)MOVE_IDLE_GRID_DIM - 1 : i;
}

static void move_idle_stamp(uint64_t *grid, box2_t const *bounds, float inv_w, float inv_h,
                            float min_x, float min_y, float max_x, float max_y, uint64_t bit) {
    int const x0 = move_idle_grid_clamp((min_x - bounds->min.x - MOVE_IDLE_GRID_PAD) * inv_w);
    int const x1 = move_idle_grid_clamp((max_x - bounds->min.x + MOVE_IDLE_GRID_PAD) * inv_w);
    int const y0 = move_idle_grid_clamp((min_y - bounds->min.y - MOVE_IDLE_GRID_PAD) * inv_h);
    int const y1 = move_idle_grid_clamp((max_y - bounds->min.y + MOVE_IDLE_GRID_PAD) * inv_h);
    for (int y = y0; y <= y1; y++) {
        uint64_t *row = grid + (uint32_t)y * MOVE_IDLE_GRID_DIM;
        for (int x = x0; x <= x1; x++) row[x] |= bit;
    }
}

void S_MoveIdleBuildIndex(moveIdleSnapshot_t *snapshot) {
    if (!snapshot || (!snapshot->count && !snapshot->boxes)) {
        if (snapshot) snapshot->indexed = false;
        return;
    }
    box2_t bounds = { { FLT_MAX, FLT_MAX }, { -FLT_MAX, -FLT_MAX } };
    FOR_LOOP(i, snapshot->boxes) {
        box2_t const *b = &snapshot->cells[i];
        bounds.min.x = MIN(bounds.min.x, b->min.x), bounds.min.y = MIN(bounds.min.y, b->min.y);
        bounds.max.x = MAX(bounds.max.x, b->max.x), bounds.max.y = MAX(bounds.max.y, b->max.y);
    }
    FOR_LOOP(i, snapshot->count) {
        float const r = snapshot->radii[i], r2 = r * r;
        snapshot->r2_low[i] = r2 * (1.0f - MOVE_IDLE_SQRT_BAND);
        snapshot->r2_high[i] = r2 * (1.0f + MOVE_IDLE_SQRT_BAND);
        bounds.min.x = MIN(bounds.min.x, snapshot->positions[i].x - r);
        bounds.min.y = MIN(bounds.min.y, snapshot->positions[i].y - r);
        bounds.max.x = MAX(bounds.max.x, snapshot->positions[i].x + r);
        bounds.max.y = MAX(bounds.max.y, snapshot->positions[i].y + r);
    }
    bounds.min.x -= MOVE_IDLE_GRID_PAD, bounds.min.y -= MOVE_IDLE_GRID_PAD;
    bounds.max.x += MOVE_IDLE_GRID_PAD, bounds.max.y += MOVE_IDLE_GRID_PAD;
    snapshot->bounds = bounds;
    snapshot->inv_w = (float)MOVE_IDLE_GRID_DIM / MAX(1.0f, bounds.max.x - bounds.min.x);
    snapshot->inv_h = (float)MOVE_IDLE_GRID_DIM / MAX(1.0f, bounds.max.y - bounds.min.y);
    memset(snapshot->box_grid, 0, sizeof(snapshot->box_grid));
    memset(snapshot->circle_grid, 0, sizeof(snapshot->circle_grid));
    FOR_LOOP(i, snapshot->boxes) {
        box2_t const *b = &snapshot->cells[i];
        move_idle_stamp(snapshot->box_grid, &bounds, snapshot->inv_w, snapshot->inv_h,
                        b->min.x, b->min.y, b->max.x, b->max.y, 1ULL << i);
    }
    FOR_LOOP(i, snapshot->count) {
        float const r = snapshot->radii[i];
        move_idle_stamp(snapshot->circle_grid, &bounds, snapshot->inv_w, snapshot->inv_h,
                        snapshot->positions[i].x - r, snapshot->positions[i].y - r,
                        snapshot->positions[i].x + r, snapshot->positions[i].y + r, 1ULL << i);
    }
    snapshot->indexed = true;
}

bool S_MoveIdleBlocked(vec2_t const *point, void *opaque) {
    moveIdleSnapshot_t const *snapshot = opaque;
    if (snapshot->indexed) {
        if (!move_idle_box_contains(&snapshot->bounds, point)) return false;
        int gx = (int)((point->x - snapshot->bounds.min.x) * snapshot->inv_w);
        int gy = (int)((point->y - snapshot->bounds.min.y) * snapshot->inv_h);
        if (gx >= (int)MOVE_IDLE_GRID_DIM) gx = (int)MOVE_IDLE_GRID_DIM - 1;
        if (gy >= (int)MOVE_IDLE_GRID_DIM) gy = (int)MOVE_IDLE_GRID_DIM - 1;
        uint32_t const cell = (uint32_t)gy * MOVE_IDLE_GRID_DIM + (uint32_t)gx;
        for (uint64_t mask = snapshot->box_grid[cell]; mask; mask &= mask - 1)
            if (move_idle_box_contains(&snapshot->cells[__builtin_ctzll(mask)], point)) return true;
        for (uint64_t mask = snapshot->circle_grid[cell]; mask; mask &= mask - 1) {
            uint32_t const i = (uint32_t)__builtin_ctzll(mask);
            float const dx = point->x - snapshot->positions[i].x, dy = point->y - snapshot->positions[i].y;
            float const d2 = dx * dx + dy * dy;
            if (d2 > snapshot->r2_high[i]) continue;
            if (d2 < snapshot->r2_low[i] || sqrtf(d2) < snapshot->radii[i]) return true;
        }
        return false;
    }
    FOR_LOOP(i, snapshot->boxes)
        if (move_idle_box_contains(&snapshot->cells[i], point)) return true;
    FOR_LOOP(i, snapshot->count) {
        float const dx = point->x - snapshot->positions[i].x, dy = point->y - snapshot->positions[i].y;
        float const d2 = dx * dx + dy * dy, r2 = snapshot->radii[i] * snapshot->radii[i];
        if (d2 > r2 * (1.0f + MOVE_IDLE_SQRT_BAND)) continue;
        if (d2 < r2 * (1.0f - MOVE_IDLE_SQRT_BAND) || sqrtf(d2) < snapshot->radii[i]) return true;
    }
    return false;
}
