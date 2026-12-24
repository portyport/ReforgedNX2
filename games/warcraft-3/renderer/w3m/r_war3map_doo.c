/* What the renderer itself takes from war3map.doo: where the terrain's own doodads stand (r_war3map_special.c), and the
 * lights of placed doodads that the map changed. All else of a placement is the game's (common/world_placements.inc).
 *
 * Placements have no common size. A file of version 8 does not say whether each names a skin, which 1.32 added without
 * a new version; it is read the way that ends at its last byte. */
#include "r_war3map.h"
#include "renderer/r_shader.h"

#define DOO_HEAD 16       // bytes: magic, version, subversion, count
#define DOO_LIGHT 36      // bytes of one light: number, unknown, BGRA, strength, the shadow's near and far, falloff
#define DOO_PLACED 36     // bytes up to the scale, with it: type, variation, place, angle
#define DOO_SPECIAL 16    // bytes of a terrain doodad: type, unknown, column, row

typedef struct {
    uint8_t const *at, *end;
} dooReader_t;

typedef struct {
    vec2_t place;
    uint32_t number; /* which of the model's lights */
    vec3_t color;
    float intensity, falloff[3];
} placedLight_t;

static struct {
    placedLight_t *all;
    uint32_t count, room;
} placed_lights;

void R_W3ClearPlacedLights(void) {
    SAFE_DELETE(placed_lights.all, ri.MemFree);
    placed_lights.count = placed_lights.room = 0;
}

static uint8_t const *R_DooTake(dooReader_t *r, size_t size) {
    if (!r->at || size > (size_t)(r->end - r->at)) return r->at = NULL;
    r->at += size;
    return r->at - size;
}

static uint32_t R_DooWord(dooReader_t *r) {
    uint32_t word = 0;
    uint8_t const *const at = R_DooTake(r, sizeof(word));
    if (at) memcpy(&word, at, sizeof(word));
    return word;
}

/* Every placement lists the lights of its model, those that the map's maker left alone with no strength. The falloff's
 * terms are per squared unit, per unit, and the squared unit's in the exponent (hd_shade). */
static void R_KeepPlacedLight(vec2_t place, uint8_t const *record) {
    uint32_t number;
    float terms[6];
    memcpy(&number, record, sizeof(number));
    memcpy(terms, record + 12, sizeof(terms));
    FOR_LOOP(i, 6) if (!isfinite(terms[i])) return;
    if (terms[0] <= 0.0f || terms[3] < 0.0f || terms[4] < 0.0f || terms[5] < 0.0f) return;
    if (placed_lights.count == placed_lights.room) {
        uint32_t const room = placed_lights.room ? placed_lights.room * 2 : 64; // lights
        placedLight_t *const all = ri.MemAlloc(room * sizeof(*all));
        if (!all) return;
        if (placed_lights.count) memcpy(all, placed_lights.all, placed_lights.count * sizeof(*all));
        SAFE_DELETE(placed_lights.all, ri.MemFree);
        placed_lights.all = all, placed_lights.room = room;
    }
    placed_lights.all[placed_lights.count++] = (placedLight_t){
        .place = place, .number = number, .intensity = terms[0],
        .falloff = { MAX(terms[3], 1e-9f), terms[5], terms[4] }, /* above 0, which says that the light has its own */
        .color = { record[10] / 255.0f, record[9] / 255.0f, record[8] / 255.0f },
    };
}

