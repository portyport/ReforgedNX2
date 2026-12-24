/*
 * g_doodad_map.c - a map's own doodads (war3map.w3d): all 35 DoodadMetaData.slk fields, including the 32
 * scalar fields (file, pathTex, walkable, floats, showInFog, animInFog, defScale, fixedRot, soundLoop,
 * shadow, minimap colors, ...) and the 3 variation-indexed vertex-tint channels (dvr1/dvg1/dvb1, levels 1..10).
 *
 * Previously AddMapDoodadOverride only handled dfil and dvar, dropping 33 of 35 fields. Custom doodads start
 * from stock Doodads.slk rather than edited originals, matching retail 1.29.2.
 */
#include "g_local.h"
#include "world/g_doodad_map.h"

#define G(a, b, c, d) MAKEFOURCC(a, b, c, d)
#define DF(a, b, c, d, member, kind) { G(a, b, c, d), offsetof(Doodads_t, member), kind }

typedef struct {
    uint32_t mod_id;
    size_t offset;
    bzFieldType_t type;
} doodadField_t;

/* All 32 non-variation rows of retail 1.29.2 Doodads\DoodadMetaData.slk. */
static doodadField_t const doodad_fields[] = {
    DF('d','n','a','m', Name, BZ_FIELD_CSTR),
    DF('d','c','a','t', category, BZ_FIELD_CSTR),
    DF('d','t','i','l', tilesets, BZ_FIELD_CSTR),
    DF('d','t','s','p', tilesetSpecific, BZ_FIELD_BOOL),
    DF('d','f','i','l', file, BZ_FIELD_CSTR),
    DF('d','s','n','d', soundLoop, BZ_FIELD_CSTR),
    DF('d','s','e','l', selSize, BZ_FIELD_FLOAT),
    DF('d','d','e','s', defScale, BZ_FIELD_FLOAT),
    DF('d','m','i','s', minScale, BZ_FIELD_FLOAT),
    DF('d','m','a','s', maxScale, BZ_FIELD_FLOAT),
    DF('d','c','p','r', canPlaceRandScale, BZ_FIELD_BOOL),
    DF('d','u','c','h', useClickHelper, BZ_FIELD_BOOL),
    DF('d','i','m','c', ignoreModelClick, BZ_FIELD_BOOL),
    DF('d','m','a','p', maxPitch, BZ_FIELD_FLOAT),
    DF('d','m','a','r', maxRoll, BZ_FIELD_FLOAT),
    DF('d','v','i','s', visRadius, BZ_FIELD_FLOAT),
    DF('d','w','l','k', walkable, BZ_FIELD_BOOL),
    DF('d','v','a','r', numVar, BZ_FIELD_U32),
    DF('d','o','n','c', onCliffs, BZ_FIELD_BOOL),
    DF('d','o','n','w', onWater, BZ_FIELD_BOOL),
    DF('d','f','l','t', floats, BZ_FIELD_BOOL),
    DF('d','s','h','d', shadow, BZ_FIELD_CSTR),
    DF('d','s','h','f', showInFog, BZ_FIELD_BOOL),
    DF('d','a','n','f', animInFog, BZ_FIELD_BOOL),
    DF('d','f','x','r', fixedRot, BZ_FIELD_FLOAT),
    DF('d','p','t','x', pathTex, BZ_FIELD_CSTR),
    DF('d','s','m','m', showInMM, BZ_FIELD_BOOL),
    DF('d','u','m','c', useMMColor, BZ_FIELD_BOOL),
    DF('d','m','m','r', MMRed, BZ_FIELD_U32),
    DF('d','m','m','g', MMGreen, BZ_FIELD_U32),
    DF('d','m','m','b', MMBlue, BZ_FIELD_U32),
    DF('d','u','s','r', UserList, BZ_FIELD_CSTR),
};

static Doodads_t *map_doodads;
static uint32_t map_doodad_count;

Doodads_t const *G_MapDoodadData(uint32_t id) {
    FOR_LOOP(i, map_doodad_count)
        if (map_doodads[i].id == id) return map_doodads + i;
    return NULL;
}

