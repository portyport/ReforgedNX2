/*
 * w3_shadow.c - war3map.shd as World Editor 1.29.2 bakes it (docs/editor/shadows.md). One byte per pathing cell, a
 * quarter of a tile side, row 0 at the south edge: W3_SHADOW_DARK where the sun does not reach the cell's ground, else
 * 0. World Editor's own strings name the two stages, "Computing Heights" and "Adding Object Shadows":
 *   - the heights: every cell's ground at its centre, where a cliff model stands the top of that model (the model the
 *     renderer picks for the tile, placed as the renderer places it), elsewhere the ground between the tile's
 *     vertices with a ramp's low end lifted half a layer;
 *   - the sun: UI\MiscData.txt's [Light] Direction, the vector from the sun to the world (0.3, 0.3, -0.25 in 1.29.2:
 *     shadows fall north-east, 1.2 units in x and in y for each unit down);
 *   - a cell is dark when the ray from its height towards the sun passes under the heights it crosses, or through a
 *     triangle of a placed doodad whose Doodads\Doodads.slk shadow is 1 (in its bind pose, turned and scaled as
 *     placed). Destructables, units and special doodads cast nothing: the game draws their shadows itself.
 * The rules were measured on the maps of the 1.29.2 install; maptool -shadows compares a map's cells with them and
 * docs/editor/shadows.md lists how close each map comes.
 */
#include "games/warcraft-3/common/w3_shadow.h"
#include "games/warcraft-3/common/war3map_vertices.h"
#include <ctype.h>
#include <float.h>
#include <math.h>
#include <stdlib.h>

#define W3S_MATS_LOD 84     // bytes after a geoset's MATS flags from version 900 on: level of detail, name
#define W3S_LOD_AT 12       // bytes; where in the tail the level of detail stands, after material, group, flags
#define W3S_REFORGED 900    // the first version with these
#define W3S_BYTE_SKIN 1200  // the last version whose SKIN numbers are bytes, not 16-bit
#define W3S_CLIFF_SEARCH 2  // vertices; how far R_CliffTexture looks for a cliff type when a tile's corners name none
#define W3S_CLIFF_REACH 2   // tiles; how far a cliff model reaches past its tile: a ramp's model spans two tiles
#define W3S_MODEL_MARGIN TILE_SIZE // world units; a cliff model's vertices stay within a layer of its corners' ground
#define W3S_MATS_TAIL 40    // bytes after a geoset's MATS indices: material, selection group, flags, and one extent
#define W3S_EXTENT 28       // bytes; one geoset extent: a radius and the box's minimum and maximum
#define W3S_TRIANGLES 4     // MDX PTYP value of a triangle list; geosets of other primitives are skipped, logged
#define W3S_SEQ 132         // bytes; one SEQS entry: name, interval, move speed, flags, rarity, sync point, extent
#define W3S_SEQ_NAME 80     // bytes; a SEQS entry's name, NUL-padded
#define W3S_GEOA 28         // bytes; a GEOA entry before its tracks: size, alpha, flags, colour, geoset index
#define W3S_TRACK 16        // bytes; a track's head: tag, key count, interpolation, global sequence
#define W3S_LINEAR 1        // MDX track interpolation; above it (Hermite, Bezier) a key carries two tangents too

enum {
    W3S_ID_MDLX = MAKEFOURCC('M','D','L','X'),
    W3S_ID_GEOS = MAKEFOURCC('G','E','O','S'),
    W3S_ID_VRTX = MAKEFOURCC('V','R','T','X'),
    W3S_ID_NRMS = MAKEFOURCC('N','R','M','S'),
    W3S_ID_PTYP = MAKEFOURCC('P','T','Y','P'),
    W3S_ID_PCNT = MAKEFOURCC('P','C','N','T'),
    W3S_ID_PVTX = MAKEFOURCC('P','V','T','X'),
    W3S_ID_GNDX = MAKEFOURCC('G','N','D','X'),
    W3S_ID_MTGC = MAKEFOURCC('M','T','G','C'),
    W3S_ID_MATS = MAKEFOURCC('M','A','T','S'),
    W3S_ID_UVAS = MAKEFOURCC('U','V','A','S'),
    W3S_ID_UVBS = MAKEFOURCC('U','V','B','S'),
    W3S_ID_TANG = MAKEFOURCC('T','A','N','G'),
    W3S_ID_SKIN = MAKEFOURCC('S','K','I','N'),
    W3S_ID_VERS = MAKEFOURCC('V','E','R','S'),
    W3S_ID_SEQS = MAKEFOURCC('S','E','Q','S'),
    W3S_ID_GEOA = MAKEFOURCC('G','E','O','A'),
    W3S_ID_KGAO = MAKEFOURCC('K','G','A','O'),
    W3S_ID_KGAC = MAKEFOURCC('K','G','A','C'),
};

/* A run of one geoset chunk's elements in the file. */
typedef struct { uint8_t const *data; uint32_t count; } w3sSpan_t;
/* What the shadows read of a geoset: its vertices, triangle corners (uint16) and primitive types. */
typedef struct { w3sSpan_t verts, corners, types; uint32_t lod; } w3sGeoset_t;

/* A geoset chunk: after its tag a uint32 count of elements of size bytes, kept at field (-1: skipped). MATS has
 * W3S_MATS_TAIL bytes and a counted list of extents after its elements. */
typedef struct { uint32_t tag, size; ptrdiff_t field; } w3sChunk_t;

static w3sChunk_t const w3s_geoset_chunks[] = {
    { W3S_ID_VRTX, sizeof(vec3_t), offsetof(w3sGeoset_t, verts) },
    { W3S_ID_NRMS, sizeof(vec3_t), -1 },
    { W3S_ID_PTYP, sizeof(uint32_t), offsetof(w3sGeoset_t, types) },
    { W3S_ID_PCNT, sizeof(uint32_t), -1 },
    { W3S_ID_PVTX, sizeof(uint16_t), offsetof(w3sGeoset_t, corners) },
    { W3S_ID_GNDX, sizeof(uint8_t), -1 },
    { W3S_ID_MTGC, sizeof(uint32_t), -1 },
    { W3S_ID_MATS, sizeof(uint32_t), -1 },
    { W3S_ID_UVAS, 0, -1 },
    { W3S_ID_UVBS, sizeof(vec2_t), -1 },
    { W3S_ID_TANG, 4 * sizeof(float), -1 },
    { W3S_ID_SKIN, sizeof(uint16_t), -1 }, /* W3S_Geoset takes bytes in the older files */
};

