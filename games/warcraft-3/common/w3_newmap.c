/*
 * w3_newmap.c - the map World Editor 1.29.2's File > New Map makes (docs/editor/new-map.md). The dialog's choices come
 * from World Editor's data (ed_newmap.c); what the data does not hold is read off the 187 maps of the 1.29.2 install
 * (maptool -newmap), where a map New Map made keeps it until its author changes it:
 *   - the terrain is centred on the world's origin, its lower left corner at minus half its size (146 maps; the others
 *     were resized), and each tile outside the playable area marks its lower left vertex with the map edge, the last
 *     column and row of vertices none (171 maps);
 *   - every vertex stands at ground zero on the initial cliff level and tile, with the cliff type whose CliffTypes.slk
 *     groundTile is that tile (the margins of 104 maps), a ground variation drawn by [TerrainCellRarity] and a cliff
 *     variation drawn from 0 to 2 (the untouched margins of (6)HavenOfTheDamned and (12)WormWar);
 *   - war3map.w3i has one player and one force with every player, the flags, fog and water tint most Frozen Throne maps
 *     keep, and its texts in war3map.wts; the placement, region and camera files are empty at the Frozen Throne maps'
 *     versions. The pathing, shadows and minimap are built from the terrain as a save builds them.
 *   - war3map.wtg and war3map.wct hold the triggers World Editor gives a new map (w3_triggers.c: UI\TriggerData.txt's
 *     [DefaultTriggers], Melee Initialization). war3map.j is not written here: the editor writes the whole script
 *     from the map's files when it saves (w3_jassgen_whole.c, docs/editor/map-script.md).
 */
#include "games/warcraft-3/common/w3_newmap.h"
#include "games/warcraft-3/common/w3_placing.h"
#include "games/warcraft-3/common/w3_props.h"
#include "games/warcraft-3/common/w3_resize.h"
#include "games/warcraft-3/common/w3_scenario.h"
#include "games/warcraft-3/common/war3map_vertices.h"
#include "common/mapinfo.h"
#include <stdlib.h>

/* TODO: the random height field's shape is World Editor's code; not compared. Hills of about a tile's eighth. */
#define W3_NEW_RANDOM 256      // raw height; the most a vertex is moved either way before the hills are smoothed
#define W3_NEW_SMOOTH 3        // passes of a 3 by 3 average over the random heights
#define W3_NEW_CLIFF_VARS 3    // cliff variations a new vertex draws from: 0 to 2, as the two maps with untouched
                               // margins hold them (1,829, 1,836, 1,771 and 747, 723, 698); TODO: not compared
#define W3_NEW_FOG_START 3000.0f // world units; terrain fog's start in 95 of the 187 maps, the most common
#define W3_NEW_FOG_END 5000.0f   // world units; its end in the same maps
#define W3_NEW_FOG_DENSITY 0.5f  // its density in the same maps
#define W3_NEW_FLAGS (melee_map | masked_area_are_partially_visible | show_water_waves_on_cliff_shores | \
                      W3I_ITEM_CLASSES) // war3map.w3i flags held by more than 90% of the 142 Frozen Throne maps
                      // (132, 137, 134, 140), less 0x400, which only Map Properties sets; TODO: not compared
#define W3_PLAYER_USER 1       // war3map.w3i player type: a user's slot, as player 1 is in every 1.29.2 map
#define W3_PLAYER_RACE 1       // war3map.w3i race: Human. TODO: the 1.29.2 maps name every race; not compared
#define W3_ALL_PLAYERS 0xFFFFFFFFu // a force's players: all bits, as in every one of the 159 maps with one force
#define W3E_WATER 0x40         // war3map.w3e version 11 ground byte: the vertex is under water
#define W3E_CLIFF_SHIFT 5      // war3map.w3e version 11 detail byte: the cliff variation above the ground variation
#define W3E_GROUNDS 16         // ground tiles a version 11 vertex names: its ground byte's low nibble
#define W3E_MAX_LAYER 15       // cliff layers a vertex names: its cliff byte's low nibble
#define W3_WTS_END 4           // bytes; CR LF CR LF after war3map.wts's last "}", as all 187 maps end it

