/* Indexed WTS (TRIGSTR_) string lookup and self-validating CS_GENERAL entity-name cache (#2775).
 * G_CustomizeEntity resolves every hoverable unit's display name on every snapshot view (player + replay views).
 * Walking info->strings (thousands of WTS entries in custom maps) and scanning CS_GENERAL linearly cost ~10% of
 * server CPU in Footman Frenzy. Both caches are purely derived runtime accelerators with zero save/wire impact. */
#include <stdlib.h>

#include "../g_local.h"
#include "../hud/hover_label.h"
#include "../skills/s_shadowmeld.h"
#include "g_strings.h"

#define MAP_STRING_INDEX_MIN 8u // entries; smaller lists stay linear so stack-allocated test mapInfo_t skips caching
#define NAME_CACHE_SIZE 512u // slots; power of two >= 2 * CS_MAX_NAMES (256) for low load factor
#define NAME_CACHE_MASK (NAME_CACHE_SIZE - 1u)

_Static_assert((NAME_CACHE_SIZE & NAME_CACHE_MASK) == 0, "NAME_CACHE_SIZE must be a power of two");
_Static_assert(NAME_CACHE_SIZE >= CS_MAX_NAMES * 2, "NAME_CACHE_SIZE must stay under 50% load");

typedef struct {
    uint32_t id;
    cstring_t text;
    bool used;
} mapStringSlot_t;

static struct {
    mapInfo_t const *info;
    mapTrigStr_t const *head;
    uint32_t head_id;
    mapTrigStr_t const *head_next;
    mapStringSlot_t *slots;
    uint32_t mask;
} map_string_cache;

/* Packed 1-based CS_GENERAL indices keyed by FNV-1a of the text.
 * Every hit verifies against gi.GetConfigstring so map reloads or test resets never read stale indices. */
static uint16_t name_cs_cache[NAME_CACHE_SIZE];

static inline uint32_t hash_u32(uint32_t x) {
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    return x ^ (x >> 16);
}

static uint32_t hash_entity_name(cstring_t name) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; name[i]; i++)
        h = (h ^ (uint8_t)name[i]) * 16777619u;
    return h;
}

void G_ResetStringCaches(void) {
    free(map_string_cache.slots);
    memset(&map_string_cache, 0, sizeof(map_string_cache));
    memset(name_cs_cache, 0, sizeof(name_cs_cache));
    S_ResetShadowMeldCache();
    UI_ResetHoverLabels();
}

static bool map_string_cache_matches(mapInfo_t const *info) {
    return map_string_cache.slots && map_string_cache.info == info &&
        map_string_cache.head == info->strings && info->strings &&
        info->strings->id == map_string_cache.head_id &&
        info->strings->next == map_string_cache.head_next;
}

static bool map_string_build_cache(mapInfo_t const *info) {
    uint32_t count = 0;
    FOR_EACH_LIST(mapTrigStr_t, s, info->strings) count++;
    if (count <= MAP_STRING_INDEX_MIN) return false;
    uint32_t cap = 32;
    while (cap < count * 2u) cap <<= 1;
    mapStringSlot_t *slots = calloc(cap, sizeof(*slots));
    if (!slots) return false;
    uint32_t const mask = cap - 1u;
    FOR_EACH_LIST(mapTrigStr_t, s, info->strings) {
        uint32_t pos = hash_u32(s->id) & mask;
        while (slots[pos].used) {
            if (slots[pos].id == s->id) goto next_entry; /* keep first occurrence, matching linear scan */
            pos = (pos + 1u) & mask;
        }
        slots[pos] = (mapStringSlot_t){ .id = s->id, .text = s->text, .used = true };
    next_entry:;
    }
    free(map_string_cache.slots);
    map_string_cache.info = info;
    map_string_cache.head = info->strings;
    map_string_cache.head_id = info->strings->id;
    map_string_cache.head_next = info->strings->next;
    map_string_cache.slots = slots;
    map_string_cache.mask = mask;
    return true;
}

static bool parse_trigstr_id(cstring_t name, uint32_t *out) {
    if (!name || name[0] != 'T' || strncmp(name, "TRIGSTR_", 8)) return false;
    cstring_t p = name + 8;
    if (*p >= '0' && *p <= '9') {
        uint64_t val = 0;
        while (*p >= '0' && *p <= '9') {
            val = val * 10u + (uint32_t)(*p++ - '0');
            if (val > UINT32_MAX) break;
        }
        if (*p == '\0' && val <= UINT32_MAX) { *out = (uint32_t)val; return true; }
    }
    unsigned int string_id = 0;
    char trailing;
    if (sscanf(name, "TRIGSTR_%u%c", &string_id, &trailing) != 1) return false;
    *out = (uint32_t)string_id;
    return true;
}

/* Loading metadata resolves WTS before the gameplay level exists; gameplay uses the same lookup. */
cstring_t G_MapString(mapInfo_t const *info, cstring_t name) {
    uint32_t string_id = 0;
    if (!info || !info->strings || !parse_trigstr_id(name, &string_id)) return name;
    if (map_string_cache_matches(info) || map_string_build_cache(info)) {
        uint32_t pos = hash_u32(string_id) & map_string_cache.mask;
        while (map_string_cache.slots[pos].used) {
            if (map_string_cache.slots[pos].id == string_id) return map_string_cache.slots[pos].text;
            pos = (pos + 1u) & map_string_cache.mask;
        }
        return name;
    }
    FOR_EACH_LIST(mapTrigStr_t, trigstr, info->strings)
        if (trigstr->id == string_id) return trigstr->text;
    return name;
}

