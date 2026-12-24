/*
 * w3_placing.c - a doodad or destructable as World Editor 1.29.2 places it (docs/editor/placement.md). The
 * rules were read off the 744,437 placements of the 187 maps the 1.29.2 install ships; maptool -doodads counts how many
 * keep each:
 *   - variation: a random model below the row's numVar;
 *   - facing: the row's fixedRot in degrees, or a random angle from 0 to 2 pi where fixedRot is -1;
 *   - scale: canPlaceRandScale draws one scale for all three axes from minScale to maxScale; otherwise defScale;
 *   - grid: an object with a pathing texture puts the texture's lower-left corner, turned with it (W3_FootTurns), on
 *     the 64-unit grid from the map's corner; one without is placed where it is clicked;
 *   - z: the ground between the cell's four vertices; a doodad that floats (Doodads.slk floats) whose nearest vertex
 *     is under water lies on the water surface where that is higher;
 *   - flags 2 (visible, solid), life 100 for a destructable and 255 for a doodad, and in version 8 no item drops.
 */
#include "games/warcraft-3/common/w3_placing.h"
#include "games/warcraft-3/common/war3map_vertices.h"
#include <math.h>
#include <stdlib.h>

#define W3_RAND_BITS 24 // bits of a W3_Rand number: the LCG's 32 with the low 8, the weakest, dropped

static slkField_t const w3_doodad_schema[] = {
    { "", offsetof(w3PlaceRow_t, id), STB_SLK_FOURCC },
    { "category", offsetof(w3PlaceRow_t, category), STB_SLK_STR },
    { "tilesets", offsetof(w3PlaceRow_t, tilesets), STB_SLK_STR },
    { "Name", offsetof(w3PlaceRow_t, name), STB_SLK_STR },
    { "numVar", offsetof(w3PlaceRow_t, numVar), STB_SLK_INT },
    { "version", offsetof(w3PlaceRow_t, version), STB_SLK_INT },
    { "minScale", offsetof(w3PlaceRow_t, minScale), STB_SLK_FLOAT },
    { "maxScale", offsetof(w3PlaceRow_t, maxScale), STB_SLK_FLOAT },
    { "defScale", offsetof(w3PlaceRow_t, defScale), STB_SLK_FLOAT },
    { "fixedRot", offsetof(w3PlaceRow_t, fixedRot), STB_SLK_FLOAT },
    { "canPlaceRandScale", offsetof(w3PlaceRow_t, randScale), STB_SLK_BOOL },
    { "floats", offsetof(w3PlaceRow_t, floats), STB_SLK_BOOL },
    { NULL, 0, 0 },
};

/* TODO: DestructableData.slk has no defScale column; every 1.29.2 row has canPlaceRandScale 1, so the maps cannot
 * show what World Editor gives a destructable without it. Its 1 is the scale of the model as drawn. */
static slkField_t const w3_destruct_schema[] = {
    { "", offsetof(w3PlaceRow_t, id), STB_SLK_FOURCC },
    { "category", offsetof(w3PlaceRow_t, category), STB_SLK_STR },
    { "tilesets", offsetof(w3PlaceRow_t, tilesets), STB_SLK_STR },
    { "Name", offsetof(w3PlaceRow_t, name), STB_SLK_STR },
    { "EditorSuffix", offsetof(w3PlaceRow_t, suffix), STB_SLK_STR },
    { "numVar", offsetof(w3PlaceRow_t, numVar), STB_SLK_INT },
    { "version", offsetof(w3PlaceRow_t, version), STB_SLK_INT },
    { "minScale", offsetof(w3PlaceRow_t, minScale), STB_SLK_FLOAT },
    { "maxScale", offsetof(w3PlaceRow_t, maxScale), STB_SLK_FLOAT },
    { "defScale", offsetof(w3PlaceRow_t, defScale), STB_SLK_FLOAT, NULL, "1" },
    { "HP", offsetof(w3PlaceRow_t, hp), STB_SLK_INT },
    { "fixedRot", offsetof(w3PlaceRow_t, fixedRot), STB_SLK_FLOAT },
    { "canPlaceRandScale", offsetof(w3PlaceRow_t, randScale), STB_SLK_BOOL },
    { NULL, 0, 0 },
};

