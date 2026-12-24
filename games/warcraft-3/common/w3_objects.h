#ifndef W3_OBJECTS_H
#define W3_OBJECTS_H

#include "games/warcraft-3/common/w3_mapfiles.h"
#include "common/stb_slk.h"
#include "games/warcraft-3/common/w3_props.h"

/* World Editor 1.29.2's Object Editor as its data describes it (docs/editor/object-editor.md): each kind's fields from
 * its *MetaData.slk (the field's modification id, the table and column a standard object's value comes from, its
 * category, display name, sort key, type and limits), the choices of each field type from UI\UnitEditorData.txt, a
 * standard object's value from the tables and profile files the metadata names, and the edits World Editor makes to
 * a map's object data (war3map.w3u, w3t, w3b, w3d, w3a, w3h, w3q): a field changed or reset, a custom object made
 * with World Editor's new id, copied or deleted. Data only, shared by the editor's Object Editor (games/warcraft-3/editor/
 * ed_object.c) and maptool -objects. */

#define W3O_MAX_TABLES 8  // base tables one kind reads: the units' UnitData, UnitBalance, UnitUI, UnitWeapons,
                          // UnitAbilities and profile files are 1.29.2's most, and two to spare
#define W3O_ID_DIGITS 3   // characters of a new id's number after its letter: World Editor's h000 ... hZZZ
#define W3O_ID_BASE 36    // the number's digits 0-9 then A-Z, as I009 is followed by I00A in the 1.29.2 maps
#define W3O_MAX_VALUE 1024 // bytes of one value as text: the longest 1.29.2 profile tooltip is about 600

/* The kinds of object the Object Editor edits, in its tabs' order. */
typedef enum {
    W3O_UNITS, W3O_ITEMS, W3O_DESTS, W3O_DOODADS, W3O_ABILITIES, W3O_BUFFS, W3O_UPGRADES, W3O_KINDS
} w3ObjKind_t;

/* Which objects a field applies to: the metadata's useUnit, useBuilding, useHero and useItem. */
enum { W3O_USE_UNIT = 1, W3O_USE_BUILDING = 2, W3O_USE_HERO = 4, W3O_USE_ITEM = 8 };

/* A kind: its map file, its metadata, the letter its custom objects' ids begin with (0: the base id's own, as units'
 * h000 from hfoo), the use* columns that pick its fields from the metadata (0: none, every row is the kind's), and
 * what only some kinds have: levels, a table that lists the standard objects, effects. */
typedef struct {
    cstring_t file;     /* war3map.w3u ... */
    w3FileKind_t codec;
    cstring_t meta;     /* Units\UnitMetaData.slk ... */
    char letter;
    uint32_t use;       /* W3O_USE_*: units and items share UnitMetaData.slk */
    cstring_t const *profiles; /* the files of the metadata's "Profile" table; NULL ends the list */
    bool ext;           /* a new file's modifications carry level and data-pointer words (W3L_EXT) */
    uint32_t levels;    /* the field that holds how many levels an object has (an upgrade's glvl, an ability's alev): a
                         * field with repeat then has one value per level, numbered from 1. 0: a field with repeat has
                         * that many numbered columns (a doodad's variations) */
    cstring_t list;     /* the table whose rows are the kind's standard objects, for a kind no palette lists */
    cstring_t code;     /* the list table's column of the code an object runs (AbilityData.slk's code beside its alias):
                         * a field of one code's objects alone names it (w3ObjField_t.specific) */
    cstring_t shown;    /* the list table's column that is 0 for an object World Editor does not list (useInEditor) */
    cstring_t sort;     /* the list table's column the Object Editor's tree groups by below the race (sort: unit, hero
                         * or item) */
    cstring_t effects;  /* Units\UpgradeEffectMetaData.slk: what an effect's values are (w3ObjEffect_t) */
} w3ObjKindInfo_t;

extern w3ObjKindInfo_t const w3_obj_kinds[W3O_KINDS];
/* The profile files of units and items, Func and Strings, every race's and the campaign's: their "Profile" table. The
 * Unit palette reads its names and icons from them too (ed_unit.c). NULL ends the list. */
extern cstring_t const w3_profile_files[];