int32_t const w3_new_margins[4] = { 6, 6, 4, 8 }; /* the camera margins of 80 of the 187 maps, the most common at every
                                                   * size; World Editor's data has none */

uint16_t W3_NewWater(w3Water_t water, uint32_t layer) {
    if (water == W3_WATER_NONE) return W3_NEW_DRY;
    return (uint16_t)(W3_NEW_HEIGHT + ((int32_t)layer - 2 + (int32_t)water) * W3_LAYER_WATER);
}

uint8_t W3_NewCell(uint32_t const *rarity, uint32_t *seed) {
    uint32_t sum = 0, id = 0;
    FOR_LOOP(i, W3_CELL_IDS) sum += rarity[i];
    if (!sum) return 0;
    uint32_t pick = W3_Rand(seed) % sum;
    while (pick >= rarity[id]) pick -= rarity[id++];
    return (uint8_t)id;
}

/* Random height field: each vertex moved by up to W3_NEW_RANDOM, then smoothed into hills. False without memory. */
static bool W3_RandomHeights(w3eFile_t *w3e, uint32_t *seed) {
    uint32_t const w = w3e->width, h = w3e->height, n = w * h;
    float *a = malloc(n * sizeof(float)), *b = malloc(n * sizeof(float));
    if (!a || !b) return free(a), free(b), false;
    FOR_LOOP(i, n) a[i] = (float)((int32_t)(W3_Rand(seed) % (2 * W3_NEW_RANDOM + 1)) - W3_NEW_RANDOM);
    FOR_LOOP(pass, W3_NEW_SMOOTH) {
        FOR_LOOP(y, h) FOR_LOOP(x, w) {
            float sum = 0, count = 0;
            for (int32_t dy = -1; dy <= 1; dy++) for (int32_t dx = -1; dx <= 1; dx++) {
                int32_t const X = (int32_t)x + dx, Y = (int32_t)y + dy;
                if (X >= 0 && Y >= 0 && X < (int32_t)w && Y < (int32_t)h) sum += a[Y * w + X], count++;
            }
            b[y * w + x] = sum / count;
        }
        memcpy(a, b, n * sizeof(float));
    }
    FOR_LOOP(i, n) w3e->verts[i].height = (uint16_t)(W3_NEW_HEIGHT + (int32_t)a[i]);
    free(a), free(b);
    return true;
}

/* war3map.w3e: the vertices of a width by height tile map, as the header comment says. */
static w3eFile_t *W3_NewTerrain(w3NewMap_t const *in, uint32_t *seed) {
    uint32_t const W = in->width, H = in->height, vw = W + 1, n = vw * (H + 1);
    w3eFile_t *w3e = calloc(1, sizeof(*w3e));
    if (!w3e) return NULL;
    *w3e = (w3eFile_t){ .magic = W3E_MAGIC, .version = W3_NEW_W3E, .tileset = in->tileset, .width = vw,
                        .height = H + 1, .center = { -0.5f * TILE_SIZE * (float)W, -0.5f * TILE_SIZE * (float)H } };
    w3e->grounds = malloc(MAX(ARRAY_COUNT(in->grounds), 1u) * 4);
    w3e->cliffs = malloc(MAX(ARRAY_COUNT(in->cliffs), 1u) * 4);
    w3e->verts = malloc(n * sizeof(w3eVertex_t));
    if (!w3e->grounds || !w3e->cliffs || !w3e->verts) return W3_FreeFile(W3F_W3E, w3e), NULL;
    memcpy(w3e->grounds, in->grounds, ARRAY_COUNT(in->grounds) * 4);
    memcpy(w3e->cliffs, in->cliffs, ARRAY_COUNT(in->cliffs) * 4);
    ARRAY_COUNT(w3e->grounds) = ARRAY_COUNT(in->grounds), ARRAY_COUNT(w3e->cliffs) = ARRAY_COUNT(in->cliffs);
    ARRAY_COUNT(w3e->verts) = n;
    uint16_t const water = W3_NewWater(in->water, in->layer);
    uint8_t const ground = (uint8_t)(in->tile | (in->water != W3_WATER_NONE ? W3E_WATER : 0));
    FOR_LOOP(y, H + 1) FOR_LOOP(x, vw) {
        uint8_t const cell = W3_NewCell(in->rarity, seed), cv = (uint8_t)(W3_Rand(seed) % W3_NEW_CLIFF_VARS);
        w3e->verts[y * vw + x] = (w3eVertex_t){ .height = W3_NEW_HEIGHT, .water = water, .ground = ground,
                                                .detail = (uint8_t)(cell | cv << W3E_CLIFF_SHIFT),
                                                .cliff = (uint8_t)(in->cliff << 4 | in->layer) };
    }
    W3_MarkEdge(w3e, in->margins);
    /* TODO: the water flag stays on every vertex the random heights lift; World Editor's rule is not compared. */
    if (in->random && !W3_RandomHeights(w3e, seed)) return W3_FreeFile(W3F_W3E, w3e), NULL;
    return w3e;
}

