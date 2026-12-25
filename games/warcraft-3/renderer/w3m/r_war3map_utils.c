#include "r_war3map.h"

war3mapVertex_t const *GetWar3MapVertex(war3map_t const *war3Map, uint32_t x, uint32_t y) {
    x = MIN(x, war3Map->width - 1);
    y = MIN(y, war3Map->height - 1);
    int const index = x + y * war3Map->width;
    char const *ptr = ((char const *)war3Map->vertices) + index * sizeof(war3mapVertex_t);
    return (war3mapVertex_t const *)ptr;
}

vec2_t GetWar3MapSize(war3map_t const *war3Map) {
    vec2_t size = {
        .x = (tr.world->width - 1) * TILE_SIZE,
        .y = (tr.world->height - 1) * TILE_SIZE
    };
    return size;
}

vec2_t GetWar3MapPosition(war3map_t const *war3Map, float x, float y) {
    vec2_t size = GetWar3MapSize(war3Map);
    vec2_t point = {
        .x = (x - war3Map->center.x) / size.x,
        .y = (y - war3Map->center.y) / size.y,
    };
    return point;
}

/* Water.slk colors interpolate across two depth bands; depth is in tiles below the water surface.
 * Band edges follow HiveWE/Warsmash: shallow from 10/128 to 64/128, deep from 64/128 to 72/128. */
color32_t R_WaterDepthColor(wc3WaterStyle_t const *style, float depth) {
    float const min_depth = 10.f / 128, deep_level = 64.f / 128, max_depth = 72.f / 128;
    color32_t const *from = &style->shallow_min, *to = &style->shallow_max;
    float t;
    depth = MIN(MAX(depth, 0), 1);
    if (depth <= deep_level) {
        t = MAX(0, depth - min_depth) / (deep_level - min_depth);
    } else {
        from = &style->deep_min; to = &style->deep_max;
        t = MIN(depth - deep_level, max_depth - deep_level) / (max_depth - deep_level);
    }
    return (color32_t) {
        .r = (uint8_t)lroundf(LerpNumber(from->r, to->r, t)),
        .g = (uint8_t)lroundf(LerpNumber(from->g, to->g, t)),
        .b = (uint8_t)lroundf(LerpNumber(from->b, to->b, t)),
        .a = (uint8_t)lroundf(LerpNumber(from->a, to->a, t)),
    };
}

/* A water tile needs only one wet corner, so the outer edge of every water region has only dry corners.
 * Fading those to nothing removes the grid-aligned seam left by Smin_A (issue #658). */
color32_t R_WaterCornerColor(wc3WaterStyle_t const *style, war3mapVertex_t const *vertex, float depth) {
    color32_t color = R_WaterDepthColor(style, depth);
    if (!vertex->water) color.a = 0;
    return color;
}

/* Tile atlases are four cells tall; an extended atlas is twice as wide and adds 16 variations on its right
 * half. The cell size follows the texture, not a fixed 64 pixels: Outland_Abyss is a 64x64 4x4 atlas. */
void SetTileUV(war3mapVertex_t const *mv, uint32_t tile, vertex_t *vertices, texture_t const *texture) {
    float u = texture->width > texture->height ? 0.125f : 0.25f;
    float v = 0.25f;
    float ux = 0.0f;
    
    if (tile == 15 && texture->width > texture->height) {
        if (mv->groundVariation <= 15) {
            tile = mv->groundVariation;
            ux = 0.5f;
        } else if (mv->groundVariation == 16) {
            tile = 15;
        } else {
            tile = 0;
        }
    }

    vertices[0].texcoord.x = u * ((tile%4)+0)+ux;
    vertices[0].texcoord.y = v * ((tile/4)+1);
    vertices[1].texcoord.x = u * ((tile%4)+1)+ux;
    vertices[1].texcoord.y = v * ((tile/4)+1);
    vertices[2].texcoord.x = u * ((tile%4)+1)+ux;
    vertices[2].texcoord.y = v * ((tile/4)+0);
    vertices[3].texcoord.x = u * ((tile%4)+0)+ux;
    vertices[3].texcoord.y = v * ((tile/4)+1);
    vertices[4].texcoord.x = u * ((tile%4)+1)+ux;
    vertices[4].texcoord.y = v * ((tile/4)+0);
    vertices[5].texcoord.x = u * ((tile%4)+0)+ux;
    vertices[5].texcoord.y = v * ((tile/4)+0);
    
    FOR_LOOP(i, 6) {
        vertices[i].texcoord.x = LerpNumber(vertices[i].texcoord.x, u * ((tile%4)+0.5)+ux, 0.05);
        vertices[i].texcoord.y = LerpNumber(vertices[i].texcoord.y, v * ((tile/4)+0.5), 0.05);
    }
}