static w3TableDef_t const w3_place_tables[W3_PLACE_TABLES] = {
    [W3_PLACE_DOODADS] = { W3_DOODADS_SLK, w3_doodad_schema, sizeof(w3PlaceRow_t) },
    [W3_PLACE_DESTRUCTS] = { W3_DESTRUCTS_SLK, w3_destruct_schema, sizeof(w3PlaceRow_t) },
};

static cstring_t const w3_rule_names[W3_RULE_COUNT] = {
    [W3_RULE_VARIATION] = "variation",
    [W3_RULE_FACING] = "facing",
    [W3_RULE_SCALE] = "scale",
    [W3_RULE_GRID] = "grid",
    [W3_RULE_Z] = "z",
    [W3_RULE_FLAGS] = "flags",
    [W3_RULE_LIFE] = "life",
    [W3_RULE_DROPS] = "drops",
};

bool W3_LoadPlaceTables(w3PlaceTables_t *t) {
    bool all = true;
    FOR_LOOP(i, W3_PLACE_TABLES) {
        t->count[i] = W3_ReadTable(t->path, &w3_place_tables[i], (void **)&t->rows[i]);
        FS_SLKBuildIndex(&t->index[i], t->rows[i], t->count[i], sizeof(w3PlaceRow_t));
        all &= t->count[i] > 0;
    }
    return all;
}

void W3_FreePlaceTables(w3PlaceTables_t *t) {
    FOR_LOOP(i, W3_PLACE_TABLES) {
        FS_SLKFreeRows(w3_place_tables[i].schema, t->rows[i], t->count[i], sizeof(w3PlaceRow_t));
        FS_SLKFreeIndex(&t->index[i]);
        t->rows[i] = NULL, t->count[i] = 0;
    }
}

w3PlaceRow_t const *W3_PlaceRow(w3PlaceTables_t const *t, uint32_t id, w3PlaceTable_t *table) {
    FOR_LOOP(i, W3_PLACE_TABLES) {
        w3PlaceRow_t const *row = FS_SLKLookup(&t->index[i], id);
        if (row && table) *table = (w3PlaceTable_t)i;
        if (row) return row;
    }
    return NULL;
}

bool W3_SiteOf(w3PlaceTables_t *t, uint32_t id, w3Site_t *site) {
    site->row = W3_PlaceRow(t, id, &site->table);
    site->foot = site->row ? W3_PathTexture(t->path, id) : NULL;
    return site->row;
}

bool W3_PlaceListed(w3PlaceRow_t const *row, char tileset, bool tft) {
    bool const any = row->tilesets && !strcmp(row->tilesets, "*");
    return row->version <= (tft ? 1u : 0u) && (any || (row->tilesets && tileset && strchr(row->tilesets, tileset)));
}

uint32_t W3_Rand(uint32_t *seed) { return (*seed = *seed * 1664525u + 1013904223u) >> (32 - W3_RAND_BITS); }
float W3_Fraction(uint32_t *seed, bool closed) {
    return (float)W3_Rand(seed) / (float)((1u << W3_RAND_BITS) - (closed ? 1 : 0));
}

/* Vertex i (y * width + x) of w3e, or of verts, a copy of its vertices. */
static war3mapVertex_t W3_VertexAt(w3eFile_t const *w3e, uint8_t const *verts, size_t i) {
    war3mapVertex_t v;
    size_t const size = w3e->version >= 12 ? sizeof(w3eVertex12_t) : sizeof(w3eVertex_t);
    uint8_t const *own = w3e->version >= 12 ? (uint8_t const *)w3e->verts12 : (uint8_t const *)w3e->verts;
    W3E_DecodeVertex((verts ? verts : own) + i * size, w3e->version, &v);
    return v;
}

