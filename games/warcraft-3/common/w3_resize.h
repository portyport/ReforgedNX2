#ifndef W3_RESIZE_H
#define W3_RESIZE_H

#include "games/warcraft-3/common/w3_shadow.h"

/* A map's terrain made larger or smaller at its four sides, as World Editor 1.29.2's Map Size and Camera Bounds page
 * does with Modify Map Bounds (w3_resize.c, docs/editor/map-size.md): every file that is as large as the terrain or
 * places something on it follows. The world keeps its coordinates: tiles added at the left or bottom move the
 * terrain's corner, as 41 of the 227 maps below the 1.29.2 install's Maps folder show (their corner is not minus half
 * their size). Shared by the editor's Map Properties dialog (games/warcraft-3/editor/ed_resize.c) and
 * maptool -props -resize. */

#define W3E_MAP_EDGE 0x4000  // war3map.w3e water word: the vertex is a tile's lower left outside the playable area
#define W3_FILL_LAYER 2      // cliff layer of a vertex a resize adds: the added sides of (10)RagingStream, Element TD
                             // 3.0 and (6)SwampOfSorrows hold it on 12,737 vertices with no cliff type
#define W3_FILL_CLIFFS 3     // cliff variations a vertex a resize adds draws from: 0 to 2, as the same vertices hold

/* What a resize changes; a file the map lacks is NULL. The tables build the added pathing and shadows: a map with
 * war3map.wpm needs path, one with war3map.shd needs shadows. rarity is [TerrainCellRarity]'s 18 weights for the added
 * vertices' ground variations (NULL: variation 0), seed its generator's. map names the map in the log. */
typedef struct {
    w3eFile_t *w3e;
    w3iFile_t *w3i;
    wpmFile_t *wpm;
    blobFile_t *shd;
    dooFile_t *doo;
    unitsFile_t *units;
    w3rFile_t *w3r;
    w3cFile_t *w3c;
    w3PathTables_t *path;
    w3ShadowTables_t *shadows;
    uint32_t const *rarity;
    uint32_t seed;
    cstring_t map;
} w3Resize_t;

/* What a resize took off the map with the terrain under it, and the regions it cut at the new edge. */
typedef struct { uint32_t doodads, specials, units, regions, cameras, cut; } w3Resized_t;

/* Each tile outside the playable area that margins (left, right, bottom, top) leave marks its lower left vertex with
 * the map edge, every other vertex loses it: what New Map writes and 171 of the 187 1.29.2 maps hold. */
void W3_MarkEdge(w3eFile_t *w3e, int32_t const margins[4]);
/* Whether a terrain of in's size with add tiles more at its left, right, bottom and top (negative: fewer) and these
 * camera margins is a map: a playable tile is left and the codecs hold its vertices. err says why not. */
bool W3_CanResize(w3Resize_t const *in, int32_t const add[4], int32_t const margins[4], char *err, size_t errsz);
/* The resize: war3map.w3e's vertices kept where they stand in the world, added ones at ground zero on the first tile
 * (W3_FILL_LAYER, no cliff type), the map edge marked by margins; war3map.wpm's and war3map.shd's cells kept, the
 * added ones and those at the old and new edges built; doodads, units, items, start locations and cameras that stand
 * off the new terrain taken out, terrain doodads moved with their vertex, regions cut at the new edge and taken out
 * when nothing is left; war3map.w3i takes margins, and its playable area and camera bounds follow. out says what
 * went. False, err saying why and nothing changed, when W3_CanResize refuses, a table is missing or memory runs
 * out. */
bool W3_Resize(w3Resize_t const *in, int32_t const add[4], int32_t const margins[4], w3Resized_t *out, char *err, size_t errsz);

#endif
