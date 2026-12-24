/*
 * w3_minimap.c - war3mapMap.blp and war3map.mmp as World Editor 1.29.2 builds them (docs/editor/minimap.md). The
 * picture is W3_MINIMAP_SIZE pixels square and shows the playable area (war3map.w3i's margins), the longer side across
 * the whole picture and the shorter one centred, the pixels beside it transparent. A pixel shows:
 *   - the ground tile of the vertex at the south-west of the cell it lies in: the average colour of its texture's base
 *     cells (the left square of an extended texture);
 *   - a cliff, where the cell's corners lie on different layers: the average of the upper-left quarter of the cliff
 *     texture of the highest corner's cliff type, the tileset archive's own (L.mpq) before the base one;
 *   - water over that vertex: Water.slk's minimap colour laid over it at mmAlpha, deep water (deeper than
 *     W3_PATH_DEEP) twice;
 *   - a doodad or destructable whose table row has showInMM and useMMColor: its MMRed, MMGreen, MMBlue over its
 *     pathing texture's footprint.
 * Then WorldEditData.txt's [MinimapGeneration]: a median filter of MedianRadius, noise of NoisePercent and a Gaussian
 * blur of BlurRadius. war3map.mmp lists the start locations, gold mines and neutral buildings of war3mapUnits.doo.
 * The rules were read off the 1.29.2 install's maps; maptool -minimap measures how close they come.
 */
#include "games/warcraft-3/common/w3_minimap.h"
#include "games/warcraft-3/common/w3_models.h"
#include "games/warcraft-3/common/war3map_vertices.h"
#include "games/warcraft-3/common/asset_names.h"
#include <math.h>
#include <stdlib.h>

#define W3_GOLD_ABILITY "Agld" // UnitAbilities.slk abilList entry of a gold mine (Gold Mine ability); its icon is gold
#define W3_MM_FOOT_CELLS 4.0f  // pathing cells per tile side: a pathing texture's size in tiles is its pixels / 4
#define W3_MM_SEED 0x5eed1e55u // noise seed: World Editor's own is unknown, so every rebuild draws the same noise
#define W3_MM_MAX_MEDIAN 8     // pixels; MedianRadius beyond it is cut (logged): retail's is 2
#define W3_MM_MAX_BLUR 8.0f    // pixels; BlurRadius beyond it is cut (logged): retail's is .5

/* The playable area as the picture frames it: its west and north edges (x0, y1) and sides (w, h) in vertices, and per
 * axis the whole-pixel margin, the pixels drawn and the pixels per tile. The longer side spans the picture. Along the
 * shorter one World Editor draws floor(side * 256 / longer side) pixels after a margin of half the rest, rounded
 * down, and places by a scale of (256 - 2 * margin) / side: so every non-square map of the 1.29.2 install has its
 * transparent columns or rows and its icons (all but 13 of 1169 along that axis, against 140 for a centred scale). */
typedef struct {
    float x0, y1, w, h;
    int32_t pad[2], count[2];
    float k[2];
} w3Frame_t;

/* A Terrain.slk row: where a ground tile's texture is. */
typedef struct { uint32_t id; char *dir, *file; } w3MmTileRow_t;
/* A CliffTypes.slk row: where a cliff type's texture is. */
typedef struct { uint32_t id; char *texDir, *texFile; } w3CliffRow_t;
/* A Water.slk row: a tileset's water and its minimap colour. */
typedef struct { uint32_t id; float height; uint32_t alpha, red, green, blue; } w3MmWaterRow_t;
/* A Doodads.slk or DestructableData.slk row: whether and how its objects show on the minimap. */
typedef struct { uint32_t id; bool show, useColor; uint32_t red, green, blue; char *pathTex; } w3MarkRow_t;
/* A UnitUI.slk row: nbmmIcon, the neutral building icon. */
typedef struct { uint32_t id; bool neutral; } w3UnitUIRow_t;
/* A UnitAbilities.slk row: the abilities, for the gold mine's. */
typedef struct { uint32_t id; char *abilList; } w3AbilRow_t;

