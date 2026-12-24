/*
 * w3_melee.c - whether a map is a melee map as World Editor 1.29.2 decides it (w3_melee.h, docs/editor/melee.md).
 * The reasons are World Editor's own list (UI\WorldEditStrings.txt, WESTRING_NOTMELEE_*); what each looks at is read
 * off the 377 maps of a 1.29.2 install (maptool -melee): the 175 that carry war3map.w3i's melee flag hold none of
 * them, each of the 202 others several, custom triggers always among them. Every melee map's war3map.wtg is, byte
 * for byte, the triggers UI\TriggerData.txt's [DefaultTriggers] gives a new map.
 */
#include "games/warcraft-3/common/w3_melee.h"
#include "games/warcraft-3/common/w3_models.h"
#include "games/warcraft-3/common/w3_units.h"
#include "common/mapinfo.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define W3_WTG_MAGIC MAKEFOURCC('W', 'T', 'G', '!') // war3map.wtg's first four bytes
#define W3_WTG_ROC 4   // war3map.wtg version of Reign of Chaos
#define W3_WTG_TFT 7   // war3map.wtg version of The Frozen Throne: a comment flag per category and trigger, a count
                       // of nested functions per function
#define W3_WTG_KINDS 3 // function kinds of war3map.wtg: event 0, condition 1, action 2
#define W3_DATASET_W3I 25 // war3map.w3i format The Frozen Throne's game data set starts in
#define W3_DEF_KEY 40  // bytes; a [DefaultTriggers] key, "Trigger01Condition01" at its longest

cstring_t const w3_notmelee_keys[W3_NM_COUNT] = {
    [W3_NM_TRIGGERS] = "WESTRING_NOTMELEE_CUSTOMTRIGGERS",
    [W3_NM_PLAYERUNITS] = "WESTRING_NOTMELEE_PLAYERUNITS",
    [W3_NM_STARTLOCS] = "WESTRING_NOTMELEE_INVALIDSTARTLOCS",
    [W3_NM_FORCES] = "WESTRING_NOTMELEE_CUSTOMFORCES",
    [W3_NM_TECHTREE] = "WESTRING_NOTMELEE_CUSTOMTECHTREE",
    [W3_NM_UPGRADES] = "WESTRING_NOTMELEE_CUSTOMUPGRADES",
    [W3_NM_MINIMAP] = "WESTRING_NOTMELEE_HIDDENMINIMAP",
    [W3_NM_DARKMASK] = "WESTRING_NOTMELEE_NODARKMASK",
    [W3_NM_FIXEDSTART] = "WESTRING_NOTMELEE_FIXEDSTARTLOCS",
    [W3_NM_UNITS] = "WESTRING_NOTMELEE_CUSTOMUNITS",
    [W3_NM_ITEMS] = "WESTRING_NOTMELEE_CUSTOMITEMS",
    [W3_NM_DESTRUCTABLES] = "WESTRING_NOTMELEE_CUSTOMDESTRUCTABLES",
    [W3_NM_DOODADS] = "WESTRING_NOTMELEE_CUSTOMDOODADS",
    [W3_NM_ABILITIES] = "WESTRING_NOTMELEE_CUSTOMABILITIES",
    [W3_NM_BUFFS] = "WESTRING_NOTMELEE_CUSTOMBUFFDATA",
    [W3_NM_UPGRADEDATA] = "WESTRING_NOTMELEE_CUSTOMUPGRADEDATA",
    [W3_NM_MISC] = "WESTRING_NOTMELEE_CUSTOMMISCDATA",
    [W3_NM_SKIN] = "WESTRING_NOTMELEE_CUSTOMSKINDATA",
    [W3_NM_DATASET] = "WESTRING_NOTMELEE_GAMEDATASET",
};

/* The map files whose mere content is a reason: an object file holding an object, a text file holding anything. */
static struct { cstring_t name; w3NotMelee_t why; } const w3_melee_files[] = {
    { "war3map.w3u", W3_NM_UNITS },
    { "war3map.w3t", W3_NM_ITEMS },
    { "war3map.w3b", W3_NM_DESTRUCTABLES },
    { "war3map.w3d", W3_NM_DOODADS },
    { "war3map.w3a", W3_NM_ABILITIES },
    { "war3map.w3h", W3_NM_BUFFS },
    { "war3map.w3q", W3_NM_UPGRADEDATA },
    { "war3mapMisc.txt", W3_NM_MISC },
    { "war3mapSkin.txt", W3_NM_SKIN },
};

