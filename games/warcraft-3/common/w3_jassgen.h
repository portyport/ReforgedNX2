#ifndef W3_JASSGEN_H
#define W3_JASSGEN_H

#include "games/warcraft-3/common/w3_jassdata.h"
#include "games/warcraft-3/common/w3_triggers.h"
#include "common/stb_slk.h"

/* The parts of war3map.j World Editor 1.29.2 writes from the map's own files on every save (docs/editor/map-script.md):
 * from war3map.w3i config, InitCustomPlayerSlots, InitCustomTeams, InitAllyPriorities, the Upgrades and TechTree
 * sections and main; from war3map.w3r, w3c and w3s the Regions, Cameras and Sounds sections and their globals; from
 * war3mapUnits.doo and war3map.doo the Unit Item Tables, Unit Creation, Items and Destructable Objects sections.
 * W3_JassRewrite puts them into a script in World Editor's text form and leaves every other byte as it was; a part the
 * script holds in another form (written by hand or optimised) is left alone and reported. W3_JassWhole writes the
 * script of a map that has none (w3_jassgen_whole.c). Shared by the editor (ed_props.c, ed_mapscript.c) and maptool
 * -jassgen, which measures each part against the 1.29.2 maps' own scripts. */

typedef enum {
    JG_CONFIG,    /* function config */
    JG_SLOTS,     /* function InitCustomPlayerSlots */
    JG_TEAMS,     /* function InitCustomTeams */
    JG_ALLYPRI,   /* function InitAllyPriorities */
    JG_UPGRADES,  /* the Upgrades section: InitUpgrades_PlayerN and InitUpgrades */
    JG_TECHTREE,  /* the TechTree section: InitTechTree_PlayerN and InitTechTree */
    JG_MAIN,      /* main: camera bounds, lights, fog, water, weather, sounds, music, and its calls of the sections'
                   * functions */
    JG_GLOBALS,   /* the globals World Editor declares: regions, cameras, sounds, and the triggers, units and
                   * destructables the map's triggers name; the random groups' arrays */
    JG_DROPS,     /* the Unit Item Tables section: UnitNNNNNN_DropItems of each unit with item sets of its own */
    JG_SOUNDS,    /* the Sounds section: InitSounds */
    JG_DESTS,     /* the Destructable Objects section: CreateAllDestructables */
    JG_ITEMS,     /* the Items section: CreateAllItems */
    JG_UNITS,     /* the Unit Creation section: a function per owner for buildings and for units, CreateAllUnits */
    JG_REGIONS,   /* the Regions section: CreateRegions */
    JG_CAMERAS,   /* the Cameras section: CreateCameras */
    JG_GROUPS,    /* the Random Groups section: InitRandomGroups, a row of each of war3map.w3i's unit tables */
    JG_TABLES,    /* the Map Item Tables section: ItemTableNNNNNN_DropItems of each of war3map.w3i's item tables */
    JG_COUNT
} w3JassPart_t;

/* What main's environment lines take from UI\WorldEditData.txt by the map's tileset letter ([TerrainLights] and
 * [UnitLights] by its light environment when it has one, [DayAmbience], [NightAmbience], [SoundEnvironment]). The
 * strings belong to the cache W3_JassEnv read them from. */
typedef struct {
    cstring_t terrainLight, unitLight, day, night, sound;
} w3JassEnv_t;

/* What the map's triggers hold of the generated parts, which World Editor reads from war3map.wtg and a rewrite reads
 * from the script itself (W3_JassRefs): the globals' lines of the triggers, units and destructables they name, and
 * whether a trigger runs at map initialization, for main's RunInitializationTriggers call. The text is the caller's. */
typedef struct {
    char const *globals;
    uint32_t len;
    bool runinit;
} w3JassRefs_t;

/* What a rewrite reads: the map's properties and terrain (camera bounds, weather area), its environment, its regions,
 * cameras, sounds and placements (each may be NULL: none), its strings for the header comment, what its triggers
 * name, and what the data says of an id: whether a tech list id is an ability (AbilityData.slk or the map's
 * war3map.w3a: World Editor writes an ability unavailable with SetPlayerAbilityAvailable, a unit with
 * SetPlayerTechMaxAllowed), and what a placement is, what a unit can do and what a sound file holds (data, NULL only
 * for a map without regions, cameras, sounds and placements). */
