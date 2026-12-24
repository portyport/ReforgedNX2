/*
 * w3_pathing.c - war3map.wpm as World Editor 1.29.2 builds it (docs/editor/pathing.md). The cells are a quarter of a
 * tile side, (w3e width - 1) * 4 by (height - 1) * 4 of them, row 0 at the south edge. A cell's flags come from:
 *   - the map edge and the boundary: a tile whose south-west corner carries either is closed to everything;
 *   - the ground tile of the cell's nearest corner: Terrain.slk's walkable, flyable and buildable;
 *   - water at the nearest corner: deeper than W3_PATH_DEEP is deep water; shallower is shallow water where all four
 *     corners of the cell's tile are under water and shore (dry, unbuildable) where one is not. Water.slk's impassable
 *     makes any water a wall;
 *   - cliffs: a tile whose corners lie on different layers, and is no ramp, is a wall, unless deep water covers it. A
 *     ramp's low end lies half a layer up, where the renderer draws it, and water is measured from there;
 *   - blight at the nearest corner;
 *   - the placed doodads, in war3map.doo's order: a doodad's pathing texture, turned with it, adds its flags; a walkable
 *     destructable (a bridge) clears every cell its texture marks. Other destructables, special doodads and units stamp
 *     nothing: the game places them.
 * The rules were read off the maps of the 1.29.2 install, cell by cell; maptool -pathing compares a map's cells with
 * these, and docs/editor/pathing.md lists what the maps that differ hold.
 */
#include "games/warcraft-3/common/w3_pathing.h"
#include "games/warcraft-3/common/war3map_vertices.h"
#include "games/warcraft-3/common/asset_names.h"
#include <math.h>
#include <stdlib.h>

#pragma pack(push, 1)
typedef struct {
    uint8_t id_length, colormap_type, image_type;
    uint16_t colormap_index, colormap_length;
    uint8_t colormap_size;
    uint16_t x_origin, y_origin, width, height;
    uint8_t pixel_size, attributes;
} tgaHeader_t;
#pragma pack(pop)

#define TGA_TOP_LEFT 0x20 // TGA attributes bit: rows are stored from the top; clear (every PathTextures file), the bottom

/* A placed object's stamp, where it lands and how far it is turned. */
typedef struct {
    w3Stamp_t st;
    w3CellRect_t at;
    uint32_t turns;
} w3Place_t;

uint8_t W3_TilePathing(bool walkable, bool flyable, bool buildable) {
    return (walkable ? 0 : WC3_PATH_UNWALKABLE) | (flyable ? 0 : WC3_PATH_UNFLYABLE) |
           (buildable ? 0 : WC3_PATH_UNBUILDABLE);
}

/* The game's reading of a pathing texture, which g_pathing.c's LoadTGA hands out: uncompressed true-colour or grey,
 * 8, 24 or 32 bits, the file's bytes copied per pixel in their stored order with alpha 255 where the file has none. */
pathTex_t *W3_ReadPathTex(uint8_t const *mem, size_t size, handle_t (*alloc)(long)) {
    tgaHeader_t const *header = (tgaHeader_t const *)mem;
    if (!mem || size < sizeof(*header)) return NULL;
    size_t const offset = sizeof(*header) + header->id_length, step = header->pixel_size / 8;
    size_t const n = (size_t)header->width * header->height;
    bool const types = header->image_type == 2 || header->image_type == 3;
    bool const depth = header->pixel_size == 8 || header->pixel_size == 24 || header->pixel_size == 32;
    if (offset > size || !n || !types || header->colormap_type || !depth) return NULL;
    /* Pathing TGAs are archive data, but a truncated payload must not read past its buffer. */
    if (n > (SIZE_MAX - sizeof(pathTex_t)) / sizeof(color32_t) || n > (size - offset) / step) return NULL;
    pathTex_t *tex = alloc((long)(n * sizeof(color32_t) + sizeof(pathTex_t)));
    if (!tex) return NULL;
    tex->width = header->width, tex->height = header->height;
    uint8_t const *src = mem + offset;
    FOR_LOOP(i, header->height) {
        uint32_t const row = header->attributes & TGA_TOP_LEFT ? i : header->height - 1 - i;
        FOR_LOOP(x, header->width) {
            uint8_t *dest = (uint8_t *)&tex->map[x + row * header->width];
            FOR_LOOP(c, 3) dest[c] = src[step == 1 ? 0 : c];
            dest[3] = step == 4 ? src[3] : 0xff;
            src += step;
        }
    }
    return tex;
}

