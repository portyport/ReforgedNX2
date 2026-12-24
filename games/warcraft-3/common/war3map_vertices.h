#ifndef W3E_VERTEX_IO_H
#define W3E_VERTEX_IO_H

#include "common/common.h"
#include <limits.h>
#include <string.h>

/* W3E vertices are packed as 7 bytes in v11 and 8 bytes in v12, not sizeof(war3mapVertex_t).
 * Preserve version-specific disk strides for both collision and renderer terrain. */
#define W3E_VERTEX_BATCH 4096u // vertices; bounds stack reads to 32 KiB while amortizing MPQ calls
#define W3E_VERTEX_FILE_SIZE_V11 7u
#define W3E_VERTEX_FILE_SIZE_V12 8u
#define W3E_MAX_VERTEX_DIMENSION 2049u // vertices; bounds each axis before applying the one-million-vertex cap
#define W3E_MAX_VERTICES (1024u * 1024u) // vertices; caps decoded terrain allocation at about 14 MiB

/* Decode one little-endian W3E record into the shared runtime shape. */
static inline void W3E_DecodeVertex(uint8_t const *data, uint32_t version, war3mapVertex_t *vert) {
    uint16_t const water_and_edge = (uint16_t)data[2] | ((uint16_t)data[3] << 8);
    uint16_t const ground_and_flags = version >= 12
        ? (uint16_t)data[4] | ((uint16_t)data[5] << 8)
        : data[4];
    uint8_t const variation = data[version >= 12 ? 6 : 5];
    uint8_t const cliff_and_layer = data[version >= 12 ? 7 : 6];
    uint16_t const flags = version >= 12 ? ground_and_flags & 0xffc0u : ground_and_flags & 0x00f0u;

    memset(vert, 0, sizeof(*vert));
    vert->accurate_height = (uint16_t)data[0] | ((uint16_t)data[1] << 8);
    vert->waterlevel = water_and_edge & 0x3fffu;
    vert->mapedge = (water_and_edge & 0x4000u) != 0;
    vert->ground = version >= 12 ? ground_and_flags & 0x3fu : ground_and_flags & 0x0fu;
    vert->ramp = (flags & (version >= 12 ? 0x0040u : 0x0010u)) != 0;
    vert->blight = (flags & (version >= 12 ? 0x0080u : 0x0020u)) != 0;
    vert->water = (flags & (version >= 12 ? 0x0100u : 0x0040u)) != 0;
    vert->boundary = (flags & (version >= 12 ? 0x0200u : 0x0080u)) != 0;
    vert->cliffVariation = version >= 12 ? variation & 0x07u : (variation >> 5) & 0x07u;
    vert->groundVariation = version >= 12 ? (variation >> 3) & 0x1fu : variation & 0x1fu;
    vert->cliff = (cliff_and_layer >> 4) & 0x0fu;
    vert->level = cliff_and_layer & 0x0fu;
}

/* A ramp's low end, which the terrain lifts half a layer to the midpoint between its layers: a ramp vertex between two
 * ramp neighbours on different layers, itself on the lower one. side holds the neighbours left, right, below and above
 * (x - 1, x + 1, y - 1, y + 1), NULL off the map. The renderer's cliff and ground bakes lift it, and World Editor's
 * pathing reads its water depth from the lifted ground (w3_pathing.c). A high corner can also lie between differently
 * layered ramp neighbours where two ramps meet (Human03); only the low one is lifted. */
static inline bool W3E_RampMidpoint(war3mapVertex_t const *v, war3mapVertex_t const *const side[4]) {
    FOR_LOOP(i, 2) {
        war3mapVertex_t const *a = side[2 * i], *b = side[2 * i + 1];
        if (v->ramp && a && b && a->ramp && b->ramp && a->level != b->level && v->level == MIN(a->level, b->level))
            return true;
    }
    return false;
}

/* A cell's corners and their neighbours, vertex columns x-1..x+2 by rows y-1..y+2 of cell (x, y): all 1.29.2 reads to
 * draw the cell. on has bit row * 4 + column for each vertex on the map. W3E_ClassifyGridCell fills it. */
typedef struct {
    war3mapVertex_t v[4][4]; /* [row][column] */
    uint16_t on;
} w3eWindow_t;

