#ifndef S_MOVE_IDLE_H
#define S_MOVE_IDLE_H

#include "s_skills.h"

#define MOVE_LOCAL_IDLE_BLOCKERS 64 // bodies; max stationary blockers captured for one local crowd detour search
#define MOVE_IDLE_GRID_DIM 16u // buckets per axis; 16x16 bitmask grid indexes <=64 blockers in O(1) per sample (#2775)
#define MOVE_IDLE_SQRT_BAND 1e-4f // relative; d2 within this band of radius^2 falls back to sqrtf to match Vector2_distance

_Static_assert(MOVE_LOCAL_IDLE_BLOCKERS <= 64, "idle blocker spatial grid requires <= 64 blockers per uint64_t");

/* Transient local stationary-body snapshot owned by move_idle_detour_steer and M_ChaseCrowded (stack-lived, never saved). */
typedef struct {
    vec2_t positions[MOVE_LOCAL_IDLE_BLOCKERS];
    float radii[MOVE_LOCAL_IDLE_BLOCKERS];
    float r2_low[MOVE_LOCAL_IDLE_BLOCKERS];
    float r2_high[MOVE_LOCAL_IDLE_BLOCKERS];
    box2_t cells[MOVE_LOCAL_IDLE_BLOCKERS];
    edict_t *crossing;
    uint32_t count, boxes;
    int width;
    bool indexed;
    box2_t bounds;
    float inv_w, inv_h;
    uint64_t box_grid[MOVE_IDLE_GRID_DIM * MOVE_IDLE_GRID_DIM];
    uint64_t circle_grid[MOVE_IDLE_GRID_DIM * MOVE_IDLE_GRID_DIM];
} moveIdleSnapshot_t;

void S_MoveIdleBuildIndex(moveIdleSnapshot_t *snapshot);
bool S_MoveIdleBlocked(vec2_t const *point, void *opaque);

#endif