static handle_t W3_Malloc(long size) { return malloc((size_t)size); }

w3Footprint_t *W3_ReadFootprint(uint8_t const *mem, size_t size) {
    pathTex_t *tex = W3_ReadPathTex(mem, size, W3_Malloc);
    w3Footprint_t *foot = tex ? malloc(sizeof(*foot) + (size_t)tex->width * tex->height) : NULL;
    if (foot) {
        foot->width = tex->width, foot->height = tex->height;
        FOR_LOOP(y, foot->height) FOR_LOOP(x, foot->width) {
            color32_t const p = tex->map[(foot->height - 1 - y) * foot->width + x]; /* r, g, b: the file's blue, green, red */
            foot->cells[y * foot->width + x] = (p.b ? W3_PATH_WALL & ~WC3_PATH_UNBUILDABLE : 0) |
                                               (p.g ? WC3_PATH_UNFLYABLE : 0) | (p.r ? WC3_PATH_UNBUILDABLE : 0);
        }
    }
    free(tex);
    return foot;
}

war3mapVertex_t W3_TerrainVertex(w3eFile_t const *w3e, uint32_t x, uint32_t y) {
    war3mapVertex_t v;
    size_t const i = (size_t)y * w3e->width + x;
    W3E_DecodeVertex(w3e->version >= 12 ? (uint8_t const *)&w3e->verts12[i] : (uint8_t const *)&w3e->verts[i],
                     w3e->version, &v);
    return v;
}

/* A vertex as the terrain draws it: on a ramp, cliffVariation marks the low end the renderer lifts half a layer
 * (W3E_RampMidpoint). The 1.29.2 maps measure water over that lifted ground. */
war3mapVertex_t W3_GroundVertex(w3eFile_t const *w3e, uint32_t x, uint32_t y) {
    static int32_t const dx[4] = { -1, 1, 0, 0 }, dy[4] = { 0, 0, -1, 1 };
    war3mapVertex_t v = W3_TerrainVertex(w3e, x, y), n[4];
    war3mapVertex_t const *side[4];
    if (!v.ramp) return v;
    FOR_LOOP(i, 4) {
        int32_t const nx = (int32_t)x + dx[i], ny = (int32_t)y + dy[i];
        bool const on = nx >= 0 && ny >= 0 && nx < (int32_t)w3e->width && ny < (int32_t)w3e->height;
        side[i] = on ? (n[i] = W3_TerrainVertex(w3e, (uint32_t)nx, (uint32_t)ny), &n[i]) : NULL;
    }
    v.cliffVariation = W3E_RampMidpoint(&v, side);
    return v;
}

/* Water over a corner's ground, in world units; negative when the ground is above the water. */
static float W3_Depth(w3Pathing_t const *in, war3mapVertex_t const *v) {
    float const lift = v->ramp && v->cliffVariation ? TILE_SIZE / 2 : 0;
    float const ground = DECODE_HEIGHT((float)v->accurate_height) + v->level * TILE_SIZE - HEIGHT_COR + lift;
    return W3_WaterSurfaceHeight(v->waterlevel, in->water) - ground;
}

static bool W3_Wet(w3Pathing_t const *in, war3mapVertex_t const *v) { return v->water && W3_Depth(in, v) > 0; }
static bool W3_Deep(w3Pathing_t const *in, war3mapVertex_t const *v) {
    return W3_Wet(in, v) && W3_Depth(in, v) > W3_PATH_DEEP;
}

