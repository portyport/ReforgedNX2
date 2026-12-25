#ifndef __r_war3map_h__
#define __r_war3map_h__

#include "renderer/r_local.h"
#include "renderer/r_shader.h"
#include "games/warcraft-3/common/terrain.h"
#include "games/warcraft-3/common/w3_camera_height.h"
#include "games/warcraft-3/common/war3map_vertices.h"
#include "r_terrain_layers.h"

#define MAX_MAP_LAYERS 16
#define GROUND_WHOLE MAX_MAP_LAYERS // ground batch; from here on the whole tiles of each ground, drawn without blending
#define GROUND_BATCHES (GROUND_WHOLE + MAX_MAP_LAYERS)

extern mapsegment_t *g_mapSegments;
/* Spatial queries stay at the interpolated game position even when the visible footprint is asymmetric. */
static inline vec2_t R_W3GroundOrigin(renderEntity_t const *entity) {
    if (entity->ground_snapshot_valid) return entity->ground_origin;
    return (vec2_t){ entity->origin.x, entity->origin.y };
}
splat_shader_t *R_W3ShadowShader(texture_t const *texture);
void R_W3ShutdownShadowShader(void);
void R_ResetCliffSplatIndex(void);

static const uint8_t r_cliff_corners[] = { 1, 0, 2, 3 }; /* Native MDX configuration: NW,NE,SE,SW. */
/* Retail rotates cliff geometry -90 degrees; selecting a rotated filename does not preserve authored UVs/shape. */
static const mat4_t r_cliff_axes = { .v = {0,-1,0,0, 1,0,0,0, 0,0,1,0, 0,0,0,1} };

maplayer_t *R_BuildGroundLayerGlobal(war3map_t const *map, uint32_t layer); /* GROUND_WHOLE + layer: its whole tiles */
void R_UpdateGroundSegment(war3map_t const *map, uint32_t sx, uint32_t sy);
void R_PrepareGroundVisibility(bool cull);
void R_DrawGroundLayer(maplayer_t const *layer);
void R_DrawGroundLayerLit(maplayer_t const *layer, terrainLighting_t const *base_env);
maplayer_t *R_BuildMapSegmentCliffs(war3map_t const *map, uint32_t sx, uint32_t sy, uint32_t cliff);
void R_BakeMapSegmentCliffsForWeld(war3map_t const *map, uint32_t sx, uint32_t sy, uint32_t cliff);
maplayer_t *R_BuildMapSegmentWater(war3map_t const *map, uint32_t sx, uint32_t sy);
void R_ResetGroundTextures(void);
void R_InvalidateSplatGeometryCache(void);
void R_BeginTerrainNormalCache(war3map_t const *map);
void R_EndTerrainNormalCache(void);
void R_ResetTerrainNormalCache(void);
void R_ResetCliffCache(void);
/* Visual-only terrain replacement cells covered by special war3map.doo doodads. */
bool R_W3SpecialCellCovered(war3map_t const *map, uint32_t x, uint32_t y);
/* war3map.doo's terrain doodads, 16 bytes each: type, unknown, column, row. False when the file does not end where its
 * last one does. Also keeps the lights that the map's maker changed, until the next map or R_W3ClearPlacedLights. */
