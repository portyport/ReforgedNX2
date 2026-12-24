#ifndef W3_CAMERA_HEIGHT_H
#define W3_CAMERA_HEIGHT_H

#include "common/common.h"
#include "games/warcraft-3/common/terrain.h"
#include <math.h>

/* The ground 1.29.2's camera target stands on (GetCameraTargetPositionZ with a zero Z offset), which is not the ground
 * under the target (GetLocationZ) but a smoothed copy of it, measured in #1233 (tools/parity/probes/camera-height-bump.py,
 * docs/games/warcraft-3/camera-height.md):
 * the map's mean ground over blocks of 4 by 4 cells, between block centres bilinear, read at the target and at eight
 * points 500 units off it on each axis, weighted 1 at the target and the corners and 1.5 on the axes. A single raised
 * vertex, the edges of Element TD's cliffs and points between block centres all match it to the 0.001 JASS prints.
 * The game composes the camera's height from it (CM_GetCameraHeightAtPoint) and the renderer draws the camera on it
 * (R_W3CameraHeightAtPoint), so both read the same function of the map's vertices. */
#define W3_CAMERA_BLOCK 4 // terrain cells per side of a camera block (512 units): single-vertex bumps reach whole blocks
#define W3_CAMERA_RING 500.0f // world units; the outer samples' offset on each axis, 12 short of a block (#1233)
#define W3_CAMERA_AXIS_WEIGHT 1.5f // weight of the four samples on the axes; target and diagonals weigh 1, all 11

/* A vertex's ground in world units, as the game and renderer decode it (common/terrain.h); off the map, the edge's. */
static inline float W3_CameraVertexZ(war3map_t const *map, int x, int y) {
    war3mapVertex_t const *v = (war3mapVertex_t const *)map->vertices +
        (size_t)MAX(0, MIN((int)map->height - 1, y)) * map->width + MAX(0, MIN((int)map->width - 1, x));
    return DECODE_HEIGHT(v->accurate_height) + v->level * TILE_SIZE - HEIGHT_COR;
}

/* Block (bx, by)'s mean ground: the mean of its cells' corner means, so a vertex on a block's border counts half to
 * each side, as the bumps measured. Off the map the edge block's.
 * TODO: a map whose cells are not a multiple of 4 has a part block at its top and right edges, read here with the edge
 * vertices repeated; and how 1.29.2 reads beyond the outermost block centres is not measured (#1233). */
static inline float W3_CameraBlockZ(war3map_t const *map, int bx, int by) {
    int const nx = MAX(1, ((int)map->width + W3_CAMERA_BLOCK - 2) / W3_CAMERA_BLOCK);
    int const ny = MAX(1, ((int)map->height + W3_CAMERA_BLOCK - 2) / W3_CAMERA_BLOCK);
    float sum = 0;
    bx = MAX(0, MIN(nx - 1, bx)) * W3_CAMERA_BLOCK, by = MAX(0, MIN(ny - 1, by)) * W3_CAMERA_BLOCK;
    for (int j = 0; j <= W3_CAMERA_BLOCK; j++)
        for (int i = 0; i <= W3_CAMERA_BLOCK; i++)
            sum += (i % W3_CAMERA_BLOCK ? 2 : 1) * (j % W3_CAMERA_BLOCK ? 2 : 1) * W3_CameraVertexZ(map, bx + i, by + j);
    return sum / (4 * W3_CAMERA_BLOCK * W3_CAMERA_BLOCK);
}

/* The block means at a world point, bilinear between the four block centres round it. */
static inline float W3_CameraBlocksAt(war3map_t const *map, float x, float y) {
    float const gx = (x - map->center.x) / (W3_CAMERA_BLOCK * TILE_SIZE) - 0.5f;
    float const gy = (y - map->center.y) / (W3_CAMERA_BLOCK * TILE_SIZE) - 0.5f;
    int const x0 = (int)floorf(gx), y0 = (int)floorf(gy);
    float const tx = gx - x0, ty = gy - y0;
    return LerpNumber(LerpNumber(W3_CameraBlockZ(map, x0, y0), W3_CameraBlockZ(map, x0 + 1, y0), tx),
                      LerpNumber(W3_CameraBlockZ(map, x0, y0 + 1), W3_CameraBlockZ(map, x0 + 1, y0 + 1), tx), ty);
}

/* The camera's ground at a world point; 0 without a map. */
static inline float W3_CameraHeight(war3map_t const *map, float x, float y) {
    float sum = 0;
    if (!map || !map->vertices || !map->width || !map->height) return 0;
    for (int j = -1; j <= 1; j++)
        for (int i = -1; i <= 1; i++)
            sum += (!i != !j ? W3_CAMERA_AXIS_WEIGHT : 1.0f) * W3_CameraBlocksAt(map, x + i * W3_CAMERA_RING, y + j * W3_CAMERA_RING);
    return sum / (5 + 4 * W3_CAMERA_AXIS_WEIGHT);
}

#endif
