#ifndef W3_PATHING_H
#define W3_PATHING_H

#include "common/common.h"
#include "games/warcraft-3/common/w3_mapfiles.h"
#include "games/warcraft-3/common/terrain.h"
#include "common/stb_slk.h"
#include <math.h>

/* war3map.wpm as World Editor 1.29.2 builds it from the terrain, the placed doodads and the game's tables (w3_pathing.c,
 * docs/editor/pathing.md). The editor rebuilds the cells an edit touches; maptool -pathing rebuilds a whole map to
 * compare with the cells it holds. */

#define W3_PATH_SCALE 4                               // cells per tile side: war3map.wpm is (w3e width - 1) * 4 wide
#define W3_PATH_CELL (TILE_SIZE / W3_PATH_SCALE)      // world units; one cell's side, 32
#define W3_PATH_DEEP 52.0f // world units of water over a corner's ground: deeper is deep water. The 1.29.2 maps put
                           // their deepest shallow cell at 51.90 and their shallowest deep cell at 52.15
#define W3_PATH_WALL (WC3_PATH_SOLID | WC3_PATH_UNSWIMMABLE | WC3_PATH_UNBUILDABLE | WC3_PATH_UNWALKABLE) // 0xCA
#define W3_PATH_EDGE (W3_PATH_WALL | WC3_PATH_UNFLYABLE)                                                   // 0xCE
#define W3_MAX_GROUNDS 64 // ground tiles a war3map.w3e vertex can name: version 12's six bits, version 11's four

/* A pathing texture (PathTextures\*.tga) as cells of WC3_PATH_* flags, row 0 at the south edge: red is a wall, green
 * closes the air, blue forbids building. */
typedef struct {
    uint32_t width, height;
    uint8_t cells[];
} w3Footprint_t;

/* What a placed doodad or destructable stamps into the pathing: nothing (foot NULL), its footprint's flags, or for a
 * walkable destructable (a bridge) a clearing: every cell its footprint marks loses all its flags. */
typedef struct {
    w3Footprint_t const *foot;
    bool clears;
} w3Stamp_t;

/* A rectangle of pathing cells. */
typedef struct { int32_t x, y, w, h; } w3CellRect_t;

/* What the pathing is built from: the map's terrain and doodads, and from the tables (W3_PathingFor, or a test's own
 * values) its tileset's water, its ground tiles' flags and the stamps. */
typedef struct {
    w3eFile_t const *w3e;
    dooFile_t const *doo;     /* NULL: the map places no doodads */
    float water;              /* TerrainArt\Water.slk height of the map's tileset ("<tileset>Sha"), in tiles */
    bool impassable;          /* the same row's impassable: water is a wall (Outland's abyss) */
    uint8_t tiles[W3_MAX_GROUNDS]; /* WC3_PATH_* of each w3e ground tile, from W3_TilePathing */
    w3Stamp_t (*stamp)(uint32_t id, void *user); /* the stamp of a placed doodad or destructable */
    void *user;
} w3Pathing_t;

/* The game's tables pathing is built from, in w3PathTables_t's order. */
typedef enum { W3_PT_TILES, W3_PT_WATER, W3_PT_DOODADS, W3_PT_DESTRUCTS, W3_PT_COUNT } w3PathTable_t;

/* A pathing texture as read; foot NULL when it is not in the data or does not read (logged once). */
typedef struct { PATHSTR name; w3Footprint_t *foot; } w3PathFoot_t;

/* The tables as W3_LoadPathTables reads them through the caller's file reader (FS_ReadFile's contract: the size, or
 * below 0 when the data lacks the file), indexed by their first column, and the pathing textures read so far. */
typedef struct {
    int (*read)(cstring_t name, void **buf);
    void (*release)(void *buf);
    void *rows[W3_PT_COUNT];
    uint32_t count[W3_PT_COUNT];
    slkIndex_t index[W3_PT_COUNT];
    ARRAY(w3PathFoot_t, feet);
} w3PathTables_t;

/* A vertex of war3map.w3e as its version stores it. */
war3mapVertex_t W3_TerrainVertex(w3eFile_t const *w3e, uint32_t x, uint32_t y);
/* A vertex as the terrain draws it: on a ramp's low end (W3E_RampMidpoint) cliffVariation is set, as the renderer
 * lifts that end half a layer. Pathing measures water and the shadows their heights over it. */
war3mapVertex_t W3_GroundVertex(w3eFile_t const *w3e, uint32_t x, uint32_t y);
#define W3_DOODADS_SLK "Doodads\\Doodads.slk"            /* the doodads World Editor places */
#define W3_DESTRUCTS_SLK "Units\\DestructableData.slk" /* the destructables it places */

