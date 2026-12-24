#ifndef W3_NEWMAP_H
#define W3_NEWMAP_H

#include "games/warcraft-3/common/w3_mapdoc.h"
#include "games/warcraft-3/common/w3_minimap.h"
#include "games/warcraft-3/common/w3_shadow.h"
#include "games/warcraft-3/common/w3_triggers.h"
#include "games/warcraft-3/common/w3_units.h"

/* A new map as World Editor 1.29.2's File > New Map makes it (w3_newmap.c, docs/editor/new-map.md): the terrain of the
 * chosen size, tileset, tile, cliff level and water, war3map.w3i with one player and one force, their texts in
 * war3map.wts, empty placements, regions and cameras, World Editor's default triggers (Melee Initialization) in
 * war3map.wtg and war3map.wct, and the pathing, shadows and minimap built from them. What the
 * data and the 187 maps of the 1.29.2 install do not settle is marked TODO where it is chosen. Shared by the editor's
 * New Map dialog (games/warcraft-3/editor/ed_newmap.c) and maptool -newmap, which compares it with the retail maps. */

#define W3_NEW_W3I 25        // war3map.w3i format: The Frozen Throne's, which every 1.29 map (editor 6059, 6060) has
#define W3_NEW_W3E 11        // war3map.w3e version of every 1.29.2 map
#define W3_NEW_DOO 8         // war3map.doo and war3mapUnits.doo version of the 142 Frozen Throne maps
#define W3_NEW_DOO_SUB 11    // and their subversion
#define W3_NEW_W3R 5         // war3map.w3r version of every 1.29.2 map
#define W3_NEW_EDITOR 6060   // World Editor version war3map.w3i records: the newest among the 187 maps (1.29's).
                             // TODO: a map New Map writes in World Editor 1.29.2 is not compared
#define W3_NEW_HEIGHT 0x2000 // raw height; ground zero, where every vertex of a new map stands (the margins of 117 of
                             // the 187 maps); Random height field moves vertices from there
#define W3_NEW_DRY 0x2000    // raw water level of a map without water: 106 of the 187 maps' dry vertices hold it
#define W3_LAYER_WATER 0x200 // raw water level per cliff layer: a layer is 128 world units, a raw unit a quarter
#define W3_CELL_IDS 18       // [TerrainCellRarity] ids: 0-15 a tile texture's extra cells, 16 and 17 its two first

/* The water New Map lays over the whole map: none, or water as deep over the initial cliff level as the cliff
 * palette's Shallow Water and Deep Water make it ([MiscBrushes] ShallowWater and DeepWater): one or two cliff layers
 * above the ground's, as the margins of the 1.29.2 maps hold it: of the 86 whose margins are under water, 16 one layer
 * and 62 two. */
typedef enum { W3_WATER_NONE, W3_WATER_SHALLOW, W3_WATER_DEEP, W3_WATER_COUNT } w3Water_t;

/* The texts New Map writes, in the order war3map.wts numbers them from 1 (the 72 Frozen Throne maps whose name is
 * TRIGSTR_001 number name, suggested players, description, author, then players and forces): World Editor's
 * defaults ([WorldEditStrings] WESTRING_DEFAULT_MAPNAME, _MAPSUGGESTEDPLAYERS, _MAPDESC, _MAPAUTHOR), and the player's
 * and force's names, WESTRING_PLAYER and WESTRING_FORCE with their number. */
typedef enum { W3N_NAME, W3N_SUGGESTED, W3N_DESC, W3N_AUTHOR, W3N_PLAYER, W3N_FORCE, W3N_COUNT } w3NewText_t;

/* What New Map is given: the terrain's size in tiles, the camera margins, the tileset's letter and its lists (a
 * standard tileset's: its Terrain.slk tiles and CliffTypes.slk cliff types, in the tables' order), the initial tile
 * and the cliff type it stands on (indices into the lists), the cliff level, the water, the random height field and
 * its generator's seed, [TerrainCellRarity]'s weights, the edition and the texts. The table sets build
 * war3map.wpm, war3map.shd, war3mapMap.blp and war3map.mmp; NULL leaves that file out (maptool -newmap compares the
 * rest). */
typedef struct {
    uint32_t width, height;
    int32_t margins[4];
    uint8_t tileset;
    ARRAY(uint32_t const, grounds);
    ARRAY(uint32_t const, cliffs);
    uint32_t tile, cliff, layer;
    w3Water_t water;
    bool random, tft;
    uint32_t seed;
    uint32_t const *rarity; /* W3_CELL_IDS weights */
    cstring_t texts[W3N_COUNT];
    w3PathTables_t *path;
    w3ShadowTables_t *shadows;
    w3MinimapTables_t *minimap;
    w3Triggers_t const *triggers; /* war3map.wtg and war3map.wct: World Editor's default triggers; NULL leaves both out */
    w3UnitSite_t const *start;    /* the start location (its terrain is the new map's): player 1 gets one; NULL: none */
} w3NewMap_t;

extern int32_t const w3_new_margins[4]; /* the camera margins New Map gives: left, right, bottom, top */

/* A [TerrainCellRarity] cell id drawn by its W3_CELL_IDS weights, 0 without any: a new vertex's ground variation. */
uint8_t W3_NewCell(uint32_t const *rarity, uint32_t *seed);
/* The new map's raw water level for a choice over a cliff level. */
uint16_t W3_NewWater(w3Water_t water, uint32_t layer);
/* The new map as a document, every file encoded and decoded, behind its HM3W header; false, with the reason in err and
 * nothing held, when a choice is out of range, memory runs out or a file does not build. */
bool W3_NewMap(w3NewMap_t const *in, w3MapDoc_t *doc, char *err, size_t errsz);

#endif
