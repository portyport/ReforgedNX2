/* The ground's shadow grid (#3188): one cell per 32 units, dark or clear. It holds war3map.shd, the shadows World Editor
 * baked, and the shadow pictures of the buildings and destructables in view, which 1.29.2 stamps into the same grid: two
 * shadows on one cell are no darker than one, and all share one colour. The terrain shader covers the ground, the cliffs
 * and the buildings' ground textures with it (BZ_SHADOW_BAKED). Unit shadows stay decals of their own (R_RenderShadow).
 *
 * 1.29.2 draws the grid in pieces of four by four tiles, each a picture of 16 by 16 texels stretched so that the
 * outermost texels lie on the piece's edges. Texels there hold the mean of the cells on both sides, or the seams would
 * show. Measured with tools/parity/probes/shadow-strength.py; docs/games/warcraft-3/ground-shadows.md. */
#include "r_war3map.h"
#include "renderer/r_shader.h"

#define SHADE_CELL 32.0f // world units along a cell
#define SHADE_PIECE 16 // cells along a piece, four tiles
#define SHADE_OPAQUE 128 // 0..255; a picture's texel from here on darkens its cell. In stock pictures 255 does, 35 not
#define SHADE_PICTURE_MAX 256 // texels along a side; a larger picture stays a decal. Stock ones have 4 to 20
/* The colour over the dark cells and how much it covers: fitted to 1.29.2's ground at noon, dusk and midnight, where
 * ground * 0.494 plus this, lit as the ground is, leaves at most one step of 255. */
#define SHADE_COLOR { 14 / 255.0f, 14 / 255.0f, 25 / 255.0f, 129 / 255.0f }

/* A shadow picture's cells, read back from its texture once. ax, ay: the texel that lies on the owner's cell. */
typedef struct {
    texture_t const *texture;
    uint32_t texid, w, h;
    int32_t ax, ay;
    uint8_t *dark; /* w by h, first row north; NULL when the picture has no anchor and stays a decal */
} shadePicture_t;

/* One picture in the grid: its south-west cell. */
typedef struct { int32_t x, y; uint32_t picture; } shadeStamp_t;

static struct {
    uint8_t *baked, *cells; /* 0 or 1, first row south; what the map holds and what is drawn */
    uint32_t w, h;
    shadePicture_t *pictures;
    shadeStamp_t *drawn, *wanted; /* sorted; the stamps in the cells, and this view's */
    shadeStamp_t *listed; /* the stamps in the cells in the order of the view's entities; as many as drawn */
    uint32_t num_pictures, max_pictures, num_drawn, num_wanted, max_stamps;
} shade;

void R_ShadeClear(void) {
    FOR_LOOP(i, shade.num_pictures) if (shade.pictures[i].dark) ri.MemFree(shade.pictures[i].dark);
    SAFE_DELETE(shade.pictures, ri.MemFree);
    SAFE_DELETE(shade.drawn, ri.MemFree);
    SAFE_DELETE(shade.wanted, ri.MemFree);
    SAFE_DELETE(shade.listed, ri.MemFree);
    SAFE_DELETE(shade.baked, ri.MemFree);
    SAFE_DELETE(shade.cells, ri.MemFree);
    memset(&shade, 0, sizeof(shade));
}

/* The mean of a cell and, at the edge of a piece, of its neighbour across that edge, in each direction. */
static uint8_t R_ShadeTexel(uint32_t x, uint32_t y) {
    uint32_t const kx = x % SHADE_PIECE, ky = y % SHADE_PIECE;
    uint32_t const x2 = !kx && x ? x - 1 : kx == SHADE_PIECE - 1 && x + 1 < shade.w ? x + 1 : x;
    uint32_t const y2 = !ky && y ? y - 1 : ky == SHADE_PIECE - 1 && y + 1 < shade.h ? y + 1 : y;
    uint32_t const sum = shade.cells[y * shade.w + x] + shade.cells[y * shade.w + x2] +
                         shade.cells[y2 * shade.w + x] + shade.cells[y2 * shade.w + x2];
    return (uint8_t)(sum * 255 / 4);
}

/* Fills the texels of cells x0 to x1 and y0 to y1, the upper ends excluded, and of the cells beside them, whose texels
 * take a mean with them. */
static void R_ShadeUpload(int32_t x0, int32_t y0, int32_t x1, int32_t y1) {
    texture_t *texture = tr.texture[TEX_TERRAIN_SHADOW];
    x0 = MAX(0, x0 - 1), y0 = MAX(0, y0 - 1), x1 = MIN((int32_t)shade.w, x1 + 1), y1 = MIN((int32_t)shade.h, y1 + 1);
    if (x0 >= x1 || y0 >= y1) return;
    uint32_t const w = (uint32_t)(x1 - x0), h = (uint32_t)(y1 - y0);
    color32_t *pixels = ri.MemAlloc((long)((size_t)w * h * sizeof(color32_t)));
    FOR_LOOP(y, h) FOR_LOOP(x, w) pixels[y * w + x] = (color32_t){ 0, 0, 0, R_ShadeTexel((uint32_t)x0 + x, (uint32_t)y0 + y) };
    texMip_t const part = { pixels, w, h, 0, PIXEL_RGBA };
    if (texture) {
        R_UpdateTextureRect(texture, (uint32_t)x0, (uint32_t)y0, &part);
    } else {
        tr.texture[TEX_TERRAIN_SHADOW] = texture = R_AllocateTexture(w, h);
        R_LoadTextureMipLevel(texture, &part);
        R_SetTextureWrap(texture, false, false);
    }
    ri.MemFree(pixels);
}