/* A geoset animation's tracks: alpha, read, and colour, skipped; size is one key's value in bytes. */
static w3sChunk_t const w3s_geoa_tracks[] = {
    { W3S_ID_KGAO, sizeof(float), 0 },
    { W3S_ID_KGAC, sizeof(vec3_t), -1 },
};

/* The cells' heights a bake reads: a window of the map's cells, w by h floats from cell (x, y), row 0 at the south,
 * their lowest and highest, and the map's cells across and up. */
typedef struct { int32_t x, y, w, h, mw, mh; float lo, hi; float *z; } w3sHeights_t;

/* ---- models ---- */

static uint32_t W3S_U32(uint8_t const *p) { uint32_t v; memcpy(&v, p, sizeof(v)); return v; }

/* One geoset's chunks between p and end; false when a chunk is unknown or runs past the geoset. */
static bool W3S_Geoset(uint8_t const *p, uint8_t const *end, uint32_t version, w3sGeoset_t *g) {
    size_t const tail = W3S_MATS_TAIL + (version >= W3S_REFORGED ? W3S_MATS_LOD : 0);
    memset(g, 0, sizeof(*g));
    while (end - p >= 8) {
        uint32_t const tag = W3S_U32(p), count = W3S_U32(p + 4);
        w3sChunk_t const *c = NULL;
        FOR_LOOP(i, sizeof(w3s_geoset_chunks) / sizeof(*w3s_geoset_chunks))
            if (w3s_geoset_chunks[i].tag == tag) c = &w3s_geoset_chunks[i];
        uint32_t const each = !c ? 0 : tag == W3S_ID_SKIN && version <= W3S_BYTE_SKIN ? 1 : c->size;
        if (!c || (uint64_t)count * each > (uint64_t)(end - p - 8)) return false;
        if (c->field >= 0) *(w3sSpan_t *)((uint8_t *)g + c->field) = (w3sSpan_t){ p + 8, count };
        p += 8 + (size_t)count * each;
        if (tag != W3S_ID_MATS) continue;
        if ((size_t)(end - p) < tail + 4) return false;
        if (version >= W3S_REFORGED) g->lod = W3S_U32(p + W3S_LOD_AT);
        uint32_t const extents = W3S_U32(p + tail);
        if ((uint64_t)extents * W3S_EXTENT > (uint64_t)(end - p) - tail - 4) return false;
        p += tail + 4 + (size_t)extents * W3S_EXTENT;
    }
    return p == end;
}

/* Whether a geoset is a triangle list whose corners name its vertices. */
static bool W3S_Triangles(w3sGeoset_t const *g) {
    FOR_LOOP(i, g->types.count) if (W3S_U32(g->types.data + 4 * i) != W3S_TRIANGLES) return false;
    FOR_LOOP(i, g->corners.count) {
        uint16_t c;
        memcpy(&c, g->corners.data + 2 * i, sizeof(c));
        if (c >= g->verts.count) return false;
    }
    return g->corners.count % 3 == 0;
}

/* An MDX file's top-level chunk by tag; empty when the file has none (or a chunk before it runs past the end). */
static w3sSpan_t W3S_Find(uint8_t const *mem, size_t size, uint32_t tag) {
    for (size_t off = 4; off + 8 <= size;) {
        uint32_t const len = W3S_U32(mem + off + 4);
        if (len > size - off - 8) break;
        if (W3S_U32(mem + off) == tag) return (w3sSpan_t){ mem + off + 8, len };
        off += 8 + (size_t)len;
    }
    return (w3sSpan_t){ NULL, 0 };
}

/* The interval of a model's first sequence named Stand ("Stand", "Stand - 2", not "Standing"), the one the game
 * starts a doodad on (SP_SpawnDoodad); false when it has none. */
static bool W3S_Stand(w3sSpan_t seqs, uint32_t stand[2]) {
    FOR_LOOP(i, seqs.count / W3S_SEQ) {
        uint8_t const *seq = seqs.data + i * W3S_SEQ;
        if (strncasecmp((char const *)seq, "stand", 5) || isalnum(seq[5])) continue;
        stand[0] = W3S_U32(seq + W3S_SEQ_NAME), stand[1] = W3S_U32(seq + W3S_SEQ_NAME + 4);
        return true;
    }
    return false;
}

/* Whether Stand hides a geoset, as the renderer evaluates its alpha at Stand's first frame
 * (MDLX_EvaluateGeosetColor): the first alpha key inside Stand, else the static alpha; another sequence's keys never
 * count, and a global sequence's run on their own clock, so its static alpha stands. A geoset without an animation
 * shows. The fishing-village huts' PortraitBackground quad (ASv0..ASv4) is 0 from Stand's first key on: baked in its
 * bind pose it put a 1200-unit band of shadow beside every hut that the 1.29.2 maps placing them do not hold. */
