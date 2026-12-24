#ifndef W3_MINIMAP_H
#define W3_MINIMAP_H

#include "games/warcraft-3/common/w3_blp.h"
#include "games/warcraft-3/common/w3_pathing.h"

/* war3mapMap.blp and war3map.mmp as World Editor 1.29.2 builds them from the terrain, the placements and the game's
 * tables (w3_minimap.c, docs/editor/minimap.md). The editor rebuilds both when it saves a changed map; maptool -minimap
 * rebuilds a whole map to compare with the files it holds. */

#define W3_MINIMAP_SIZE 256   // pixels across war3mapMap.blp: every map of the 1.29.2 install has a 256 by 256 one
#define W3_MINIMAP_QUALITY 40 // IJG JPEG quality: the tables of every minimap World Editor 1.29.2 saved
#define W3_MAX_CLIFFS 16      // cliff types a w3e vertex can name: the four high bits of its cliff byte
#define W3_MAX_TEAMS 24       // player colours, ReplaceableTextures\TeamColor\TeamColor00 to 23: the 1.29 players

/* A war3map.mmp icon's type: the first three of WorldEditData.txt's [WorldEditArt] MinimapIcon* rows. */
typedef enum { W3_ICON_GOLD, W3_ICON_NEUTRAL, W3_ICON_START, W3_ICON_NONE } w3Icon_t;

/* What a placed doodad or destructable draws: its colour over its footprint, w by h tiles about its position. */
typedef struct {
    bool show;
    color32_t color;
    float w, h;
} w3MiniMark_t;

/* What the minimap is built from: the map's terrain, properties and placements, and from the tables (W3_MinimapFor,
 * or a test's own values) its colours, World Editor's filters and how each object shows. */
typedef struct {
    w3eFile_t const *w3e;
    w3iFile_t const *w3i;       /* the margins: the minimap shows the playable area */
    dooFile_t const *doo;       /* NULL: no doodads */
    unitsFile_t const *units;   /* NULL: no units, so no icons */
    color32_t tiles[W3_MAX_GROUNDS];  /* each w3e ground tile's colour: its texture's base cells' average */
    color32_t cliffs[W3_MAX_CLIFFS];  /* each w3e cliff type's colour: its cliff texture's upper-left quarter */
    color32_t water;            /* TerrainArt\Water.slk mmRed, mmGreen, mmBlue and (a) mmAlpha of "<tileset>Sha" */
    float waterHeight;          /* the same row's height, in tiles */
    color32_t team[W3_MAX_TEAMS]; /* start locations' colours */
    uint32_t median;            /* WorldEditData.txt [MinimapGeneration] MedianRadius, pixels */
    float blur, noise;          /* BlurRadius (pixels, the Gaussian's sigma) and NoisePercent */
    uint32_t seed;              /* the noise's: the same seed draws the same minimap */
    w3MiniMark_t (*mark)(uint32_t id, void *user);
    w3Icon_t (*icon)(uint32_t id, void *user);
    void *user;
} w3Minimap_t;

/* The game's tables the minimap is built from, in w3MinimapTables_t's order. */
typedef enum {
    W3_MT_TILES, W3_MT_CLIFFS, W3_MT_WATER, W3_MT_DOODADS, W3_MT_DESTRUCTS, W3_MT_UNITUI, W3_MT_ABILS, W3_MT_COUNT
} w3MinimapTable_t;

/* A texture's colour as read: the average of its upper-left fw by fh fraction; ok false when it is not in the data or
 * does not read (logged once). */
typedef struct { PATHSTR name; float fw, fh; color32_t color; bool ok; } w3MiniColor_t;

/* The tables as W3_LoadMinimapTables reads them through the caller's file reader (FS_ReadFile's contract: the size,
 * or below 0 when the data lacks the file), indexed by their first column; WorldEditData.txt's filters; the texture
 * colours and pathing textures read so far. */
typedef struct {
    int (*read)(cstring_t name, void **buf);
    void (*release)(void *buf);
    void *rows[W3_MT_COUNT];
    uint32_t count[W3_MT_COUNT];
    slkIndex_t index[W3_MT_COUNT];
    uint32_t median;
    float blur, noise;
    color32_t team[W3_MAX_TEAMS];
    ARRAY(w3MiniColor_t, colors);
    w3PathTables_t feet; /* only its pathing textures: a mark's footprint is its pathTex's size */
} w3MinimapTables_t;

/* Read the tables, [MinimapGeneration] and the team colours; false, each gap logged, when one is missing. read and
 * release are set. */
bool W3_LoadMinimapTables(w3MinimapTables_t *t);
void W3_FreeMinimapTables(w3MinimapTables_t *t);
/* in's colours, filters, marks and icons from the tables, for in->w3e; what the tables lack is logged with the map. */
void W3_MinimapFor(w3MinimapTables_t *t, w3Minimap_t *in, cstring_t map);
/* The minimap picture, W3_MINIMAP_SIZE square, malloc'ed; NULL (logged) when the terrain or the margins are empty. */
w3Image_t *W3_BuildMinimap(w3Minimap_t const *in);
/* A world position's place in that picture, in pixels from its top-left corner, and the world position a pixel of
 * it shows: the map editor's minimap window draws the view's outline with the one and moves the camera with the
 * other. False when the playable area is empty. */
bool W3_MinimapPoint(w3eFile_t const *w3e, w3iFile_t const *w3i, float const pos[2], float out[2]);
bool W3_MinimapWorld(w3eFile_t const *w3e, w3iFile_t const *w3i, float const pixel[2], float out[2]);
/* The minimap icons of the placed units: gold mines and neutral buildings, then start locations, each in
 * war3mapUnits.doo's order; out's icons are malloc'ed, its version 0. */
bool W3_BuildMinimapIcons(w3Minimap_t const *in, mmpFile_t *out);

#endif
