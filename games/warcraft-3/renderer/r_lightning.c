#include "r_lightning.h"
#include "common/stb_slk.h"
#include "games/warcraft-3/common/weather.h"

typedef struct {
    uint32_t id;
    cstring_t dir;
    cstring_t file;
    float avg_seg_len;
    float width; /* world units to each side of the bolt's line */
    uint32_t r, g, b, a;
    float noise_scale;
    float texcoord_scale; /* seconds in which the texture runs one bolt length on */
    texture_t const *texture;
} w3lightningart_t;

/* Not read: Duration, which changed no bolt of 1.29.2 (2 and 4 looked alike on every stock row), and version, 1 for the
 * rows the expansion added (#3165). */
static slkField_t const lightning_schema[] = {
    { "", offsetof(w3lightningart_t, id), STB_SLK_FOURCC },
    { "Dir", offsetof(w3lightningart_t, dir), STB_SLK_STR },
    { "file", offsetof(w3lightningart_t, file), STB_SLK_STR },
    { "AvgSegLen", offsetof(w3lightningart_t, avg_seg_len), STB_SLK_FLOAT },
    { "Width", offsetof(w3lightningart_t, width), STB_SLK_FLOAT },
    { "R", offsetof(w3lightningart_t, r), STB_SLK_INT },
    { "G", offsetof(w3lightningart_t, g), STB_SLK_INT },
    { "B", offsetof(w3lightningart_t, b), STB_SLK_INT },
    { "A", offsetof(w3lightningart_t, a), STB_SLK_INT },
    { "NoiseScale", offsetof(w3lightningart_t, noise_scale), STB_SLK_FLOAT },
    { "TexCoordScale", offsetof(w3lightningart_t, texcoord_scale), STB_SLK_FLOAT },
    { NULL, 0, 0 },
};

static w3lightningart_t *lightning_rows;
static uint32_t lightning_count;
static slkIndex_t lightning_index;
static struct {
    ARRAY(uint32_t, ids);
    uint32_t capacity;
} lightning_missing;

/* Remember every unresolved row for the current map so alternating effects do not warn per draw. */
static bool R_LightningMissing(uint32_t id) {
    uint32_t *ids;
    uint32_t capacity;

    FOR_LOOP(i, ARRAY_COUNT(lightning_missing.ids))
        if (lightning_missing.ids[i] == id) return true;
    if (ARRAY_COUNT(lightning_missing.ids) == lightning_missing.capacity) {
        capacity = lightning_missing.capacity ? lightning_missing.capacity * 2 : 16;
        ids = ri.MemAlloc(sizeof(*ids) * capacity);
        if (!ids) {
            fprintf(stderr, "WC3 Lightning: unable to cache missing row %08x\n", (unsigned)id);
            return false;
        }
        if (lightning_missing.ids) {
            memcpy(ids, lightning_missing.ids, sizeof(*ids) * ARRAY_COUNT(lightning_missing.ids));
            ri.MemFree(lightning_missing.ids);
        }
        lightning_missing.ids = ids;
        lightning_missing.capacity = capacity;
    }
    lightning_missing.ids[ARRAY_COUNT(lightning_missing.ids)++] = id;
    return false;
}

/* Release the per-map missing-row cache before the next asset scope is loaded. */
static void R_LightningClearMissing(void) {
    if (lightning_missing.ids) ri.MemFree(lightning_missing.ids);
    lightning_missing.ids = NULL;
    ARRAY_COUNT(lightning_missing.ids) = lightning_missing.capacity = 0;
}

/* Resolve a map-scoped LightningData table before falling back to the base archive. */
static uint32_t R_LightningLoadSlk(cstring_t filename, void **dest) {
    PATHSTR scoped;
    uint32_t count = 0;
    if (R_MapAssetCandidate(filename, scoped, sizeof(scoped)))
        count = ri.LoadSlk(scoped, lightning_schema, dest, sizeof(w3lightningart_t));
    if (!count) count = ri.LoadSlk(filename, lightning_schema, dest, sizeof(w3lightningart_t));
    return count;
}