cstring_t G_LevelString(cstring_t name) { return G_MapString(level.mapinfo, name); }

static bool name_cs_slot_matches(uint16_t packed, cstring_t name) {
    if (!packed || packed > CS_MAX_NAMES) return false;
    uint32_t const flat = (uint32_t)packed - 1u;
    cstring_t cs = gi.GetConfigstring(CS_GENERAL + flat / ENT_NAMES_PER_CS);
    if (!cs) return false;
    cstring_t entry = cs + (flat % ENT_NAMES_PER_CS) * ENT_NAME_SLOT_SIZE;
    return !entity_name_slot_empty(entry) && entity_name_slot_equals(entry, name);
}

static void name_cs_cache_store(uint32_t hash, cstring_t name, uint16_t packed) {
    uint32_t pos = hash & NAME_CACHE_MASK;
    FOR_LOOP(probe, NAME_CACHE_SIZE) {
        uint16_t const cur = name_cs_cache[pos];
        if (!cur || cur == packed || name_cs_slot_matches(cur, name)) {
            name_cs_cache[pos] = packed;
            return;
        }
        pos = (pos + 1u) & NAME_CACHE_MASK;
    }
    /* Table saturated with stale entries after configstring clears: reset and record the live entry. */
    memset(name_cs_cache, 0, sizeof(name_cs_cache));
    S_ResetShadowMeldCache();
    name_cs_cache[hash & NAME_CACHE_MASK] = packed;
}

/* The first free run of count slots in one pool string, ENT_NAMES_PER_CS if there is none. */
static uint32_t name_cs_free_run(cstring_t cs, uint32_t count) {
    uint32_t run = 0;
    FOR_LOOP(sub, ENT_NAMES_PER_CS) {
        run = !cs || !*cs || entity_name_slot_free(cs, sub) ? run + 1 : 0;
        if (run == count) return sub + 1 - count;
    }
    return ENT_NAMES_PER_CS;
}

/* Look up or register a display name or hover label in the packed CS_GENERAL configstring pool.
 * Each configstring stores ENT_NAMES_PER_CS slots of ENT_NAME_SLOT_SIZE bytes; a longer text takes consecutive slots of
 * one string. It was cut after 31 bytes, wherever an UTF-8 character ended.
 * Returns a 1-based packed index (0 = not found / pool full). */
uint16_t G_NameConfigstring(cstring_t name) {
    char buf[ENT_NAME_SLOT_SIZE * ENT_NAMES_PER_CS], whole[ENT_NAME_SLOT_SIZE * ENT_NAMES_PER_CS];
    if (!name || !*name) return 0;
    if (strlen(name) >= sizeof(whole)) {
        size_t end = sizeof(whole) - 1;
        while (end && ((uint8_t)name[end] & 0xc0) == 0x80) end--; /* back to the start of a UTF-8 character */
        memcpy(whole, name, end), whole[end] = '\0';
        name = whole;
    }
    uint32_t const hash = hash_entity_name(name);
    uint32_t pos = hash & NAME_CACHE_MASK;
    FOR_LOOP(probe, NAME_CACHE_SIZE) {
        uint16_t const cur = name_cs_cache[pos];
        if (!cur) break;
        if (name_cs_slot_matches(cur, name)) return cur;
        pos = (pos + 1u) & NAME_CACHE_MASK;
    }
    uint32_t const count = entity_name_slot_count(name);
    uint32_t free_at = CS_MAX_NAMES;
    FOR_LOOP(slot, CS_MAX_NAMES / ENT_NAMES_PER_CS) {
        cstring_t const cs = gi.GetConfigstring(CS_GENERAL + slot);
        if (free_at == CS_MAX_NAMES) {
            uint32_t const sub = name_cs_free_run(cs, count);
            if (sub < ENT_NAMES_PER_CS) free_at = slot * ENT_NAMES_PER_CS + sub;
        }
        if (!cs || !*cs) continue;
        FOR_LOOP(sub, ENT_NAMES_PER_CS) {
            cstring_t const entry = cs + sub * ENT_NAME_SLOT_SIZE;
            if (entity_name_slot_empty(entry) || !entity_name_slot_equals(entry, name)) continue;
            uint16_t const packed = (uint16_t)(slot * ENT_NAMES_PER_CS + sub + 1u);
            name_cs_cache_store(hash, name, packed);
            return packed;
        }
    }
    if (free_at == CS_MAX_NAMES) {
        fprintf(stderr, "G_NameConfigstring: pool full for \"%s\"\n", name);
        return 0;
    }
    entity_name_pool_prepare(buf, gi.GetConfigstring(CS_GENERAL + free_at / ENT_NAMES_PER_CS));
    entity_name_slot_store(buf, free_at % ENT_NAMES_PER_CS, name);
    gi.configstring(CS_GENERAL + free_at / ENT_NAMES_PER_CS, buf);
    name_cs_cache_store(hash, name, (uint16_t)(free_at + 1u));
    return (uint16_t)(free_at + 1u);
}