/* [DefaultTriggers]' function lists of one trigger, in war3map.wtg's kind order. */
static cstring_t const w3_def_kinds[W3_WTG_KINDS][2] = {
    { "Events", "Event" },
    { "Conditions", "Condition" },
    { "Actions", "Action" },
};

/* A cursor over war3map.wtg: reads past the end clear ok and give 0 or "". */
typedef struct {
    uint8_t const *at, *end;
    bool ok;
} w3Wtg_t;

static uint32_t W3_WtgInt(w3Wtg_t *c) {
    uint32_t v = 0;
    if (c->end - c->at < 4) return c->ok = false, 0;
    memcpy(&v, c->at, 4), c->at += 4;
    return v;
}

static cstring_t W3_WtgStr(w3Wtg_t *c) {
    uint8_t const *nul = memchr(c->at, 0, (size_t)(c->end - c->at));
    cstring_t const s = (cstring_t)c->at;
    if (!nul) return c->ok = false, "";
    c->at = nul + 1;
    return s;
}

/* A [DefaultTriggers] count: the key's number, 0 when the file has no such key. */
static uint32_t W3_DefCount(stbIniCache_t const *ini, cstring_t section, cstring_t key) {
    cstring_t const v = Stb_IniCacheFind(ini, section, key);
    return v ? (uint32_t)strtoul(v, NULL, 10) : 0;
}

bool W3_LoadDefaultTriggers(stbIniCache_t const *ini, w3DefTriggers_t *out) {
    char key[W3_DEF_KEY];
    memset(out, 0, sizeof(*out));
    if (!Stb_IniCacheFind(ini, "DefaultTriggers", "NumTriggers"))
        return fprintf(stderr, "w3_melee: UI\\TriggerData.txt has no [DefaultTriggers] NumTriggers\n"), false;
    out->categories = W3_DefCount(ini, "DefaultTriggerCategories", "NumCategories");
    out->num = W3_DefCount(ini, "DefaultTriggers", "NumTriggers");
    if (out->num > W3_DEF_TRIGGERS)
        return fprintf(stderr, "w3_melee: [DefaultTriggers] has %u triggers, over %u\n", out->num, W3_DEF_TRIGGERS), false;
    FOR_LOOP(t, out->num) {
        w3DefTrigger_t *trig = &out->triggers[t];
        snprintf(key, sizeof(key), "Trigger%02uCategory", t + 1);
        trig->category = W3_DefCount(ini, "DefaultTriggers", key) - 1;
        FOR_LOOP(k, W3_WTG_KINDS) {
            snprintf(key, sizeof(key), "Trigger%02u%s", t + 1, w3_def_kinds[k][0]);
            uint32_t const n = W3_DefCount(ini, "DefaultTriggers", key);
            FOR_LOOP(i, n) {
                snprintf(key, sizeof(key), "Trigger%02u%s%02u", t + 1, w3_def_kinds[k][1], i + 1);
                cstring_t const name = Stb_IniCacheFind(ini, "DefaultTriggers", key);
                if (!name || trig->num == W3_DEF_FUNCS || strlen(name) >= W3_DEF_NAME)
                    return fprintf(stderr, "w3_melee: [DefaultTriggers] %s is missing, too long or one too many\n", key), false;
                trig->funcs[trig->num].kind = k;
                snprintf(trig->funcs[trig->num++].name, W3_DEF_NAME, "%s", name);
            }
        }
    }
    return true;
}

/* The layout is the 1.29.2 maps' (403 bytes in the 43 Reign of Chaos melee maps, 447 in the 132 of The Frozen
 * Throne): the magic and version; the categories (id, name, 7: comment flag); the variables' version (1 and 2) and
 * count; the triggers (name, comment, 7: comment flag, enabled, custom text, initially off, run on initialization,
 * category id, the functions: kind, name, enabled, 7: nested count). A default function takes no parameter, as
 * 1.29.2's nine: TODO: one with parameters would need UI\TriggerData.txt's parameter lists, M6's. */
