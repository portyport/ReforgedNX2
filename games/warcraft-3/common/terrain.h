#ifndef __wc3_common_terrain_h__
#define __wc3_common_terrain_h__

#include "common/mapinfo.h"
#include "common/terrain_mask.h"

/* Warcraft III W3E terrain decode constants belong to the game module, not shared engine code. */
#define HEIGHT_COR (TILE_SIZE * 2) // world units; W3E layerHeight - 2 correction; used as the cliff baseline offset
#define DECODE_HEIGHT(x) (((x) - 0x2000) / 4) // raw W3E units; removes encoded bias and scales terrain height
#define BZ_WC3_NO_CLIFF_TEXTURE 15 // index; no explicit W3E corner texture; resolved from neighbouring vertices
                                   // (the renderer's R_CliffTexture); the map editor's cliff brushes write the others
#define WC3_PATH_UNWALKABLE 0x02 // pathing flags; ground movement/building placement blocked
#define WC3_PATH_UNFLYABLE 0x04 // pathing flags; air movement blocked: the map edge, a footprint's green
#define WC3_PATH_UNBUILDABLE 0x08 // pathing flags; building placement blocked
#define WC3_PATH_BLIGHTED 0x20 // pathing flags; authored/runtime Undead Blight; used by WC3 placement and terrain queries
#define WC3_PATH_UNSWIMMABLE 0x40 // pathing flags; not water: World Editor clears it only on shallow and deep water
/* TODO: what the game reads 0x80 as is not known. World Editor sets it with every wall it writes (cliff, map edge,
 * a footprint's red, impassable water), never with deep water alone (w3_pathing.c). */
#define WC3_PATH_SOLID 0x80 // pathing flags; set with every wall in war3map.wpm, never with water alone

#ifdef WC3_DEBUG_BLIGHT
#define BLIGHT_LOG(...) do { fprintf(stderr, "WC3_BLIGHT "); fprintf(stderr, __VA_ARGS__); } while (0)
#else
#define BLIGHT_LOG(...) ((void)0)
#endif

/* Whether a point reads blighted in a Blight raster of 32-unit cells, four to a tile side. 1.29.2 keeps Blight per
 * cell and changes it a terrain corner at a time: blighting a corner blights the four tiles round it and removing it
 * clears them, even where a corner of them stays blighted, while the terrain texture follows the corners
 * (tools/parity/probes/blight-grid.j and create-dispel-grid.j, #932, #1029). So the raster holds each tile's read in
 * its cells but the one on its south-west corner, which holds that corner, where the renderer reads it
 * (TerrainMask_CornerValue); a point in that cell reads the cell east of it, in the same tile. The server's
 * IsPointBlighted and the client's placement preview share it. */
static inline bool WC3_IsBlightedAt(terrainMask_t const *mask, vec2_t const *point) {
    uint32_t const per = (uint32_t)(TILE_SIZE / mask->cell_size + 0.5f);
    uint32_t x, y;
    if (!mask->cells || !per) return false;
    if (!TerrainMask_CellForPoint(mask->origin, mask->cell_size, mask->width, mask->height, point, &x, &y))
        return false;
    if (!(x % per) && !(y % per)) x = MIN(x + 1, mask->width - 1);
    return mask->cells[x + y * mask->width] != 0;
}

/* Water surface Z: the W3E water level plus the tileset's TerrainArt\Water.slk "<tileset>Sha" height, in tiles
 * (-0.7 for most tilesets, -1.5 for Outland). The game's water queries and the renderer share this decode so units
 * float on the drawn surface. */
static inline float W3_WaterSurfaceHeight(uint16_t waterlevel, float slk_height) {
    return ((float)waterlevel - 0x2000) / 4.0f + slk_height * TILE_SIZE;
}

/* Collision-world side: the game applies the loaded map's Water.slk height. */
void CM_W3SetWaterHeight(float slk_height);
float CM_W3WaterHeight(void);
float CM_W3LocationHeight(vec2_t const *point);
float CM_W3FlyerHeight(vec2_t const *point);

/* The corner whose ground the queries answer for a point; false off a map or without one. */
bool CM_W3GroundCell(vec2_t const *point, uint32_t *x, uint32_t *y);
int CM_W3GroundIndex(uint32_t type); /* a ground's place in the map's list, -1 when the map has it not */
/* Paint a corner; false when it is not on the map. */
bool CM_W3PaintGround(groundCell_t const *cell);
uint32_t CM_W3GroundTypeAtPoint(vec2_t const *point);
uint8_t CM_W3GroundVariationAtPoint(vec2_t const *point);

static inline bool WC3_ParseBlightTilesetLine(cstring_t line, char *key_out, string_t path_out) {
    char key = 0;
    if (!line || !key_out || !path_out) return false;
    /* 255 is MAX_PATHLEN-1; keeps WorldEditData values inside a PATHSTR. */
    if (sscanf(line, " %c = %*[^,] , %255[^\r\n]", &key, path_out) < 2) return false;
    *key_out = key;
    return true;
}

#endif