typedef struct {
    uint8_t const *records;
    uint32_t count;
} w3Specials_t;
bool R_W3ReadPlacements(uint8_t const *file, uint32_t size, w3Specials_t *out);
void R_W3ClearPlacedLights(void);
/* What the map gave light `number` of the doodad at that place instead of the model's values, if anything. */
void R_W3SetPlacedLight(vec2_t place, uint32_t number, vec3_t *color, float *intensity, float falloff[3]);
void R_W3LoadSpecialCutouts(handle_t archive, war3map_t const *map);
void R_W3ClearSpecialCutouts(void);
void R_W3InvalidateSpecialModels(void);
struct mdxModel_s const *R_W3SpecialModel(renderEntity_t const *entity, mat4_t const *transform);
/* Resolve MDX replaceable texture 11 from the local W3E cliff palette. */
texture_t const *R_W3CliffReplacementAt(float world_x, float world_y);
void R_FinishCliffs(void);
vec3_t R_GetVertexPosition(war3map_t const *map, uint32_t x, uint32_t y, bool useLevel);
vec3_t R_GetVertexNormal(war3map_t const *map, uint32_t x, uint32_t y);
void R_ResetBlightCache(void);
void R_LoadBlightTexture(uint8_t tileset);
texture_t const *R_BlightTexture(void);
#define WC3_MAX_WATER_FRAMES 64 // textures; Water.slk numTex is 45 for stock water, 1 for Outland's Abyss
typedef enum { W3_SHORE_LINE, W3_SHORE_OUTSIDE_CORNER, W3_SHORE_INSIDE_CORNER, W3_SHORE_COUNT } w3ShoreKind_t;
/* One tileset's Water.slk "<tileset>Sha" row: animated surface frames and the shallow/deep depth tint bands. */
typedef struct {
    texture_t const *frames[WC3_MAX_WATER_FRAMES];
    uint32_t num_frames;
    float frame_rate; /* frames per second (texRate) */
    color32_t shallow_min, shallow_max, deep_min, deep_max;
    float height; /* tiles below the W3E water level; see W3_WaterSurfaceHeight */
    PATHSTR shore_models[W3_SHORE_COUNT]; /* empty when the row names no shoreline model */
    bool shore_in_fog; /* shoreInFog: shore waves go on pouring foam in the fog of war; 0 in every stock row */
} wc3WaterStyle_t;
/* What the renderer reads from war3map.w3i (R_W3ParseMapInfo): the flags that turn shore waves on, and the four
 * margins (left, right, bottom, top, in tiles) the minimap leaves out, since World Editor draws war3mapMap.blp over
 * the playable area only (docs/games/warcraft-3/minimap-playable-area.md). */
typedef struct {
    uint32_t flags;
    int32_t margins[4];
} w3MapInfo_t;
bool R_W3ParseMapInfo(uint8_t const *data, size_t size, w3MapInfo_t *info);
bool R_W3LoadMapInfo(uint8_t const *data, size_t size);
void R_W3InvalidateBoundary(void);
uint32_t R_W3MapFlags(void);
float R_W3BoundaryObject(renderEntity_t const *entity);
rect_t R_W3MinimapFogUV(void);
bool R_W3ShoreWavePlacement(float const depth[4], w3ShoreKind_t *kind, float *angle);
void R_W3BuildShoreWaves(war3map_t const *map, uint32_t map_flags);
void R_W3ClearShoreWaves(void);
void R_W3DrawShoreWaves(void);
uint32_t R_W3ShoreWaveCount(void);
void R_LoadWaterStyle(uint8_t tileset);
texture_t const *R_WaterFrame(wc3WaterStyle_t const *style, uint32_t time_ms);
void R_W3OpenTilesetArchive(uint8_t tileset);
wc3WaterStyle_t const *R_WaterStyle(void);
color32_t R_WaterDepthColor(wc3WaterStyle_t const *style, float depth);
color32_t R_WaterCornerColor(wc3WaterStyle_t const *style, war3mapVertex_t const *vertex, float depth);
void R_WaterTileCorners(war3map_t const *map, uint32_t x, uint32_t y, vec3_t pos[4], color32_t color[4]);
void R_LaySplatOnWater(rectSplatParams_t const *params);
void R_DrawSplatsOnWater(void);
void R_ResetWaterSplats(void);
/* The ground's shadow grid (r_war3map_shade.c). */
void R_ShadeBaked(uint8_t const *cells, uint32_t w, uint32_t h);
void R_ShadeClear(void);
void R_ShadeEntities(void);
bool R_ShadeTakes(renderEntity_t const *entity);
void R_UpdateBlightLayer(void);
void R_InvalidateBlightLayer(void);
void R_DrawBlightLayer(void);
bool R_BlightedCorner(uint32_t x, uint32_t y); /* a vertex of the map; as of the last R_UpdateBlightLayer */
/* The Reforged graphics' plants (r_foliage.c). */
void R_RegisterFoliage(war3map_t const *map);
void R_DrawFoliage(void);
void R_ClearFoliage(void);
void _W3M_ClearMap(void);
float R_W3CameraHeightAtPoint(float x, float y);
float R_W3TerrainHeightAtPoint(float x, float y);
void R_W3StartTerrainDeformation(terrainDeform_t const *deformation);
void R_W3StopTerrainDeformation(uint32_t id, uint32_t fade_ms);
void R_W3StopAllTerrainDeformations(void);
void R_W3PaintGround(groundCell_t const *cells, uint32_t count, bool reset);
void R_W3UpdateTerrainDeformations(void);
float R_W3TerrainOffsetAtPoint(float x, float y);
extern bool w3_terrain_offsets_active;