/* One cell from the terrain alone; counts in odd a nearest corner whose ground tile the w3e does not list. */
static uint8_t W3_Cell(w3Pathing_t const *in, uint32_t cell, uint32_t *odd) {
    uint32_t const pw = (in->w3e->width - 1) * W3_PATH_SCALE, cx = cell % pw, cy = cell / pw;
    uint32_t const tx = cx / W3_PATH_SCALE, ty = cy / W3_PATH_SCALE;
    war3mapVertex_t const n = W3_GroundVertex(in->w3e, (cx + W3_PATH_SCALE / 2) / W3_PATH_SCALE,
                                      (cy + W3_PATH_SCALE / 2) / W3_PATH_SCALE);
    war3mapVertex_t c[4];
    bool wet = true, deep = false, level = true, ramp = true;
    FOR_LOOP(i, 4) {
        c[i] = W3_GroundVertex(in->w3e, tx + (i & 1), ty + (i >> 1));
        wet &= W3_Wet(in, &c[i]), deep |= W3_Deep(in, &c[i]);
        level &= c[i].level == c[0].level, ramp &= c[i].ramp != 0;
    }
    if (c[0].mapedge || c[0].boundary) return W3_PATH_EDGE;
    bool const listed = n.ground < ARRAY_COUNT(in->w3e->grounds);
    uint8_t m = WC3_PATH_UNSWIMMABLE | (listed ? in->tiles[n.ground] : 0);
    *odd += !listed;
    if (W3_Wet(in, &n) && in->impassable) m |= W3_PATH_WALL;
    else if (W3_Deep(in, &n)) m = (m & ~WC3_PATH_UNSWIMMABLE) | WC3_PATH_UNBUILDABLE | WC3_PATH_UNWALKABLE;
    else if (W3_Wet(in, &n)) m = wet ? (m & ~WC3_PATH_UNSWIMMABLE) | WC3_PATH_UNBUILDABLE : m | WC3_PATH_UNBUILDABLE;
    if (!level && !ramp) {
        /* A cliff under deep water is deep water: where its nearest corner is deep, or the whole tile is under water
         * and a corner of it deep. */
        if (!in->impassable && (W3_Deep(in, &n) || (wet && deep)))
            m = (m & ~WC3_PATH_UNSWIMMABLE) | WC3_PATH_UNBUILDABLE | WC3_PATH_UNWALKABLE;
        else
            m |= W3_PATH_WALL;
    }
    if (n.blight) m |= WC3_PATH_BLIGHTED;
    return m;
}

/* Where a placed doodad's stamp lands. World Editor draws a pathing texture for an object facing 270 degrees
 * (MiscData.txt's BuildingAngle) and turns it counter-clockwise with the object, to the nearest quarter turn; the
 * turned texture's centre is the object's position, rounded down to a cell. */
static bool W3_Place(w3Pathing_t const *in, dooDoodad_t const *d, w3Place_t *out) {
    out->st = in->stamp(d->id, in->user);
    if (!out->st.foot) return false;
    out->turns = W3_FootTurns(d->angle);
    out->at = W3_FootRect(in->w3e, out->st.foot, d->pos, out->turns);
    return true;
}

w3CellRect_t W3_FootRect(w3eFile_t const *w3e, w3Footprint_t const *foot, float const pos[2], uint32_t turns) {
    w3CellRect_t at = { .w = (int32_t)(turns & 1 ? foot->height : foot->width) };
    at.h = (int32_t)(turns & 1 ? foot->width : foot->height);
    at.x = (int32_t)floorf((pos[0] - w3e->center[0]) / W3_PATH_CELL - at.w * 0.5f);
    at.y = (int32_t)floorf((pos[1] - w3e->center[1]) / W3_PATH_CELL - at.h * 0.5f);
    return at;
}

uint8_t W3_FootCell(w3Footprint_t const *foot, uint32_t turns, int32_t x, int32_t y) {
    int32_t const w = (int32_t)foot->width, h = (int32_t)foot->height;
    int32_t const sx[4] = { x, y, w - 1 - x, w - 1 - y }, sy[4] = { y, h - 1 - x, h - 1 - y, x };
    return foot->cells[sy[turns] * w + sx[turns]];
}

/* The footprint's flags at (x, y) of its turned rectangle. */
static uint8_t W3_PlaceCell(w3Place_t const *p, int32_t x, int32_t y) { return W3_FootCell(p->st.foot, p->turns, x, y); }