/* war3map.w3i and the texts it keeps in war3map.wts, numbered from 1 in the order of w3NewText_t. */
static bool W3_NewInfo(w3NewMap_t const *in, w3eFile_t const *w3e, w3iFile_t *w, wtsFile_t *wts) {
    char player[160], force[160];
    *w = (w3iFile_t){ .format = W3_NEW_W3I, .editor = W3_NEW_EDITOR, .ground = in->tileset,
                      .flags = W3_NEW_FLAGS | (in->tft ? W3I_EXPANSION : 0), .background = UINT32_MAX,
                      .fogStart = W3_NEW_FOG_START, .fogEnd = W3_NEW_FOG_END, .fogDense = W3_NEW_FOG_DENSITY,
                      .fogColor = { 0, 0, 0, 255 }, .water = { 255, 255, 255, 255 }, .hasUpg = true, .hasTech = true,
                      .hasUnits = true, .hasItems = true };
    memcpy(w->margins, in->margins, sizeof(w->margins));
    W3_CameraBounds(w, w3e);
    w->playerList = calloc(1, sizeof(w3iPlayer_t)), w->forces = calloc(1, sizeof(w3iForce_t));
    if (!w->playerList || !w->forces) return false;
    ARRAY_COUNT(w->playerList) = ARRAY_COUNT(w->forces) = 1;
    /* TODO: where World Editor 1.29.2 puts a new map's player 1 (here the map's middle, the world's origin, with a
     * start location on it when W3_NewMap is given one) */
    w->playerList[0] = (w3iPlayer_t){ .type = W3_PLAYER_USER, .race = W3_PLAYER_RACE };
    w->forces[0] = (w3iForce_t){ .players = W3_ALL_PLAYERS };
    snprintf(player, sizeof(player), "%s 1", in->texts[W3N_PLAYER]);
    snprintf(force, sizeof(force), "%s 1", in->texts[W3N_FORCE]);
    char **const field[W3N_COUNT] = { &w->name, &w->players, &w->desc, &w->author, &w->playerList[0].name,
                                      &w->forces[0].name };
    cstring_t const text[W3N_COUNT] = { in->texts[W3N_NAME], in->texts[W3N_SUGGESTED], in->texts[W3N_DESC],
                                        in->texts[W3N_AUTHOR], player, force };
    FOR_LOOP(i, W3N_COUNT) if (!W3_SetText(field[i], wts, text[i])) return false;
    return (wts->head.tail = malloc(4)) && (memcpy(wts->head.tail, "\r\n\r\n", 4), ARRAY_COUNT(wts->head.tail) = 4);
}