static slkField_t const w3_mm_tile_schema[] = {
    { "", offsetof(w3MmTileRow_t, id), STB_SLK_FOURCC },
    { "dir", offsetof(w3MmTileRow_t, dir), STB_SLK_STR },
    { "file", offsetof(w3MmTileRow_t, file), STB_SLK_STR },
    { NULL, 0, 0 },
};

static slkField_t const w3_mm_cliff_schema[] = {
    { "", offsetof(w3CliffRow_t, id), STB_SLK_FOURCC },
    { "texDir", offsetof(w3CliffRow_t, texDir), STB_SLK_STR },
    { "texFile", offsetof(w3CliffRow_t, texFile), STB_SLK_STR },
    { NULL, 0, 0 },
};

static slkField_t const w3_mm_water_schema[] = {
    { "", offsetof(w3MmWaterRow_t, id), STB_SLK_FOURCC },
    { "height", offsetof(w3MmWaterRow_t, height), STB_SLK_FLOAT },
    { "mmAlpha", offsetof(w3MmWaterRow_t, alpha), STB_SLK_INT },
    { "mmRed", offsetof(w3MmWaterRow_t, red), STB_SLK_INT },
    { "mmGreen", offsetof(w3MmWaterRow_t, green), STB_SLK_INT },
    { "mmBlue", offsetof(w3MmWaterRow_t, blue), STB_SLK_INT },
    { NULL, 0, 0 },
};

static slkField_t const w3_mm_mark_schema[] = {
    { "", offsetof(w3MarkRow_t, id), STB_SLK_FOURCC },
    { "showInMM", offsetof(w3MarkRow_t, show), STB_SLK_BOOL },
    { "useMMColor", offsetof(w3MarkRow_t, useColor), STB_SLK_BOOL },
    { "MMRed", offsetof(w3MarkRow_t, red), STB_SLK_INT },
    { "MMGreen", offsetof(w3MarkRow_t, green), STB_SLK_INT },
    { "MMBlue", offsetof(w3MarkRow_t, blue), STB_SLK_INT },
    { "pathTex", offsetof(w3MarkRow_t, pathTex), STB_SLK_STR },
    { NULL, 0, 0 },
};

static slkField_t const w3_mm_unitui_schema[] = {
    { "", offsetof(w3UnitUIRow_t, id), STB_SLK_FOURCC },
    { "nbmmIcon", offsetof(w3UnitUIRow_t, neutral), STB_SLK_BOOL },
    { NULL, 0, 0 },
};

static slkField_t const w3_mm_abil_schema[] = {
    { "", offsetof(w3AbilRow_t, id), STB_SLK_FOURCC },
    { "abilList", offsetof(w3AbilRow_t, abilList), STB_SLK_STR },
    { NULL, 0, 0 },
};

static w3TableDef_t const w3_mm_tables[W3_MT_COUNT] = {
    [W3_MT_TILES] = { "TerrainArt\\Terrain.slk", w3_mm_tile_schema, sizeof(w3MmTileRow_t) },
    [W3_MT_CLIFFS] = { "TerrainArt\\CliffTypes.slk", w3_mm_cliff_schema, sizeof(w3CliffRow_t) },
    [W3_MT_WATER] = { "TerrainArt\\Water.slk", w3_mm_water_schema, sizeof(w3MmWaterRow_t) },
    [W3_MT_DOODADS] = { W3_DOODADS_SLK, w3_mm_mark_schema, sizeof(w3MarkRow_t) },
    [W3_MT_DESTRUCTS] = { W3_DESTRUCTS_SLK, w3_mm_mark_schema, sizeof(w3MarkRow_t) },
    [W3_MT_UNITUI] = { "Units\\UnitUI.slk", w3_mm_unitui_schema, sizeof(w3UnitUIRow_t) },
    [W3_MT_ABILS] = { "Units\\UnitAbilities.slk", w3_mm_abil_schema, sizeof(w3AbilRow_t) },
};