static bool W3S_Hidden(w3sSpan_t geoa, uint32_t const stand[2], uint32_t geoset) {
    for (uint8_t const *p = geoa.data, *end = p + geoa.count; end - p >= W3S_GEOA; p += W3S_U32(p)) {
        uint32_t const inclusive = W3S_U32(p);
        if (inclusive < W3S_GEOA || inclusive > (size_t)(end - p)) return false;
        if (W3S_U32(p + W3S_GEOA - 4) != geoset) continue;
        float alpha;
        memcpy(&alpha, p + 4, sizeof(alpha));
        for (uint8_t const *k = p + W3S_GEOA, *kend = p + inclusive; kend - k >= W3S_TRACK;) {
            uint32_t const tag = W3S_U32(k), n = W3S_U32(k + 4), lerp = W3S_U32(k + 8), global = W3S_U32(k + 12);
            w3sChunk_t const *t = NULL;
            FOR_LOOP(i, sizeof(w3s_geoa_tracks) / sizeof(*w3s_geoa_tracks))
                if (w3s_geoa_tracks[i].tag == tag) t = &w3s_geoa_tracks[i];
            size_t const key = t ? sizeof(int32_t) + t->size * (lerp > W3S_LINEAR ? 3 : 1) : 0;
            if (!t || (uint64_t)n * key > (uint64_t)(kend - k - W3S_TRACK)) {
                fprintf(stderr, "shadows: a model's geoset animation has a track this cannot read; its alpha is "
                                "taken from the tracks before it\n");
                break;
            }
            for (uint32_t i = 0; t->field >= 0 && global == UINT32_MAX && i < n; i++) {
                uint8_t const *at = k + W3S_TRACK + i * key;
                int32_t const time = (int32_t)W3S_U32(at);
                if (time < (int32_t)stand[0] || time > (int32_t)stand[1]) continue;
                memcpy(&alpha, at + sizeof(int32_t), sizeof(alpha));
                break;
            }
            k += W3S_TRACK + n * key;
        }
        return isfinite(alpha) && alpha < EPSILON;
    }
    return false;
}

/* Walk an MDX file's geosets: count their vertices and corners, and copy them when mesh is given. A geoset its Stand
 * hides casts nothing (W3S_Hidden); a model with no Stand casts every geoset. */
static bool W3S_Walk(uint8_t const *mem, size_t size, w3Mesh_t *mesh, uint32_t *nverts, uint32_t *ncorners) {
    *nverts = *ncorners = 0;
    if (size < 4 || W3S_U32(mem) != W3S_ID_MDLX) return false;
    /* Zeroed though only read when posed: CI's GCC 11 at -O2 cannot see that W3S_Stand set it (maybe-uninitialized). */
    uint32_t stand[2] = { 0, 0 }, index = 0;
    bool const posed = W3S_Stand(W3S_Find(mem, size, W3S_ID_SEQS), stand);
    w3sSpan_t const geoa = W3S_Find(mem, size, W3S_ID_GEOA), vers = W3S_Find(mem, size, W3S_ID_VERS);
    uint32_t const version = vers.count >= 4 ? W3S_U32(vers.data) : 800;
    for (size_t off = 4; off + 8 <= size;) {
        uint32_t const tag = W3S_U32(mem + off), len = W3S_U32(mem + off + 4);
        if (len > size - off - 8) return false;
        uint8_t const *p = mem + off + 8, *end = p + len;
        off += 8 + (size_t)len;
        if (tag != W3S_ID_GEOS) continue;
        while (end - p >= 4) {
            uint32_t const inclusive = W3S_U32(p);
            w3sGeoset_t g;
            if (inclusive < 4 || inclusive > (size_t)(end - p) || !W3S_Geoset(p + 4, p + inclusive, version, &g)) return false;
            p += inclusive;
            if (posed && W3S_Hidden(geoa, stand, index++)) continue; /* index counts geosets only when posed */
            if (g.lod) continue; /* a coarser copy of a mesh already here */
            if (!W3S_Triangles(&g)) {
                fprintf(stderr, "shadows: a model has a geoset that is no triangle list; it casts no shadow\n");
                continue;
            }
            if (mesh) {
                memcpy(mesh->verts + *nverts, g.verts.data, g.verts.count * sizeof(vec3_t));
                FOR_LOOP(i, g.corners.count) {
                    uint16_t c;
                    memcpy(&c, g.corners.data + 2 * i, sizeof(c));
                    mesh->corners[*ncorners + i] = *nverts + c;
                }
            }
            *nverts += g.verts.count, *ncorners += g.corners.count;
        }
    }
    return true;
}

/* TODO: the vertices are the bind pose; World Editor may pose a model in its stand sequence first. The doodads the
 * 1.29.2 maps bake (rocks, columns, statues) have one unanimated bone, so their poses are the same. Which geosets
 * cast is Stand's already (W3S_Hidden). */
w3Mesh_t *W3_ReadMesh(uint8_t const *mem, size_t size) {
    uint32_t nv, nc;
    if (!mem || !W3S_Walk(mem, size, NULL, &nv, &nc)) return NULL;
    w3Mesh_t *mesh = malloc(sizeof(*mesh) + nv * sizeof(vec3_t) + nc * sizeof(uint32_t));
    if (!mesh) return NULL;
    *mesh = (w3Mesh_t){ .verts = (vec3_t *)(mesh + 1) };
    mesh->corners = (uint32_t *)(mesh->verts + nv);
    W3S_Walk(mem, size, mesh, &ARRAY_COUNT(mesh->verts), &ARRAY_COUNT(mesh->corners));
    FOR_EACH_ARRAY(vec3_t, v, mesh->verts) {
        mesh->mins = (vec3_t){ MIN(mesh->mins.x, v->x), MIN(mesh->mins.y, v->y), MIN(mesh->mins.z, v->z) };
        mesh->maxs = (vec3_t){ MAX(mesh->maxs.x, v->x), MAX(mesh->maxs.y, v->y), MAX(mesh->maxs.z, v->z) };
    }
    return mesh;
}

/* ---- the heights ---- */

static vec2_t W3S_Slope(w3Shadows_t const *in) {
    return (vec2_t){ in->light.x / -in->light.z, in->light.y / -in->light.z };
}

/* The ground's height without its layer at (x, y) world units from the map's corner, between the vertices, as the
 * renderer lays a cliff model's vertices on it (GetAccurateHeightAtPoint). */
static float W3S_Raw(w3eFile_t const *w3e, float x, float y) {
    float const fx = MAX(0, MIN(x / TILE_SIZE, w3e->width - 1.001f));
    float const fy = MAX(0, MIN(y / TILE_SIZE, w3e->height - 1.001f));
    uint32_t const ix = (uint32_t)fx, iy = (uint32_t)fy;
    float const u = fx - ix, v = fy - iy;
    float z[4];
    FOR_LOOP(i, 4) z[i] = DECODE_HEIGHT((float)W3_TerrainVertex(w3e, ix + (i & 1), iy + (i >> 1)).accurate_height);
    return (z[0] * (1 - u) + z[1] * u) * (1 - v) + (z[2] * (1 - u) + z[3] * u) * v;
}

