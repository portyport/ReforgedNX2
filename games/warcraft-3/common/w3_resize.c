/*
 * w3_resize.c - a map's terrain made larger or smaller (docs/editor/map-size.md), as World Editor 1.29.2's Map Size and
 * Camera Bounds page does with Modify Map Bounds. World Editor's data holds the page and its limits; what a resized map
 * holds is read off the maps of the 1.29.2 install:
 *   - the world keeps its coordinates and the terrain's corner moves: 41 of the 227 maps have a corner that is not minus
 *     half their size, by whole tiles ((4)LostTemple by -2 and 2), so every placement stays where it was;
 *   - the sides World Editor added stand at ground zero, dry, on cliff layer 2 with no cliff type (nibble 15) and the
 *     first tile, their ground variations drawn as New Map draws them: 12,737 such vertices at the added sides of
 *     (10)RagingStream (16 tiles), Element TD 3.0 (32 and 8) and (6)SwampOfSorrows (8 and 8). TODO: a map resized in
 *     World Editor 1.29.2 is not compared vertex for vertex; an old New Map may have written the same vertices.
 * TODO, not compared with World Editor 1.29.2: what it does with objects, regions and cameras a smaller map no longer
 * holds (here they go; a region is cut at the edge), and with a player's start position there (here it stays in
 * war3map.w3i).
 */
#include "games/warcraft-3/common/w3_resize.h"
#include "games/warcraft-3/common/w3_newmap.h"
#include "games/warcraft-3/common/w3_placing.h"
#include "games/warcraft-3/common/w3_props.h"
#include "games/warcraft-3/common/war3map_vertices.h"
#include <stdlib.h>

#define W3E_WATER_AT 2      // bytes; the water word's offset in a war3map.w3e vertex of either version
#define W3E_CLIFF_SHIFT 5   // war3map.w3e detail byte: the cliff variation above the ground variation
#define W3E_NO_CLIFF 0xF0   // war3map.w3e cliff byte: no cliff type, the high nibble's 15
#define W3_SIDES 4          // left, right, bottom, top: war3map.w3i's margin order

/* A terrain's size before and after: vertices, and the tiles added at the left and the bottom, which move every
 * vertex's column and row. */
typedef struct {
    uint32_t ow, oh, nw, nh;
    int32_t dx, dy;
} w3Regrid_t;

static size_t W3_VertexSize(w3eFile_t const *w3e) {
    return w3e->version >= 12 ? sizeof(w3eVertex12_t) : sizeof(w3eVertex_t);
}

static uint8_t *W3_Vertices(w3eFile_t const *w3e) {
    return w3e->version >= 12 ? (uint8_t *)w3e->verts12 : (uint8_t *)w3e->verts;
}

void W3_MarkEdge(w3eFile_t *w3e, int32_t const m[4]) {
    int32_t const W = (int32_t)w3e->width - 1, H = (int32_t)w3e->height - 1;
    size_t const size = W3_VertexSize(w3e);
    uint8_t *verts = W3_Vertices(w3e);
    FOR_LOOP(y, w3e->height) FOR_LOOP(x, w3e->width) {
        int32_t const X = (int32_t)x, Y = (int32_t)y;
        bool const edge = X < W && Y < H && (X < m[0] || X >= W - m[1] || Y < m[2] || Y >= H - m[3]);
        uint8_t *water = verts + ((size_t)y * w3e->width + x) * size + W3E_WATER_AT;
        water[1] = (uint8_t)((water[1] & ~(W3E_MAP_EDGE >> 8)) | (edge ? W3E_MAP_EDGE >> 8 : 0));
    }
}

