#ifndef W3_MODELS_H
#define W3_MODELS_H

#include "games/warcraft-3/common/w3_pathing.h"

/* The model a placed object shows, as the game spawns it (g_spawn.c, g_monster.c, g_items.c, g_teamcolor.c) and the
 * map editor draws it (ed_models.c, docs/editor/models.md): the file its table names, its variation,
 * the Phoenix Egg's row, its team colour and its owner. Data only; maptool -models counts what every retail map's
 * placements resolve to. */

#define W3_UNITUI_SLK "Units\\UnitUI.slk"     /* units' models, scales and team colours */
#define W3_ITEMDATA_SLK "Units\\ItemData.slk" /* items' models and scales, placed in war3mapUnits.doo too */
#define W3_START_LOCATION MAKEFOURCC('s', 'l', 'o', 'c') // war3mapUnits.doo id of a start location: no table row
#define W3_RANDOM_UNIT MAKEFOURCC('u', 'D', 'N', 'R')     // war3mapUnits.doo id of World Editor's random unit
#define W3_RANDOM_BUILDING MAKEFOURCC('b', 'D', 'N', 'R') // and of its random building (4 of the 187 1.29.2 maps)
#define W3_SEL_SCALE 72 // world units; a unit's selection circle across at UnitUI.slk scale 1, as the game draws it
#define W3_SEL_DEFAULT 50.0f // world units; a destructable's selection radius when its row gives neither selcircsize
                             // nor radius, as the game spawns it

/* The tables a placement's model comes from: war3map.doo's ids are doodads' or destructables', war3mapUnits.doo's
 * units' or items'. */
typedef enum { W3_MODEL_DOODADS, W3_MODEL_DESTRUCTS, W3_MODEL_UNITS, W3_MODEL_ITEMS, W3_MODEL_TABLES } w3ModelTable_t;

/* A row of any of the four tables, each schema filling its own columns. file and dir are the table's own: a full path
 * without extension in 1.29.2, or in older data a folder (dir) with a short file name. skin is DestructableData.slk's
 * texFile ("_": none), the texture the model's replaceable texture takes. shadow is its ground shadow texture.
 * scale is UnitUI.slk's modelScale or
 * ItemData.slk's scale (0: the placement's); team and custom UnitUI.slk's teamColor and customTeamColor; tint its red,
 * green and blue or a destructable's colorR/G/B (255 each where absent). sel is the circle size: UnitUI.slk's scale,
 * ItemData.slk's and Doodads.slk's selSize, DestructableData.slk's selcircsize, with its radius in radius. helper is
 * useClickHelper of Doodads.slk, DestructableData.slk and UnitUI.slk: World Editor draws its click helper there.
 * versions is UnitUI.slk's fileVerFlags, as w3UnitModel_t's. */
typedef struct {
    uint32_t id;
    char *file, *dir, *skin, *shadow;
    uint32_t numVar;
    float scale;
    int32_t team;
    bool custom, helper;
    int32_t tint[3];
    float sel, radius;
    uint32_t versions;
} w3ModelRow_t;

typedef struct {
    w3PathTables_t *path; /* the reader */
    w3ModelRow_t *rows[W3_MODEL_TABLES];
    uint32_t count[W3_MODEL_TABLES];
    slkIndex_t index[W3_MODEL_TABLES];
} w3ModelTables_t;

/* A doodad's or destructable's model before it is a path: its row's dir and file, numVar, and the placement's
 * variation. */
typedef struct {
    cstring_t dir, file;
    uint32_t numVar, variation;
} w3ObjectModel_t;

/* A unit type's model before it is a path, for the game and the editor: its id and UnitUI.slk row's file (umdl), its
 * fileVerFlags (uver: 1 << edition for each edition with a model of its own) and the edition played, fs_expansion's 0
 * Reign of Chaos or 1 The Frozen Throne. */
typedef struct {
    uint32_t id;
    cstring_t file;
    uint32_t versions, edition;
} w3UnitModel_t;

/* A map's object data that can change a placement's model, by the table its records' base ids name: war3map.w3d
 * (doodads), w3b (destructables), w3u (units) and w3t (items); NULL where the map has none. */
typedef struct { objFile_t const *files[W3_MODEL_TABLES]; } w3MapObjects_t;

/* Whether the data holds a file: the game's, the editor's or maptool's file system. */
typedef bool (*w3Exists_t)(cstring_t path);