/* A vertex's ground in world units: its height, its layer and, at a ramp's low end, half a layer. */
static float W3S_Ground(war3mapVertex_t const *v) {
    return DECODE_HEIGHT((float)v->accurate_height) + v->level * TILE_SIZE - HEIGHT_COR +
           (v->ramp && v->cliffVariation ? TILE_SIZE / 2 : 0);
}

/* The renderer's R_CliffTexture: the first cliff type named by the tile's corners (south-west, south-east,
 * north-west, north-east), else the first in the neighbourhood, column by column; else type 0. */
static uint32_t W3S_CliffType(w3eFile_t const *w3e, int32_t x, int32_t y) {
    FOR_LOOP(i, 4) {
        uint32_t const c = W3_TerrainVertex(w3e, x + (i & 1), y + (i >> 1)).cliff;
        if (c != BZ_WC3_NO_CLIFF_TEXTURE) return c;
    }
    for (int32_t cx = MAX(0, x - W3S_CLIFF_SEARCH); cx <= x + W3S_CLIFF_SEARCH && cx < (int32_t)w3e->width; cx++)
        for (int32_t cy = MAX(0, y - W3S_CLIFF_SEARCH); cy <= y + W3S_CLIFF_SEARCH && cy < (int32_t)w3e->height; cy++) {
            uint32_t const c = W3_TerrainVertex(w3e, cx, cy).cliff;
            if (c != BZ_WC3_NO_CLIFF_TEXTURE) return c;
        }
    return 0;
}

/* Raise the heights under a triangle (world units from the map's corner) to its surface, at every cell centre it
 * covers seen from above. */
static void W3S_Cover(w3sHeights_t *hs, vec3_t const t[3]) {
    float const s = W3_PATH_CELL;
    float const den = (t[1].y - t[2].y) * (t[0].x - t[2].x) + (t[2].x - t[1].x) * (t[0].y - t[2].y);
    if (fabsf(den) < 1e-6f) return;
    int32_t const x0 = MAX(hs->x, (int32_t)floorf(MIN(t[0].x, MIN(t[1].x, t[2].x)) / s - 0.5f));
    int32_t const y0 = MAX(hs->y, (int32_t)floorf(MIN(t[0].y, MIN(t[1].y, t[2].y)) / s - 0.5f));
    int32_t const x1 = MIN(hs->x + hs->w - 1, (int32_t)ceilf(MAX(t[0].x, MAX(t[1].x, t[2].x)) / s));
    int32_t const y1 = MIN(hs->y + hs->h - 1, (int32_t)ceilf(MAX(t[0].y, MAX(t[1].y, t[2].y)) / s));
    for (int32_t y = y0; y <= y1; y++) for (int32_t x = x0; x <= x1; x++) {
        float const px = (x + 0.5f) * s, py = (y + 0.5f) * s;
        float const a = ((t[1].y - t[2].y) * (px - t[2].x) + (t[2].x - t[1].x) * (py - t[2].y)) / den;
        float const b = ((t[2].y - t[0].y) * (px - t[2].x) + (t[0].x - t[2].x) * (py - t[2].y)) / den;
        if (a < 0 || b < 0 || a + b > 1) continue;
        float *z = &hs->z[(size_t)(y - hs->y) * hs->w + x - hs->x];
        *z = MAX(*z, a * t[0].z + b * t[1].z + (1 - a - b) * t[2].z);
    }
}

static war3mapVertex_t W3S_Vertex(void const *w3e, uint32_t x, uint32_t y) { return W3_TerrainVertex(w3e, x, y); }

/* A tile's cliff model as the renderer's R_MakeCliff places it: the cell as 1.29.2 draws it (W3E_ClassifyCell), an
 * ordinary cliff named by its corners' layers over the lowest (north-west, north-east, south-east, south-west; A B
 * C) or a ramp transition named by the classifier, turned -90 degrees, at the tile's south-west corner and the
 * transition's offset, its vertices on the lowest layer over the ground's height beneath them. Raises the heights
 * under it. */
static void W3S_CliffTile(w3Shadows_t const *in, w3sHeights_t *hs, uint32_t x, uint32_t y) {
    w3eFile_t const *w3e = in->w3e;
    w3eCell_t const cell = W3E_ClassifyGridCell(&(w3eGrid_t){ w3e, w3e->width, w3e->height, W3S_Vertex }, (int)x,
                                                (int)y);
    if (cell.kind != W3E_CELL_CLIFF && cell.kind != W3E_CELL_RAMP) return;
    bool const ramp = cell.kind == W3E_CELL_RAMP;
    war3mapVertex_t c[4]; /* north-west, north-east, south-east, south-west, the order of a model's letters */
    uint32_t base = UINT32_MAX;
    FOR_LOOP(i, 4) c[i] = W3_TerrainVertex(w3e, x + (i == 1 || i == 2), y + (i < 2)), base = MIN(base, c[i].level);
    char cfg[5] = { 0 };
    FOR_LOOP(i, 4) cfg[i] = ramp ? cell.cfg[i] : "ABC"[MIN(c[i].level - base, 2u)];
    uint32_t const type = W3S_CliffType(w3e, (int32_t)x, (int32_t)y);
    if (type >= ARRAY_COUNT(w3e->cliffs)) return;
    w3Mesh_t const *mesh = in->cliff(w3e->cliffs[type], cfg, c[3].cliffVariation, ramp, in->user);
    if (!mesh) return;
    vec2_t const off = { ((int)x + cell.ox) * TILE_SIZE, ((int)y + cell.oy) * TILE_SIZE };
    for (uint32_t i = 0; i + 2 < ARRAY_COUNT(mesh->corners); i += 3) {
        vec3_t t[3];
        FOR_LOOP(j, 3) {
            vec3_t const *v = &mesh->verts[mesh->corners[i + j]];
            t[j].x = v->y + off.x, t[j].y = -v->x + off.y;
            t[j].z = v->z + base * TILE_SIZE + W3S_Raw(w3e, t[j].x, t[j].y) - HEIGHT_COR;
        }
        W3S_Cover(hs, t);
    }
}

