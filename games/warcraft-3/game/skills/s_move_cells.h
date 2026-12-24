#ifndef S_MOVE_CELLS_H
#define S_MOVE_CELLS_H

#include "s_skills.h"

#define MOVE_POINT_RANGE 16.0f // world units; first movement update inside this radius ends a point walk (move-end.j)

/* A temporary steering point for this frame. Only STOP can change the walker's
 * resting position. The issued order and its shared waypoint stay intact. */
typedef enum {
    MOVE_CELL_NONE,
    MOVE_CELL_PASS,
    MOVE_CELL_APPROACH,
    MOVE_CELL_STOP
} moveCellGoal_t;

moveCellGoal_t S_MoveCellGoal(edict_t *ent, float step, vec2_t *spot);

#endif