bool W3_CanResize(w3Resize_t const *in, int32_t const add[4], int32_t const m[4], char *err, size_t errsz) {
    int64_t const W = (int64_t)in->w3e->width - 1 + add[0] + add[1], H = (int64_t)in->w3e->height - 1 + add[2] + add[3];
    if (W < 1 || H < 1 || W >= W3E_MAX_VERTEX_DIMENSION || H >= W3E_MAX_VERTEX_DIMENSION)
        return snprintf(err, errsz, "a map of %lld by %lld tiles is none the map files hold", (long long)W, (long long)H), false;
    if (m[0] < 0 || m[1] < 0 || m[2] < 0 || m[3] < 0 || m[0] + m[1] >= W || m[2] + m[3] >= H)
        return snprintf(err, errsz, "the camera margins %d %d %d %d leave a map of %lld by %lld tiles no playable area", m[0], m[1], m[2], m[3], (long long)W, (long long)H), false;
    if ((in->wpm && !in->path) || (in->shd && !in->shadows))
        return snprintf(err, errsz, "the game data lacks a table its %s is built from", in->wpm && !in->path ? "pathing" : "shadows"), false;
    return true;
}

/* A grid of size-byte cells, scale to a tile, as the resize leaves it: every cell that stays at its new column and
 * row, the added ones zero. NULL without memory. */
static uint8_t *W3_Regrid(uint8_t const *old, w3Regrid_t const *g, size_t size, uint32_t scale, uint32_t rim) {
    uint32_t const ow = (g->ow - 1) * scale + rim, oh = (g->oh - 1) * scale + rim;
    uint32_t const nw = (g->nw - 1) * scale + rim, nh = (g->nh - 1) * scale + rim;
    int32_t const dx = g->dx * (int32_t)scale, dy = g->dy * (int32_t)scale;
    int32_t const x0 = MAX(dx, 0), x1 = MIN((int32_t)ow + dx, (int32_t)nw);
    uint8_t *grid = calloc((size_t)nw * nh, size);
    if (!grid || x1 <= x0) return grid;
    for (int32_t y = MAX(dy, 0); y < MIN((int32_t)oh + dy, (int32_t)nh); y++)
        memcpy(grid + ((size_t)y * nw + x0) * size, old + ((size_t)(y - dy) * ow + (x0 - dx)) * size, (size_t)(x1 - x0) * size);
    return grid;
}

/* The vertices a resize added, as the header comment says World Editor leaves them. */
static void W3_FillAdded(w3Resize_t const *in, uint8_t *verts, w3Regrid_t const *g) {
    size_t const size = W3_VertexSize(in->w3e);
    uint32_t seed = in->seed | 1;
    FOR_LOOP(y, g->nh) FOR_LOOP(x, g->nw) {
        int32_t const ox = (int32_t)x - g->dx, oy = (int32_t)y - g->dy;
        if (ox >= 0 && oy >= 0 && ox < (int32_t)g->ow && oy < (int32_t)g->oh) continue;
        uint8_t const cell = in->rarity ? W3_NewCell(in->rarity, &seed) : 0;
        uint8_t const detail = (uint8_t)(cell | (W3_Rand(&seed) % W3_FILL_CLIFFS) << W3E_CLIFF_SHIFT);
        uint8_t *v = verts + ((size_t)y * g->nw + x) * size;
        if (in->w3e->version >= 12)
            *(w3eVertex12_t *)v = (w3eVertex12_t){ .height = W3_NEW_HEIGHT, .water = W3_NEW_DRY, .detail = detail, .cliff = W3E_NO_CLIFF | W3_FILL_LAYER };
        else
            *(w3eVertex_t *)v = (w3eVertex_t){ .height = W3_NEW_HEIGHT, .water = W3_NEW_DRY, .detail = detail, .cliff = W3E_NO_CLIFF | W3_FILL_LAYER };
    }
}

/* The placements of a list that stand on the terrain stay, in their order; the others are released. Returns how many
 * went. */
static uint32_t W3_DropOutside(uint8_t *recs, uint32_t *count, size_t size, size_t pos, w3FileKind_t kind, float const box[4]) {
    uint32_t kept = 0;
    FOR_LOOP(i, *count) {
        uint8_t *rec = recs + i * size;
        float const *p = (float const *)(rec + pos);
        if (p[0] < box[0] || p[1] < box[1] || p[0] > box[2] || p[1] > box[3]) {
            W3_ReleaseRecord(kind, rec);
            continue;
        }
        if (kept != i) memcpy(recs + kept * size, rec, size);
        kept++;
    }
    uint32_t const gone = *count - kept;
    return *count = kept, gone;
}