bool W3_IsDefaultWtg(uint8_t const *wtg, uint32_t size, w3DefTriggers_t const *def) {
    w3Wtg_t c = { wtg, wtg + size, true };
    bool ok = W3_WtgInt(&c) == (uint32_t)W3_WTG_MAGIC;
    uint32_t const ver = W3_WtgInt(&c);
    bool const tft = ver == W3_WTG_TFT;
    ok &= (tft || ver == W3_WTG_ROC) && W3_WtgInt(&c) == def->categories;
    FOR_LOOP(i, ok ? def->categories : 0) {
        ok &= W3_WtgInt(&c) == i;
        W3_WtgStr(&c);
        ok &= !tft || !W3_WtgInt(&c);
    }
    W3_WtgInt(&c); /* the variables' version */
    ok &= !W3_WtgInt(&c) && W3_WtgInt(&c) == def->num;
    FOR_LOOP(t, ok && c.ok ? def->num : 0) {
        w3DefTrigger_t const *trig = &def->triggers[t];
        W3_WtgStr(&c), W3_WtgStr(&c);
        ok &= !tft || !W3_WtgInt(&c);
        ok &= W3_WtgInt(&c) == 1 && !W3_WtgInt(&c) && !W3_WtgInt(&c) && !W3_WtgInt(&c);
        ok &= W3_WtgInt(&c) == trig->category && W3_WtgInt(&c) == trig->num;
        FOR_LOOP(f, ok && c.ok ? trig->num : 0) {
            ok &= W3_WtgInt(&c) == trig->funcs[f].kind;
            ok &= !strcmp(W3_WtgStr(&c), trig->funcs[f].name) && W3_WtgInt(&c) == 1;
            ok &= !tft || !W3_WtgInt(&c);
        }
    }
    return ok && c.ok && c.at == c.end;
}

/* Whether a file holds anything: a decoded object file an object, a decoded war3map.j a byte of the script as it is
 * now (the script window's empty one is no script), any other file a byte. */
static bool W3_MeleeHolds(w3MapFile_t const *file) {
    objFile_t const *obj = file->data;
    blobFile_t const *blob = file->data;
    if ((file->kind == W3F_J || file->kind == W3F_MISC || file->kind == W3F_SKIN) && blob) return ARRAY_COUNT(blob->bytes) > 0;
    bool const objects = file->kind >= W3F_W3U && file->kind <= W3F_W3Q && obj;
    return objects ? ARRAY_COUNT(obj->original) || ARRAY_COUNT(obj->custom) : ARRAY_COUNT(file->bytes) > 0;
}

uint32_t W3_NotMelee(w3MapDoc_t *doc, w3DefTriggers_t const *def) {
    w3MapFile_t const *fi = W3Map_Find(doc, "war3map.w3i"), *fu = W3Map_Find(doc, "war3mapUnits.doo");
    w3MapFile_t const *wtg = W3Map_Find(doc, "war3map.wtg");
    w3iFile_t const *w = fi ? fi->data : NULL;
    unitsFile_t const *units = fu ? fu->data : NULL;
    w3MapFile_t const *j = W3Map_Find(doc, "war3map.j");
    uint32_t why = 0, size = 0;
    uint8_t const *bytes = W3Map_Blob(wtg, &size); /* as the Trigger Editor's edits left them */
    if (!j) j = W3Map_Find(doc, "scripts\\war3map.j");
    /* Without war3map.wtg (a map New Map made, w3_newmap.c's TODO, or one whose triggers were taken out) the map's
     * triggers are the default ones until it has a script: TODO: M6 writes war3map.wtg and tells by it alone. */
    if (wtg ? def && !W3_IsDefaultWtg(bytes, size, def) : j && W3_MeleeHolds(j))
        why |= 1u << W3_NM_TRIGGERS;
    for (uint32_t i = 0; i < sizeof(w3_melee_files) / sizeof(*w3_melee_files); i++) {
        w3MapFile_t const *file = W3Map_Find(doc, w3_melee_files[i].name);
        if (file && W3_MeleeHolds(file)) why |= 1u << w3_melee_files[i].why;
    }
    if (!w) return why;
    uint32_t const neutral = W3_NeutralSlot(w);
    for (uint32_t i = 0; units && i < ARRAY_COUNT(units->units); i++)
        if (units->units[i].id != (uint32_t)W3_START_LOCATION && units->units[i].player < neutral) why |= 1u << W3_NM_PLAYERUNITS;
    FOR_EACH_ARRAY(w3iPlayer_t, p, w->playerList) if (p->flags & fixed_start_position) why |= 1u << W3_NM_FIXEDSTART;
    if (w->flags & use_custom_forces) why |= 1u << W3_NM_FORCES;
    if (w->flags & (use_custom_techtree | use_custom_abilities)) why |= 1u << W3_NM_TECHTREE;
    if (w->flags & use_custom_upgrades) why |= 1u << W3_NM_UPGRADES;
    if (w->flags & hide_minimap_in_preview_screens) why |= 1u << W3_NM_MINIMAP;
    if (!(w->flags & masked_area_are_partially_visible)) why |= 1u << W3_NM_DARKMASK;
    /* Format 18 has no game data set (the field is its loading screen number); 0 and -1 are the default. */
    if (w->format >= W3_DATASET_W3I && w->dataset && w->dataset != UINT32_MAX) why |= 1u << W3_NM_DATASET;
    return why;
}