/* One of the game's SLK tables: the file, its schema and row size. */
typedef struct {
    cstring_t file;
    slkField_t const *schema;
    uint32_t stride;
} w3TableDef_t;

/* How far World Editor turns a placed object's pathing texture, in quarter turns counter-clockwise: the texture is
 * drawn for an object facing 270 degrees (MiscData.txt's BuildingAngle) and turns to the quarter nearest its angle. */
static inline uint32_t W3_FootTurns(float angle) {
    return (uint32_t)(int32_t)floorf((angle - 1.5f * (float)M_PI) / (0.5f * (float)M_PI) + 0.5f) & 3;
}

/* A ground tile's flags from its TerrainArt\Terrain.slk walkable, flyable and buildable. */
uint8_t W3_TilePathing(bool walkable, bool flyable, bool buildable);
/* Read TerrainArt\Terrain.slk, TerrainArt\Water.slk, Doodads\Doodads.slk and Units\DestructableData.slk; false, each
 * gap logged, when one is missing or empty. read and release are set. */
bool W3_LoadPathTables(w3PathTables_t *t);
void W3_FreePathTables(w3PathTables_t *t);
/* A table's rows through t's reader, malloc'ed into *rows; 0, logged, when the data lacks the file or it has none. */
uint32_t W3_ReadTable(w3PathTables_t const *t, w3TableDef_t const *def, void **rows);
/* A pathing texture by the name a table gives, read once through t's reader; NULL (logged once) when it is missing
 * or not a TGA the game reads. The minimap sizes its marks by it (w3_minimap.c). */
w3Footprint_t const *W3_PathFoot(w3PathTables_t *t, cstring_t name);
/* The pathing texture Doodads.slk or DestructableData.slk names for an object, read once; NULL when it has none. */
w3Footprint_t const *W3_PathTexture(w3PathTables_t *t, uint32_t id);
/* A pathing texture by the name a table gives (UnitData.slk's pathTex), read once; NULL for "_", "none" or none. */
w3Footprint_t const *W3_FootNamed(w3PathTables_t *t, cstring_t name);
/* The Water.slk height of a tileset's water ("<tileset>Sha"), in tiles, and whether it is impassable; 0 when the
 * table lacks the row (W3_PathingFor logs it). */
float W3_TilesetWater(w3PathTables_t const *t, char tileset, bool *impassable);
/* in's water, tiles and stamps from the tables, for in->w3e and in->doo; the stamps read their pathing textures now.
 * A tile, a water row or a placed object the tables lack is logged, with its map named. */
void W3_PathingFor(w3PathTables_t *t, w3Pathing_t *in, cstring_t map);
/* in's water and tile flags alone, for in->w3e's tileset and ground tiles as they are now: W3_PathingFor's first part,
 * again after the map editor changed them (Modify Tileset). */
void W3_PathingTiles(w3PathTables_t *t, w3Pathing_t *in, cstring_t map);
/* A pathing texture's TGA bytes as the game reads them (color32_t r, g, b hold the file's blue, green, red; row 0 is
 * the image's top); NULL for a format the game does not read. alloc is the caller's allocator. */
pathTex_t *W3_ReadPathTex(uint8_t const *mem, size_t size, handle_t (*alloc)(long));
/* A pathing texture's TGA bytes as a footprint, malloc'ed; NULL for a format the game does not read. */
w3Footprint_t *W3_ReadFootprint(uint8_t const *mem, size_t size);
/* The cells a footprint covers at pos, turned by turns quarter turns (W3_FootTurns): its turned rectangle's centre is
 * pos, rounded down to a cell. */
w3CellRect_t W3_FootRect(w3eFile_t const *w3e, w3Footprint_t const *foot, float const pos[2], uint32_t turns);
/* A turned footprint's flags at (x, y) of that rectangle. */
uint8_t W3_FootCell(w3Footprint_t const *foot, uint32_t turns, int32_t x, int32_t y);
/* The cells a placed doodad's footprint covers; false when it stamps nothing. */
bool W3_StampRect(w3Pathing_t const *in, dooDoodad_t const *doodad, w3CellRect_t *out);
/* The cells the vertices of a w3e rectangle decide: the tiles they are corners of and the cells nearest them. */
w3CellRect_t W3_VertexCells(uint32_t x, uint32_t y, uint32_t w, uint32_t h);
/* Whether wpm is as large as the terrain's pathing: (width - 1) * 4 by (height - 1) * 4 cells. */
bool W3_PathingFits(w3eFile_t const *w3e, wpmFile_t const *wpm);
/* Rebuild wpm's cells inside rect from the terrain and the stamps over it. False, logged, and nothing written when wpm
 * does not fit the terrain (W3_PathingFits). */
bool W3_BuildPathing(w3Pathing_t const *in, wpmFile_t *wpm, w3CellRect_t rect);

#endif