/* Terrain doodads stand on a vertex: they move with it, and go with one the map no longer has. */
static uint32_t W3_MoveSpecials(dooFile_t *doo, w3Regrid_t const *g) {
    uint32_t kept = 0;
    FOR_EACH_ARRAY(dooSpecial_t, s, doo->specials) {
        int64_t const x = (int64_t)s->x + g->dx, y = (int64_t)s->y + g->dy;
        if (x < 0 || y < 0 || x >= g->nw || y >= g->nh) continue;
        doo->specials[kept] = *s, doo->specials[kept].x = (uint32_t)x, doo->specials[kept++].y = (uint32_t)y;
    }
    uint32_t const gone = ARRAY_COUNT(doo->specials) - kept;
    return ARRAY_COUNT(doo->specials) = kept, gone;
}

/* Regions are cut at the terrain's edge; one with nothing left goes. */
static void W3_CutRegions(w3rFile_t *w3r, float const box[4], w3Resized_t *out) {
    uint32_t kept = 0;
    FOR_EACH_ARRAY(w3rRegion_t, r, w3r->regions) {
        float const cut[4] = { MAX(r->rect[0], box[0]), MAX(r->rect[1], box[1]), MIN(r->rect[2], box[2]), MIN(r->rect[3], box[3]) };
        if (cut[0] >= cut[2] || cut[1] >= cut[3]) {
            W3_ReleaseRecord(W3F_W3R, r), out->regions++;
            continue;
        }
        out->cut += memcmp(cut, r->rect, sizeof(cut)) != 0;
        memcpy(r->rect, cut, sizeof(cut));
        w3r->regions[kept++] = *r;
    }
    ARRAY_COUNT(w3r->regions) = kept;
}

/* The cells along a side whose pathing or shadows the resize can change: the tiles it added there, the margin as it
 * was and as it is (the map edge closes its tiles), and a tile more, whose cells the edge's vertices also decide.
 * False for a side nothing changed at. */
static bool W3_SideCells(w3Resize_t const *in, w3Regrid_t const *g, int32_t const add[4], int32_t const m[4], uint32_t side, w3CellRect_t *out) {
    int32_t const was = in->w3i->margins[side], cw = (int32_t)(g->nw - 1) * W3_PATH_SCALE, ch = (int32_t)(g->nh - 1) * W3_PATH_SCALE;
    int32_t const deep = (MAX(MAX(add[side] + was, m[side]), 0) + 1) * W3_PATH_SCALE;
    if (!add[side] && was == m[side]) return false;
    if (side < 2) *out = (w3CellRect_t){ side ? MAX(cw - deep, 0) : 0, 0, MIN(deep, cw), ch };
    else *out = (w3CellRect_t){ 0, side == 2 ? 0 : MAX(ch - deep, 0), cw, MIN(deep, ch) };
    return true;
}