/* [MinimapGeneration]'s keys, each with the field of w3MinimapTables_t it fills. */
static struct {
    cstring_t key;
    size_t ofs;
    bool whole;
} const w3_mm_generation[] = {
    { "MedianRadius", offsetof(w3MinimapTables_t, median), true },
    { "BlurRadius", offsetof(w3MinimapTables_t, blur), false },
    { "NoisePercent", offsetof(w3MinimapTables_t, noise), false },
};

/* ---- the picture ---- */

static w3Frame_t W3_MinimapFrame(w3eFile_t const *w3e, w3iFile_t const *w3i) {
    int32_t const *m = w3i->margins, n = W3_MINIMAP_SIZE;
    int32_t const w = (int32_t)w3e->width - 1 - m[0] - m[1], h = (int32_t)w3e->height - 1 - m[2] - m[3];
    w3Frame_t f = { (float)m[0], (float)((int32_t)w3e->height - 1 - m[3]), (float)w, (float)h };
    int32_t const side[2] = { w, h }, s = MAX(w, h);
    FOR_LOOP(i, 2) if (s > 0 && side[i] > 0) {
        f.count[i] = (int32_t)((int64_t)side[i] * n / s);
        f.pad[i] = (n - f.count[i]) / 2;
        f.k[i] = (float)(n - 2 * f.pad[i]) / (float)side[i];
    }
    return f;
}

/* A world position's place in the picture, in pixels from its top-left corner. */
static void W3_MinimapPixel(w3Frame_t const *f, w3eFile_t const *w3e, float const *pos, float out[2]) {
    out[0] = f->pad[0] + ((pos[0] - w3e->center[0]) / TILE_SIZE - f->x0) * f->k[0];
    out[1] = f->pad[1] + (f->y1 - (pos[1] - w3e->center[1]) / TILE_SIZE) * f->k[1];
}

bool W3_MinimapPoint(w3eFile_t const *w3e, w3iFile_t const *w3i, float const pos[2], float out[2]) {
    w3Frame_t const f = W3_MinimapFrame(w3e, w3i);
    if (f.k[0] <= 0 || f.k[1] <= 0) return false;
    W3_MinimapPixel(&f, w3e, pos, out);
    return true;
}

bool W3_MinimapWorld(w3eFile_t const *w3e, w3iFile_t const *w3i, float const pixel[2], float out[2]) {
    w3Frame_t const f = W3_MinimapFrame(w3e, w3i);
    if (f.k[0] <= 0 || f.k[1] <= 0) return false;
    out[0] = w3e->center[0] + (f.x0 + (pixel[0] - f.pad[0]) / f.k[0]) * TILE_SIZE;
    out[1] = w3e->center[1] + (f.y1 - (pixel[1] - f.pad[1]) / f.k[1]) * TILE_SIZE;
    return true;
}

static war3mapVertex_t W3_MmVertex(w3eFile_t const *w3e, int32_t x, int32_t y) {
    war3mapVertex_t v;
    size_t const i = (size_t)MIN(MAX(y, 0), (int32_t)w3e->height - 1) * w3e->width +
                     (size_t)MIN(MAX(x, 0), (int32_t)w3e->width - 1);
    W3E_DecodeVertex(w3e->version >= 12 ? (uint8_t const *)&w3e->verts12[i] : (uint8_t const *)&w3e->verts[i],
                     w3e->version, &v);
    return v;
}

static void W3_Blend(float c[3], color32_t w) {
    float const a = w.a / 255.0f;
    c[0] += (w.r - c[0]) * a, c[1] += (w.g - c[1]) * a, c[2] += (w.b - c[2]) * a;
}