/* The pathing, shadows and minimap of the new map, from the decoded terrain, properties and placements. */
static bool W3_NewDerived(w3NewMap_t const *in, w3MapDoc_t *doc, char *err, size_t errsz) {
    cstring_t const name = "a new map";
    w3eFile_t const *w3e = W3Map_Find(doc, "war3map.w3e")->data;
    w3iFile_t const *w3i = W3Map_Find(doc, "war3map.w3i")->data;
    dooFile_t const *doo = W3Map_Find(doc, "war3map.doo")->data;
    unitsFile_t const *units = W3Map_Find(doc, "war3mapUnits.doo")->data;
    uint32_t const cw = (w3e->width - 1) * W3_PATH_SCALE, ch = (w3e->height - 1) * W3_PATH_SCALE;
    w3CellRect_t const all = { 0, 0, (int32_t)cw, (int32_t)ch };
    if (in->path) {
        w3Pathing_t p = { .w3e = w3e, .doo = doo };
        uint8_t *cells = calloc(cw * ch, 1);
        wpmFile_t *wpm = cells ? calloc(1, sizeof(*wpm)) : NULL;
        if (!wpm) return free(cells), snprintf(err, errsz, "out of memory for the pathing"), false;
        *wpm = (wpmFile_t){ .magic = WPM_MAGIC, .width = cw, .height = ch, .cells = cells };
        ARRAY_COUNT(wpm->cells) = cw * ch;
        W3_PathingFor(in->path, &p, name);
        if (!W3_BuildPathing(&p, wpm, all))
            return W3_FreeFile(W3F_WPM, wpm), snprintf(err, errsz, "its pathing does not build"), false;
        if (!W3Map_Add(doc, &(w3MapFile_t){ .name = "war3map.wpm", .kind = W3F_WPM, .data = wpm }, err, errsz))
            return false;
    }
    if (in->shadows) {
        w3Shadows_t s = { .w3e = w3e, .doo = doo };
        uint8_t *cells = calloc(cw * ch, 1);
        blobFile_t *shd = cells ? calloc(1, sizeof(*shd)) : NULL;
        if (!shd) return free(cells), snprintf(err, errsz, "out of memory for the shadows"), false;
        shd->bytes = cells, ARRAY_COUNT(shd->bytes) = cw * ch;
        W3_ShadowsFor(in->shadows, &s, name);
        if (!W3_BuildShadows(&s, shd->bytes, all))
            return W3_FreeFile(W3F_SHD, shd), snprintf(err, errsz, "its shadows do not bake"), false;
        if (!W3Map_Add(doc, &(w3MapFile_t){ .name = "war3map.shd", .kind = W3F_SHD, .data = shd }, err, errsz))
            return false;
    }
    if (in->minimap) {
        w3Minimap_t m = { .w3e = w3e, .w3i = w3i, .doo = doo, .units = units };
        mmpFile_t *mmp = calloc(1, sizeof(*mmp));
        uint8_t *blp = NULL;
        uint32_t size = 0;
        W3_MinimapFor(in->minimap, &m, name);
        w3Image_t *img = mmp ? W3_BuildMinimap(&m) : NULL;
        bool const ok = img && W3_WriteBLPJpeg(img, W3_MINIMAP_QUALITY, &blp, &size) && W3_BuildMinimapIcons(&m, mmp);
        free(img);
        if (!ok) return free(blp), W3_FreeFile(W3F_MMP, mmp), snprintf(err, errsz, "its minimap does not build"), false;
        w3MapFile_t pic = { .name = "war3mapMap.blp", .kind = W3F_RAW, .bytes = blp };
        ARRAY_COUNT(pic.bytes) = size;
        if (!W3Map_Add(doc, &pic, err, errsz)) return W3_FreeFile(W3F_MMP, mmp), false;
        if (!W3Map_Add(doc, &(w3MapFile_t){ .name = "war3map.mmp", .kind = W3F_MMP, .data = mmp }, err, errsz))
            return false;
    }
    return true;
}