/* Cache the authored ribbon texture; malformed rows are logged once and skipped by the caller. */
static texture_t const *R_LightningTexture(w3lightningart_t *art) {
    PATHSTR path;
    if (!art) return NULL;
    if (art->texture) return art->texture;
    if (!art->file || !*art->file) {
        if (!R_LightningMissing(art->id))
            fprintf(stderr, "WC3 Lightning: row %08x has no texture file\n", (unsigned)art->id);
        return NULL;
    }
    if (art->dir && *art->dir) snprintf(path, sizeof(path), "%s\\%s", art->dir, art->file);
    else strlcpy(path, art->file, sizeof(path));
    art->texture = R_LoadTexture(path);
    R_SetTextureWrap(art->texture, true, false);
    return art->texture;
}

/* Reset map-independent renderer state before the first map is registered. */
void R_LightningInit(void) {
    lightning_rows = NULL;
    lightning_count = 0;
    memset(&lightning_index, 0, sizeof(lightning_index));
    R_LightningClearMissing();
}

/* Release the table and texture references owned by the current map. */
void R_LightningShutdown(void) {
    FS_SLKFreeIndex(&lightning_index);
    FS_SLKFreeRows(lightning_schema, lightning_rows, lightning_count, sizeof(w3lightningart_t));
    lightning_rows = NULL;
    lightning_count = 0;
    R_LightningClearMissing();
}

/* Rebuild the authored LightningData lookup whenever the map asset scope changes. */
void R_LightningRegisterMap(void) {
    FS_SLKFreeIndex(&lightning_index);
    FS_SLKFreeRows(lightning_schema, lightning_rows, lightning_count, sizeof(w3lightningart_t));
    lightning_rows = NULL;
    R_LightningClearMissing();
    lightning_count = R_LightningLoadSlk("Splats\\LightningData.slk", (void **)&lightning_rows);
    if (!lightning_count) fprintf(stderr, "WC3 Lightning: Splats\\LightningData.slk has no rows\n");
    FS_SLKBuildIndex(&lightning_index, lightning_rows, lightning_count, sizeof(w3lightningart_t));
}

/* Apply the authored channel multiplier without overflowing the byte product. */
static uint8_t R_LightningMulByte(uint32_t authored, uint8_t tint) {
    uint32_t value = MIN(authored, 255u) * (uint32_t)tint;
    return (uint8_t)((value + 127u) / 255u);
}

#define WC3_LIGHTNING_MAX_SEGMENTS 512 // segments; a bolt of the drains' 50 units a segment right across the largest map
#define WC3_LIGHTNING_BEND 0.22f // bolt lengths per NoiseScale; half the range of each of a bend's three throws (1.29.2)

/* Produce a deterministic integer hash for a bolt's bends. */
static uint32_t R_LightningHash(uint32_t value) {
    value ^= value >> 16; value *= 0x7feb352d; value ^= value >> 15;
    value *= 0x846ca68b; return value ^ (value >> 16);
}

/* One throw in -1..1, and the next state for the one after it. */
static float R_LightningThrow(uint32_t *state) {
    *state += 0x9e3779b9u;
    return (float)(R_LightningHash(*state) & 0x00ffffffu) / 8388607.5f - 1.0f;
}

/* Build the line a bolt follows this frame. Fix (#3165), measured with tools/parity/probes/input-lightning-bolts.j: a
 * bolt of 1.29.2 has floor(length / AvgSegLen) + 2 segments of one length (110 units made 3 of 100, 700 made 9). It
 * moves each joint between them by its own random amount on every axis, as far at the ends as in the middle: the sum of
 * three throws of up to 0.22 * NoiseScale * length matches the spread (that of one, 0.22) and the limit (0.66) it
 * showed. Every frame throws again, in a paused game too. Ours had one segment less, bent sideways by the width with a
 * sine that flattened the ends, and kept a shape for 55 ms. */