/* The cells of a stamp the map has, the rest of it lying outside. */
static bool R_ShadeClip(shadeStamp_t const *stamp, int32_t *x0, int32_t *y0, int32_t *x1, int32_t *y1) {
    shadePicture_t const *picture = shade.pictures + stamp->picture;
    *x0 = MAX(0, stamp->x), *x1 = MIN((int32_t)shade.w, stamp->x + (int32_t)picture->w);
    *y0 = MAX(0, stamp->y), *y1 = MIN((int32_t)shade.h, stamp->y + (int32_t)picture->h);
    return *x0 < *x1 && *y0 < *y1;
}

static void R_ShadePaint(shadeStamp_t const *stamp, int32_t x0, int32_t y0, int32_t x1, int32_t y1) {
    shadePicture_t const *picture = shade.pictures + stamp->picture;
    int32_t px0, py0, px1, py1;
    if (!R_ShadeClip(stamp, &px0, &py0, &px1, &py1)) return;
    for (int32_t y = MAX(y0, py0); y < MIN(y1, py1); y++) for (int32_t x = MAX(x0, px0); x < MIN(x1, px1); x++)
        shade.cells[(uint32_t)y * shade.w + (uint32_t)x] |=
            picture->dark[((int32_t)picture->h - 1 - (y - stamp->y)) * (int32_t)picture->w + x - stamp->x];
}

/* The map's own cells, any byte but 0 being dark; NULL for a map without war3map.shd, whose buildings shade it still.
 * Load reads them from the map, the map editor hands new ones after each edit (_W3M_UpdateMapFile). */
void R_ShadeBaked(uint8_t const *cells, uint32_t w, uint32_t h) {
    if (shade.w != w || shade.h != h) {
        SAFE_DELETE(shade.baked, ri.MemFree);
        SAFE_DELETE(shade.cells, ri.MemFree);
        shade.baked = ri.MemAlloc((long)((size_t)w * h));
        shade.cells = ri.MemAlloc((long)((size_t)w * h));
        shade.w = w, shade.h = h;
    }
    FOR_LOOP(i, w * h) shade.cells[i] = shade.baked[i] = cells && cells[i];
    FOR_LOOP(i, shade.num_drawn) R_ShadePaint(shade.drawn + i, 0, 0, (int32_t)w, (int32_t)h);
    R_ShadeUpload(0, 0, (int32_t)w, (int32_t)h);
}

/* Every stock building's picture marks the texel on its own cell with a little red: the first one with any, in reading
 * order. A bright red one often follows it, which is not the mark. */
static void R_ShadeReadPicture(shadePicture_t *picture) {
    size_t const count = (size_t)picture->w * picture->h;
    if (!count || picture->w > SHADE_PICTURE_MAX || picture->h > SHADE_PICTURE_MAX) return;
    color32_t *pixels = ri.MemAlloc((long)(count * sizeof(*pixels)));
    size_t mark = count;
    if (R_ReadTexture(picture->texture, pixels)) for (mark = 0; mark < count && !pixels[mark].r; mark++) {}
    if (mark < count) {
        picture->ax = (int32_t)(mark % picture->w), picture->ay = (int32_t)(mark / picture->w);
        picture->dark = ri.MemAlloc((long)count);
        FOR_LOOP(i, count) picture->dark[i] = pixels[i].a >= SHADE_OPAQUE;
    }
    ri.MemFree(pixels);
}

static void *R_ShadeGrow(void *list, uint32_t count, uint32_t room, size_t size) {
    void *grown = ri.MemAlloc((long)(room * size));
    if (list) memcpy(grown, list, count * size), ri.MemFree(list);
    return grown;
}

static uint32_t R_ShadePicture(texture_t const *texture) {
    FOR_LOOP(i, shade.num_pictures) {
        shadePicture_t const *known = shade.pictures + i;
        if (known->texture == texture && known->texid == texture->texid && known->w == texture->width &&
            known->h == texture->height) return i;
    }
    if (shade.num_pictures == shade.max_pictures) {
        shade.max_pictures = MAX(32, shade.max_pictures * 2);
        shade.pictures = R_ShadeGrow(shade.pictures, shade.num_pictures, shade.max_pictures, sizeof(*shade.pictures));
    }
    shade.pictures[shade.num_pictures] = (shadePicture_t){ .texture = texture, .texid = texture->texid,
                                                           .w = texture->width, .h = texture->height };
    R_ShadeReadPicture(shade.pictures + shade.num_pictures);
    return shade.num_pictures++;
}

