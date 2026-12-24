#ifndef W3_UNITS_H
#define W3_UNITS_H

#include "games/warcraft-3/common/w3_placing.h"
#include "games/warcraft-3/common/w3_models.h"
#include "common/mapinfo.h"

/* A unit, building, hero, item or start location World Editor 1.29.2 places, as war3mapUnits.doo keeps it: what the
 * unit and item tables say about a new one, which of World Editor's Unit palette groups it falls in, and the defaults a
 * click gives it (w3_units.c, docs/editor/units-and-items.md). The editor places with these; maptool -units compares a
 * map's placements with them. */

#define W3_UNIT_GOLD 12500     // war3mapUnits.doo gold of every new unit, building and hero: 21,632 of the 23,153 units
                               // of the 1.29.2 maps; a gold mine holds what it gives, the rest carry it unread
#define W3_UNIT_OWN (-1)       // war3mapUnits.doo life and mana: the unit's own from its tables, at full
#define W3_UNIT_FULL 100       // percent; life the properties dialog writes as W3_UNIT_OWN (full)
#define W3_ACQUIRE_NORMAL (-1.0f) // world units; war3mapUnits.doo acquire range: the unit's own (World Editor's Normal)
#define W3_ACQUIRE_CAMP (-2.0f)   // world units; acquire range Camp, what neutral hostile units place with
#define W3_UNIT_LEVEL 1u        // war3mapUnits.doo level of a new unit, building or hero (a hero's level)
#define W3_UNIT_RANDLEVEL 1    // war3mapUnits.doo random word (random 0) of every placement that is no random unit
#define W3_NO_INDEX (-1)       // war3mapUnits.doo custom colour and waygate target: none
#define W3_UNIT_EPSILON 0.01f  // world units and radians; how far a stored float may lie from a rule and still keep it
#define W3_PASSIVE (PLAYER_NEUTRAL_PASSIVE - PLAYER_NEUTRAL_AGGRESSIVE) // player numbers from Neutral Hostile to
                               // Neutral Passive, Victim and Extra between, in either numbering

/* What a placement is, as the palette groups it and its defaults differ. */
typedef enum { W3_UK_UNIT, W3_UK_BUILDING, W3_UK_HERO, W3_UK_ITEM, W3_UK_START, W3_UK_COUNT } w3UnitKind_t;

/* A unit as Units\UnitData.slk (race, pathTex, movetp, version), UnitUI.slk (campaign, special, inEditor, hiddenInEditor,
 * hostilePal, teamColor), UnitBalance.slk (isbldg, tilesets, and HP, manaN, STR, AGI and INT, which the properties dialog
 * shows) and UnitAbilities.slk (abilList) give it; the strings are the tables' own. version 1 rows are The Frozen
 * Throne's. hostile is hostilePal: 1, else 0 ("-" reads 0). */
typedef struct {
    uint32_t id;
    char *race, *pathTex, *movetp, *tilesets, *abilities;
    uint32_t version, hostile;
    int32_t color;               /* UnitUI.slk teamColor: the player colour it wears whoever owns it; -1 its owner's */
    uint32_t hp, mana, stats[3]; /* stats: strength, agility, intelligence, as war3mapUnits.doo orders them */
    uint32_t level;              /* UnitBalance.slk level: what a creep adds to its camp's level (ed_camps.c) */
    bool campaign, special, inEditor, hidden, building;
} w3UnitRow_t;

/* An item as Units\ItemData.slk gives it: its class (Permanent, Charged, PowerUp, Artifact, Purchasable, Campaign,
 * Miscellaneous), level and version. */
typedef struct {
    uint32_t id;
    char *cls;
    uint32_t level, version;
} w3ItemRow_t;

/* The unit and item tables, read through the pathing tables' reader, with what World Editor places by: the facing
 * buildings, items and start locations take (Units\MiscData.txt BuildingAngle, degrees) and a start location's
 * pathing texture (UI\WorldEditData.txt StartLocPathingTexture), which puts it on the grid. */
typedef struct {
    w3PathTables_t *path;
    ARRAY(w3UnitRow_t, units);
    ARRAY(w3ItemRow_t, items);
    slkIndex_t uindex, iindex;
    float facing;               /* radians */
    w3Footprint_t const *start; /* NULL: the data lacks it (logged) */
} w3UnitTables_t;

/* A new or placed unit where it goes: its kind and row, the map's terrain, its pathing texture (NULL: none, it is not
 * put on the grid), the war3mapUnits.doo subversion (9 or 11), its owner and whether that is Neutral Hostile, and the
 * facing of buildings; for a new one the facing its placer gives it over its kind's (a script's ed_place; NULL: the
 * kind's). */
typedef struct {
    w3UnitKind_t kind;
    uint32_t id;
    w3eFile_t const *w3e;
    w3Footprint_t const *foot;
    uint32_t subver, player;
    bool hostile;
    float facing;
    uint8_t move; /* WC3_PATH_*: a cell holding all of them refuses its movement type (the placement ghost) */
    float const *turn; /* radians, 0 to 2 pi (W3_Radians) */
} w3UnitSite_t;