/* How 1.29.2 draws a cell (Warcraft III.exe: the cell loop at 0x77f840, the ground count at 0x743cc0). */
typedef enum {
    W3E_CELL_GROUND,   /* ground, also where a ramp's middle corner names no transition (the ramp's own surface) */
    W3E_CELL_CLIFF,    /* an ordinary cliff of its layers, Doodads\Terrain\Cliffs; no ground */
    W3E_CELL_RAMP,     /* a ramp transition, Doodads\Terrain\CliffTrans<cfg>, ox, oy cells off the cell; no ground */
    W3E_CELL_RAMP_LOW, /* the second cell a neighbour's transition covers: no ground and no model of its own */
} w3eCellKind_t;

/* A classified cell: cfg is the transition's letters, north-west, north-east, south-east, south-west. */
typedef struct {
    w3eCellKind_t kind;
    char cfg[5];
    int8_t ox, oy;
} w3eCell_t;

/* A vertex store the classifier reads: get(map, x, y) for x below width and y below height. The renderer's war3map_t
 * (R_ClassifyCell) and the shadow baker's w3eFile_t (W3S_CliffTile) hand it theirs. */
typedef struct {
    void const *map;
    uint32_t width, height; /* vertices */
    war3mapVertex_t (*get)(void const *map, uint32_t x, uint32_t y);
} w3eGrid_t;

static inline war3mapVertex_t const *W3E_At(w3eWindow_t const *w, int c, int r) {
    return w->on >> (r * 4 + c) & 1 ? &w->v[r][c] : NULL;
}

/* 0x792b60: the vertex is on the highest layer among the ramp corners of the cells around it, and they differ. */
static inline bool W3E_RampHigh(w3eWindow_t const *w, int c, int r) {
    int lo = INT_MAX, hi = INT_MIN;
    FOR_LOOP(k, 4) {
        int const cc = c - (int)(k & 1), cr = r - (int)(k >> 1);
        if (!W3E_At(w, cc, cr) || !W3E_At(w, cc + 1, cr + 1)) continue; /* the cell is off the map */
        FOR_LOOP(j, 4) {
            war3mapVertex_t const *v = &w->v[cr + (j >> 1)][cc + (j & 1)];
            if (v->ramp) lo = MIN(lo, (int)v->level), hi = MAX(hi, (int)v->level);
        }
    }
    return lo != hi && lo != INT_MAX && w->v[r][c].level == hi;
}

static inline bool W3E_RampStep(war3mapVertex_t const *a, war3mapVertex_t const *b) {
    return a && b && a->ramp && b->ramp && a->level != b->level;
}

/* 0x792790 and 0x792960: a corner's letter. A plain vertex is A, or B on the high side; a ramp vertex H on the high
 * side; else, from its 3x3 neighbourhood, R between ramp neighbours on two layers along one axis (S along both, or in
 * a flat field of ramp), L elsewhere, and ! when the layers there span more than a ramp. */
static inline char W3E_RampLetter(w3eWindow_t const *w, int c, int r) {
    war3mapVertex_t const *v = &w->v[r][c];
    bool const high = W3E_RampHigh(w, c, r);
    if (!v->ramp) return high ? 'B' : 'A';
    if (high) return 'H';
    int alo = v->level, ahi = v->level, rlo = v->level, rhi = v->level;
    bool all = true;
    for (int dr = -1; dr <= 1; dr++) for (int dc = -1; dc <= 1; dc++) {
        war3mapVertex_t const *n = W3E_At(w, c + dc, r + dr);
        if (!n) { all = false; continue; }
        alo = MIN(alo, (int)n->level), ahi = MAX(ahi, (int)n->level);
        if (n->ramp) rlo = MIN(rlo, (int)n->level), rhi = MAX(rhi, (int)n->level);
        else all = false;
    }
    if ((all && ahi == alo) || rhi - rlo > 1) return '!';
    bool const ew = W3E_RampStep(W3E_At(w, c - 1, r), W3E_At(w, c + 1, r));
    bool const ns = W3E_RampStep(W3E_At(w, c, r - 1), W3E_At(w, c, r + 1));
    if (ew && ns) return ahi - alo > 1 ? '!' : 'S';
    if (ew || ns) return ahi - alo > 1 ? '!' : 'R';
    return all ? 'S' : 'L';
}