/* The heights of the cells in window (clipped to the map): the cliff models where they stand, the ground between the
 * tile's vertices elsewhere. The cliff tiles read are the window's and W3S_CLIFF_REACH beyond, whose models can
 * reach into it. */
static bool W3S_Heights(w3Shadows_t const *in, w3CellRect_t window, w3sHeights_t *hs) {
    w3eFile_t const *w3e = in->w3e;
    int32_t const mw = (int32_t)(w3e->width - 1) * W3_PATH_SCALE, mh = (int32_t)(w3e->height - 1) * W3_PATH_SCALE;
    int32_t const x0 = MAX(window.x, 0), y0 = MAX(window.y, 0);
    *hs = (w3sHeights_t){ x0, y0, MIN(window.x + window.w, mw) - x0, MIN(window.y + window.h, mh) - y0, mw, mh };
    if (hs->w <= 0 || hs->h <= 0 || !(hs->z = malloc((size_t)hs->w * hs->h * sizeof(float)))) return false;
    FOR_LOOP(i, (uint32_t)(hs->w * hs->h)) hs->z[i] = -FLT_MAX;
    int32_t const tx0 = MAX(0, x0 / W3_PATH_SCALE - W3S_CLIFF_REACH);
    int32_t const ty0 = MAX(0, y0 / W3_PATH_SCALE - W3S_CLIFF_REACH);
    int32_t const tx1 = MIN((int32_t)w3e->width - 1, (x0 + hs->w - 1) / W3_PATH_SCALE + W3S_CLIFF_REACH + 1);
    int32_t const ty1 = MIN((int32_t)w3e->height - 1, (y0 + hs->h - 1) / W3_PATH_SCALE + W3S_CLIFF_REACH + 1);
    for (int32_t y = ty0; y < ty1; y++) for (int32_t x = tx0; x < tx1; x++)
        W3S_CliffTile(in, hs, (uint32_t)x, (uint32_t)y);
    hs->lo = FLT_MAX, hs->hi = -FLT_MAX;
    FOR_LOOP(j, (uint32_t)hs->h) FOR_LOOP(i, (uint32_t)hs->w) {
        float *z = &hs->z[(size_t)j * hs->w + i];
        uint32_t const cx = x0 + i, cy = y0 + j, tx = cx / W3_PATH_SCALE, ty = cy / W3_PATH_SCALE;
        float const u = ((cx % W3_PATH_SCALE) + 0.5f) / W3_PATH_SCALE;
        float const v = ((cy % W3_PATH_SCALE) + 0.5f) / W3_PATH_SCALE;
        float g[4];
        if (*z == -FLT_MAX) {
            FOR_LOOP(c, 4) {
                war3mapVertex_t const vert = W3_GroundVertex(w3e, tx + (c & 1), ty + (c >> 1));
                g[c] = W3S_Ground(&vert);
            }
            *z = (g[0] * (1 - u) + g[1] * u) * (1 - v) + (g[2] * (1 - u) + g[3] * u) * v;
        }
        hs->lo = MIN(hs->lo, *z), hs->hi = MAX(hs->hi, *z);
    }
    return true;
}

/* The heights between cell centres at (x, y) cells of the map; false outside the window. */
static bool W3S_HeightAt(w3sHeights_t const *hs, float x, float y, float *z) {
    float const fx = x - 0.5f - hs->x, fy = y - 0.5f - hs->y;
    if (fx < 0 || fy < 0 || fx > hs->w - 1 || fy > hs->h - 1) return false;
    int32_t const ix = MIN((int32_t)fx, MAX(hs->w - 2, 0)), iy = MIN((int32_t)fy, MAX(hs->h - 2, 0));
    int32_t const dx = hs->w > 1, dy = hs->h > 1 ? hs->w : 0;
    float const u = fx - ix, v = fy - iy, *r = &hs->z[(size_t)iy * hs->w + ix];
    *z = (r[0] * (1 - u) + r[dx] * u) * (1 - v) + (r[dy] * (1 - u) + r[dy + dx] * u) * v;
    return true;
}

/* Whether the ray from a cell's height towards the sun passes under the heights it crosses. */
static bool W3S_Shaded(w3sHeights_t const *hs, vec2_t k, int32_t cx, int32_t cy) {
    float const h0 = hs->z[(size_t)(cy - hs->y) * hs->w + cx - hs->x];
    float const dt = W3_SHADOW_STEP / sqrtf(k.x * k.x + k.y * k.y);
    for (float t = dt; h0 + t < hs->hi; t += dt) {
        float z;
        if (!W3S_HeightAt(hs, cx + 0.5f - t * k.x / W3_PATH_CELL, cy + 0.5f - t * k.y / W3_PATH_CELL, &z)) return false;
        if (z > h0 + t) return true;
    }
    return false;
}

/* ---- the casters ---- */

/* A placed doodad's model vertex in world units from the map's corner: scaled (war3map.doo's scale times the
 * model's, Doodads.slk defScale), turned and moved as placed. */
static vec3_t W3S_Place(w3eFile_t const *w3e, dooDoodad_t const *d, float scale, vec3_t const *v) {
    float const c = cosf(d->angle), s = sinf(d->angle);
    float const x = v->x * d->scale[0] * scale, y = v->y * d->scale[1] * scale;
    return (vec3_t){ x * c - y * s + d->pos[0] - w3e->center[0], x * s + y * c + d->pos[1] - w3e->center[1],
                     v->z * d->scale[2] * scale + d->pos[2] };
}

/* Darken the cells inside r whose ray towards the sun passes through triangle t (world units from the map's
 * corner) above their height. The triangle seen along the sun on the plane z = 0 holds a cell's centre shifted by
 * its height along the sun when the ray meets it; the cells that can are those its outline, moved back by the
 * heights from the lowest to the triangle's top, covers. */
