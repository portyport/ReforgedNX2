#ifndef W3_MELEE_H
#define W3_MELEE_H

#include "games/warcraft-3/common/w3_mapdoc.h"
#include "common/stb_slk.h"

/* Whether a map is a melee map as World Editor 1.29.2 decides it (docs/editor/melee.md): war3map.w3i's melee flag
 * (melee_map, 0x4) is set while none of the reasons UI\WorldEditStrings.txt lists under "Melee condition failures"
 * holds. W3_NotMelee says which hold; maptool -melee measures it against the flag of every map of the install. Shared
 * by the editor (ed_melee.c), which keeps the flag with every edit, and maptool. */

/* The reasons, in the strings' order: WESTRING_NOTMELEE_<key> is what World Editor says for each. */
typedef enum {
    W3_NM_TRIGGERS,      /* war3map.wtg is not the default triggers; without one, the map has a script of its own */
    W3_NM_PLAYERUNITS,   /* war3mapUnits.doo places something a player owns that is no start location */
    W3_NM_STARTLOCS,     /* TODO: a start location placed where World Editor does not allow one; never set */
    W3_NM_FORCES,        /* use_custom_forces */
    W3_NM_TECHTREE,      /* use_custom_techtree or use_custom_abilities */
    W3_NM_UPGRADES,      /* use_custom_upgrades */
    W3_NM_MINIMAP,       /* hide_minimap_in_preview_screens */
    W3_NM_DARKMASK,      /* masked_area_are_partially_visible is off */
    W3_NM_FIXEDSTART,    /* a player has a fixed start location */
    W3_NM_UNITS,         /* war3map.w3u holds an object */
    W3_NM_ITEMS,         /* war3map.w3t */
    W3_NM_DESTRUCTABLES, /* war3map.w3b */
    W3_NM_DOODADS,       /* war3map.w3d */
    W3_NM_ABILITIES,     /* war3map.w3a */
    W3_NM_BUFFS,         /* war3map.w3h */
    W3_NM_UPGRADEDATA,   /* war3map.w3q */
    W3_NM_MISC,          /* war3mapMisc.txt: gameplay constants */
    W3_NM_SKIN,          /* war3mapSkin.txt: game interface */
    W3_NM_DATASET,       /* war3map.w3i's game data set is not the default */
    W3_NM_COUNT
} w3NotMelee_t;

extern cstring_t const w3_notmelee_keys[W3_NM_COUNT];

#define W3_DEF_TRIGGERS 4 // default triggers read from UI\TriggerData.txt; 1.29.2's has one, Melee Initialization
#define W3_DEF_FUNCS 16   // events, conditions and actions of one default trigger; 1.29.2's has nine
#define W3_DEF_NAME 64    // bytes; a trigger function's name; 1.29.2's longest of them all has 54

/* The triggers World Editor gives a new map: UI\TriggerData.txt's [DefaultTriggerCategories] and [DefaultTriggers].
 * A function's kind is war3map.wtg's: 0 an event, 1 a condition, 2 an action. */
typedef struct {
    uint32_t kind;
    char name[W3_DEF_NAME];
} w3DefFunc_t;

typedef struct {
    uint32_t category; /* index into the categories, from 0 */
    uint32_t num;
    w3DefFunc_t funcs[W3_DEF_FUNCS];
} w3DefTrigger_t;

typedef struct {
    uint32_t categories, num;
    w3DefTrigger_t triggers[W3_DEF_TRIGGERS];
} w3DefTriggers_t;

/* The default triggers from a loaded UI\TriggerData.txt; false, logged, when it has no [DefaultTriggers] or holds
 * more than fits. */
bool W3_LoadDefaultTriggers(stbIniCache_t const *triggerData, w3DefTriggers_t *out);
/* Whether a war3map.wtg (version 4 or 7) holds exactly the default triggers, as every melee map of the 1.29.2 install
 * does: each category and trigger in order, enabled, with its functions and nothing else. Their names and comments
 * are free: World Editor writes them in its own language. */
bool W3_IsDefaultWtg(uint8_t const *wtg, uint32_t size, w3DefTriggers_t const *def);
/* The reasons the map is no melee map, a bit for each w3NotMelee_t; 0 for a melee map. Without def (no
 * UI\TriggerData.txt) a war3map.wtg cannot be judged and counts as the default. */
uint32_t W3_NotMelee(w3MapDoc_t *doc, w3DefTriggers_t const *def);

#endif