float W3_VertexZ(w3eFile_t const *w3e, uint8_t const *verts, size_t i) {
    war3mapVertex_t const v = W3_VertexAt(w3e, verts, i);
    return DECODE_HEIGHT((float)v.accurate_height) + v.level * TILE_SIZE - HEIGHT_COR;
}

float W3_GroundZ(w3eFile_t const *w3e, uint8_t const *verts, float const pos[2]) {
    float const gx = MAX(0, MIN((pos[0] - w3e->center[0]) / TILE_SIZE, w3e->width - 1.0f));
    float const gy = MAX(0, MIN((pos[1] - w3e->center[1]) / TILE_SIZE, w3e->height - 1.0f));
    uint32_t const ix = MIN((uint32_t)gx, w3e->width - 2), iy = MIN((uint32_t)gy, w3e->height - 2);
    size_t const sw = (size_t)iy * w3e->width + ix, nw = sw + w3e->width; /* the cell's south-west, north-west */
    float const fx = gx - ix, fy = gy - iy;
    float const s = W3_VertexZ(w3e, verts, sw) * (1 - fx) + W3_VertexZ(w3e, verts, sw + 1) * fx;
    float const n = W3_VertexZ(w3e, verts, nw) * (1 - fx) + W3_VertexZ(w3e, verts, nw + 1) * fx;
    return s * (1 - fy) + n * fy;
}

/* Where a new object stands: the ground, or for a doodad that floats over water at its nearest vertex the water
 * surface when that is higher. */
float W3_SiteZ(w3Site_t const *site, float const pos[2]) {
    w3eFile_t const *w3e = site->w3e;
    float const ground = W3_GroundZ(w3e, NULL, pos);
    long const x = lroundf((pos[0] - w3e->center[0]) / TILE_SIZE), y = lroundf((pos[1] - w3e->center[1]) / TILE_SIZE);
    size_t const nx = (size_t)MAX(0, MIN(x, (long)w3e->width - 1)), ny = (size_t)MAX(0, MIN(y, (long)w3e->height - 1));
    war3mapVertex_t const v = W3_VertexAt(w3e, NULL, ny * w3e->width + nx);
    return site->row->floats && v.water ? MAX(ground, W3_WaterSurfaceHeight(v.waterlevel, site->water)) : ground;
}

/* Half the side of a pathing texture as it is turned at angle, in world units. */
static void W3_HalfFoot(w3Footprint_t const *foot, float angle, float half[2]) {
    bool const turned = W3_FootTurns(angle) & 1;
    half[0] = (turned ? foot->height : foot->width) * W3_PATH_CELL * 0.5f;
    half[1] = (turned ? foot->width : foot->height) * W3_PATH_CELL * 0.5f;
}

void W3_PutOnGrid(w3eFile_t const *w3e, w3Footprint_t const *foot, float angle, float pos[2]) {
    float half[2];
    W3_HalfFoot(foot, angle, half);
    FOR_LOOP(i, 2) pos[i] = w3e->center[i] + roundf((pos[i] - half[i] - w3e->center[i]) / W3_PLACE_GRID) *
                            W3_PLACE_GRID + half[i];
}

bool W3_OnGrid(w3eFile_t const *w3e, w3Footprint_t const *foot, float angle, float const pos[2]) {
    float on[2] = { pos[0], pos[1] };
    W3_PutOnGrid(w3e, foot, angle, on);
    return fabsf(on[0] - pos[0]) <= W3_PLACE_EPSILON && fabsf(on[1] - pos[1]) <= W3_PLACE_EPSILON;
}

float W3_Radians(double degrees) { return (float)DEG2RAD(fmod(fmod(degrees, 360) + 360, 360)); }