static void W3S_CastTriangle(w3sHeights_t const *hs, vec2_t k, vec3_t const t[3], w3CellRect_t r, uint8_t *cells) {
    float const s = W3_PATH_CELL, top = MAX(t[0].z, MAX(t[1].z, t[2].z));
    vec2_t q[3];
    if (top <= hs->lo) return;
    FOR_LOOP(i, 3) q[i] = (vec2_t){ (t[i].x + t[i].z * k.x) / s, (t[i].y + t[i].z * k.y) / s };
    float const den = (q[1].y - q[2].y) * (q[0].x - q[2].x) + (q[2].x - q[1].x) * (q[0].y - q[2].y);
    if (fabsf(den) < 1e-9f) return;
    float const qx0 = MIN(q[0].x, MIN(q[1].x, q[2].x)), qx1 = MAX(q[0].x, MAX(q[1].x, q[2].x));
    float const qy0 = MIN(q[0].y, MIN(q[1].y, q[2].y)), qy1 = MAX(q[0].y, MAX(q[1].y, q[2].y));
    int32_t const x0 = MAX(r.x, (int32_t)floorf(qx0 - MAX(top * k.x, hs->lo * k.x) / s - 0.5f));
    int32_t const x1 = MIN(r.x + r.w - 1, (int32_t)ceilf(qx1 - MIN(top * k.x, hs->lo * k.x) / s));
    int32_t const y0 = MAX(r.y, (int32_t)floorf(qy0 - MAX(top * k.y, hs->lo * k.y) / s - 0.5f));
    int32_t const y1 = MIN(r.y + r.h - 1, (int32_t)ceilf(qy1 - MIN(top * k.y, hs->lo * k.y) / s));
    for (int32_t y = y0; y <= y1; y++) for (int32_t x = x0; x <= x1; x++) {
        float const h = hs->z[(size_t)(y - hs->y) * hs->w + x - hs->x];
        float const px = x + 0.5f + h * k.x / s, py = y + 0.5f + h * k.y / s;
        float const a = ((q[1].y - q[2].y) * (px - q[2].x) + (q[2].x - q[1].x) * (py - q[2].y)) / den;
        float const b = ((q[2].y - q[0].y) * (px - q[2].x) + (q[0].x - q[2].x) * (py - q[2].y)) / den;
        if (a >= 0 && b >= 0 && a + b <= 1 && a * t[0].z + b * t[1].z + (1 - a - b) * t[2].z > h)
            cells[(size_t)y * hs->mw + x] = W3_SHADOW_DARK;
    }
}

bool W3_ShadowsFit(w3eFile_t const *w3e, uint32_t bytes) {
    return w3e->width >= 2 && w3e->height >= 2 &&
           bytes == (w3e->width - 1) * W3_PATH_SCALE * (w3e->height - 1) * W3_PATH_SCALE;
}

bool W3_CasterCells(w3Shadows_t const *in, dooDoodad_t const *doodad, w3CellRect_t *out) {
    float scale;
    w3Mesh_t const *mesh = in->caster(doodad, &scale, in->user);
    if (!mesh) return false;
    float x0 = FLT_MAX, y0 = FLT_MAX, x1 = -FLT_MAX, y1 = -FLT_MAX;
    FOR_LOOP(i, 8) {
        vec3_t const corner = { i & 1 ? mesh->maxs.x : mesh->mins.x, i & 2 ? mesh->maxs.y : mesh->mins.y, 0 };
        vec3_t const p = W3S_Place(in->w3e, doodad, scale, &corner);
        x0 = MIN(x0, p.x), y0 = MIN(y0, p.y), x1 = MAX(x1, p.x), y1 = MAX(y1, p.y);
    }
    int32_t const cx = (int32_t)floorf(x0 / W3_PATH_CELL), cy = (int32_t)floorf(y0 / W3_PATH_CELL);
    int32_t const ex = (int32_t)ceilf(x1 / W3_PATH_CELL), ey = (int32_t)ceilf(y1 / W3_PATH_CELL);
    *out = (w3CellRect_t){ cx, cy, ex - cx + 1, ey - cy + 1 };
    return true;
}

/* How many cells along the sun, across and up, a shadow can fall from what casts it: the highest a vertex's ground
 * (W3S_MODEL_MARGIN above for a cliff model's top) or a placed doodad's model stands over the lowest ground. */
static void W3S_Reach(w3Shadows_t const *in, vec2_t k, int32_t reach[2]) {
    float lo = FLT_MAX, hi = -FLT_MAX;
    FOR_LOOP(y, in->w3e->height) FOR_LOOP(x, in->w3e->width) {
        war3mapVertex_t const v = W3_GroundVertex(in->w3e, x, y);
        lo = MIN(lo, W3S_Ground(&v) - W3S_MODEL_MARGIN), hi = MAX(hi, W3S_Ground(&v) + W3S_MODEL_MARGIN);
    }
    if (in->doo) FOR_EACH_ARRAY(dooDoodad_t, d, in->doo->doodads) {
        float scale;
        w3Mesh_t const *mesh = in->caster(d, &scale, in->user);
        if (mesh) hi = MAX(hi, d->pos[2] + mesh->maxs.z * d->scale[2] * scale);
    }
    reach[0] = (int32_t)ceilf((hi - lo) * fabsf(k.x) / W3_PATH_CELL) + 1;
    reach[1] = (int32_t)ceilf((hi - lo) * fabsf(k.y) / W3_PATH_CELL) + 1;
}

w3CellRect_t W3_ShadowsOver(w3Shadows_t const *in, w3CellRect_t changed) {
    int32_t reach[2];
    vec2_t const k = W3S_Slope(in);
    if (!(in->light.z < 0)) return changed;
    W3S_Reach(in, k, reach);
    /* Shadows fall along k: a change darkens or lights the cells from it up to the reach that way. */
    return (w3CellRect_t){ changed.x - (k.x < 0 ? reach[0] : 0), changed.y - (k.y < 0 ? reach[1] : 0),
                           changed.w + reach[0], changed.h + reach[1] };
}