bool W3_StampRect(w3Pathing_t const *in, dooDoodad_t const *doodad, w3CellRect_t *out) {
    w3Place_t p;
    if (!W3_Place(in, doodad, &p)) return false;
    *out = p.at;
    return true;
}

w3CellRect_t W3_VertexCells(uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    return (w3CellRect_t){ ((int32_t)x - 1) * W3_PATH_SCALE, ((int32_t)y - 1) * W3_PATH_SCALE,
                           ((int32_t)w + 1) * W3_PATH_SCALE, ((int32_t)h + 1) * W3_PATH_SCALE };
}

bool W3_PathingFits(w3eFile_t const *w3e, wpmFile_t const *wpm) {
    return w3e->width >= 2 && w3e->height >= 2 && wpm->width == (w3e->width - 1) * W3_PATH_SCALE &&
           wpm->height == (w3e->height - 1) * W3_PATH_SCALE && ARRAY_COUNT(wpm->cells) == wpm->width * wpm->height;
}

bool W3_BuildPathing(w3Pathing_t const *in, wpmFile_t *wpm, w3CellRect_t r) {
    w3eFile_t const *w3e = in->w3e;
    if (!W3_PathingFits(w3e, wpm)) {
        fprintf(stderr, "W3_BuildPathing: war3map.wpm is %ux%u cells, war3map.w3e %ux%u vertices: not rebuilt\n",
                wpm->width, wpm->height, w3e->width, w3e->height);
        return false;
    }
    int32_t const x0 = MAX(r.x, 0), y0 = MAX(r.y, 0);
    int32_t const x1 = MIN(r.x + r.w, (int32_t)wpm->width), y1 = MIN(r.y + r.h, (int32_t)wpm->height);
    uint32_t odd = 0;
    for (int32_t y = y0; y < y1; y++) for (int32_t x = x0; x < x1; x++) {
        uint32_t const i = (uint32_t)y * wpm->width + (uint32_t)x;
        wpm->cells[i] = W3_Cell(in, i, &odd);
    }
    if (odd) fprintf(stderr, "W3_BuildPathing: %u cells lie nearest a vertex whose ground tile is past the %u "
                     "war3map.w3e lists; they take no tile flags\n", odd, ARRAY_COUNT(w3e->grounds));
    if (in->doo) FOR_EACH_ARRAY(dooDoodad_t, d, in->doo->doodads) {
        w3Place_t p;
        if (!W3_Place(in, d, &p)) continue;
        for (int32_t y = MAX(p.at.y, y0); y < MIN(p.at.y + p.at.h, y1); y++)
            for (int32_t x = MAX(p.at.x, x0); x < MIN(p.at.x + p.at.w, x1); x++) {
                uint8_t *cell = &wpm->cells[(size_t)y * wpm->width + x];
                uint8_t const f = W3_PlaceCell(&p, x - p.at.x, y - p.at.y);
                *cell = p.st.clears ? (f ? 0 : *cell) : *cell | f;
            }
    }
    return true;
}

/* ---- the game's tables ---- */

/* A Terrain.slk row: a ground tile's pathing. */
typedef struct { uint32_t id; bool walkable, flyable, buildable; } w3TileRow_t;
/* A Water.slk row: a tileset's water, "<tileset>Sha". */
typedef struct { uint32_t id; float height; bool impassable; } w3WaterRow_t;
/* A Doodads.slk or DestructableData.slk row: what its objects stamp into war3map.wpm. */
typedef struct { uint32_t id; char *pathTex; bool walkable; } w3StampRow_t;

static slkField_t const w3_tile_schema[] = {
    { "", offsetof(w3TileRow_t, id), STB_SLK_FOURCC },
    { "walkable", offsetof(w3TileRow_t, walkable), STB_SLK_BOOL },
    { "flyable", offsetof(w3TileRow_t, flyable), STB_SLK_BOOL },
    { "buildable", offsetof(w3TileRow_t, buildable), STB_SLK_BOOL },
    { NULL, 0, 0 },
};

