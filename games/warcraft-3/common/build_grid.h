#ifndef WC3_BUILD_GRID_H
#define WC3_BUILD_GRID_H

/* Where a structure's centre snaps on the build grid, shared by the game (a build order's G_SnapBuildingPoint,
 * CreateUnit's G_PlaceCreatedStructure) and the client's build cursor ghost (CL_GameSnapBuildCursor), so the ghost
 * stands where the server will build. Measured in 1.29.2: docs/games/warcraft-3/create-structure-snap.md. */
#include "common/common.h"
#include <math.h>

#define WC3_BUILD_GRID 64.0f // world units; the build grid a structure's footprint corners stay on
#define WC3_BUILD_CELL 32.0f // world units; one pathing cell, one path-texture texel, half a grid step

/* An even ground footprint extends one cell farther west and south (#2516). Classify the snapshot
 * on the authored grid without reading the server's live pathmap. */
static inline bool WC3_EvenGroundFootprint(entityState_t const *state) {
    uint32_t const ground = EF_UNIT | EF_GROUND_CONFORM;
    if ((state->flags & ground) != ground || (state->flags & (EF_BUILDING | EF_SELECTION_CIRCLE_ON_WATER))) return false;
    if (state->ground_offset != 0 || !isfinite(state->collision) || state->collision <= 0) return false;
    return !(CM_FootprintCellsForSize(state->collision, WC3_BUILD_CELL) & 1);
}

/* Where the model of a unit in this snapshot stands: on the footprint's centre, continuously, including between cell
 * centres (#2516). The client places the unit with it and the game the art the unit wears (#3109). */
static inline void WC3_PositionModel(entityState_t const *state, vec3_t *origin) {
    if (!WC3_EvenGroundFootprint(state)) return;
    origin->x -= WC3_BUILD_CELL * 0.5f;
    origin->y -= WC3_BUILD_CELL * 0.5f;
}

/* One axis of a centre with a path texture TEXELS wide: truncated toward zero to the grid, then half a step further
 * from zero when the footprint is an odd number of grid steps wide, which keeps the corners on the grid. A Farm (4
 * texels) asked for at -1016 stands at -960, a Ziggurat (6) at -992; 0 counts as positive (a Ziggurat at 0 stands at
 * 32). */
static inline float WC3_SnapBuildAxis(float v, uint32_t texels) {
    return truncf(v / WC3_BUILD_GRID) * WC3_BUILD_GRID + ((texels / 2) & 1 ? copysignf(WC3_BUILD_CELL, v) : 0.0f);
}

/* A centre for a footprint of WIDTH x HEIGHT texels; a structure with no path texture (0) floors to the pathing cell.
 * TODO: the no-texture case is unmeasured in 1.29.2; it keeps the floor it always had. */
static inline void WC3_SnapBuildPoint(vec2_t *p, uint32_t width, uint32_t height) {
    if (!width || !height)
        *p = MAKE(vec2_t, floorf(p->x / WC3_BUILD_CELL) * WC3_BUILD_CELL, floorf(p->y / WC3_BUILD_CELL) * WC3_BUILD_CELL);
    else
        *p = MAKE(vec2_t, WC3_SnapBuildAxis(p->x, width), WC3_SnapBuildAxis(p->y, height));
}

/* Whether a path-texture texel is part of the footprint: it stamps anything. color32_t.b holds the file's red
 * (no-walk), so reading only .b skipped the blue-only ring round a Town Hall's 12x12 or a Gold Mine's 8x8 centre;
 * 1.29.2 checks the whole texture, for a build order (#1646) and for CreateUnit (#1787) alike. */
static inline bool WC3_PathTexelUsed(color32_t texel) { return texel.r || texel.g || texel.b; }

#endif