/* The rules a placement can break, as maptool -units counts them; W3_UnitCheck answers a mask of them. */
typedef enum {
    W3_UR_VARIATION, /* variation 0 */
    W3_UR_FACING,    /* BuildingAngle for a building, item or start location; any angle from 0 to 2 pi for a unit */
    W3_UR_SCALE,     /* 1 on the three axes */
    W3_UR_GRID,      /* a building's or start location's pathing texture corner on the W3_PLACE_GRID */
    W3_UR_Z,         /* on the ground */
    W3_UR_FLAGS,     /* W3_PLACE_FLAGS and the two bytes after the owner 0 */
    W3_UR_LIFE,      /* life and mana W3_UNIT_OWN; 0 for an item */
    W3_UR_GOLD,      /* W3_UNIT_GOLD; 0 for an item and a start location */
    W3_UR_ACQUIRE,   /* W3_ACQUIRE_NORMAL, W3_ACQUIRE_CAMP for a Neutral Hostile unit; 0 for an item and start */
    W3_UR_LEVEL,     /* level 1 (0 for an item and start) and, in subversion 11, attributes 0 */
    W3_UR_DROPS,     /* no item table (-1 in subversion 11) and no item sets */
    W3_UR_INVENTORY, /* no items carried and no abilities changed */
    W3_UR_RANDOM,    /* random 0 with W3_UNIT_RANDLEVEL */
    W3_UR_INDEX,     /* custom colour and waygate W3_NO_INDEX */
    W3_UR_COUNT
} w3UnitRule_t;

/* The fields of a placement World Editor's Unit Properties dialog sets from a number, by the names maptool -units -set
 * takes (w3_unit_fields). */
typedef enum { W3_UF_OWNER, W3_UF_FACING, W3_UF_LIFE, W3_UF_MANA, W3_UF_LEVEL, W3_UF_GOLD, W3_UF_COUNT } w3UnitField_t;

/* One field's new value: an owner's player number, a facing in degrees, life in percent, mana in points, a level, a
 * gold amount; max_level bounds the level (Units\MiscGame.txt MaxHeroLevel), 0 for none. */
typedef struct {
    w3UnitField_t field;
    double value;
    uint32_t max_level;
} w3UnitSet_t;

/* Set a placement's field as the dialog writes it: a facing turned into 0 to 2 pi; full life (100%) and a unit's own
 * mana (row's manaN) as W3_UNIT_OWN, the forms the 1.29.2 maps keep (maptool -units); a level from 1 to max_level. */
void W3_SetUnitField(dooUnit_t *u, w3UnitRow_t const *row, w3UnitSet_t const *set);
/* The field of a name ("owner", "facing", "life", "mana", "level", "gold"); W3_UF_COUNT for none. */
w3UnitField_t W3_UnitFieldByName(cstring_t name);

/* Read the four tables, BuildingAngle and StartLocPathingTexture through t->path's reader; false, each gap logged,
 * when a table is missing or empty. */
bool W3_LoadUnitTables(w3UnitTables_t *t);
void W3_FreeUnitTables(w3UnitTables_t *t);
w3UnitRow_t const *W3_UnitRow(w3UnitTables_t const *t, uint32_t id);
w3ItemRow_t const *W3_ItemRow(w3UnitTables_t const *t, uint32_t id);
/* Whether a unit's UnitAbilities.slk abilList names an ability (Agld: a gold mine, Awrp: a way gate, AInv: an
 * inventory). */
bool W3_UnitHas(w3UnitRow_t const *u, uint32_t ability);
/* What an id is: a start location, an item, a building (isbldg), a hero (an id beginning with a capital letter, as the
 * game tells heroes) or a unit; false when no table lists it. */
bool W3_UnitKind(w3UnitTables_t const *t, uint32_t id, w3UnitKind_t *kind);
/* Whether a kind faces BuildingAngle (a building, an item, a start location); units and heroes face any way. */
bool W3_FixedFacing(w3UnitKind_t kind);
/* site's kind, pathing texture and facing for an id; its terrain, subversion and owner are the caller's. False when
 * no table lists the id. */
bool W3_UnitSiteOf(w3UnitTables_t *t, uint32_t id, w3UnitSite_t *site);
/* The first neutral player number of a map: 24 when its war3map.w3i is format 28 or later, was saved by 1.29's World
 * Editor or lists a player past 11; else 12. Neutral Hostile is that number, Neutral Passive three after it. */
uint32_t W3_NeutralSlot(w3iFile_t const *w3i);
/* A new placement at pos as a click gives it: the facing drawn from seed for a unit or hero, put on the grid, on the
 * ground, with World Editor's defaults for its kind. editorId is the caller's. */
dooUnit_t W3_NewUnit(w3UnitSite_t const *site, float const pos[2], uint32_t *seed);
/* The rules a placement breaks, a bit for each w3UnitRule_t. */
uint32_t W3_UnitCheck(w3UnitSite_t const *site, dooUnit_t const *u);
cstring_t W3_UnitRuleName(w3UnitRule_t rule);

#endif