static slkField_t const w3_water_schema[] = {
    { "", offsetof(w3WaterRow_t, id), STB_SLK_FOURCC },
    { "height", offsetof(w3WaterRow_t, height), STB_SLK_FLOAT },
    { "impassable", offsetof(w3WaterRow_t, impassable), STB_SLK_BOOL },
    { NULL, 0, 0 },
};

static slkField_t const w3_stamp_schema[] = {
    { "", offsetof(w3StampRow_t, id), STB_SLK_FOURCC },
    { "pathTex", offsetof(w3StampRow_t, pathTex), STB_SLK_STR },
    { "walkable", offsetof(w3StampRow_t, walkable), STB_SLK_BOOL },
    { NULL, 0, 0 },
};

static w3TableDef_t const w3_path_tables[W3_PT_COUNT] = {
    [W3_PT_TILES] = { "TerrainArt\\Terrain.slk", w3_tile_schema, sizeof(w3TileRow_t) },
    [W3_PT_WATER] = { "TerrainArt\\Water.slk", w3_water_schema, sizeof(w3WaterRow_t) },
    [W3_PT_DOODADS] = { W3_DOODADS_SLK, w3_stamp_schema, sizeof(w3StampRow_t) },
    [W3_PT_DESTRUCTS] = { W3_DESTRUCTS_SLK, w3_stamp_schema, sizeof(w3StampRow_t) },
};

uint32_t W3_ReadTable(w3PathTables_t const *t, w3TableDef_t const *def, void **rows) {
    void *buf;
    int const size = t->read(def->file, &buf);
    char *text = size >= 0 ? malloc((size_t)size + 1) : NULL;
    if (text) memcpy(text, buf, (size_t)size), text[size] = '\0';
    if (size >= 0) t->release(buf);
    uint32_t const count = text ? Stb_SlkLoadBuffer(text, def->schema, rows, def->stride) : 0;
    free(text);
    if (!count) fprintf(stderr, "tables: %s %s\n", def->file, size < 0 ? "is not in the game data" : "has no rows");
    return count;
}

bool W3_LoadPathTables(w3PathTables_t *t) {
    bool all = true;
    FOR_LOOP(i, W3_PT_COUNT) {
        t->count[i] = W3_ReadTable(t, &w3_path_tables[i], &t->rows[i]);
        FS_SLKBuildIndex(&t->index[i], t->rows[i], t->count[i], w3_path_tables[i].stride);
        all &= t->count[i] > 0;
    }
    return all;
}

void W3_FreePathTables(w3PathTables_t *t) {
    FOR_LOOP(i, W3_PT_COUNT) {
        FS_SLKFreeRows(w3_path_tables[i].schema, t->rows[i], t->count[i], w3_path_tables[i].stride);
        FS_SLKFreeIndex(&t->index[i]);
        t->rows[i] = NULL, t->count[i] = 0;
    }
    FOR_EACH_ARRAY(w3PathFoot_t, f, t->feet) free(f->foot);
    free(t->feet);
    t->feet = NULL, ARRAY_COUNT(t->feet) = 0;
}

w3Footprint_t const *W3_PathFoot(w3PathTables_t *t, cstring_t name) {
    void *buf;
    FOR_EACH_ARRAY(w3PathFoot_t, f, t->feet) if (!strcasecmp(f->name, name)) return f->foot;
    w3PathFoot_t *grown = realloc(t->feet, (ARRAY_COUNT(t->feet) + 1) * sizeof(*grown));
    if (!grown) return fprintf(stderr, "pathing: out of memory reading %s; it stamps nothing\n", name), NULL;
    t->feet = grown;
    w3PathFoot_t *f = &grown[ARRAY_COUNT(t->feet)++];
    PATHSTR tga;
    int size = t->read(name, &buf);
    if (size < 0 && W3_PathTextureTga(name, tga, sizeof(tga))) size = t->read(tga, &buf);
    snprintf(f->name, sizeof(f->name), "%s", name);
    f->foot = size > 0 ? W3_ReadFootprint(buf, (size_t)size) : NULL;
    if (size >= 0) t->release(buf);
    if (!f->foot) fprintf(stderr, "pathing: %s %s; what names it stamps nothing\n", name,
                          size > 0 ? "is not a TGA the game reads" : "is not in the game data");
    return f->foot;
}