/* The terrain's colour at (gx, gy), in vertices: the ground, a cliff, the water over it. */
static void W3_TerrainColor(w3Minimap_t const *in, float gx, float gy, float c[3]) {
    w3eFile_t const *w3e = in->w3e;
    int32_t const vx = (int32_t)floorf(gx), vy = (int32_t)floorf(gy);
    war3mapVertex_t const v = W3_MmVertex(w3e, vx, vy);
    color32_t const g = v.ground < W3_MAX_GROUNDS ? in->tiles[v.ground] : (color32_t){ 0 };
    c[0] = g.r, c[1] = g.g, c[2] = g.b;
    int32_t const cx = MIN(MAX(vx, 0), (int32_t)w3e->width - 2), cy = MIN(MAX(vy, 0), (int32_t)w3e->height - 2);
    war3mapVertex_t k[4];
    uint32_t top = 0;
    bool cliff = false;
    FOR_LOOP(i, 4) {
        k[i] = W3_MmVertex(w3e, cx + (int32_t)(i & 1), cy + (int32_t)(i >> 1));
        cliff |= k[i].level != k[0].level, top = k[i].level > k[top].level ? i : top;
    }
    if (cliff && k[top].cliff < W3_MAX_CLIFFS) {
        color32_t const t = in->cliffs[k[top].cliff];
        c[0] = t.r, c[1] = t.g, c[2] = t.b;
    }
    float const ground = DECODE_HEIGHT((float)v.accurate_height) + v.level * TILE_SIZE - HEIGHT_COR;
    float const depth = W3_WaterSurfaceHeight(v.waterlevel, in->waterHeight) - ground;
    if (v.water && depth > 0) W3_Blend(c, in->water);
    if (v.water && depth > W3_PATH_DEEP) W3_Blend(c, in->water);
}

/* Each band's median over the square of radius r about a pixel, inside the content rectangle. */
static void W3_Median(float *img, uint32_t n, int32_t const box[4], uint32_t r) {
    float *src = malloc(sizeof(float) * n * n * 3), win[(2 * W3_MM_MAX_MEDIAN + 1) * (2 * W3_MM_MAX_MEDIAN + 1)];
    if (!src) return (void)fprintf(stderr, "minimap: out of memory; no median filter\n");
    memcpy(src, img, sizeof(float) * n * n * 3);
    for (int32_t y = box[1]; y < box[3]; y++) for (int32_t x = box[0]; x < box[2]; x++) FOR_LOOP(b, 3) {
        uint32_t k = 0;
        for (int32_t j = MAX(y - (int32_t)r, box[1]); j <= MIN(y + (int32_t)r, box[3] - 1); j++)
            for (int32_t i = MAX(x - (int32_t)r, box[0]); i <= MIN(x + (int32_t)r, box[2] - 1); i++) {
                float const s = src[((size_t)j * n + i) * 3 + b];
                uint32_t at = k++;
                for (; at && win[at - 1] > s; at--) win[at] = win[at - 1];
                win[at] = s;
            }
        img[((size_t)y * n + x) * 3 + b] = win[k / 2];
    }
    free(src);
}

/* A separable Gaussian of the given sigma, inside the content rectangle (its edge pixels repeat outwards). */
static void W3_Blur(float *img, uint32_t n, int32_t const box[4], float sigma) {
    int32_t const r = (int32_t)ceilf(sigma * 3);
    float kern[2 * (int32_t)(W3_MM_MAX_BLUR * 3) + 1], sum = 0;
    float *tmp = malloc(sizeof(float) * n * n * 3);
    if (!tmp) return (void)fprintf(stderr, "minimap: out of memory; no blur\n");
    for (int32_t i = -r; i <= r; i++) sum += kern[i + r] = expf(-(float)(i * i) / (2 * sigma * sigma));
    for (int32_t i = -r; i <= r; i++) kern[i + r] /= sum;
    FOR_LOOP(pass, 2) {
        memcpy(tmp, img, sizeof(float) * n * n * 3);
        for (int32_t y = box[1]; y < box[3]; y++) for (int32_t x = box[0]; x < box[2]; x++) FOR_LOOP(b, 3) {
            float s = 0;
            for (int32_t i = -r; i <= r; i++) {
                int32_t const sx = pass ? x : MIN(MAX(x + i, box[0]), box[2] - 1);
                int32_t const sy = pass ? MIN(MAX(y + i, box[1]), box[3] - 1) : y;
                s += kern[i + r] * tmp[((size_t)sy * n + sx) * 3 + b];
            }
            img[((size_t)y * n + x) * 3 + b] = s;
        }
    }
    free(tmp);
}

