/*
 * g_buff_map.c - a map's own buffs and effects (war3map.w3h): AbilityBuffData rows (feff, frac) and all 25
 * AbilityBuffMetaData.slk Profile fields (Bufftip, Buffubertip, Buffart, EditorName, EditorSuffix, TargetArt,
 * SpecialArt, EffectArt, LightningEffect, Missileart/speed/arc/Homing, Targetattach/1..5/count, Effectattach,
 * Specialattach, Effectsound/looped, Spelldetail). Covers both Buffs (B...) and Effects (X...).
 *
 * Custom records start from their stock base rather than an edited original, matching retail 1.29.2. Explicit
 * empty string overrides return "" so they clear the base field instead of falling back.
 */
#include "g_local.h"
#include "units/g_buff_map.h"

#define BUFF_BASE_DEPTH 8 // maximum custom-to-custom inheritance hops before guarding against loops
#define G(a, b, c, d) MAKEFOURCC(a, b, c, d)

typedef struct {
    cstring_t key;
    uint32_t mod_id;
} buffTextField_t;

/* All 25 Profile rows of retail 1.29.2 Units\AbilityBuffMetaData.slk. Matched with strcasecmp. */
static buffTextField_t const buff_text_fields[] = {
    { "EditorName", G('f','n','a','m') },
    { "EditorSuffix", G('f','n','s','f') },
    { "Bufftip", G('f','t','i','p') },
    { "Buffubertip", G('f','u','b','e') },
    { "Buffart", G('f','a','r','t') },
    { "TargetArt", G('f','t','a','t') },
    { "SpecialArt", G('f','s','a','t') },
    { "EffectArt", G('f','e','a','t') },
    { "LightningEffect", G('f','l','i','g') },
    { "Missileart", G('f','m','a','t') },
    { "Missilespeed", G('f','m','s','p') },
    { "Missilearc", G('f','m','a','c') },
    { "MissileHoming", G('f','m','h','o') },
    { "Targetattachcount", G('f','t','a','c') },
    { "Targetattach", G('f','t','a','0') },
    { "Targetattach1", G('f','t','a','1') },
    { "Targetattach2", G('f','t','a','2') },
    { "Targetattach3", G('f','t','a','3') },
    { "Targetattach4", G('f','t','a','4') },
    { "Targetattach5", G('f','t','a','5') },
    { "Effectattach", G('f','e','f','t') },
    { "Specialattach", G('f','s','p','t') },
    { "Effectsound", G('f','e','f','s') },
    { "Effectsoundlooped", G('f','e','f','l') },
    { "Spelldetail", G('f','s','p','d') },
};

typedef struct {
    AbilityBuffData_t row;
    uint32_t base;
    bool custom;
    unitData_t const *record;
    char *texts[sizeof(buff_text_fields) / sizeof(*buff_text_fields)];
} mapBuff_t;

static mapBuff_t *map_buffs;
static uint32_t map_buff_count;
static uint32_t map_buff_asking;
static uint32_t map_buff_depth;

static mapBuff_t *FindMapBuff(uint32_t id, bool custom_only) {
    FOR_LOOP(i, map_buff_count)
        if (map_buffs[i].row.id == id && (!custom_only || map_buffs[i].custom)) return map_buffs + i;
    return NULL;
}

AbilityBuffData_t const *G_MapBuffData(uint32_t id) {
    mapBuff_t const *b = FindMapBuff(id, false);
    return b ? &b->row : NULL;
}

static void AddMapBuff(unitData_t const *record, uint32_t target_id, uint32_t base_id, bool custom) {
    AbilityBuffData_t const *base = G_StandardAbilityBuffData(base_id);
    if (!base) base = G_MapBuffData(base_id);
    mapBuff_t *entry = map_buffs + map_buff_count++;
    memset(entry, 0, sizeof(*entry));
    if (base) entry->row = *base;
    entry->row.id = target_id;
    if (!entry->row.code) entry->row.code = base_id;
    entry->base = base_id;
    entry->custom = custom;
    entry->record = record;

    FOR_LOOP(i, record->numbeOfModifications) {
        unitModification_t const *mod = record->modifications + i;
        if (!mod->data) continue;
        if (mod->modID == G('f','e','f','f')) {
            if (mod->type == mod_int) entry->row.isEffect = *(int32_t const *)mod->data != 0;
            else if (mod->type == mod_bool) entry->row.isEffect = *(uint8_t const *)mod->data != 0;
        } else if (mod->modID == G('f','r','a','c') && UnitModificationString(mod)) {
            entry->row.race = (cstring_t)mod->data;
        }
    }
}