/* How 1.29.2 draws cell (x, y), from its window. A cell with a ramp's middle corner (R or S) is a ramp transition when
 * its letters are one of the 16 in the executable's table (0xeb66d8: the cell, the second cell the model covers, the
 * model's offset), its model named by the letters with R as L and stood at the offset on the cell's lowest layer
 * (0x7911e0, 0x793100); the second cell has no ground; any other cell with a middle corner is ground. A cell without
 * one is an ordinary cliff when its layers differ. So retail never names the X and C transitions of War3.mpq, and a
 * ramp's side against a deeper drop (BattleShips Allstars, epicwar 944, cell 41,16: a ramp corner whose neighbourhood
 * spans two layers is !) is an ordinary cliff. The renderer's cliff and ground bakes and the shadow baker read this. */
static inline w3eCell_t W3E_ClassifyCell(w3eWindow_t const *w) {
    static struct { char cell[5], low[5]; int8_t ox, oy; } const ramps[16] = {
        { "HRAA", "RLAA", 0, 0 },
        { "RHAA", "LRAA", -1, 0 },
        { "AARH", "AALR", 0, 0 },
        { "AAHR", "AARL", -1, 0 },
        { "AHRA", "ARLA", 0, -1 },
        { "ARHA", "ALRA", 0, 0 },
        { "HAAR", "RAAL", 0, -1 },
        { "RAAH", "LAAR", 0, 0 },
        { "HRAB", "RLAA", 0, 0 },
        { "RHBA", "LRAA", -1, 0 },
        { "BARH", "AALR", 0, 0 },
        { "ABHR", "AARL", -1, 0 },
        { "BHRA", "ARLA", 0, -1 },
        { "ARHB", "ALRA", 0, 0 },
        { "HBAR", "RAAL", 0, -1 },
        { "RABH", "LAAR", 0, 0 },
    };
    w3eCell_t cell = { .kind = W3E_CELL_GROUND };
    bool ramp = false, cliff = false;
    FOR_LOOP(i, 4) {
        war3mapVertex_t const *v = &w->v[1 + (i >> 1)][1 + (i & 1)];
        ramp |= v->ramp, cliff |= v->level != w->v[1][1].level;
    }
    if (!ramp) return cell.kind = cliff ? W3E_CELL_CLIFF : W3E_CELL_GROUND, cell;
    char l[5] = { W3E_RampLetter(w, 1, 2), W3E_RampLetter(w, 2, 2), W3E_RampLetter(w, 2, 1), W3E_RampLetter(w, 1, 1) };
    if (!strpbrk(l, "RS")) return cell.kind = cliff ? W3E_CELL_CLIFF : W3E_CELL_GROUND, cell;
    FOR_LOOP(i, 16) {
        if (!memcmp(l, ramps[i].low, 4)) return cell.kind = W3E_CELL_RAMP_LOW, cell;
        if (memcmp(l, ramps[i].cell, 4)) continue;
        FOR_LOOP(j, 4) cell.cfg[j] = l[j] == 'R' ? 'L' : l[j];
        return cell.kind = W3E_CELL_RAMP, cell.ox = ramps[i].ox, cell.oy = ramps[i].oy, cell;
    }
    return cell;
}

/* Cell (x, y) of a grid as 1.29.2 draws it. */
static inline w3eCell_t W3E_ClassifyGridCell(w3eGrid_t const *g, int x, int y) {
    w3eWindow_t w = { .on = 0 };
    FOR_LOOP(i, 16) {
        int const vx = x - 1 + (int)(i & 3), vy = y - 1 + (int)(i >> 2);
        if (vx < 0 || vy < 0 || vx >= (int)g->width || vy >= (int)g->height) continue;
        w.v[i >> 2][i & 3] = g->get(g->map, (uint32_t)vx, (uint32_t)vy), w.on |= (uint16_t)(1u << i);
    }
    return W3E_ClassifyCell(&w);
}

#define W3E_MAX_PALETTE_ENTRIES 256u // entries; bounds malformed W3E palette allocations to 1 KiB

/* Reject short MPQ reads so callers never decode partially initialized fields. */
static inline bool W3E_ReadExact(handle_t file, void *dst, uint32_t size) {
    uint32_t actual = 0;
    return SFileReadFile(file, dst, size, &actual, NULL) && actual == size;
}