w3Image_t *W3_BuildMinimap(w3Minimap_t const *in) {
    uint32_t const n = W3_MINIMAP_SIZE;
    w3Frame_t const f = W3_MinimapFrame(in->w3e, in->w3i);
    if (f.w <= 0 || f.h <= 0 || in->w3e->width < 2 || in->w3e->height < 2)
        return fprintf(stderr, "minimap: the playable area is %gx%g tiles; no minimap\n", f.w, f.h), NULL;
    int32_t const box[4] = { f.pad[0], f.pad[1], f.pad[0] + f.count[0], f.pad[1] + f.count[1] };
    float *img = calloc((size_t)n * n * 3, sizeof(float));
    w3Image_t *out = malloc(sizeof(*out) + (size_t)n * n * 4);
    if (!img || !out) return free(img), free(out), fprintf(stderr, "minimap: out of memory\n"), NULL;
    for (int32_t y = box[1]; y < box[3]; y++) for (int32_t x = box[0]; x < box[2]; x++)
        W3_TerrainColor(in, f.x0 + (x + 0.5f - f.pad[0]) / f.k[0], f.y1 - (y + 0.5f - f.pad[1]) / f.k[1],
                        &img[((size_t)y * n + x) * 3]);
    if (in->doo && in->mark) FOR_EACH_ARRAY(dooDoodad_t, d, in->doo->doodads) {
        w3MiniMark_t const m = in->mark(d->id, in->user);
        if (!m.show) continue;
        float p[2];
        W3_MinimapPixel(&f, in->w3e, d->pos, p);
        float const px = p[0], py = p[1], hw = m.w / 2 * f.k[0], hh = m.h / 2 * f.k[1];
        for (int32_t y = MAX((int32_t)ceilf(py - hh - 0.5f), box[1]); y < box[3] && y + 0.5f <= py + hh; y++)
            for (int32_t x = MAX((int32_t)ceilf(px - hw - 0.5f), box[0]); x < box[2] && x + 0.5f <= px + hw; x++) {
                float *c = &img[((size_t)y * n + x) * 3];
                c[0] = m.color.r, c[1] = m.color.g, c[2] = m.color.b;
            }
    }
    if (in->median) W3_Median(img, n, box, in->median);
    if (in->noise > 0) {
        uint32_t seed = in->seed;
        for (int32_t y = box[1]; y < box[3]; y++) for (int32_t x = box[0]; x < box[2]; x++) FOR_LOOP(b, 3) {
            seed = seed * 1664525u + 1013904223u; /* Numerical Recipes' LCG: any fixed sequence will do */
            img[((size_t)y * n + x) * 3 + b] *= 1 + in->noise / 100 * ((float)(seed >> 8) / (1u << 24) * 2 - 1);
        }
    }
    if (in->blur > 0) W3_Blur(img, n, box, in->blur);
    out->width = out->height = n;
    memset(out->rgba, 0, (size_t)n * n * 4);
    for (int32_t y = box[1]; y < box[3]; y++) for (int32_t x = box[0]; x < box[2]; x++) {
        uint8_t *o = &out->rgba[((size_t)y * n + x) * 4];
        FOR_LOOP(b, 3) o[b] = (uint8_t)MIN(MAX(lroundf(img[((size_t)y * n + x) * 3 + b]), 0), 255);
        o[3] = 0xff;
    }
    free(img);
    return out;
}

