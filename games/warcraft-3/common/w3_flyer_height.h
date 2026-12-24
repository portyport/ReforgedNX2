#ifndef W3_FLYER_HEIGHT_H
#define W3_FLYER_HEIGHT_H

#include "common/common.h"
#include "games/warcraft-3/common/terrain.h"
#include <float.h>
#include <math.h>

/* The ground 1.29.2 measures a flyer's height from: not the one under it but a coarse copy that stands over every hill
 * near it. The copy has a point in the middle of every 2 by 2 cells, which holds the highest surface in the square of 3
 * by 3 cells around it, and is bilinear between its points. Measured in #3118 (tools/parity/probes/input-flyer-ground.j,
 * docs/games/warcraft-3/unit-altitude.md). */
#define W3_FLYER_NODE (2 * TILE_SIZE) // world units between two points of the copy

/* What a flyer clears at a vertex, off the map the edge's: the ground, or the water over a submerged vertex. A dry one
 * keeps a water level too, which does not count. `water` is the tileset's Water.slk height in tiles. */
static inline float W3_FlyerVertexZ(war3map_t const *map, float water, int x, int y) {
    war3mapVertex_t const *v = (war3mapVertex_t const *)map->vertices +
        (size_t)MAX(0, MIN((int)map->height - 1, y)) * map->width + MAX(0, MIN((int)map->width - 1, x));
    float const ground = DECODE_HEIGHT((float)v->accurate_height) + v->level * TILE_SIZE - HEIGHT_COR;
    return v->water ? MAX(ground, W3_WaterSurfaceHeight(v->waterlevel, water)) : ground;
}

/* The copy's point (nx, ny). The surface is bilinear in each cell, so only the vertices in the square and the places
 * where its edge cuts a cell in half can be highest. */
static inline float W3_FlyerNodeZ(war3map_t const *map, float water, int nx, int ny) {
    static int const reach[] = { -3, -2, 0, 2, 3 }; // half cells
    float top = -FLT_MAX;
    FOR_LOOP(i, sizeof(reach) / sizeof(*reach)) FOR_LOOP(j, sizeof(reach) / sizeof(*reach)) {
        float const x = 2 * nx + 1 + reach[i] * 0.5f, y = 2 * ny + 1 + reach[j] * 0.5f; /* vertices from the corner */
        int const x0 = (int)floorf(x), x1 = (int)ceilf(x), y0 = (int)floorf(y), y1 = (int)ceilf(y);
        top = MAX(top, (W3_FlyerVertexZ(map, water, x0, y0) + W3_FlyerVertexZ(map, water, x1, y0) +
                        W3_FlyerVertexZ(map, water, x0, y1) + W3_FlyerVertexZ(map, water, x1, y1)) / 4);
    }
    return top;
}

/* The copy's height at a world point; 0 without a map. */
static inline float W3_FlyerHeight(war3map_t const *map, float water, vec2_t const *point) {
    if (!map || !map->vertices || !map->width || !map->height) return 0;
    float const x = (point->x - map->center.x) / W3_FLYER_NODE - 0.5f, y = (point->y - map->center.y) / W3_FLYER_NODE - 0.5f;
    int const nx = (int)floorf(x), ny = (int)floorf(y);
    float const tx = x - nx, ty = y - ny;
    return LerpNumber(LerpNumber(W3_FlyerNodeZ(map, water, nx, ny), W3_FlyerNodeZ(map, water, nx + 1, ny), tx),
                      LerpNumber(W3_FlyerNodeZ(map, water, nx, ny + 1), W3_FlyerNodeZ(map, water, nx + 1, ny + 1), tx), ty);
}

#endif
