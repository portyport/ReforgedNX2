#include "hero_names.h"

/* One draw history per rawcode for the whole map. Equal text in two slots still gives two draws. */
typedef struct heroNames_s {
    struct heroNames_s *next;
    uint32_t type, slots, round, left;
    uint8_t used[];
} heroNames_t;

static heroNames_t *cycles;
#define BZ_MAX_NAME_SLOTS (1u << 20)  /* Bound map and save allocations alike. */
static uint32_t const values[] = { 1000, 900, 500, 400, 100, 90, 50, 40, 10, 9, 5, 4, 1 };
static cstring_t const digits[] = { "M", "CM", "D", "CD", "C", "XC", "L", "XL", "X", "IX", "V", "IV", "I" };

void G_ClearHeroNames(void) {
    while (cycles) {
        heroNames_t *old = cycles;
        cycles = old->next;
        gi.MemFree(old);
    }
}

static heroNames_t *name_cycle(uint32_t type, uint32_t slots) {
    FOR_EACH_LIST(heroNames_t, cycle, cycles)
        if (cycle->type == type) return cycle;
    heroNames_t *cycle = gi.MemAlloc(sizeof(*cycle) + slots);
    *cycle = MAKE(heroNames_t, .next = cycles, .type = type, .slots = slots);
    cycles = cycle;
    return cycle;
}

static cstring_t next_name(cstring_t *cursor, size_t *len) {
    while (**cursor) {
        cstring_t start = *cursor;
        cstring_t end = start + strcspn(start, ",");
        *cursor = *end ? end + 1 : end;
        while (start < end && isspace((unsigned char)*start)) start++;
        while (end > start && isspace((unsigned char)end[-1])) end--;
        if (end > start) {
            *len = end - start;
            return start;
        }
    }
    return NULL;
}

static cstring_t numbered_name(cstring_t start, size_t len, uint32_t round) {
    string_t token = gi.MemAlloc(len + 1);
    memcpy(token, start, len);
    token[len] = '\0';
    cstring_t base = G_LevelString(token);
    if (round == 1 || !base || !*base) {
        cstring_t result = base && *base ? G_InternAnimationName(base) : NULL;
        gi.MemFree(token);
        return result;
    }
    /* Below a thousand the longest Roman numeral has twelve characters (DCCCLXXXVIII). */
    string_t text = gi.MemAlloc(strlen(base) + round / 1000 + 14);
    string_t out = text;
    memcpy(out, base, strlen(base));
    out += strlen(base);
    *out++ = ' ';
    FOR_LOOP(i, sizeof(values) / sizeof(values[0])) {
        while (round >= values[i]) {
            for (cstring_t p = digits[i]; *p; p++) *out++ = *p;
            round -= values[i];
        }
    }
    *out = '\0';
    cstring_t result = G_InternAnimationName(text);
    gi.MemFree(text);
    gi.MemFree(token);
    return result;
}

cstring_t G_SelectHeroProperName(edict_t const *hero) {
    if (!hero || !hero->data.UnitProfile) return NULL;
    cstring_t names = G_LevelString(hero->data.UnitProfile->properNames);
    if (!names || !*names) return NULL;
    cstring_t cursor = names, start;
    uint32_t entries = 0;
    size_t len;
    while (next_name(&cursor, &len)) entries++;
    if (!entries) return NULL;
    int32_t count = hero->data.UnitData ? hero->data.UnitData->nameCount : 0;
    uint32_t slots = count > 0 ? (uint32_t)count : entries;
    if (slots > BZ_MAX_NAME_SLOTS) {
        fprintf(stderr, "Too many Hero name slots for %s: %u\n", GetClassName(hero->class_id), slots);
        return NULL;
    }
    /* Keep one RNG draw per spawn, including fixed campaign names. */
    uint32_t draw = G_Rand();
    if (slots == 1) {
        start = next_name(&names, &len);
        return numbered_name(start, len, 1);
    }
    heroNames_t *cycle = name_cycle(hero->class_id, slots);
    if (cycle->slots != slots) {
        fprintf(stderr, "Hero name list changed for %s\n", GetClassName(hero->class_id));
        return NULL;
    }
    if (!cycle->left) {
        memset(cycle->used, 0, slots);
        cycle->left = slots;
        cycle->round++;
    }
    uint32_t pick = draw % cycle->left;
    FOR_LOOP(i, slots) {
        if (cycle->used[i] || pick--) continue;
        cycle->used[i] = 1;
        cycle->left--;
        /* Hpal has 15 slots but only 14 strings, so its last slot repeats the first. */
        cursor = names;
        start = next_name(&cursor, &len);
        FOR_LOOP(j, i % entries) start = next_name(&cursor, &len);
        return numbered_name(start, len, cycle->round);
    }
    return NULL;
}

bool G_WriteHeroNames(FILE *f) {
    uint32_t count = 0;
    FOR_EACH_LIST(heroNames_t, cycle, cycles) count++;
    if (fwrite(&count, sizeof(count), 1, f) != 1) return false;
    FOR_EACH_LIST(heroNames_t, cycle, cycles) {
        uint32_t row[] = { cycle->type, cycle->slots, cycle->round };
        if (fwrite(row, sizeof(row), 1, f) != 1 || fwrite(cycle->used, 1, cycle->slots, f) != cycle->slots)
            return false;
    }
    return true;
}

bool G_ReadHeroNames(FILE *f) {
    uint32_t count;
    G_ClearHeroNames();
    if (fread(&count, sizeof(count), 1, f) != 1 || count > MAX_ENTITIES) return false;
    FOR_LOOP(i, count) {
        uint32_t row[3];
        if (fread(row, sizeof(row), 1, f) != 1 || !row[1] || row[1] > BZ_MAX_NAME_SLOTS || !row[2]) return false;
        heroNames_t *cycle = name_cycle(row[0], row[1]);
        if (cycle->round || fread(cycle->used, 1, cycle->slots, f) != cycle->slots) return false;
        cycle->round = row[2];
        FOR_LOOP(j, cycle->slots) {
            if (cycle->used[j] > 1) return false;
            if (!cycle->used[j]) cycle->left++;
        }
    }
    return true;
}