/* One row of a *MetaData.slk: an Object Editor field. Read through w3_meta_schema; use to store follow. */
typedef struct {
    uint32_t id;             /* ID: the modification's id in the map's object data */
    char *field, *slk;       /* the column and its table ("UnitBalance", "Profile" ...) */
    char *category;          /* a key of [ObjectEditorCategories] ("stats") */
    char *display, *sort;    /* displayName, a WESTRING key; sort, the list's order within a category */
    char *type;              /* int, bool, real, unreal, string, or a UI\UnitEditorData.txt section */
    char *minv, *maxv;       /* limits; empty: none; TTName, TTDesc, TTUber: World Editor's own lengths */
    int32_t index;           /* -1 or 0: the whole cell; else the element of a list the field and its siblings split */
    uint32_t repeat;         /* DoodadMetaData: the field has numbered columns vertR01 ... and as many levels;
                              * UpgradeMetaData, AbilityMetaData: not 0 when the field has a value per level
                              * (w3ObjKindInfo_t.levels), and for a table's field the numbered columns it has (Cast1 to
                              * Cast4) */
    uint32_t data;           /* AbilityMetaData: 1 to 9 for a field that is one of an ability's Data A to Data I cells
                              * (its columns DataA1 ...), which a modification names in its data pointer; else 0 */
    char *specific, *exclude; /* useSpecific: the objects, by id or code, that alone have the field (what Data A means
                              * depends on the ability); notSpecific: the objects that lack a field every other has */
    uint32_t append;         /* appendIndex 1: a level past the first has a profile key of its own, the field's name
                              * and the level less one (Requires, Requires1 ...); else one key's comma list */
    char *effect;            /* effectType: EffectID for the field that names an upgrade's effect, Base, Mod or Code
                              * for a value of it */
    uint32_t slot;           /* effectIndex: which of the object's effects (1 to 4) the field belongs to */
    uint32_t version;        /* 1: The Frozen Throne's */
    uint32_t stringExt;      /* 1: World Editor keeps the text in war3map.wts behind a TRIGSTR_ reference */
    bool hero, unit, building, item, empty; /* the use* columns; canBeEmpty */
    uint32_t use;            /* W3O_USE_*, from the four */
    uint32_t table, cell;    /* the base table, an index of w3ObjData_t's tables, and the field's first cell there */
    uint8_t list;            /* 0: the whole cell; N: its Nth comma element, when another field reads the same cell */
    objType_t store;         /* how a map's object data stores it (W3_ObjStorage) */
} w3ObjField_t;

/* A choice of a field type, a row "NN=data,WESTRING_KEY[,version]" of UI\UnitEditorData.txt. */
typedef struct {
    char *data, *key;        /* one block: data's, which key points into */
    uint32_t version;        /* 1: The Frozen Throne's */
} w3ObjChoice_t;

/* A section of UI\UnitEditorData.txt: a field type's choices, whether World Editor sorts them by name (Sort=1), and
 * whether every data value is a number, which a map then stores as an integer. */
typedef struct {
    char *name;
    bool sort, ints;
    ARRAY(w3ObjChoice_t, choices);
} w3ObjEnum_t;

/* UI\UnitEditorData.txt and the sections read from it so far, each the first time a field names its type. read and
 * release are the caller's file reader (FS_ReadFile's contract: the size, below 0 when the data lacks the file). */
typedef struct {
    int (*read)(cstring_t name, void **buf);
    void (*release)(void *buf);
    stbIniCache_t ini;
    char *text;
    ARRAY(w3ObjEnum_t, types);
} w3ObjEnums_t;

/* A row of Units\UpgradeEffectMetaData.slk: what the Base, Mod or Code value (data) of an upgrade effect is: its
 * name, a WESTRING key that fills the "%s" of the value field's displayName, and its type and limits. */
typedef struct {
    uint32_t id, effect;     /* ID; effectID, a choice of the upgradeEffect type (ratd ...) */
    char *data;              /* dataType: Base, Mod or Code, a value field's effectType */
    char *display, *type, *minv, *maxv;
} w3ObjEffect_t;

/* A base table's row: the object's id, then one value per cell the kind's fields read (NULL: the table has none). */
typedef struct {
    uint32_t id;
    char *cells[];
} w3ObjRow_t;