bool W3_BuildMinimapIcons(w3Minimap_t const *in, mmpFile_t *out) {
    w3Frame_t const f = W3_MinimapFrame(in->w3e, in->w3i);
    *out = (mmpFile_t){ 0 };
    if (!in->units || !in->icon) return true;
    out->icons = calloc(MAX(ARRAY_COUNT(in->units->units), 1u), sizeof(*out->icons));
    if (!out->icons) return fprintf(stderr, "minimap: out of memory for the icons\n"), false;
    /* The gold mines and neutral buildings first, then the start locations, each in war3mapUnits.doo's order: so
     * every 1.29.2 map lists them. */
    FOR_LOOP(pass, 2) FOR_EACH_ARRAY(dooUnit_t, u, in->units->units) {
        w3Icon_t const type = in->icon(u->id, in->user);
        if (type == W3_ICON_NONE || (type == W3_ICON_START) != pass) continue;
        float p[2];
        W3_MinimapPixel(&f, in->w3e, u->pos, p);
        color32_t const c = type != W3_ICON_START ? (color32_t){ 0xff, 0xff, 0xff, 0xff } : u->player < W3_MAX_TEAMS ?
                            in->team[u->player] : (color32_t){ 0xff, 0xff, 0xff, 0xff };
        if (type == W3_ICON_START && u->player >= W3_MAX_TEAMS)
            fprintf(stderr, "minimap: a start location of player %u, past the %u team colours, is white\n", u->player,
                    W3_MAX_TEAMS);
        /* x rounds down and y up: so every icon of the 1.29.2 maps sits. TODO: no retail map places an icon outside
         * its playable area, so where World Editor puts one is not seen; it is kept on the picture's edge. */
        float const x = MIN(MAX(floorf(p[0]), 0), W3_MINIMAP_SIZE - 1);
        float const y = MIN(MAX(ceilf(p[1]), 0), W3_MINIMAP_SIZE - 1);
        out->icons[ARRAY_COUNT(out->icons)++] = (mmpIcon_t){ type, (uint32_t)x, (uint32_t)y, { c.b, c.g, c.r, c.a } };
    }
    return true;
}

/* ---- the game's tables ---- */

static void *W3_MmRow(w3MinimapTables_t const *t, w3MinimapTable_t table, uint32_t id) {
    return FS_SLKLookup(&t->index[table], id);
}

/* The average colour of the upper-left fw by fh fraction of a BLP texture, read once per name and fraction. */
static color32_t W3_TextureColor(w3MinimapTables_t *t, cstring_t name, float fw, float fh, bool *ok) {
    void *buf;
    char err[160] = "";
    FOR_EACH_ARRAY(w3MiniColor_t, c, t->colors)
        if (!strcasecmp(c->name, name) && c->fw == fw && c->fh == fh) return *ok = c->ok, c->color;
    w3MiniColor_t *grown = realloc(t->colors, (ARRAY_COUNT(t->colors) + 1) * sizeof(*grown));
    if (!grown) return *ok = false, fprintf(stderr, "minimap: out of memory reading %s\n", name), (color32_t){ 0 };
    t->colors = grown;
    w3MiniColor_t *c = &grown[ARRAY_COUNT(t->colors)++];
    int const size = t->read(name, &buf);
    w3Image_t *img = size > 0 ? W3_ReadBLP(buf, (size_t)size, err, sizeof(err)) : NULL;
    if (size >= 0) t->release(buf);
    *c = (w3MiniColor_t){ .fw = fw, .fh = fh, .ok = img != NULL };
    snprintf(c->name, sizeof(c->name), "%s", name);
    if (!img) fprintf(stderr, "minimap: %s %s; what takes its colour is black\n", name,
                      size > 0 ? err : "is not in the game data");
    if (img) {
        uint32_t const w = MAX((uint32_t)(img->width * fw), 1u), h = MAX((uint32_t)(img->height * fh), 1u);
        double sum[3] = { 0 };
        FOR_LOOP(y, h) FOR_LOOP(x, w) FOR_LOOP(b, 3) sum[b] += img->rgba[((size_t)y * img->width + x) * 4 + b];
        c->color = (color32_t){ (uint8_t)lround(sum[0] / (w * h)), (uint8_t)lround(sum[1] / (w * h)),
                                (uint8_t)lround(sum[2] / (w * h)), 0xff };
    }
    free(img);
    return *ok = c->ok, c->color;
}