/* A shadow without a rectangle of its own is a building's or a destructable's. 1.29.2 stamps it into the grid.
 * TODO: what it does with a custom picture that has no red texel is not measured; such a shadow stays a decal. */
bool R_ShadeTakes(renderEntity_t const *entity) {
    if (!shade.cells || !entity->shadow || entity->shadow_rect.w > 0) return false;
    uint32_t const n = R_ShadePicture(entity->shadow); /* may move the list */
    return shade.pictures[n].dark;
}

static int R_ShadeOrder(void const *a, void const *b) {
    shadeStamp_t const *l = a, *r = b;
    return l->y != r->y ? (l->y < r->y ? -1 : 1) : l->x != r->x ? (l->x < r->x ? -1 : 1) :
        l->picture != r->picture ? (l->picture < r->picture ? -1 : 1) : 0;
}

/* Paints the cells under one stamp that came or went anew, with every stamp that reaches them. */
static void R_ShadeRedo(shadeStamp_t const *stamp) {
    int32_t x0, y0, x1, y1;
    if (!R_ShadeClip(stamp, &x0, &y0, &x1, &y1)) return;
    for (int32_t y = y0; y < y1; y++)
        memcpy(shade.cells + (uint32_t)y * shade.w + x0, shade.baked + (uint32_t)y * shade.w + x0, (size_t)(x1 - x0));
    FOR_LOOP(i, shade.num_wanted) R_ShadePaint(shade.wanted + i, x0, y0, x1, y1);
    R_ShadeUpload(x0, y0, x1, y1);
}

/* Before the ground of a view is drawn: the grid takes the shadows that came into it and drops those that left. */
void R_ShadeEntities(void) {
    war3map_t const *map = tr.world;
    if (!map || !shade.cells) return;
    shade.num_wanted = 0;
    FOR_LOOP(i, tr.viewDef.num_entities) {
        renderEntity_t const *entity = tr.viewDef.entities + i;
        if ((entity->flags & (RF_HIDDEN | RF_NO_SHADOW)) || !entity->model || !R_ShadeTakes(entity)) continue;
        if (shade.num_wanted == shade.max_stamps) {
            shade.max_stamps = MAX(64, shade.max_stamps * 2);
            shade.wanted = R_ShadeGrow(shade.wanted, shade.num_wanted, shade.max_stamps, sizeof(*shade.wanted));
            shade.drawn = R_ShadeGrow(shade.drawn, shade.num_drawn, shade.max_stamps, sizeof(*shade.drawn));
            shade.listed = R_ShadeGrow(shade.listed, shade.num_drawn, shade.max_stamps, sizeof(*shade.listed));
        }
        uint32_t const n = R_ShadePicture(entity->shadow);
        shadePicture_t const *picture = shade.pictures + n;
        shade.wanted[shade.num_wanted++] = (shadeStamp_t){
            .x = (int32_t)floorf((entity->origin.x - map->center.x) / SHADE_CELL) - picture->ax,
            .y = (int32_t)floorf((entity->origin.y - map->center.y) / SHADE_CELL) - ((int32_t)picture->h - 1 - picture->ay),
            .picture = n };
    }
    /* Nearly every frame: nothing was built, felled or uncovered. A map has two thousand trees to sort otherwise. */
    size_t const size = shade.num_wanted * sizeof(*shade.wanted);
    if (shade.num_wanted == shade.num_drawn && (!size || !memcmp(shade.wanted, shade.listed, size))) return;
    if (size) memcpy(shade.listed, shade.wanted, size);
    if (shade.num_wanted) qsort(shade.wanted, shade.num_wanted, sizeof(*shade.wanted), R_ShadeOrder);
    for (uint32_t i = 0, j = 0; i < shade.num_drawn || j < shade.num_wanted;) {
        int const order = i == shade.num_drawn ? 1 : j == shade.num_wanted ? -1 :
            R_ShadeOrder(shade.drawn + i, shade.wanted + j);
        if (order < 0) R_ShadeRedo(shade.drawn + i);
        if (order > 0) R_ShadeRedo(shade.wanted + j);
        i += order <= 0, j += order >= 0;
    }
    shadeStamp_t *last = shade.drawn;
    shade.drawn = shade.wanted, shade.wanted = last;
    shade.num_drawn = shade.num_wanted;
}

/* Draws of the default shader from here until it is turned off lie in the grid. Classic shadows only: the real-time map
 * replaces them. */
bool R_ShadeGround(bool on) {
    defaultState_t *state = &tr.shader_default.state;
    if (on && (!tr.world || !tr.texture[TEX_TERRAIN_SHADOW] || tr.render_phase != RENDER_PHASE_SOLID ||
               R_ShadowMode() != SHADOWS_CLASSIC)) return false;
    state->shadowMode = on ? BZ_SHADOW_BAKED : BZ_SHADOW_NONE;
    if (!on) return true;
    R_BindTexture(tr.texture[TEX_TERRAIN_SHADOW], 1);
    state->shadeColor = (vec4_t)SHADE_COLOR;
    state->shadeGrid = (vec3_t){ shade.w, shade.h, SHADE_PIECE };
    return true;
}