/* A base table as one kind reads it: an SLK's rows with only the columns its fields name, read through a schema built
 * from them, or the profile files (no rows: their values are looked up in w3ObjData_t's profile). */
typedef struct {
    uint32_t source;         /* an index of w3_obj_sources */
    slkField_t *schema;      /* the id, then one cell per field, per repeat; NULL for the profile */
    char *names;             /* the repeated fields' numbered column names the schema points to */
    uint32_t cells;
    int32_t version;         /* the cell of the list table's version column (1: The Frozen Throne's object); else -1 */
    int32_t code, shown, sort; /* the cells of the list table's code, shown and sort columns (w3ObjKindInfo_t);
                              * else -1 */
    void *rows;
    uint32_t count;
    size_t stride;
    slkIndex_t index;
} w3ObjTable_t;

/* One kind's fields and standard values, read through the caller's file reader (w3ObjEnums_t's contract). */
typedef struct {
    w3ObjKind_t kind;
    int (*read)(cstring_t name, void **buf);
    void (*release)(void *buf);
    ARRAY(w3ObjField_t, fields);
    w3ObjTable_t tables[W3O_MAX_TABLES];
    uint32_t num_tables;
    stbIniCache_t profile;   /* the profile files as one INI text, a unit's Func and Strings sections both searched */
    char *ptext;
    ARRAY(w3ObjEffect_t, effects);
} w3ObjData_t;

/* A field's value as a map or the tables hold it: its type and the value, a string pointing into its owner. */
typedef struct {
    objType_t type;
    union { int32_t i; float f; cstring_t s; } v;
} w3ObjValue_t;

/* Read UI\UnitEditorData.txt through e's reader; false, logged, when the data lacks it. */
bool W3_LoadObjEnums(w3ObjEnums_t *e);
void W3_FreeObjEnums(w3ObjEnums_t *e);
/* A field type's choices, its section read the first time; NULL when the file has no section for it. */
w3ObjEnum_t const *W3_ObjEnum(w3ObjEnums_t *e, cstring_t type);
/* How a map stores a field of type: int and bool as integers, real and unreal as such, a type whose choices are all
 * numbers as an integer, every other type as a string. */
objType_t W3_ObjStorage(w3ObjEnums_t *e, cstring_t type);

/* A kind's metadata and the tables and profile files its fields name, through d's reader; false, logged, when the data
 * lacks the metadata. A table or column the data lacks is logged and its values are empty. */
bool W3_LoadObjData(w3ObjData_t *d, w3ObjKind_t kind, w3ObjEnums_t *e);
void W3_FreeObjData(w3ObjData_t *d);
w3ObjField_t const *W3_ObjField(w3ObjData_t const *d, uint32_t id);
/* Whether a field shows for an object of a W3O_USE_* class (0: a kind without use* columns, every field). */
bool W3_ObjFieldFor(w3ObjField_t const *f, uint32_t use);
/* How many numbered columns a field has in its table: a doodad's repeat, an ability's leveled table field's (Cast1 to
 * Cast4); 1 for any other, a profile field of a kind with levels among them (one key holds every level). */
uint32_t W3_ObjColumns(w3ObjData_t const *d, w3ObjField_t const *f);
/* Whether a field has a value per level of its object: a field with repeat of a kind with levels. */
bool W3_ObjLeveled(w3ObjData_t const *d, w3ObjField_t const *f);
/* A standard object's value of a field at level (a repeated field's 1 on, else 0) copied to out, its quotes taken
 * off: a numbered column (the last for a level past them), or for a kind with levels the level's element of the
 * profile's comma list (the last when it has fewer; a comma inside quotes is the element's own) or the level's own
 * key (append). False, out empty, when the tables have no such object or cell. */
bool W3_ObjBase(w3ObjData_t const *d, uint32_t id, w3ObjField_t const *f, uint32_t level, char *out, size_t size);
/* Whether the tables list a standard object. */
bool W3_ObjStandard(w3ObjData_t const *d, uint32_t id);
/* The ith standard object of a kind with a list table, tft set when its row's version is 1, hidden when its shown
 * column is 0 (World Editor does not list it); 0 past the last. */