/* A pathing texture by name: "_", "none" and the other no-asset spellings name none (W3_AssetPath). */
w3Footprint_t const *W3_FootNamed(w3PathTables_t *t, cstring_t name) {
    return W3_AssetPath(name) ? W3_PathFoot(t, name) : NULL;
}

static w3Footprint_t const *W3_RowTexture(w3PathTables_t *t, w3StampRow_t const *row) {
    return W3_FootNamed(t, row ? row->pathTex : NULL);
}

w3Footprint_t const *W3_PathTexture(w3PathTables_t *t, uint32_t id) {
    w3StampRow_t const *row = FS_SLKLookup(&t->index[W3_PT_DOODADS], id);
    return W3_RowTexture(t, row ? row : FS_SLKLookup(&t->index[W3_PT_DESTRUCTS], id));
}

/* What a placed doodad or destructable stamps: a doodad its pathing texture, a walkable destructable (a bridge) a
 * clearing; other destructables nothing, as the game places them. */
static w3Stamp_t W3_TableStamp(uint32_t id, void *user) {
    w3PathTables_t *t = user;
    w3StampRow_t const *row = FS_SLKLookup(&t->index[W3_PT_DOODADS], id);
    bool const doodad = row;
    if (!row) row = FS_SLKLookup(&t->index[W3_PT_DESTRUCTS], id);
    if (!row || (!doodad && !row->walkable)) return (w3Stamp_t){ NULL, false };
    return (w3Stamp_t){ W3_RowTexture(t, row), !doodad };
}

float W3_TilesetWater(w3PathTables_t const *t, char tileset, bool *impassable) {
    w3WaterRow_t const *water = FS_SLKLookup(&t->index[W3_PT_WATER], MAKEFOURCC(tileset, 'S', 'h', 'a'));
    if (impassable) *impassable = water && water->impassable;
    return water ? water->height : 0;
}

void W3_PathingTiles(w3PathTables_t *t, w3Pathing_t *in, cstring_t map) {
    w3eFile_t const *w3e = in->w3e;
    if (!FS_SLKLookup(&t->index[W3_PT_WATER], MAKEFOURCC(w3e->tileset, 'S', 'h', 'a')))
        fprintf(stderr, "pathing: TerrainArt\\Water.slk has no %cSha; %s's water lies at its w3e level\n", w3e->tileset,
                map);
    in->water = W3_TilesetWater(t, w3e->tileset, &in->impassable);
    memset(in->tiles, 0, sizeof(in->tiles));
    FOR_LOOP(i, MIN(ARRAY_COUNT(w3e->grounds), W3_MAX_GROUNDS)) {
        w3TileRow_t const *tile = FS_SLKLookup(&t->index[W3_PT_TILES], w3e->grounds[i]);
        if (!tile) fprintf(stderr, "pathing: TerrainArt\\Terrain.slk has no %.4s; %s's cells on it take no tile "
                           "flags\n", (char const *)&w3e->grounds[i], map);
        in->tiles[i] = tile ? W3_TilePathing(tile->walkable, tile->flyable, tile->buildable) : 0;
    }
}

void W3_PathingFor(w3PathTables_t *t, w3Pathing_t *in, cstring_t map) {
    W3_PathingTiles(t, in, map);
    in->stamp = W3_TableStamp, in->user = t;
    /* TODO: a map's own doodads and destructables (war3map.w3d, war3map.w3b) can change a pathTex or add an object;
     * object data is not read here yet, so those stamp what the tables say, or nothing. */
    uint32_t unknown = 0, first = 0;
    if (in->doo) FOR_EACH_ARRAY(dooDoodad_t, d, in->doo->doodads) {
        bool const listed = FS_SLKLookup(&t->index[W3_PT_DOODADS], d->id) ||
                            FS_SLKLookup(&t->index[W3_PT_DESTRUCTS], d->id);
        first = listed || unknown ? first : d->id, unknown += !listed;
        if (listed) W3_TableStamp(d->id, t);
    }
    if (unknown) fprintf(stderr, "pathing: %s places objects no table lists (%u, such as %.4s); they stamp nothing\n",
                         map, unknown, (char const *)&first);
}