dooDoodad_t W3_NewPlacement(w3Site_t const *site, float const pos[2], uint32_t *seed) {
    w3PlaceRow_t const *row = site->row;
    /* The draws in a fixed order, variation, facing, scale, so one seed always places alike. */
    uint32_t const variation = W3_Rand(seed) % MAX(row->numVar, 1u);
    float const drawn = row->fixedRot >= 0 ? (float)DEG2RAD(row->fixedRot) : W3_Fraction(seed, false) * 2 * (float)M_PI;
    float const angle = site->turn ? *site->turn : drawn; /* drawn all the same: the seed's later draws stay the click's */
    /* TODO: the maps hold 38,826 scales exactly at minScale and 30,299 exactly at maxScale beside about 29,000 in each
     * 0.02 between; whether World Editor clamps a wider draw or the makers typed the bounds, they cannot tell. */
    float const scale = row->randScale ? row->minScale + (row->maxScale - row->minScale) * W3_Fraction(seed, true)
                                       : row->defScale;
    dooDoodad_t d = {
        .id = row->id,
        .variation = variation,
        .pos = { pos[0], pos[1], 0 },
        .angle = angle,
        .scale = { scale, scale, scale },
        .skin = row->id,
        .flags = W3_PLACE_FLAGS,
        .life = site->table == W3_PLACE_DESTRUCTS ? W3_PLACE_LIFE : W3_PLACE_NO_LIFE,
        .dropTable = site->version >= 8 ? W3_NO_DROPS : 0,
    };
    if (site->foot) W3_PutOnGrid(site->w3e, site->foot, angle, d.pos);
    d.pos[2] = W3_SiteZ(site, d.pos);
    return d;
}

uint32_t W3_PlaceCheck(w3Site_t const *site, dooDoodad_t const *d) {
    w3PlaceRow_t const *row = site->row;
    float const s = d->scale[0], want = (float)DEG2RAD(row->fixedRot);
    bool const same = fabsf(d->scale[1] - s) <= W3_PLACE_EPSILON && fabsf(d->scale[2] - s) <= W3_PLACE_EPSILON;
    bool const facing = row->fixedRot < 0 ? d->angle >= 0 && d->angle < 2 * (float)M_PI
                                          : fabsf(d->angle - want) <= W3_PLACE_EPSILON;
    bool const grid = !site->foot || W3_OnGrid(site->w3e, site->foot, d->angle, d->pos);
    bool const keeps[W3_RULE_COUNT] = {
        [W3_RULE_VARIATION] = d->variation < MAX(row->numVar, 1u),
        [W3_RULE_FACING] = facing,
        [W3_RULE_SCALE] = row->randScale ? same && s >= row->minScale - W3_PLACE_EPSILON &&
                                               s <= row->maxScale + W3_PLACE_EPSILON
                                         : same && fabsf(s - row->defScale) <= W3_PLACE_EPSILON,
        [W3_RULE_GRID] = grid,
        [W3_RULE_Z] = fabsf(d->pos[2] - W3_SiteZ(site, d->pos)) <= W3_PLACE_EPSILON,
        [W3_RULE_FLAGS] = d->flags == W3_PLACE_FLAGS,
        [W3_RULE_LIFE] = d->life == (site->table == W3_PLACE_DESTRUCTS ? W3_PLACE_LIFE : W3_PLACE_NO_LIFE),
        [W3_RULE_DROPS] = site->version < 8 || (d->dropTable == W3_NO_DROPS && IS_ARRAY_EMPTY(d->drops)),
    };
    uint32_t broken = 0;
    FOR_LOOP(i, W3_RULE_COUNT) broken |= keeps[i] ? 0 : 1u << i;
    return broken;
}

cstring_t W3_PlaceRuleName(w3PlaceRule_t rule) { return rule < W3_RULE_COUNT ? w3_rule_names[rule] : "?"; }