/* Avoid unchecked SFileReadArray allocations from a malformed palette count. */
static inline bool W3E_ReadPalette(handle_t file, uint32_t *count, uint32_t **ids,
                                   handle_t (*alloc)(long)) {
    uint32_t pos, file_size;
    if (!W3E_ReadExact(file, count, sizeof(*count)) || *count > W3E_MAX_PALETTE_ENTRIES)
        return false;
    if (!*count) return true;
    pos = SFileSetFilePointer(file, 0, NULL, FILE_CURRENT);
    file_size = SFileGetFileSize(file, NULL);
    if (pos == SFILE_INVALID_POS || pos > file_size || *count > (file_size - pos) / sizeof(**ids))
        return false;
    *ids = alloc((long)(*count * sizeof(**ids)));
    return *ids && W3E_ReadExact(file, *ids, *count * sizeof(**ids));
}

/* Read the fixed W3E header and bounded ground/cliff palettes in file order. */
static inline bool W3E_ReadHeader(handle_t file, war3map_t *map, handle_t (*alloc)(long)) {
    if (!file || !map || !alloc) return false;
    return W3E_ReadExact(file, &map->header, sizeof(map->header)) &&
           W3E_ReadExact(file, &map->version, sizeof(map->version)) &&
           W3E_ReadExact(file, &map->tileset, sizeof(map->tileset)) &&
           W3E_ReadExact(file, &map->custom, sizeof(map->custom)) &&
           W3E_ReadPalette(file, &map->num_grounds, &map->grounds, alloc) &&
           W3E_ReadPalette(file, &map->num_cliffs, &map->cliffs, alloc) &&
           W3E_ReadExact(file, &map->width, sizeof(map->width)) &&
           W3E_ReadExact(file, &map->height, sizeof(map->height)) &&
           W3E_ReadExact(file, &map->center, sizeof(map->center));
}

/* Validate dimensions and available packed bytes before allocating output.
 * A bounded stack buffer keeps the MPQ reads O(vertices / batch) while avoiding
 * a second full terrain-sized allocation during map transitions. */
static inline bool W3E_ReadVertexBlock(handle_t file, war3map_t *map,
                                        handle_t (*alloc)(long), void (*release)(handle_t)) {
    uint32_t const pos = file ? SFileSetFilePointer(file, 0, NULL, FILE_CURRENT) : SFILE_INVALID_POS;
    uint32_t const file_size = file ? SFileGetFileSize(file, NULL) : 0;
    uint64_t count, packed_size, decoded_size;
    uint8_t packed[W3E_VERTEX_BATCH * W3E_VERTEX_FILE_SIZE_V12];
    war3mapVertex_t *vertices;

    if (!map || !alloc || !release || map->vertices || pos == SFILE_INVALID_POS || pos > file_size ||
        map->width < 2 || map->height < 2 ||
        map->width > W3E_MAX_VERTEX_DIMENSION || map->height > W3E_MAX_VERTEX_DIMENSION)
        return false;
    count = (uint64_t)map->width * map->height;
    uint32_t const vertex_file_size = map->version >= 12 ? W3E_VERTEX_FILE_SIZE_V12 : W3E_VERTEX_FILE_SIZE_V11;
    if (map->version != 11 && map->version != 12) return false;
    packed_size = count * vertex_file_size;
    decoded_size = count * sizeof(*vertices);
    if (count > W3E_MAX_VERTICES || packed_size > file_size - pos || decoded_size > LONG_MAX)
        return false;

    vertices = alloc((long)decoded_size);
    if (!vertices) return false;
    for (uint32_t first = 0; first < (uint32_t)count;) {
        uint32_t const n = MIN(W3E_VERTEX_BATCH, (uint32_t)count - first);
        uint32_t const needed = n * vertex_file_size;
        uint32_t actual = 0;
        if (!SFileReadFile(file, packed, needed, &actual, NULL) || actual != needed) {
            release(vertices);
            return false;
        }
        for (uint32_t i = 0; i < n; i++)
            W3E_DecodeVertex(packed + i * vertex_file_size, map->version, &vertices[first + i]);
        first += n;
    }
    map->vertices = vertices;
    return true;
}

#endif