w3CellRect_t W3_VertexShadows(w3Shadows_t const *in, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    /* Tiles x - 1 to x + w - 1 have a changed corner; W3S_CliffType looks W3S_CLIFF_SEARCH vertices around a tile and
     * a ramp's model reaches a tile toward its low side, W3S_CLIFF_REACH covers both. */
    int32_t const m = W3S_CLIFF_SEARCH + W3S_CLIFF_REACH;
    w3CellRect_t const tiles = { (int32_t)x - m, (int32_t)y - m, (int32_t)w + 2 * m, (int32_t)h + 2 * m };
    return W3_ShadowsOver(in, (w3CellRect_t){ tiles.x * W3_PATH_SCALE, tiles.y * W3_PATH_SCALE,
                                              tiles.w * W3_PATH_SCALE, tiles.h * W3_PATH_SCALE });
}

bool W3_BuildShadows(w3Shadows_t const *in, uint8_t *cells, w3CellRect_t r) {
    w3sHeights_t hs;
    int32_t reach[2];
    vec2_t const k = W3S_Slope(in);
    uint32_t const w = in->w3e->width, h = in->w3e->height;
    if (!(in->light.z < 0) || w < 2 || h < 2) {
        cstring_t const why = in->light.z < 0 ? "the map has no tile" : "the sun is not above the map";
        fprintf(stderr, "W3_BuildShadows: %s (%ux%u vertices, sun z %g): no shadows rebuilt\n", why, w, h, in->light.z);
        return false;
    }
    /* The rays from r towards the sun cross the heights up to the reach against k. */
    W3S_Reach(in, k, reach);
    w3CellRect_t const window = { r.x - (k.x > 0 ? reach[0] : 0), r.y - (k.y > 0 ? reach[1] : 0),
                                  r.w + reach[0], r.h + reach[1] };
    int32_t const mw = (int32_t)(in->w3e->width - 1) * W3_PATH_SCALE;
    int32_t const mh = (int32_t)(in->w3e->height - 1) * W3_PATH_SCALE;
    int32_t const x1 = MIN(r.x + r.w, mw), y1 = MIN(r.y + r.h, mh);
    r.x = MAX(r.x, 0), r.y = MAX(r.y, 0), r.w = x1 - r.x, r.h = y1 - r.y;
    if (r.w <= 0 || r.h <= 0) return true;
    if (!W3S_Heights(in, window, &hs)) {
        fprintf(stderr, "W3_BuildShadows: no memory for %dx%d cells' heights: none rebuilt\n", window.w, window.h);
        return false;
    }
    for (int32_t y = r.y; y < y1; y++) for (int32_t x = r.x; x < x1; x++)
        cells[(size_t)y * mw + x] = W3S_Shaded(&hs, k, x, y) ? W3_SHADOW_DARK : 0;
    if (in->doo) FOR_EACH_ARRAY(dooDoodad_t, d, in->doo->doodads) {
        float scale;
        w3Mesh_t const *mesh = in->caster(d, &scale, in->user);
        if (mesh) for (uint32_t i = 0; i + 2 < ARRAY_COUNT(mesh->corners); i += 3) {
            vec3_t t[3];
            FOR_LOOP(j, 3) t[j] = W3S_Place(in->w3e, d, scale, &mesh->verts[mesh->corners[i + j]]);
            W3S_CastTriangle(&hs, k, t, r, cells);
        }
    }
    free(hs.z);
    return true;
}

/* ---- the game's tables ---- */

/* A Doodads.slk row: its model and whether World Editor bakes its shadow. */
typedef struct { uint32_t id; char *file; uint32_t numVar; bool shadow; float defScale; } w3sDoodadRow_t;
/* A CliffTypes.slk row: the folders of its cliff and ramp models. */
typedef struct { uint32_t id; char *cliffModelDir, *rampModelDir; } w3sCliffRow_t;

static slkField_t const w3s_doodad_schema[] = {
    { "", offsetof(w3sDoodadRow_t, id), STB_SLK_FOURCC },
    { "file", offsetof(w3sDoodadRow_t, file), STB_SLK_STR },
    { "numVar", offsetof(w3sDoodadRow_t, numVar), STB_SLK_INT },
    { "shadow", offsetof(w3sDoodadRow_t, shadow), STB_SLK_BOOL },
    { "defScale", offsetof(w3sDoodadRow_t, defScale), STB_SLK_FLOAT },
    { NULL, 0, 0 },
};

static slkField_t const w3s_cliff_schema[] = {
    { "", offsetof(w3sCliffRow_t, id), STB_SLK_FOURCC },
    { "cliffModelDir", offsetof(w3sCliffRow_t, cliffModelDir), STB_SLK_STR },
    { "rampModelDir", offsetof(w3sCliffRow_t, rampModelDir), STB_SLK_STR },
    { NULL, 0, 0 },
};

static w3TableDef_t const w3s_tables[W3_ST_COUNT] = {
    [W3_ST_DOODADS] = { W3_DOODADS_SLK, w3s_doodad_schema, sizeof(w3sDoodadRow_t) },
    [W3_ST_CLIFFS] = { "TerrainArt\\CliffTypes.slk", w3s_cliff_schema, sizeof(w3sCliffRow_t) },
};

#define W3S_MISC_DATA "UI\\MiscData.txt" // the game's misc data; its [Light] Direction is the sun

/* A file of the data as text, NUL-terminated and malloc'ed; NULL when the data lacks it. */
static char *W3S_Text(w3ShadowTables_t const *t, cstring_t name) {
    void *buf;
    int const size = t->read(name, &buf);
    char *text = size >= 0 ? malloc((size_t)size + 1) : NULL;
    if (text) memcpy(text, buf, (size_t)size), text[size] = '\0';
    if (size >= 0) t->release(buf);
    return text;
}

