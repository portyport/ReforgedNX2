#ifndef W3_PLACING_H
#define W3_PLACING_H

#include "games/warcraft-3/common/w3_pathing.h"

/* A doodad or destructable World Editor 1.29.2 places, as war3map.doo keeps it: what Doodads\Doodads.slk and
 * Units\DestructableData.slk say about a new one, and the defaults a click gives it (w3_placing.c,
 * docs/editor/placement.md). The editor places with these; maptool -doodads compares a map's placements with
 * them. */

#define W3_PLACE_GRID 64.0f     // world units; an object with a pathing texture puts the texture's corner on this grid
#define W3_PLACE_FLAGS 2        // war3map.doo flags of a new placement: visible, solid; the maps' user edits add 1, 4
#define W3_PLACE_FIXED_Z 4      // war3map.doo flags bit of a placement whose z the maker set: off the ground or water
#define W3_PLACE_LIFE 100       // percent; a new destructable's life in war3map.doo
#define W3_PLACE_NO_LIFE 255    // war3map.doo life byte of a doodad, which has none
#define W3_NO_DROPS 0xFFFFFFFFu // war3map.doo version 8 dropTable: no item table, as every new placement has
#define W3_PLACE_EPSILON 0.01f  // world units and scale; how far a stored float may lie from a rule and still keep it

/* The two tables an object can come from, in the order World Editor's palette lists them. */
typedef enum { W3_PLACE_DOODADS, W3_PLACE_DESTRUCTS, W3_PLACE_TABLES } w3PlaceTable_t;

/* A Doodads.slk or DestructableData.slk row: what the palette lists and what a new placement takes. The strings are
 * the table's own: category a letter of [DoodadCategories] or [DestructibleCategories], tilesets "*" or a list of
 * tileset letters, name and suffix WorldEditStrings keys ("_": no suffix). version 1 rows are The Frozen Throne's. */
typedef struct {
    uint32_t id;
    char *category, *tilesets, *name, *suffix;
    uint32_t numVar, version;
    float minScale, maxScale, defScale; /* defScale: DestructableData.slk has no column; its rows place at random */
    float fixedRot;                     /* degrees; -1: a random facing */
    uint32_t hp;                        /* DestructableData.slk's HP, a destructable's life at 100%; 0 for a doodad */
    bool randScale, floats;             /* canPlaceRandScale; floats on water (doodads only) */
} w3PlaceRow_t;

/* Both tables, read through the pathing tables' reader; the pathing tables also give a site its water and texture. */
typedef struct {
    w3PathTables_t *path;
    w3PlaceRow_t *rows[W3_PLACE_TABLES];
    uint32_t count[W3_PLACE_TABLES];
    slkIndex_t index[W3_PLACE_TABLES];
} w3PlaceTables_t;

/* A new or placed object where it goes: its row and table, the map's terrain, its tileset's water (Water.slk height,
 * tiles), the object's pathing texture (NULL: it has none and is not put on the grid), the war3map.doo version, and
 * for a new one the facing its placer gives it over the row's (a script's ed_place; NULL: the row's). */
typedef struct {
    w3PlaceRow_t const *row;
    w3PlaceTable_t table;
    w3eFile_t const *w3e;
    float water;
    w3Footprint_t const *foot;
    uint32_t version;
    float const *turn; /* radians, 0 to 2 pi (W3_Radians) */
} w3Site_t;

/* The rules a placement can break, as maptool -doodads counts them; W3_PlaceCheck answers a mask of them. */
typedef enum {
    W3_RULE_VARIATION, /* variation below numVar */
    W3_RULE_FACING,    /* fixedRot, or any angle from 0 to 2 pi when it is -1 */
    W3_RULE_SCALE,     /* the same scale on the three axes from minScale to maxScale, or defScale */
    W3_RULE_GRID,      /* the pathing texture's corner on the W3_PLACE_GRID */
    W3_RULE_Z,         /* on the ground, or on the water surface for a floating doodad */
    W3_RULE_FLAGS,     /* W3_PLACE_FLAGS */
    W3_RULE_LIFE,      /* W3_PLACE_LIFE or W3_PLACE_NO_LIFE */
    W3_RULE_DROPS,     /* version 8: W3_NO_DROPS and no item sets */
    W3_RULE_COUNT
} w3PlaceRule_t;

/* Read both tables through t->path's reader; false, each gap logged, when one is missing or empty. */
bool W3_LoadPlaceTables(w3PlaceTables_t *t);
void W3_FreePlaceTables(w3PlaceTables_t *t);
/* The row of an object id and the table it is in; NULL when neither lists it. */
w3PlaceRow_t const *W3_PlaceRow(w3PlaceTables_t const *t, uint32_t id, w3PlaceTable_t *table);
/* site's row, table and pathing texture for an object id; its terrain, water and version are the caller's. False
 * when neither table lists the id. */
bool W3_SiteOf(w3PlaceTables_t *t, uint32_t id, w3Site_t *site);
/* Whether World Editor's palette lists a row for a map: its tilesets are "*" or name the map's tileset, and a version
 * 1 row (The Frozen Throne's) only for a map of The Frozen Throne. */
bool W3_PlaceListed(w3PlaceRow_t const *row, char tileset, bool tft);
/* The next of a placement's random numbers: a linear congruential generator, its low 8 bits dropped (24 bits). */
uint32_t W3_Rand(uint32_t *seed);
/* A random fraction of W3_Rand from 0 up to 1, 1 itself when closed. */
float W3_Fraction(uint32_t *seed, bool closed);
/* Vertex i's (y * width + x) ground in world units, as the game and renderer decode it (common/terrain.h): its height
 * and cliff layer. verts are a copy of w3e's vertices as they were (the editor's undo), NULL for w3e's own. */
float W3_VertexZ(w3eFile_t const *w3e, uint8_t const *verts, size_t i);
/* The ground at a world point, between its cell's four vertices; at the map's edge, the edge's. verts as above. */
float W3_GroundZ(w3eFile_t const *w3e, uint8_t const *verts, float const pos[2]);
/* Where a new object of site stands at pos: the ground, or for a doodad that floats over water at its nearest vertex
 * the water surface when that is higher. */
float W3_SiteZ(w3Site_t const *site, float const pos[2]);
/* A facing in degrees as war3map.doo and war3mapUnits.doo keep it: radians from 0 up to 2 pi, a full turn taken off
 * or added first (-90 is 270). The one conversion of the properties dialogs, maptool -units -set and ed_place. */
float W3_Radians(double degrees);
/* pos put where an object with pathing texture foot, turned at angle, stands on the grid: the texture's lower-left
 * corner on the W3_PLACE_GRID from the map's corner. */
void W3_PutOnGrid(w3eFile_t const *w3e, w3Footprint_t const *foot, float angle, float pos[2]);
/* Whether pos is on that grid, within W3_PLACE_EPSILON. */
bool W3_OnGrid(w3eFile_t const *w3e, w3Footprint_t const *foot, float angle, float const pos[2]);
/* A new placement at pos as a click gives it: variation, facing and scale drawn from seed, put on the grid, on the
 * ground or the water, with the doo version's defaults. editorId is the caller's. */
dooDoodad_t W3_NewPlacement(w3Site_t const *site, float const pos[2], uint32_t *seed);
/* The rules a placement breaks, a bit for each w3PlaceRule_t. */
uint32_t W3_PlaceCheck(w3Site_t const *site, dooDoodad_t const *d);
/* A rule's name, for maptool's counts. */
cstring_t W3_PlaceRuleName(w3PlaceRule_t rule);

#endif