/* Read the four tables through t->path's reader; false, each gap logged, when one is missing or empty. */
bool W3_LoadModelTables(w3ModelTables_t *t);
void W3_FreeModelTables(w3ModelTables_t *t);
/* The row of a placement's id: of war3map.doo (units false) or war3mapUnits.doo (units true); NULL when no table
 * lists it. *table says which. */
w3ModelRow_t const *W3_ModelRow(w3ModelTables_t const *t, bool units, uint32_t id, w3ModelTable_t *table);
/* As W3_ModelRow, through the map's object data first: a custom object (h000) takes its base's row, and *row is a copy
 * of it (zero without one) with the file (dfil, bfil, umdl, ifil) and model versions (uver) the data gives a custom or
 * changed standard object; its strings stay the table's and the data's.
 * TODO: the other fields object data can change (variations, scale, team colour, tint) stay the row's. */
w3ModelRow_t const *W3_MapModelRow(w3ModelTables_t const *t, w3MapObjects_t const *objs, bool units, uint32_t id,
                                   w3ModelTable_t *table, w3ModelRow_t *row);
/* Whether an object data field is one W3_MapModelRow reads (dfil, bfil, umdl, uver, ifil): a change of any other
 * leaves every placement's model as it is. */
bool W3_ModelMod(uint32_t field);
/* A table's model file as a path: .mdx added where it has no extension. */
void W3_ModelFile(cstring_t authored, string_t out, size_t size);
/* A doodad's or destructable's model: file when it is a path, else dir\file\file, its extension dropped; then the
 * variation (at most numVar - 1) and .mdx when numVar is over 1, else .mdx alone. With exists, a variation file the
 * data lacks falls back to the file without it, as the game spawns doodads; destructables take it without asking.
 * False when the row names no file or the path is too long (logged). */
bool W3_ObjectModel(w3ObjectModel_t const *m, w3Exists_t exists, string_t out, size_t size);
/* A unit's model. Where versions has the edition's bit, NAME_V0.mdx or NAME_V1.mdx when the data holds it, as 1.29.2
 * loads it for stock and custom types and for a map's imports alike (docs/games/warcraft-3/unit-model-versions.md);
 * else the file itself. 1.29.2's Phoenix Egg row names the Phoenix, its egg is PhoenixEgg.mdx. */
void W3_UnitModel(w3UnitModel_t const *m, w3Exists_t exists, string_t out, size_t size);
/* A row's model for a placement's variation and the edition (w3UnitModel_t's), by its table's rule above. False when
 * the row names none. */
typedef struct { uint32_t variation, edition; w3Exists_t exists; } w3ModelPick_t;
bool W3_RowModel(w3ModelRow_t const *row, w3ModelTable_t table, w3ModelPick_t const *pick, string_t out, size_t size);
/* A row's selection circle radius in world units, as the game gives its entity one: a unit's scale times W3_SEL_SCALE
 * halved; an item's W3_SEL_SCALE halved whatever its selSize (the Keg's 80 and the Glyphs' 120 have the same ring in
 * 1.29.2, #3068); a destructable's selcircsize halved, else its radius, else W3_SEL_DEFAULT. TODO: the game
 * gives doodads none; their selSize is taken as a destructable's selcircsize, not compared with World Editor 1.29.2. */
float W3_SelectionRadius(w3ModelTable_t table, float sel, float radius);
/* Whether a unit type's own colour wins over its owner's: teamColor over 0, or 0 with customTeamColor (retail rows
 * leave teamColor out, which reads as 0, red). */
bool W3_UnitColorAuthored(int32_t team, bool custom);
/* A unit's team colour: its placement's colour (war3mapUnits.doo, -1 none) where customTeamColor allows one, else the
 * type's own when it has one, else its owner's. */
uint32_t W3_UnitColor(int32_t team, bool custom, int32_t placed, uint32_t player);
/* A placement's owner slot as the game numbers players (1.29's: 24 players, neutrals at PLAYER_NEUTRAL_AGGRESSIVE on):
 * a player below neutral (12 or 24, as MapInfo_NeutralSlot gives it) as it is, a neutral moved to 24-27. False for a
 * slot no player of the game holds: 16-23 of a classic map, anything past 27. */
bool W3_SlotPlayer(uint32_t slot, uint32_t neutral, uint32_t *number);

#endif