bool W3_LoadShadowTables(w3ShadowTables_t *t) {
    bool all = true;
    FOR_LOOP(i, W3_ST_COUNT) {
        char *text = W3S_Text(t, w3s_tables[i].file);
        t->count[i] = text ? Stb_SlkLoadBuffer(text, w3s_tables[i].schema, &t->rows[i], w3s_tables[i].stride) : 0;
        cstring_t const why = text ? "has no rows" : "is not in the game data";
        if (!t->count[i]) fprintf(stderr, "shadows: %s %s\n", w3s_tables[i].file, why);
        free(text);
        FS_SLKBuildIndex(&t->index[i], t->rows[i], t->count[i], w3s_tables[i].stride);
        all &= t->count[i] > 0;
    }
    char *misc = W3S_Text(t, W3S_MISC_DATA);
    stbIniCache_t ini = { 0 };
    bool const read = misc && Stb_IniCacheLoadBuffer(&ini, misc);
    cstring_t const dir = read ? Stb_IniCacheFind(&ini, "Light", "Direction") : NULL;
    t->light = (vec3_t){ 0 };
    if (!dir || sscanf(dir, "%f,%f,%f", &t->light.x, &t->light.y, &t->light.z) != 3 || !(t->light.z < 0)) {
        fprintf(stderr, "shadows: %s %s\n", W3S_MISC_DATA, !misc ? "is not in the game data" : !dir ?
                "has no [Light] Direction" : "names a [Light] Direction that does not point down");
        t->light = (vec3_t){ 0 }, all = false;
    }
    Stb_IniCacheFree(&ini);
    free(misc);
    return all;
}

void W3_FreeShadowTables(w3ShadowTables_t *t) {
    FOR_LOOP(i, W3_ST_COUNT) {
        FS_SLKFreeRows(w3s_tables[i].schema, t->rows[i], t->count[i], w3s_tables[i].stride);
        FS_SLKFreeIndex(&t->index[i]);
        t->rows[i] = NULL, t->count[i] = 0;
    }
    FOR_EACH_ARRAY(w3ShadowModel_t, m, t->models) free(m->mesh);
    free(t->models);
    t->models = NULL, ARRAY_COUNT(t->models) = 0;
}

/* A model by its path, read once; NULL, logged once, when the data lacks it or it does not read. quiet: a missing
 * file is not logged (a variation the caller falls back from). */
static w3Mesh_t const *W3S_Model(w3ShadowTables_t *t, cstring_t name, bool quiet) {
    void *buf;
    FOR_EACH_ARRAY(w3ShadowModel_t, m, t->models) if (!strcasecmp(m->name, name)) return m->mesh;
    w3ShadowModel_t *grown = realloc(t->models, (ARRAY_COUNT(t->models) + 1) * sizeof(*grown));
    if (!grown) return fprintf(stderr, "shadows: out of memory reading %s; it casts no shadow\n", name), NULL;
    t->models = grown;
    w3ShadowModel_t *m = &grown[ARRAY_COUNT(t->models)++];
    int const size = t->read(name, &buf);
    snprintf(m->name, sizeof(m->name), "%s", name);
    m->mesh = size > 0 ? W3_ReadMesh(buf, (size_t)size) : NULL;
    if (size >= 0) t->release(buf);
    if (!m->mesh && (size >= 0 || !quiet))
        fprintf(stderr, "shadows: %s %s; it casts no shadow\n", name, size >= 0 ? "is no MDX model this reads" :
                "is not in the game data");
    return m->mesh;
}

/* A tile's cliff model: TerrainArt\CliffTypes.slk's cliff or ramp folder, Doodads\Terrain\<dir>\<dir><cfg><n>.mdx. */
static w3Mesh_t const *W3S_TableCliff(uint32_t id, char const cfg[5], uint32_t variation, bool ramp, void *user) {
    w3ShadowTables_t *t = user;
    w3sCliffRow_t const *row = FS_SLKLookup(&t->index[W3_ST_CLIFFS], id);
    cstring_t const dir = row ? ramp ? row->rampModelDir : row->cliffModelDir : NULL;
    PATHSTR name;
    if (!dir || !*dir) return NULL;
    snprintf(name, sizeof(name), "Doodads\\Terrain\\%s\\%s%s%u.mdx", dir, dir, cfg, variation);
    w3Mesh_t const *m = W3S_Model(t, name, variation != 0);
    if (m || !variation) return m;
    snprintf(name, sizeof(name), "Doodads\\Terrain\\%s\\%s%s0.mdx", dir, dir, cfg);
    return W3S_Model(t, name, false);
}

/* A placed doodad's model when Doodads.slk bakes its shadow: file, with its variation when the row has several (the
 * file without it when that one is missing, as the game spawns it). Destructables are not in the table. */
static w3Mesh_t const *W3S_TableCaster(dooDoodad_t const *d, float *scale, void *user) {
    w3ShadowTables_t *t = user;
    w3sDoodadRow_t const *row = FS_SLKLookup(&t->index[W3_ST_DOODADS], d->id);
    PATHSTR name;
    if (!row || !row->shadow || !row->file || !*row->file) return NULL;
    *scale = row->defScale;
    if (row->numVar > 1) {
        snprintf(name, sizeof(name), "%s%u.mdx", row->file, MIN(d->variation, row->numVar - 1));
        w3Mesh_t const *mesh = W3S_Model(t, name, true);
        if (mesh) return mesh;
    }
    snprintf(name, sizeof(name), "%s.mdx", row->file);
    return W3S_Model(t, name, false);
}

void W3_ShadowsFor(w3ShadowTables_t *t, w3Shadows_t *in, cstring_t map) {
    in->light = t->light, in->cliff = W3S_TableCliff, in->caster = W3S_TableCaster, in->user = t;
    FOR_EACH_ARRAY(uint32_t, id, in->w3e->cliffs)
        if (!FS_SLKLookup(&t->index[W3_ST_CLIFFS], *id))
            fprintf(stderr, "shadows: TerrainArt\\CliffTypes.slk has no %.4s; %s's cliffs of it cast no shadow\n",
                    (char const *)id, map);
    /* TODO: a map's own doodads (war3map.w3d) can change a model or its shadow flag; object data is not read here. */
    if (in->doo) FOR_EACH_ARRAY(dooDoodad_t, d, in->doo->doodads) {
        float scale;
        W3S_TableCaster(d, &scale, t);
    }
}
