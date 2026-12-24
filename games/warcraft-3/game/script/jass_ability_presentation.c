#include "g_local.h"
#include "script/jass_ability_presentation.h"

typedef struct abilityTextOverride_s {
    struct abilityTextOverride_s *next;
    uint32_t code;
    int32_t rank;
    abilityTextField_t field;
    string_t text;
} abilityTextOverride_t;

typedef struct abilityPositionOverride_s {
    struct abilityPositionOverride_s *next;
    uint32_t code;
    int8_t values[4];
} abilityPositionOverride_t;

static abilityTextOverride_t *ability_text_overrides;
static abilityPositionOverride_t *ability_position_overrides;

cstring_t G_AbilityTextKey(abilityTextField_t field) {
    static cstring_t const keys[] = {
        [ABILITY_TIP] = STR_TIP,
        [ABILITY_EXTENDED_TIP] = STR_UBERTIP,
        [ABILITY_ACTIVE_TIP] = STR_UNTIP,
        [ABILITY_ACTIVE_EXTENDED_TIP] = STR_UNUBERTIP,
        [ABILITY_RESEARCH_TIP] = "Researchtip",
        [ABILITY_RESEARCH_EXTENDED_TIP] = "Researchubertip",
        [ABILITY_ICON] = STR_ART,
        [ABILITY_ACTIVE_ICON] = STR_UNART,
    };
    return keys[field];
}

static int32_t AbilityTextRanks(uint32_t code, abilityTextField_t field) {
    if (field == ABILITY_TIP || field == ABILITY_EXTENDED_TIP) return G_AbilityData(code)->levels;
    /* Research and activated setters replace existing entries in their own profile list. */
    return (int32_t)G_StringLevelCount(FindConfigValue(GetClassName(code), G_AbilityTextKey(field)));
}

static abilityTextOverride_t *FindAbilityTextOverride(uint32_t code, int32_t rank, abilityTextField_t field) {
    for (abilityTextOverride_t *entry = ability_text_overrides; entry; entry = entry->next) {
        if (entry->code == code && entry->rank == rank && entry->field == field) return entry;
    }
    return NULL;
}

cstring_t G_AbilityTextOverride(uint32_t code, int32_t rank, abilityTextField_t field) {
    if (!ability_text_overrides) return NULL;
    if (field < ABILITY_ICON) {
        int32_t const ranks = AbilityTextRanks(code, field);
        if (rank < 1 || rank > ranks) rank = ranks;
    }
    abilityTextOverride_t const *entry = FindAbilityTextOverride(code, rank, field);
    return entry ? entry->text : NULL;
}

void G_SetAbilityTextOverride(uint32_t code, int32_t rank, abilityTextField_t field, cstring_t text) {
    if (!*text || (field < ABILITY_ICON && (rank < 1 || rank > AbilityTextRanks(code, field)))) return;
    abilityTextOverride_t *entry = FindAbilityTextOverride(code, rank, field);
    if (!entry) {
        entry = gi.MemAlloc(sizeof(*entry));
        *entry = MAKE(abilityTextOverride_t, .next = ability_text_overrides, .code = code, .rank = rank, .field = field);
        ability_text_overrides = entry;
    }
    string_t const old = entry->text;
    if (old && !strcmp(old, text)) return;
    size_t const size = strlen(text) + 1;
    entry->text = gi.MemAlloc(size);
    memcpy(entry->text, text, size);
    if (old) gi.MemFree(old);
    /* Ordinary tooltip writes have a live display path. Button art, position and the alternate
     * cards pick up their edits when that card is next built. */
    if (field == ABILITY_TIP || field == ABILITY_EXTENDED_TIP) {
        FOR_LOOP(i, game.max_clients) game.clients[i].commands_dirty = true;
    }
}

static abilityPositionOverride_t *FindAbilityPositionOverride(uint32_t code) {
    for (abilityPositionOverride_t *entry = ability_position_overrides; entry; entry = entry->next) {
        if (entry->code == code) return entry;
    }
    return NULL;
}

int32_t G_AbilityPositionOverride(uint32_t code, abilityPositionField_t field) {
    abilityPositionOverride_t const *entry = FindAbilityPositionOverride(code);
    return entry ? entry->values[field] : -1;
}

void G_SetAbilityPositionOverride(uint32_t code, abilityPositionField_t field, int32_t value) {
    int32_t const limit = field == ABILITY_POS_X || field == ABILITY_ACTIVE_POS_X ? 4 : 3;
    if (value < 0 || value >= limit) return;
    abilityPositionOverride_t *entry = FindAbilityPositionOverride(code);
    if (!entry) {
        entry = gi.MemAlloc(sizeof(*entry));
        *entry = MAKE(abilityPositionOverride_t, .next = ability_position_overrides, .code = code,
                      .values = {-1, -1, -1, -1});
        ability_position_overrides = entry;
    }
    if (entry->values[field] == value) return;
    entry->values[field] = (int8_t)value;
}

void G_ClearAbilityPresentationOverrides(void) {
    while (ability_text_overrides) {
        abilityTextOverride_t *entry = ability_text_overrides;
        ability_text_overrides = entry->next;
        gi.MemFree(entry->text);
        gi.MemFree(entry);
    }
    while (ability_position_overrides) {
        abilityPositionOverride_t *entry = ability_position_overrides;
        ability_position_overrides = entry->next;
        gi.MemFree(entry);
    }
}
