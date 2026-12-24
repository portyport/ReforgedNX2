/*
 * g_custom_keys.c — CustomKeys.txt: the player's own hotkeys, button positions and tips
 * (docs/games/warcraft-3/custom-keys.md).
 *
 * 1.29.2 reads Documents\Warcraft III\CustomKeyBindings\CustomKeys.txt when the Gameplay option Custom Keyboard
 * Shortcuts is on: [rawcode] sections of units, abilities, upgrades and the Cmd* commands set eleven profile keys,
 * and a map's own edit of a key still wins, field by field. Each machine read its own file, so here, where the
 * host's game authors every card, each client sends its player's file before begin (CL_GameUserText, clc_user_text)
 * and the game keeps one set per player, forgotten at each map load. FindConfigValue asks the set of the player the
 * HUD is written for after the map's edits and before the profile files; a unit's button asks G_CustomKeyUnitText.
 */
#include "g_local.h"
#include "hud/hud_local.h"

#define CUSTOM_KEYS_ESCAPE "512" // CustomKeyInfo.txt's key code for Esc, which every Cancel button already answers

/* What a key's value is checked as before it is kept. */
typedef enum {
    CUSTOM_KEY_HOTKEY, /* one character, or a comma list of one per level; 512 is Esc */
    CUSTOM_KEY_POS,    /* x,y with x 0..3 and y 0..2 */
    CUSTOM_KEY_TIP,    /* any text */
    CUSTOM_KEY_FLAG,   /* 0 or 1 */
} customKeyKind_t;

/* The keys CustomKeyInfo.txt lists; the profile files spell some with another case (UnButtonpos), and lookups ignore
 * case. */
typedef struct {
    cstring_t key;
    customKeyKind_t kind;
} customKeyField_t;

/* One read of a file: the kept lines as text for Stb_IniCacheLoadBuffer, the section being written and whether the
 * data knows it. */
typedef struct {
    char *out;
    size_t at, size;
    char section[64];
    bool known;
    uint32_t kept;
} customKeysRead_t;

static customKeyField_t const custom_key_fields[] = {
    { "Hotkey", CUSTOM_KEY_HOTKEY },
    { "Unhotkey", CUSTOM_KEY_HOTKEY },
    { "Researchhotkey", CUSTOM_KEY_HOTKEY },
    { "Buttonpos", CUSTOM_KEY_POS },
    { "Unbuttonpos", CUSTOM_KEY_POS },
    { "Researchbuttonpos", CUSTOM_KEY_POS },
    { "Tip", CUSTOM_KEY_TIP },
    { "Untip", CUSTOM_KEY_TIP },
    { "Researchtip", CUSTOM_KEY_TIP },
    { "Revivetip", CUSTOM_KEY_TIP },
    { "Awakentip", CUSTOM_KEY_TIP },
    { "QuickCast", CUSTOM_KEY_FLAG }, /* beyond 1.29.2: the Hotkeys page's per-ability Quick Cast (g_quick_cast.c) */
};

/* One player's CustomKeys.txt, as its client sent it before begin (G_ClientUserText); forgotten at each map load, so
 * the option and the file take effect at the next map, as in 1.29.2. */
typedef struct {
    stbIniCache_t keys; /* the kept lines; empty for a file with none */
    bool on;            /* the player's Custom Keyboard Shortcuts option: its client sent a text, "" without a file */
} customKeys_t;

static customKeys_t custom_keys[MAX_PLAYERS];

static customKeyField_t const *CustomKeyField(cstring_t key) {
    FOR_LOOP(i, sizeof(custom_key_fields) / sizeof(*custom_key_fields))
        if (!strcasecmp(custom_key_fields[i].key, key)) return &custom_key_fields[i];
    return NULL;
}

/* Why a value cannot be kept, NULL when it can. A hotkey list's elements are each one character: a longer one is a
 * key code, and a command button carries a character; Esc (512) is already every Cancel button's. */
static cstring_t CustomKeyProblem(customKeyField_t const *field, cstring_t value) {
    int x, y, end = 0;
    if (field->kind == CUSTOM_KEY_POS)
        return sscanf(value, "%d,%d%n", &x, &y, &end) == 2 && !value[end] && x >= 0 && x < COMMAND_CARD_COLUMNS &&
               y >= 0 && y < COMMAND_CARD_ROWS ? NULL : "is no x,y on the 4 by 3 card";
    if (field->kind == CUSTOM_KEY_FLAG) return strcmp(value, "0") && strcmp(value, "1") ? "is neither 0 nor 1" : NULL;
    if (field->kind != CUSTOM_KEY_HOTKEY || !strcmp(value, CUSTOM_KEYS_ESCAPE)) return NULL;
    for (cstring_t p = value; *p; p++)
        if (*p != ',' && p[1] && p[1] != ',') return "is a key code a command button cannot carry";
    return NULL;
}

static void CustomKeysWrite(customKeysRead_t *read, cstring_t format, cstring_t a, cstring_t b) {
    int const wrote = snprintf(read->out + read->at, read->size - read->at, format, a, b);
    if (wrote > 0 && (size_t)wrote < read->size - read->at) read->at += (size_t)wrote;
}