vec2_t GetWar3MapPosition(war3map_t const *war3Map, float x, float y);
war3mapVertex_t const *GetWar3MapVertex(war3map_t const *terrain, uint32_t x, uint32_t y);
uint32_t GetTile(war3mapVertex_t const *mv, uint32_t ground);
float GetWar3MapVertexHeight(war3mapVertex_t const *vert);
float GetWar3MapVertexWaterLevel(war3mapVertex_t const *vert);
bool R_W3WaterAtPoint(vec2_t const *point, float *surface);
void GetTileVertices(uint32_t x, uint32_t y, war3map_t const *terrain, war3mapVertex_t *vertices);
void SetTileUV(war3mapVertex_t const *mv, uint32_t tile, vertex_t *vertices, texture_t const *texture);
uint32_t GetTileRamps(war3mapVertex_t const *vertices);
uint32_t IsTileCliff(war3mapVertex_t const *vertices);
uint32_t IsTileWater(war3mapVertex_t const *vertices);

/* Water draws over a cell when one of its corners has the flag. */
static inline bool R_CellHasWater(war3map_t const *map, uint32_t x, uint32_t y) {
    return GetWar3MapVertex(map, x, y)->water || GetWar3MapVertex(map, x + 1, y)->water ||
        GetWar3MapVertex(map, x, y + 1)->water || GetWar3MapVertex(map, x + 1, y + 1)->water;
}

/* Retail checks SW,SE,NW,NE, then an X-major 5x5 neighbourhood. A fixed slot turns Undead04 grass into dirt. */
static inline uint32_t R_CliffTexture(war3map_t const *map, int x, int y) {
    FOR_LOOP(i, 4) {
        uint32_t cliff = GetWar3MapVertex(map, x + (i & 1), y + (i >> 1))->cliff;
        if (cliff != BZ_WC3_NO_CLIFF_TEXTURE) return cliff;
    }
    for (int cx = MAX(0, x-2); cx <= x+2 && cx < map->width; cx++)
        for (int cy = MAX(0, y-2); cy <= y+2 && cy < map->height; cy++) {
            uint32_t cliff = GetWar3MapVertex(map, cx, cy)->cliff;
            if (cliff != BZ_WC3_NO_CLIFF_TEXTURE) return cliff;
        }
    /* Retail's explicit error case: no authored type in range uses slot zero, never slot one. */
    fprintf(stderr, "WC3: no cliff type near cell (%d,%d); using cliff slot 0\n", x, y);
    return 0;
}

static inline war3mapVertex_t R_VertexAt(void const *map, uint32_t x, uint32_t y) {
    return *GetWar3MapVertex(map, x, y);
}

/* Cell (x, y) as 1.29.2 draws it: ground, an ordinary cliff, a ramp transition or the cell a transition also covers
 * (W3E_ClassifyCell). */
static inline w3eCell_t R_ClassifyCell(war3map_t const *map, int x, int y) {
    return W3E_ClassifyGridCell(&(w3eGrid_t){ map, map->width, map->height, R_VertexAt }, x, y);
}

/* Ground, splats and cliff joins must agree on the cells cliffs and transitions own: 1.29.2 draws no ground under
 * them (Warcraft III.exe 0x782bc0, read by its ground mesh count at 0x743cc0). */
static inline bool R_TileHasGround(war3map_t const *map, int x, int y) {
    return R_ClassifyCell(map, x, y).kind == W3E_CELL_GROUND;
}

/* Preserve every corner of a cliff/transition footprint, including the low ramp neighbour. */
static inline bool R_CliffOwnsCorner(war3map_t const *map, int x, int y) {
    for (int cy = MAX(0, y-1); cy <= y && cy + 1 < map->height; cy++)
        for (int cx = MAX(0, x-1); cx <= x && cx + 1 < map->width; cx++) {
            if (!R_TileHasGround(map, cx, cy)) return true;
        }
    return false;
}

vec2_t GetWar3MapSize(war3map_t const *war3Map);

#endif