uint32_t W3_ObjListed(w3ObjData_t const *d, uint32_t i, bool *tft, bool *hidden);
/* The code a standard object runs, its list table's code column (an ability's alias ACbz runs AHbz); 0 when the
 * kind has no such column or the tables no such object. */
uint32_t W3_ObjCode(w3ObjData_t const *d, uint32_t id);
/* A standard object's value of its list table's sort column; NULL when the kind or the object has none. */
cstring_t W3_ObjSort(w3ObjData_t const *d, uint32_t id);
/* Whether an object of base has a field: one with useSpecific when the list names base or the code base runs, any
 * other unless notSpecific does. TODO: World Editor 1.29.2's rule is its code's; by id or by code is what places the
 * modifications of the 1.29.2 maps' abilities (docs/editor/abilities.md), not compared with it running. */
bool W3_ObjFieldOf(w3ObjData_t const *d, w3ObjField_t const *f, uint32_t base);
/* The field that names the effect a value field (Base, Mod, Code) belongs to; NULL for any other field. */
w3ObjField_t const *W3_ObjEffectField(w3ObjData_t const *d, w3ObjField_t const *f);
/* What a value field holds for an object whose effect of the field's slot is effect; NULL when the effect has no such
 * value (World Editor then has no name for the field). */
w3ObjEffect_t const *W3_ObjEffect(w3ObjData_t const *d, w3ObjField_t const *f, uint32_t effect);
/* A text as a field of the given storage holds it; false when it is no number for a number field. */
bool W3_ObjParse(objType_t store, cstring_t text, w3ObjValue_t *out);
/* A value as text: an integer, a real with World Editor's digits, a string as it is. */
void W3_ObjFormat(w3ObjValue_t const *v, char *out, size_t size);

/* The map's object data: an object's record (a custom object by its id, a standard one by its base), a field's
 * modification in it, NULL when there is none. */
objRecord_t *W3_ObjRecord(objFile_t const *f, uint32_t id);
objMod_t *W3_ObjMod(objRecord_t const *r, uint32_t field, uint32_t level);
/* A field of an object set as World Editor sets it: the modification replaced or added (a standard object's record
 * made when it has none) with the field's data pointer; level as W3_ObjBase. A string value is copied. False, nothing changed, when memory runs
 * out or the object is neither standard nor custom. */
bool W3_ObjSet(objFile_t *f, w3ObjData_t const *d, uint32_t id, w3ObjField_t const *field, uint32_t level,
               w3ObjValue_t const *v);
/* A text field of an object set as World Editor sets it: a stringExt 1 field (Name, Tip ...) through war3map.wts as
 * the Map Properties texts are (W3_SetText: a TRIGSTR_ reference's entry edited in place, an empty field given a new
 * one), any other as the text itself. wts may be NULL. False, nothing changed, when memory runs out. */
bool W3_ObjSetText(objFile_t *f, w3ObjData_t const *d, uint32_t id, w3ObjField_t const *field, uint32_t level,
                   cstring_t text, wtsFile_t *wts);
/* A field back to its standard value: the modification removed, a standard object's record with it when it was the
 * last. True when there was one. */
bool W3_ObjReset(objFile_t *f, uint32_t id, uint32_t field, uint32_t level);
/* World Editor's id for a new custom object of base: the kind's letter (a unit's base's first letter, as h000 from
 * hfoo), then the lowest W3O_ID_DIGITS-digit number no object of the file or the tables has under that letter, either
 * case. 0 when every number is taken. */
uint32_t W3_ObjNewId(objFile_t const *f, w3ObjData_t const *d, uint32_t base);
/* A custom object of base with id added at the end of the file's custom objects, with copy's modifications when given
 * (World Editor's Paste). False when memory runs out. */
bool W3_ObjAdd(objFile_t *f, uint32_t base, uint32_t id, objRecord_t const *copy);
/* A custom object removed, or a standard object's modifications; false when the file has no such record. */
bool W3_ObjRemove(objFile_t *f, uint32_t id);
/* A new object file as World Editor 1.29.2 writes one: version 2, w3d, w3a and w3q with level and data-pointer
 * words. */
objFile_t *W3_ObjNewFile(w3ObjKind_t kind);

#endif