static bool R_WalkPlacements(dooReader_t r, bool skins, bool whole, w3Specials_t *out) {
    R_DooWord(&r);
    uint32_t const version = R_DooWord(&r);
    R_DooWord(&r);
    uint32_t const count = R_DooWord(&r);
    for (uint32_t i = 0; r.at && i < count; i++) {
        uint8_t const *const head = R_DooTake(&r, DOO_PLACED);
        vec2_t place = { 0 };
        if (head) memcpy(&place, head + 8, sizeof(place));
        /* the skin, the tint, then two bytes: flags and life */
        R_DooTake(&r, (skins ? 4 : 0) + (version >= 12 ? 4 : 0) + 2);
        uint32_t const sets = version >= 8 && R_DooTake(&r, 4) ? R_DooWord(&r) : 0;
        for (uint32_t k = 0; r.at && k < sets; k++) R_DooTake(&r, (size_t)R_DooWord(&r) * 8); /* items and chances */
        R_DooTake(&r, 4); /* the editor's number */
        if (version < 12) continue;
        R_DooTake(&r, version >= 13 ? 12 : 8); /* an unknown word, the lean */
        uint32_t const lights = R_DooWord(&r);
        uint8_t const *const records = R_DooTake(&r, (size_t)lights * DOO_LIGHT);
        FOR_LOOP(k, records ? lights : 0) R_KeepPlacedLight(place, records + k * DOO_LIGHT);
    }
    uint32_t const special_version = R_DooWord(&r), specials = R_DooWord(&r);
    if (!r.at || special_version) return false;
    out->records = R_DooTake(&r, (size_t)specials * DOO_SPECIAL), out->count = specials;
    return out->records && (!whole || r.at == r.end);
}

bool R_W3ReadPlacements(uint8_t const *file, uint32_t size, w3Specials_t *out) {
    uint32_t head[2] = { 0 };
    *out = (w3Specials_t){ 0 };
    R_W3ClearPlacedLights();
    if (!file || size < DOO_HEAD) return false;
    memcpy(head, file, sizeof(head));
    dooReader_t const r = { file, file + size };
    if (head[0] != MAKEFOURCC('W', '3', 'd', 'o')) return false;
    if (head[1] != 7 && head[1] != 8 && head[1] != 12 && head[1] != 13) return false;
    if (head[1] >= 8 && R_WalkPlacements(r, true, true, out)) return true;
    if (head[1] <= 8 && R_WalkPlacements(r, false, false, out)) return true; /* old maps may have more after them */
    R_W3ClearPlacedLights();
    *out = (w3Specials_t){ 0 };
    return false;
}

void R_W3SetPlacedLight(vec2_t place, uint32_t number, vec3_t *color, float *intensity, float falloff[3]) {
    FOR_LOOP(i, placed_lights.count) {
        placedLight_t const *const light = placed_lights.all + i;
        if (light->number != number || fabsf(light->place.x - place.x) > 1.0f || fabsf(light->place.y - place.y) > 1.0f) continue;
        *color = light->color, *intensity = light->intensity;
        memcpy(falloff, light->falloff, sizeof(light->falloff));
        return;
    }
}

#ifdef BZ_TESTS
#include "shared/test.h"

typedef struct {
    uint8_t bytes[512];
    uint32_t size;
} testDoo_t;

static void doo_put(testDoo_t *doo, void const *data, uint32_t size) {
    memcpy(doo->bytes + doo->size, data, size);
    doo->size += size;
}
static void doo_word(testDoo_t *doo, uint32_t word) { doo_put(doo, &word, sizeof(word)); }
static void doo_float(testDoo_t *doo, float number) { doo_put(doo, &number, sizeof(number)); }