/* One key = value line of the file: kept with its section, or logged and dropped. */
static void CustomKeysVisit(cstring_t section, cstring_t key, cstring_t value, void *context) {
    customKeysRead_t *read = context;
    customKeyField_t const *field = CustomKeyField(key);
    cstring_t problem;
    if (strcmp(read->section, section)) {
        snprintf(read->section, sizeof(read->section), "%s", section);
        if (!(read->known = G_ProfileKnows(section)))
            fprintf(stderr, "CustomKeys.txt: [%s] names no unit, ability, upgrade or command; its keys are ignored\n", section);
        else CustomKeysWrite(read, "[%s]%s\n", section, "");
    }
    if (!read->known) return;
    problem = field ? CustomKeyProblem(field, value) : "is no key CustomKeys.txt sets";
    if (problem) {
        fprintf(stderr, "CustomKeys.txt: [%s] %s=%s %s; ignored\n", section, key, value, problem);
        return;
    }
    CustomKeysWrite(read, "%s=%s\n", key, field->kind == CUSTOM_KEY_HOTKEY && !strcmp(value, CUSTOM_KEYS_ESCAPE) ? "" : value);
    read->kept++;
}

/* A player's file in place of the last one (NULL forgets it and turns the option off): the lines naming a known
 * object and key with a value the card can use are kept, the rest logged. Returns how many lines are kept. */
uint32_t G_SetCustomKeys(uint32_t player, cstring_t text) {
    stbIniCache_t raw = { 0 };
    customKeysRead_t read = { .size = text ? 2 * strlen(text) + 64 : 0 };
    customKeys_t *ck = player < MAX_PLAYERS ? &custom_keys[player] : NULL;
    if (!ck) return 0;
    Stb_IniCacheFree(&ck->keys);
    if (!(ck->on = text != NULL) || !Stb_IniCacheLoadBuffer(&raw, text)) return 0;
    if (!(read.out = malloc(read.size))) {
        fprintf(stderr, "CustomKeys.txt: out of memory for %u bytes\n", (unsigned)read.size);
        Stb_IniCacheFree(&raw);
        return 0;
    }
    read.out[0] = '\0';
    Stb_IniCacheVisit(&raw, CustomKeysVisit, &read);
    Stb_IniCacheFree(&raw);
    if (read.kept) Stb_IniCacheLoadBuffer(&ck->keys, read.out);
    free(read.out);
    return read.kept;
}

/* At each map load, after the map's objects are known, and at shutdown: every client sends its file again. */
void G_ResetCustomKeys(void) {
    FOR_LOOP(i, MAX_PLAYERS) G_SetCustomKeys(i, NULL);
}

/* The game export: the text a player's client sent before begin, its CustomKeys.txt ("" with the option on and no
 * file); a client whose option is off sends none. */
void G_ClientUserText(edict_t *ent, cstring_t text) {
    if (!ent || !ent->client || !text) return;
    fprintf(stderr, "CustomKeys.txt: player %u, %u keys\n", (unsigned)ent->client->ps.number,
            G_SetCustomKeys(ent->client->ps.number, text));
}

/* A player's value of a key, whoever asks. */
cstring_t G_CustomKeyValue(uint32_t player, cstring_t section, cstring_t key) {
    customKeys_t const *ck = player < MAX_PLAYERS ? &custom_keys[player] : NULL;
    return ck && ck->keys.source && CustomKeyField(key) ? Stb_IniCacheFind(&ck->keys, section, key) : NULL;
}

/* Whether a client's player had the option on when it began this map (the in-game Options' read-only row shows it). */
bool G_CustomKeysOn(gameClient_t const *client) {
    return client && client->ps.number < MAX_PLAYERS && custom_keys[client->ps.number].on;
}

/* The value for the player the HUD is written for; NULL outside HUD writing. */
cstring_t G_CustomKeyText(cstring_t section, cstring_t key) {
    return G_CustomKeysOn(ui_current_client) ? G_CustomKeyValue(ui_current_client->ps.number, section, key) : NULL;
}

/* Whether the map edits a unit's field: its own record, else a custom unit's base's (whose edits it inherits). */
static bool CustomKeysMapEditsUnit(uint32_t id, uint32_t field) {
    mapInfo_t const *info = level.mapinfo;
    FOR_LOOP(depth, 2) {
        unitData_t const *record = NULL;
        FOR_LOOP(i, info ? info->num_userCreatedUnits : 0)
            if (info->userCreatedUnits[i].newUnitID == id) record = info->userCreatedUnits + i;
        FOR_LOOP(i, info && !record ? info->num_originalUnits : 0)
            if (info->originalUnits[i].originalUnitID == id) record = info->originalUnits + i;
        if (!record) return false;
        if (G_MapObjectMod(record, field, -1)) return true;
        if (!record->newUnitID) return false;
        id = record->originalUnitID;
    }
    return false;
}

/* A unit button's key (Hotkey, Tip, Revivetip, Awakentip; Buttonpos one coordinate at a time) from the file, unless
 * the map edits map_field: the unit's profile already holds the map's edits over the data, and measured in 1.29.2 a
 * map's ubpx with the file's Buttonpos puts the button at the map's x and the file's y. */
cstring_t G_CustomKeyUnitText(uint32_t unit, cstring_t key, uint32_t map_field) {
    char section[5] = { 0 };
    memcpy(section, &unit, 4);
    return !CustomKeysMapEditsUnit(unit, map_field) ? G_CustomKeyText(section, key) : NULL;
}