typedef struct {
    w3iFile_t const *w3i;
    w3eFile_t const *w3e;
    w3JassEnv_t env;
    bool (*ability)(uint32_t id);
    w3rFile_t const *w3r;
    w3cFile_t const *w3c;
    w3sFile_t const *w3s;
    unitsFile_t const *units;
    dooFile_t const *doo;
    wtsFile_t const *wts;
    w3JassRefs_t refs;
    w3JassData_t *data;
} w3JassIn_t;

/* A growing text: what a part generates or a rewrite produces. */
typedef struct {
    char *text;
    uint32_t len, cap;
} w3Text_t;

/* What W3_JassRewrite did, a bit per part: rewritten (its text changed), kept (already World Editor's text), or left
 * alone because the script holds it in another form. */
typedef struct {
    uint32_t changed, foreign;
} w3JassResult_t;

/* What a whole script takes besides the parts' inputs: the header comment's texts (the map's name and author as
 * war3map.wts holds them, the date as World Editor writes it, "Fri May 09 11:39:44 2003"), the map's triggers and
 * UI\TriggerData.txt, which names an action's function. All the caller's. */
typedef struct {
    cstring_t name, author, date;
    w3Triggers_t const *triggers;
    stbIniCache_t const *trigdata;
} w3JassWhole_t;

extern cstring_t const w3_jass_parts[JG_COUNT]; /* the parts' names for logs and maptool -script */

/* main's environment strings for a map from UI\WorldEditData.txt; a tileset the data lacks leaves its strings NULL,
 * logged (World Editor's note: "it will use the hard-coded default (Lordaeron)"). */
void W3_JassEnv(stbIniCache_t const *wedata, w3iFile_t const *w3i, w3JassEnv_t *env);
/* What a script's triggers name, read from the script's own globals and main (w3JassRefs_t). */
void W3_JassRefs(char const *script, uint32_t size, w3JassRefs_t *refs);
/* One part in World Editor's text form, lines ended by eol. */
void W3_JassPart(w3JassIn_t const *in, w3JassPart_t part, cstring_t eol, w3Text_t *out);
/* The part as the script holds it, its text in [*start, *end); false when the script has none. */
bool W3_JassFind(char const *script, uint32_t size, w3JassPart_t part, uint32_t *start, uint32_t *end);
/* A new script with every part World Editor writes from war3map.w3i in its text form (out->text, freed by the
 * caller); parts in another form are left as they are and logged. */
w3JassResult_t W3_JassRewrite(w3JassIn_t const *in, char const *script, uint32_t size, w3Text_t *out);
/* The whole script of a map that has none, as World Editor writes it (w3_jassgen_whole.c): the header comment, the
 * globals, every part in its section and the Triggers section from w's triggers. Appended to out. */
void W3_JassWhole(w3JassIn_t const *in, w3JassWhole_t const *w, cstring_t eol, w3Text_t *out);
/* What World Editor writes from war3map.wtg and war3map.wct (w3_jassgen_trig.c, docs/editor/triggers.md), a piece
 * each; JT_REFS is no text of the script's but the gg_trg_ globals a whole script's generated globals hold. */
typedef enum {
    JT_VARS,        /* the globals block's "// User-defined" lines: the variables */
    JT_INITGLOBALS, /* function InitGlobals: the variables' values */
    JT_CODE,        /* the Custom Script Code section: the map's own code */
    JT_INIT,        /* function InitCustomTriggers */
    JT_RUNINIT,     /* function RunInitializationTriggers, when a trigger runs at map initialization */
    JT_REFS,
    JT_COUNT
} w3JassTrig_t;

/* One piece appended to out; of JT_REFS, whether a trigger runs at map initialization. */
bool W3_JassTrigPart(w3JassWhole_t const *w, w3JassTrig_t part, cstring_t eol, w3Text_t *out);
/* One trigger's section: a custom-text trigger's text as it stands, else its functions. Nothing for a comment or a
 * disabled trigger, which World Editor leaves out of the script. */
void W3_JassTrigger(w3JassWhole_t const *w, wtgTrigger_t const *g, cstring_t eol, w3Text_t *out);
/* Whether the generator has a form for every trigger of t; false with the first thing it has none for in why: such a
 * map gets no whole script. */
bool W3_JassTriggersFit(w3Triggers_t const *t, stbIniCache_t const *trigdata, char *why, size_t size);
void W3_TextFree(w3Text_t *t);

#endif