/* One tree at 100 200 that drops one item, with two lights from version 12 on, then one cave at 7 9. */
static testDoo_t doo_file(uint32_t version, bool skins) {
    testDoo_t doo = { .size = 0 };
    uint8_t const orange[4] = { 0, 51, 255, 255 }, two[2] = { 2, 100 };
    doo_word(&doo, MAKEFOURCC('W', '3', 'd', 'o')), doo_word(&doo, version), doo_word(&doo, 11), doo_word(&doo, 1);
    doo_word(&doo, MAKEFOURCC('Y', 'O', 'o', 'l')), doo_word(&doo, 0);
    doo_float(&doo, 100), doo_float(&doo, 200);
    FOR_LOOP(i, 5) doo_float(&doo, 1);
    if (skins) doo_word(&doo, MAKEFOURCC('Y', 'O', 'o', 'l'));
    if (version >= 12) doo_word(&doo, ~0u);
    doo_put(&doo, two, 2);
    if (version >= 8) {
        doo_word(&doo, ~0u), doo_word(&doo, 1), doo_word(&doo, 1);
        doo_word(&doo, MAKEFOURCC('r', 'a', 't', '6')), doo_word(&doo, 100);
    }
    doo_word(&doo, 1);
    if (version >= 12) {
        doo_float(&doo, 0), doo_float(&doo, 0);
        if (version >= 13) doo_word(&doo, 0);
        doo_word(&doo, 2);
        FOR_LOOP(i, 2) {
            doo_word(&doo, i), doo_word(&doo, 0), doo_put(&doo, orange, 4);
            doo_float(&doo, i ? 20 : 0), doo_float(&doo, i ? 5 : 0), doo_float(&doo, i ? 1000 : 0);
            doo_float(&doo, 0.0002f), doo_float(&doo, 0.03f), doo_float(&doo, 0.00001f);
        }
    }
    doo_word(&doo, 0), doo_word(&doo, 1);
    doo_word(&doo, MAKEFOURCC('Y', 'C', 'r', '3')), doo_word(&doo, 0), doo_word(&doo, 7), doo_word(&doo, 9);
    return doo;
}

TEST(wc3_placements, terrain_doodads_are_found_in_every_version) {
    struct { uint32_t version; bool skins; } const kinds[] = { { 7, false }, { 8, false }, { 8, true }, { 12, true }, { 13, true } };
    FOR_LOOP(i, 5) {
        testDoo_t const doo = doo_file(kinds[i].version, kinds[i].skins);
        w3Specials_t out;
        T_ASSERT(R_W3ReadPlacements(doo.bytes, doo.size, &out));
        T_EQ(out.count, 1);
        T_ASSERT(out.records == doo.bytes + doo.size - DOO_SPECIAL);
        T_ASSERT(!R_W3ReadPlacements(doo.bytes, doo.size - 1, &out));
        T_ASSERT(!out.records && !out.count);
    }
    testDoo_t doo = doo_file(13, true);
    w3Specials_t out;
    doo.bytes[4] = 99; /* a version nobody has seen */
    T_ASSERT(!R_W3ReadPlacements(doo.bytes, doo.size, &out));
    R_W3ClearPlacedLights();
}

TEST(wc3_placements, a_changed_lamp_has_the_maps_light) {
    testDoo_t const doo = doo_file(13, true);
    w3Specials_t out;
    vec3_t color = { 1, 1, 1 };
    float intensity = 1, falloff[3] = { 0 };
    T_ASSERT(R_W3ReadPlacements(doo.bytes, doo.size, &out));
    R_W3SetPlacedLight((vec2_t){ 100, 200 }, 0, &color, &intensity, falloff); /* only repeats the model's */
    R_W3SetPlacedLight((vec2_t){ 100, 260 }, 1, &color, &intensity, falloff); /* another lamp */
    T_FEQ(intensity, 1.0f, 0.0f);
    T_FEQ(falloff[0], 0.0f, 0.0f);
    R_W3SetPlacedLight((vec2_t){ 100, 200 }, 1, &color, &intensity, falloff);
    T_FEQ(intensity, 20.0f, 0.0f);
    T_FEQ(color.x, 1.0f, 0.001f);
    T_FEQ(color.y, 0.2f, 0.001f);
    T_FEQ(color.z, 0.0f, 0.001f);
    T_FEQ(falloff[0], 0.0002f, 0.0f);
    T_FEQ(falloff[1], 0.00001f, 0.0f);
    T_FEQ(falloff[2], 0.03f, 0.0f);
    R_W3ClearPlacedLights();
    intensity = 1;
    R_W3SetPlacedLight((vec2_t){ 100, 200 }, 1, &color, &intensity, falloff);
    T_FEQ(intensity, 1.0f, 0.0f);
}
#endif