static uint32_t R_LightningBuildPoints(w3lightningart_t const *art, lightningEffect_t const *state, vec3_t *points,
                                       uint32_t point_capacity) {
    float const length = Vector3_distance(&state->source, &state->target);
    float const bend = WC3_LIGHTNING_BEND * art->noise_scale * length;
    uint32_t seed = R_LightningHash(state->handle) ^ R_LightningHash(R_HudTime());
    uint32_t segments;

    if (length <= 0.001f || point_capacity < 2) return 0;
    segments = (art->avg_seg_len > 0.0f ? (uint32_t)MIN(length / art->avg_seg_len, WC3_LIGHTNING_MAX_SEGMENTS) : 0) + 2;
    segments = MIN(segments, MIN(point_capacity - 1, WC3_LIGHTNING_MAX_SEGMENTS));
    FOR_LOOP(i, segments + 1) {
        points[i] = Vector3_lerp(&state->source, &state->target, (float)i / (float)segments);
        if (!i || i == segments) continue;
        FOR_LOOP(k, 3) {
            points[i].x += bend * R_LightningThrow(&seed);
            points[i].y += bend * R_LightningThrow(&seed);
            points[i].z += bend * R_LightningThrow(&seed);
        }
    }
    return segments + 1;
}

/* Where the texture starts on the bolt. TexCoordScale is the seconds in which it runs one bolt length on, measured on
 * rows with a ruler for a texture: 0.5 twice a second, -0.8 (the drains) back towards the source, 0 (the leash) not at
 * all. Ours ran it on at 3.2 * TexCoordScale and let the drains stand still (#3165). */
static float R_LightningTexcoord(w3lightningart_t const *art, lightningEffect_t const *state) {
    uint32_t const elapsed = tr.viewDef.time > state->start_time ? tr.viewDef.time - state->start_time : 0;
    float const period = fabsf(art->texcoord_scale) * 1000.0f;
    float const run = period >= 1.0f ? fmodf((float)elapsed, period) / period : 0.0f;
    return art->texcoord_scale < 0.0f ? run : -run;
}

/* Draw the current endpoint snapshot through the shared ribbon particle pass. The game module authors how a spell's
 * bolt fades in state->color.a (G_LightningPresented). 1.29.2 lays one pass of the texture over the whole bolt, Width to
 * each side of the line, and draws it over everything (#3165). */
void R_LightningDraw(void) {
    FOR_LOOP(i, tr.viewDef.num_lightning_effects) {
        lightningEffect_t const *state = tr.viewDef.lightning_effects + i;
        w3lightningart_t *art = FS_SLKLookup(&lightning_index, state->effect_id);
        vec3_t points[WC3_LIGHTNING_MAX_SEGMENTS + 1];
        if (!art) {
            if (!R_LightningMissing(state->effect_id))
                fprintf(stderr, "WC3 Lightning: no LightningData row for %08x\n", (unsigned)state->effect_id);
            continue;
        }
        if (!art->file || !*art->file) {
            R_LightningTexture(art);
            continue;
        }
        if (state->end_time && tr.viewDef.time >= state->end_time) continue;
        R_DrawRibbon(&(ribbonDraw_t){
            .texture = R_LightningTexture(art),
            .points = points,
            .point_count = R_LightningBuildPoints(art, state, points, sizeof(points) / sizeof(*points)),
            .half_width = art->width,
            .texcoord = R_LightningTexcoord(art, state),
            .color = {
                R_LightningMulByte(art->r, state->color.r), R_LightningMulByte(art->g, state->color.g),
                R_LightningMulByte(art->b, state->color.b), R_LightningMulByte(art->a, state->color.a),
            },
            .blend_mode = BLEND_MODE_ADD,
            .depth_test = false,
        });
    }
}