static void ApplyDoodadMod(Doodads_t *row, unitModification_t const *mod) {
    bool const integral = mod->type == mod_int, byte = mod->type == mod_bool || mod->type == mod_char;
    char text[12]; // longest int32 in decimal, "-2147483648", plus NUL

    if (!mod->data) return;
    /* Variation-indexed vertex tints: dvr1/dvg1/dvb1 store 1-based variation index in mod->level (1..10). */
    if (mod->modID == G('d','v','r','1') || mod->modID == G('d','v','g','1') || mod->modID == G('d','v','b','1')) {
        uint32_t const var = mod->level > 0 ? mod->level - 1 : 0;
        uint32_t const ch = mod->modID == G('d','v','r','1') ? 0 : mod->modID == G('d','v','g','1') ? 1 : 2;
        if (var < 10 && (integral || byte))
            row->vert[var][ch] = integral ? *(int32_t const *)mod->data : (int32_t)*(uint8_t const *)mod->data;
        return;
    }
    FOR_LOOP(i, sizeof(doodad_fields) / sizeof(*doodad_fields)) {
        doodadField_t const *f = doodad_fields + i;
        uint8_t *dest = (uint8_t *)row + f->offset;
        if (f->mod_id != mod->modID) continue;
        if (f->type == BZ_FIELD_CSTR) {
            if (UnitModificationString(mod)) *(cstring_t *)dest = (cstring_t)mod->data;
            else if (integral || byte) {
                snprintf(text, sizeof(text), "%d", integral ? *(int32_t const *)mod->data : *(uint8_t const *)mod->data);
                *(cstring_t *)dest = G_InternAnimationName(text);
            }
        } else if (f->type == BZ_FIELD_FLOAT) {
            if (mod->type == mod_real || mod->type == mod_unreal) *(float *)dest = *(float const *)mod->data;
            else if (integral) *(float *)dest = (float)*(int32_t const *)mod->data;
        } else if (f->type == BZ_FIELD_BOOL) {
            if (integral) *(bool *)dest = *(int32_t const *)mod->data != 0;
            else if (byte) *(bool *)dest = *(uint8_t const *)mod->data != 0;
        } else if (f->type == BZ_FIELD_U32) {
            if (integral) *(int32_t *)dest = *(int32_t const *)mod->data;
            else if (byte) *(int32_t *)dest = *(uint8_t const *)mod->data;
        }
        return;
    }
}

static void AddMapDoodad(unitData_t const *object, uint32_t target_id, uint32_t base_id) {
    Doodads_t const *base = G_StandardDoodad(base_id);
    if (!base) base = G_MapDoodadData(base_id);
    Doodads_t *row = map_doodads + map_doodad_count++;
    memset(row, 0, sizeof(*row));
    if (base) *row = *base;
    else FOR_LOOP(v, 10) FOR_LOOP(c, 3) row->vert[v][c] = 255;
    row->id = target_id;
    FOR_LOOP(i, object->numbeOfModifications)
        ApplyDoodadMod(row, object->modifications + i);
}

void G_SetMapDoodadOverrides(mapInfo_t const *info) {
    free(map_doodads), map_doodads = NULL, map_doodad_count = 0;
    uint32_t const n = info ? info->num_originalDoodads + info->num_userCreatedDoodads : 0;
    if (!n) return;
    if (!(map_doodads = calloc(n, sizeof(*map_doodads)))) {
        fprintf(stderr, "G_SetMapDoodadOverrides: could not allocate %u map doodads\n", (unsigned)n);
        return;
    }
    FOR_LOOP(i, info->num_originalDoodads) {
        unitData_t const *o = info->originalDoodads + i;
        AddMapDoodad(o, o->originalUnitID, o->originalUnitID);
    }
    FOR_LOOP(i, info->num_userCreatedDoodads) {
        unitData_t const *o = info->userCreatedDoodads + i;
        AddMapDoodad(o, o->newUnitID, o->originalUnitID);
    }
}