bool W3_LoadMinimapTables(w3MinimapTables_t *t) {
    bool all = true;
    void *buf;
    t->feet.read = t->read, t->feet.release = t->release;
    FOR_LOOP(i, W3_MT_COUNT) {
        t->count[i] = W3_ReadTable(&t->feet, &w3_mm_tables[i], &t->rows[i]);
        FS_SLKBuildIndex(&t->index[i], t->rows[i], t->count[i], w3_mm_tables[i].stride);
        all &= t->count[i] > 0;
    }
    int const size = t->read("UI\\WorldEditData.txt", &buf);
    char *text = size >= 0 ? malloc((size_t)size + 1) : NULL;
    stbIniCache_t ini = { 0 };
    if (text) memcpy(text, buf, (size_t)size), text[size] = '\0';
    if (size >= 0) t->release(buf);
    bool const read = text && Stb_IniCacheLoadBuffer(&ini, text);
    if (!read) fprintf(stderr, "minimap: UI\\WorldEditData.txt %s; no filters\n", size < 0 ? "is not in the game data"
                       : "does not read");
    FOR_LOOP(i, sizeof(w3_mm_generation) / sizeof(*w3_mm_generation)) {
        cstring_t const value = read ? Stb_IniCacheFind(&ini, "MinimapGeneration", w3_mm_generation[i].key) : NULL;
        if (read && !value) fprintf(stderr, "minimap: WorldEditData.txt [MinimapGeneration] has no %s; it is 0\n",
                                    w3_mm_generation[i].key);
        void *field = (uint8_t *)t + w3_mm_generation[i].ofs;
        if (w3_mm_generation[i].whole) *(uint32_t *)field = value ? (uint32_t)MAX(atoi(value), 0) : 0;
        else *(float *)field = value ? MAX((float)atof(value), 0.0f) : 0;
    }
    Stb_IniCacheFree(&ini), free(text);
    if (t->median > W3_MM_MAX_MEDIAN || t->blur > W3_MM_MAX_BLUR)
        fprintf(stderr, "minimap: MedianRadius %u or BlurRadius %g past %u and %g; cut\n", t->median, t->blur,
                W3_MM_MAX_MEDIAN, W3_MM_MAX_BLUR);
    t->median = MIN(t->median, W3_MM_MAX_MEDIAN), t->blur = MIN(t->blur, W3_MM_MAX_BLUR);
    FOR_LOOP(i, W3_MAX_TEAMS) {
        PATHSTR name;
        bool ok;
        snprintf(name, sizeof(name), "ReplaceableTextures\\TeamColor\\TeamColor%02u.blp", i);
        t->team[i] = W3_TextureColor(t, name, 0, 0, &ok);
        all &= ok || i >= 12; /* TODO: 1.29 lists 24 players; whether a 12-player install lacks the rest is not seen */
    }
    return all;
}

void W3_FreeMinimapTables(w3MinimapTables_t *t) {
    FOR_LOOP(i, W3_MT_COUNT) {
        FS_SLKFreeRows(w3_mm_tables[i].schema, t->rows[i], t->count[i], w3_mm_tables[i].stride);
        FS_SLKFreeIndex(&t->index[i]);
        t->rows[i] = NULL, t->count[i] = 0;
    }
    free(t->colors);
    t->colors = NULL, ARRAY_COUNT(t->colors) = 0;
    W3_FreePathTables(&t->feet);
}

/* What a placed doodad or destructable draws: its table's minimap colour over its pathing texture's footprint, when
 * the row shows it in that colour. */
static w3MiniMark_t W3_TableMark(uint32_t id, void *user) {
    w3MinimapTables_t *t = user;
    w3MarkRow_t const *row = W3_MmRow(t, W3_MT_DOODADS, id);
    if (!row) row = W3_MmRow(t, W3_MT_DESTRUCTS, id);
    if (!row || !row->show || !row->useColor) return (w3MiniMark_t){ 0 };
    w3Footprint_t const *foot = W3_AssetPath(row->pathTex) ? W3_PathFoot(&t->feet, row->pathTex) : NULL;
    if (!foot) return (w3MiniMark_t){ 0 };
    return (w3MiniMark_t){ true, { (uint8_t)row->red, (uint8_t)row->green, (uint8_t)row->blue, 0xff },
                           foot->width / W3_MM_FOOT_CELLS, foot->height / W3_MM_FOOT_CELLS };
}