void G_SetMapBuffOverrides(mapInfo_t const *info) {
    FOR_LOOP(i, map_buff_count) FOR_LOOP(t, sizeof(buff_text_fields) / sizeof(*buff_text_fields))
        free(map_buffs[i].texts[t]);
    free(map_buffs), map_buffs = NULL, map_buff_count = 0;
    uint32_t const n = info ? info->num_originalBuffs + info->num_userCreatedBuffs : 0;
    if (!n) return;
    if (!(map_buffs = calloc(n, sizeof(*map_buffs)))) {
        fprintf(stderr, "G_SetMapBuffOverrides: could not allocate %u map buffs\n", (unsigned)n);
        return;
    }
    FOR_LOOP(i, info->num_originalBuffs) {
        unitData_t const *r = info->originalBuffs + i;
        AddMapBuff(r, r->originalUnitID, r->originalUnitID, false);
    }
    FOR_LOOP(i, info->num_userCreatedBuffs) {
        unitData_t const *r = info->userCreatedBuffs + i;
        AddMapBuff(r, r->newUnitID, r->originalUnitID, true);
    }
}

static cstring_t FormatBuffModValue(unitModification_t const *mod, char *buf, size_t size) {
    if (UnitModificationString(mod)) return G_LevelString((cstring_t)mod->data);
    if (mod->type == mod_int) { snprintf(buf, size, "%d", (int)*(int32_t const *)mod->data); return buf; }
    if (mod->type == mod_real || mod->type == mod_unreal) { snprintf(buf, size, "%g", (double)*(float const *)mod->data); return buf; }
    if (mod->type == mod_bool) { snprintf(buf, size, "%d", (int)*(uint8_t const *)mod->data); return buf; }
    if (mod->type == mod_char) { snprintf(buf, size, "%c", *(char const *)mod->data); return buf; }
    return NULL;
}

static cstring_t BuffRecordText(unitData_t const *record, uint32_t mod_id, char **cache) {
    static char number[32];
    if (cache && *cache) return *cache;
    FOR_LOOP(m, record->numbeOfModifications) {
        unitModification_t const *mod = record->modifications + m;
        if (mod->modID != mod_id || !mod->data) continue;
        if (UnitModificationString(mod)) return G_LevelString((cstring_t)mod->data);
        cstring_t formatted = FormatBuffModValue(mod, number, sizeof(number));
        if (!formatted) continue;
        if (cache) return (*cache = strdup(formatted));
        return formatted;
    }
    return NULL;
}

static cstring_t BuffBaseText(uint32_t id, uint32_t base_id, cstring_t field) {
    char code[5] = { 0 };
    uint32_t const was = map_buff_asking;
    cstring_t value;
    if (map_buff_depth >= BUFF_BASE_DEPTH) {
        fprintf(stderr, "G_MapBuffText: %.4s's bases loop; %s is left unset\n", (char const *)&id, field);
        return NULL;
    }
    memcpy(code, &base_id, 4);
    /* Custom buffs inherit from custom-to-custom parents, or from the stock base (skipping originalBuffs edits). */
    if (!FindMapBuff(base_id, true)) map_buff_asking = base_id;
    map_buff_depth++, value = FindConfigValue(code, field), map_buff_depth--;
    map_buff_asking = was;
    return value;
}

/* Fallback for tests that attach buffs directly to level.mapinfo without calling G_SetMapBuffOverrides. */
static unitData_t const *LiveMapBuffRecord(uint32_t id, bool *custom) {
    mapInfo_t const *info = level.mapinfo;
    if (!info) return NULL;
    FOR_LOOP(i, info->num_userCreatedBuffs)
        if (info->userCreatedBuffs[i].newUnitID == id) { *custom = true; return info->userCreatedBuffs + i; }
    FOR_LOOP(i, info->num_originalBuffs)
        if (info->originalBuffs[i].originalUnitID == id) { *custom = false; return info->originalBuffs + i; }
    return NULL;
}

cstring_t G_MapBuffText(cstring_t category, cstring_t field) {
    uint32_t id, idx = sizeof(buff_text_fields) / sizeof(*buff_text_fields);
    if (!category || !field || strlen(category) != sizeof(id)) return NULL;
    memcpy(&id, category, sizeof(id));
    if (id == map_buff_asking) return NULL;

    FOR_LOOP(t, sizeof(buff_text_fields) / sizeof(*buff_text_fields))
        if (!strcasecmp(field, buff_text_fields[t].key)) { idx = t; break; }

    mapBuff_t *entry = FindMapBuff(id, false);
    if (entry) {
        cstring_t value = idx < sizeof(buff_text_fields) / sizeof(*buff_text_fields)
            ? BuffRecordText(entry->record, buff_text_fields[idx].mod_id, &entry->texts[idx]) : NULL;
        return value || !entry->custom || entry->base == id ? value : BuffBaseText(id, entry->base, field);
    }
    if (map_buff_count) return NULL;
    bool custom = false;
    unitData_t const *live = LiveMapBuffRecord(id, &custom);
    if (!live) return NULL;
    cstring_t value = idx < sizeof(buff_text_fields) / sizeof(*buff_text_fields)
        ? BuffRecordText(live, buff_text_fields[idx].mod_id, NULL) : NULL;
    return value || !custom || live->originalUnitID == id ? value : BuffBaseText(id, live->originalUnitID, field);
}