/* The atlas cell a ground layer draws in one terrain cell, 0 for none. 1.29.2 draws the cell's lowest ground whole and
 * every other ground only at the corners that hold it. The old mask (corners >= layer) also drew each layer between a
 * cell's grounds: Legend Of The Dragon's Dalaran Grass (layer 6) bloomed under every Grass Trim (7) corner and joined
 * the trim diamonds into X-shaped arms (issue #911). Layer 0 covers every cell: the ground pass draws it first,
 * opaque and writing depth, and blends the others over it, so the cell's lowest ground hides it with its full cell.
 * R_GroundCovers leaves out what is hidden that way. */
uint32_t GetTile(war3mapVertex_t const *mv, uint32_t ground) {
    uint32_t const low = MIN(MIN(mv[0].ground, mv[1].ground), MIN(mv[2].ground, mv[3].ground));
    if (ground == 0 || ground == low)
        return 15;
    return
        (mv[0].ground == ground ? 4 : 0) +
        (mv[1].ground == ground ? 8 : 0) +
        (mv[2].ground == ground ? 1 : 0) +
        (mv[3].ground == ground ? 2 : 0);
}

float GetWar3MapVertexHeight(war3mapVertex_t const *vert) {
    return DECODE_HEIGHT(vert->accurate_height) + vert->level * TILE_SIZE - HEIGHT_COR;
}

float GetWar3MapVertexWaterLevel(war3mapVertex_t const *vert) {
    return W3_WaterSurfaceHeight(vert->waterlevel, R_WaterStyle()->height);
}

/* The surface of the water at a point: the nearest corner's, where that one is wet and submerged, as for the art a script
 * makes at a point (CM_W3LocationHeight). The dry half of a shore's cell has none (#3152). */
bool R_W3WaterAtPoint(vec2_t const *point, float *surface) {
    war3map_t const *map = tr.world;
    if (!map || !map->vertices || !map->width || !map->height) return false;
    float const x = (point->x - map->center.x) / TILE_SIZE + 0.5f, y = (point->y - map->center.y) / TILE_SIZE + 0.5f;
    war3mapVertex_t const *corner = GetWar3MapVertex(map, (uint32_t)fminf(fmaxf(x, 0), map->width - 1),
                                                     (uint32_t)fminf(fmaxf(y, 0), map->height - 1));
    *surface = GetWar3MapVertexWaterLevel(corner);
    return corner->water && *surface > GetWar3MapVertexHeight(corner);
}

void GetTileVertices(uint32_t x, uint32_t y, war3map_t const *war3Map, war3mapVertex_t *vertices) {
    vertices[0] = *GetWar3MapVertex(war3Map, x+1, y+1);
    vertices[1] = *GetWar3MapVertex(war3Map, x, y+1);
    vertices[2] = *GetWar3MapVertex(war3Map, x+1, y);
    vertices[3] = *GetWar3MapVertex(war3Map, x, y);
}

uint32_t GetTileRamps(war3mapVertex_t const *vertices) {
    return vertices[0].ramp + vertices[1].ramp + vertices[2].ramp + vertices[3].ramp;
}

uint32_t IsTileCliff(war3mapVertex_t const *vertices) {
    int bIsCliff = 0;
    FOR_LOOP(index, 4) {
        bIsCliff |= vertices[index].level != vertices[0].level;
    }
    return bIsCliff;
}

/* The W3E map-edge bit marks the whole unplayable margin, not just the outer ring, and authored water
 * continues through it: Human03's left and bottom seas are mostly in that margin (issue #659). */
uint32_t IsTileWater(war3mapVertex_t const *vertices) {
    int bIsWater = 0;
    FOR_LOOP(index, 4) {
        bIsWater |= vertices[index].water;
    }
    return bIsWater;
}

/* The surface over a cell that has water: its corners SW, SE, NE and NW, and the water's colour and opacity at each. The
 * water and the shadows on it (R_DrawSplatsOnWater) share them. */
void R_WaterTileCorners(war3map_t const *map, uint32_t x, uint32_t y, vec3_t pos[4], color32_t color[4]) {
    wc3WaterStyle_t const *style = R_WaterStyle();
    FOR_LOOP(i, 4) {
        uint32_t const cx = x + (i == 1 || i == 2), cy = y + (i > 1);
        war3mapVertex_t const *vertex = GetWar3MapVertex(map, cx, cy);
        float const level = GetWar3MapVertexWaterLevel(vertex);
        pos[i] = (vec3_t){ map->center.x + cx * TILE_SIZE, map->center.y + cy * TILE_SIZE, level };
        color[i] = R_WaterCornerColor(style, vertex, (level - GetWar3MapVertexHeight(vertex)) / TILE_SIZE);
    }
}