/* A placed unit's icon: a start location, a gold mine (its abilities hold the Gold Mine ability) or a neutral
 * building (UnitUI.slk's nbmmIcon). */
static w3Icon_t W3_TableIcon(uint32_t id, void *user) {
    w3MinimapTables_t *t = user;
    w3AbilRow_t const *abil = W3_MmRow(t, W3_MT_ABILS, id);
    w3UnitUIRow_t const *ui = W3_MmRow(t, W3_MT_UNITUI, id);
    if (id == W3_START_LOCATION) return W3_ICON_START;
    if (abil && abil->abilList && strstr(abil->abilList, W3_GOLD_ABILITY)) return W3_ICON_GOLD;
    return ui && ui->neutral ? W3_ICON_NEUTRAL : W3_ICON_NONE;
}

void W3_MinimapFor(w3MinimapTables_t *t, w3Minimap_t *in, cstring_t map) {
    w3eFile_t const *w3e = in->w3e;
    PATHSTR name;
    bool ok;
    memset(in->tiles, 0, sizeof(in->tiles)), memset(in->cliffs, 0, sizeof(in->cliffs));
    FOR_LOOP(i, MIN(ARRAY_COUNT(w3e->grounds), W3_MAX_GROUNDS)) {
        w3MmTileRow_t const *row = W3_MmRow(t, W3_MT_TILES, w3e->grounds[i]);
        if (!row || !row->dir || !row->file) {
            fprintf(stderr, "minimap: TerrainArt\\Terrain.slk has no %.4s; %s's ground on it is black\n",
                    (char const *)&w3e->grounds[i], map);
            continue;
        }
        snprintf(name, sizeof(name), "%s\\%s.blp", row->dir, row->file);
        /* The base cells: the left square of an extended texture, which is twice as wide as it is high. */
        in->tiles[i] = W3_TextureColor(t, name, 0.5f, 1, &ok);
    }
    FOR_LOOP(i, MIN(ARRAY_COUNT(w3e->cliffs), W3_MAX_CLIFFS)) {
        w3CliffRow_t const *row = W3_MmRow(t, W3_MT_CLIFFS, w3e->cliffs[i]);
        if (!row || !row->texDir || !row->texFile) {
            fprintf(stderr, "minimap: TerrainArt\\CliffTypes.slk has no %.4s; %s's cliffs of it are black\n",
                    (char const *)&w3e->cliffs[i], map);
            continue;
        }
        /* The tileset's archive (L.mpq) holds its own cliff textures; the base data has the rest. */
        snprintf(name, sizeof(name), "%c.mpq\\%s\\%s.blp", w3e->tileset, row->texDir, row->texFile);
        void *buf;
        int const size = t->read(name, &buf);
        if (size >= 0) t->release(buf);
        if (size < 0) snprintf(name, sizeof(name), "%s\\%s.blp", row->texDir, row->texFile);
        in->cliffs[i] = W3_TextureColor(t, name, 0.5f, 0.5f, &ok);
    }
    w3MmWaterRow_t const *water = W3_MmRow(t, W3_MT_WATER, MAKEFOURCC(w3e->tileset, 'S', 'h', 'a'));
    if (!water) fprintf(stderr, "minimap: TerrainArt\\Water.slk has no %cSha; %s's water does not show\n", w3e->tileset,
                        map);
    in->water = water ? (color32_t){ (uint8_t)water->red, (uint8_t)water->green, (uint8_t)water->blue,
                                     (uint8_t)water->alpha } : (color32_t){ 0 };
    in->waterHeight = water ? water->height : 0;
    memcpy(in->team, t->team, sizeof(in->team));
    in->median = t->median, in->blur = t->blur, in->noise = t->noise, in->seed = W3_MM_SEED;
    in->mark = W3_TableMark, in->icon = W3_TableIcon, in->user = t;
    /* TODO: a map's own object data (war3map.w3u, w3d, w3b) can change nbmmIcon, abilities, showInMM or the colours;
     * it is not read yet, so a custom neutral building or a recoloured tree shows as the tables say. */
}