bool W3_NewMap(w3NewMap_t const *in, w3MapDoc_t *doc, char *err, size_t errsz) {
    uint32_t seed = in->seed | 1;
    *doc = (w3MapDoc_t){ .listed = true };
    int32_t const *m = in->margins;
    if (!in->width || !in->height || in->width >= W3E_MAX_VERTEX_DIMENSION || in->height >= W3E_MAX_VERTEX_DIMENSION ||
        m[0] + m[1] >= (int32_t)in->width || m[2] + m[3] >= (int32_t)in->height)
        return snprintf(err, errsz, "a %ux%u map has no playable area inside its margins", in->width, in->height), false;
    if (in->tile >= MIN(ARRAY_COUNT(in->grounds), W3E_GROUNDS) || in->cliff >= MAX(ARRAY_COUNT(in->cliffs), 1u) ||
        in->layer > W3E_MAX_LAYER || in->water >= W3_WATER_COUNT)
        return snprintf(err, errsz, "tile %u, cliff type %u, level %u or water %d is not the tileset's", in->tile,
                        in->cliff, in->layer, (int)in->water), false;
    w3eFile_t *w3e = W3_NewTerrain(in, &seed);
    w3iFile_t *w3i = calloc(1, sizeof(*w3i));
    wtsFile_t *wts = calloc(1, sizeof(*wts));
    dooFile_t *doo = calloc(1, sizeof(*doo));
    unitsFile_t *units = calloc(1, sizeof(*units));
    w3rFile_t *w3r = calloc(1, sizeof(*w3r));
    w3cFile_t *w3c = calloc(1, sizeof(*w3c));
    bool ok = w3e && w3i && wts && doo && units && w3r && w3c && W3_NewInfo(in, w3e, w3i, wts);
    if (!ok) snprintf(err, errsz, "out of memory");
    if (ok) {
        doc->ctx = W3_MapContext(w3i);
        *doo = (dooFile_t){ .magic = DOO_MAGIC, .version = W3_NEW_DOO, .subver = W3_NEW_DOO_SUB, .hasSpecial = true };
        *units = (unitsFile_t){ .magic = DOO_MAGIC, .version = W3_NEW_DOO, .subver = W3_NEW_DOO_SUB };
        w3r->version = W3_NEW_W3R;
        /* the HM3W header the map list reads, from the map's properties as every save writes it (w3_mapdoc.c) */
        ok = (doc->prefix = malloc(W3MAP_HEADER)) || (snprintf(err, errsz, "out of memory"), false);
        if (ok) W3Map_Header(w3i, wts, doc->prefix), ARRAY_COUNT(doc->prefix) = W3MAP_HEADER;
    }
    if (ok && in->start) { /* player 1's start as a start location, so it shows and the next player's goes beside it */
        w3UnitSite_t site = *in->start;
        site.w3e = w3e, site.subver = units->subver;
        ok = W3_PlaceStart(w3i, units, 0, &site) || (snprintf(err, errsz, "out of memory for its start location"), false);
    }
    w3MapFile_t const files[] = {
        { .name = "war3map.w3e", .kind = W3F_W3E, .data = w3e },
        { .name = "war3map.w3i", .kind = W3F_W3I, .data = w3i },
        { .name = "war3map.wts", .kind = W3F_WTS, .data = wts },
        { .name = "war3map.doo", .kind = W3F_DOO, .data = doo },
        { .name = "war3mapUnits.doo", .kind = W3F_UNITS, .data = units },
        { .name = "war3map.w3r", .kind = W3F_W3R, .data = w3r },
        { .name = "war3map.w3c", .kind = W3F_W3C, .data = w3c },
    };
    FOR_LOOP(i, sizeof(files) / sizeof(*files)) {
        if (ok) ok = W3Map_Add(doc, &files[i], err, errsz);
        else W3_FreeFile(files[i].kind, files[i].data);
    }
    if (ok && in->triggers) ok = W3Map_WriteTriggers(doc, in->triggers, err, errsz);
    if (ok) ok = W3_NewDerived(in, doc, err, errsz);
    if (!ok) W3Map_Free(doc);
    return ok;
}