bool W3_Resize(w3Resize_t const *in, int32_t const add[4], int32_t const margins[4], w3Resized_t *out, char *err, size_t errsz) {
    w3eFile_t *w3e = in->w3e;
    if (!W3_CanResize(in, add, margins, err, errsz)) return false;
    w3Regrid_t const g = { w3e->width, w3e->height, (uint32_t)((int32_t)w3e->width + add[0] + add[1]),
                           (uint32_t)((int32_t)w3e->height + add[2] + add[3]), add[0], add[2] };
    uint8_t *verts = W3_Regrid(W3_Vertices(w3e), &g, W3_VertexSize(w3e), 1, 1);
    uint8_t *cells = in->wpm ? W3_Regrid(in->wpm->cells, &g, 1, W3_PATH_SCALE, 0) : NULL;
    uint8_t *shade = in->shd ? W3_Regrid(in->shd->bytes, &g, 1, W3_PATH_SCALE, 0) : NULL;
    if (!verts || (in->wpm && !cells) || (in->shd && !shade))
        return free(verts), free(cells), free(shade), snprintf(err, errsz, "out of memory for the resized terrain"), false;
    w3CellRect_t sides[W3_SIDES];
    uint32_t num_sides = 0;
    FOR_LOOP(s, W3_SIDES) num_sides += W3_SideCells(in, &g, add, margins, s, &sides[num_sides]);
    *out = (w3Resized_t){ 0 };

    W3_FillAdded(in, verts, &g);
    free(W3_Vertices(w3e));
    if (w3e->version >= 12) w3e->verts12 = (w3eVertex12_t *)verts, ARRAY_COUNT(w3e->verts12) = g.nw * g.nh;
    else w3e->verts = (w3eVertex_t *)verts, ARRAY_COUNT(w3e->verts) = g.nw * g.nh;
    w3e->width = g.nw, w3e->height = g.nh;
    w3e->center[0] -= TILE_SIZE * (float)add[0], w3e->center[1] -= TILE_SIZE * (float)add[2];
    W3_MarkEdge(w3e, margins);
    memcpy(in->w3i->margins, margins, sizeof(in->w3i->margins));
    W3_CameraBounds(in->w3i, w3e);

    float const box[4] = { w3e->center[0], w3e->center[1], w3e->center[0] + TILE_SIZE * (float)(g.nw - 1),
                           w3e->center[1] + TILE_SIZE * (float)(g.nh - 1) };
    if (in->doo) {
        out->doodads = W3_DropOutside((uint8_t *)in->doo->doodads, &ARRAY_COUNT(in->doo->doodads), sizeof(dooDoodad_t), offsetof(dooDoodad_t, pos), W3F_DOO, box);
        out->specials = W3_MoveSpecials(in->doo, &g);
    }
    if (in->units)
        out->units = W3_DropOutside((uint8_t *)in->units->units, &ARRAY_COUNT(in->units->units), sizeof(dooUnit_t), offsetof(dooUnit_t, pos), W3F_UNITS, box);
    if (in->w3c)
        out->cameras = W3_DropOutside((uint8_t *)in->w3c->cameras, &ARRAY_COUNT(in->w3c->cameras), sizeof(w3cCamera_t), offsetof(w3cCamera_t, target), W3F_W3C, box);
    if (in->w3r) W3_CutRegions(in->w3r, box, out);

    if (in->wpm) {
        w3Pathing_t p = { .w3e = w3e, .doo = in->doo };
        free(in->wpm->cells);
        in->wpm->cells = cells, in->wpm->width = (g.nw - 1) * W3_PATH_SCALE, in->wpm->height = (g.nh - 1) * W3_PATH_SCALE;
        ARRAY_COUNT(in->wpm->cells) = in->wpm->width * in->wpm->height;
        W3_PathingFor(in->path, &p, in->map);
        FOR_LOOP(s, num_sides) W3_BuildPathing(&p, in->wpm, sides[s]);
    }
    if (in->shd) {
        w3Shadows_t s = { .w3e = w3e, .doo = in->doo };
        free(in->shd->bytes);
        in->shd->bytes = shade, ARRAY_COUNT(in->shd->bytes) = (g.nw - 1) * W3_PATH_SCALE * (g.nh - 1) * W3_PATH_SCALE;
        W3_ShadowsFor(in->shadows, &s, in->map);
        FOR_LOOP(i, num_sides) W3_BuildShadows(&s, in->shd->bytes, W3_ShadowsOver(&s, sides[i]));
    }
    if (out->doodads + out->specials + out->units + out->regions + out->cameras + out->cut)
        fprintf(stderr, "resize %s: %u doodads, %u terrain doodads, %u units and items, %u regions and %u cameras stood off the new terrain and went; %u regions were cut at its edge\n", in->map, out->doodads, out->specials, out->units, out->regions, out->cameras, out->cut);
    return true;
}
