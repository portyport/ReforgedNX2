/*
 * w3_objects.c - World Editor 1.29.2's Object Editor data (w3_objects.h, docs/editor/object-editor.md): the fields of
 * *MetaData.slk, the choices of UI\UnitEditorData.txt, a standard object's values from the tables the metadata names
 * and the edits World Editor makes to a map's object data.
 */
#include "w3_objects.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define W3O_PROFILE "Profile" /* the metadata's slk value for the profile files, not an SLK */
#define W3O_EFFECT_ID "EffectID" /* the effectType of the field that names an effect; its values are Base, Mod, Code */
#define W3O_VERSION "version" /* the column of a list table that marks The Frozen Throne's objects with 1 */
#define W3O_LIST_CELLS 4 // cells a list table has beside its fields': its version, code, shown and sort columns
#define W3O_REAL_DIGITS 100.0f // a real shows two decimals when it has no more, as World Editor's 1.00
#define W3O_REAL_SLOP 1e-4f    // how far a real's hundredths may be from whole and still show two decimals

/* The tables the metadata's slk column names and the files they are; the profile files are w3_profile_files. */
typedef struct {
    cstring_t slk, path;
} w3ObjSource_t;

static w3ObjSource_t const w3_obj_sources[] = {
    { "UnitData", "Units\\UnitData.slk" },
    { "UnitBalance", "Units\\UnitBalance.slk" },
    { "UnitUI", "Units\\UnitUI.slk" },
    { "UnitWeapons", "Units\\UnitWeapons.slk" },
    { "UnitAbilities", "Units\\UnitAbilities.slk" },
    { "ItemData", "Units\\ItemData.slk" },
    { "DestructableData", "Units\\DestructableData.slk" },
    { "DoodadData", "Doodads\\Doodads.slk" },
    { "UpgradeData", "Units\\UpgradeData.slk" },
    { "AbilityData", "Units\\AbilityData.slk" },
    { "AbilityBuffData", "Units\\AbilityBuffData.slk" },
    { W3O_PROFILE, NULL },
};

/* The profile files of abilities and of buffs and effects, which share them: Func and Strings, every race's, the
 * campaign's, the items' and the common ones. */
static cstring_t const w3_ability_profiles[] = {
    "Units\\HumanAbilityFunc.txt",
    "Units\\HumanAbilityStrings.txt",
    "Units\\OrcAbilityFunc.txt",
    "Units\\OrcAbilityStrings.txt",
    "Units\\UndeadAbilityFunc.txt",
    "Units\\UndeadAbilityStrings.txt",
    "Units\\NightElfAbilityFunc.txt",
    "Units\\NightElfAbilityStrings.txt",
    "Units\\NeutralAbilityFunc.txt",
    "Units\\NeutralAbilityStrings.txt",
    "Units\\CampaignAbilityFunc.txt",
    "Units\\CampaignAbilityStrings.txt",
    "Units\\CommonAbilityFunc.txt",
    "Units\\CommonAbilityStrings.txt",
    "Units\\ItemAbilityFunc.txt",
    "Units\\ItemAbilityStrings.txt",
    NULL,
};

/* The profile files of upgrades, Func and Strings, every race's and the campaign's. */
static cstring_t const w3_upgrade_profiles[] = {
    "Units\\HumanUpgradeFunc.txt",
    "Units\\HumanUpgradeStrings.txt",
    "Units\\OrcUpgradeFunc.txt",
    "Units\\OrcUpgradeStrings.txt",
    "Units\\UndeadUpgradeFunc.txt",
    "Units\\UndeadUpgradeStrings.txt",
    "Units\\NightElfUpgradeFunc.txt",
    "Units\\NightElfUpgradeStrings.txt",
    "Units\\NeutralUpgradeFunc.txt",
    "Units\\NeutralUpgradeStrings.txt",
    "Units\\CampaignUpgradeFunc.txt",
    "Units\\CampaignUpgradeStrings.txt",
    NULL,
};

w3ObjKindInfo_t const w3_obj_kinds[W3O_KINDS] = {
    [W3O_UNITS] = { "war3map.w3u", W3F_W3U, "Units\\UnitMetaData.slk", 0,
                    W3O_USE_UNIT | W3O_USE_BUILDING | W3O_USE_HERO, w3_profile_files },
    [W3O_ITEMS] = { "war3map.w3t", W3F_W3T, "Units\\UnitMetaData.slk", 'I', W3O_USE_ITEM, w3_profile_files },
    [W3O_DESTS] = { "war3map.w3b", W3F_W3B, "Units\\DestructableMetaData.slk", 'B', 0, w3_profile_files },
    [W3O_DOODADS] = { "war3map.w3d", W3F_W3D, "Doodads\\DoodadMetaData.slk", 'D', 0, w3_profile_files, .ext = true },
    [W3O_ABILITIES] = { "war3map.w3a", W3F_W3A, "Units\\AbilityMetaData.slk", 'A',
                        W3O_USE_UNIT | W3O_USE_HERO | W3O_USE_ITEM, w3_ability_profiles, .ext = true,
                        .levels = MAKEFOURCC('a', 'l', 'e', 'v'), .list = "AbilityData", .code = "code",
                        .shown = "useInEditor", .sort = "sort" },
    [W3O_BUFFS] = { "war3map.w3h", W3F_W3H, "Units\\AbilityBuffMetaData.slk", 'B', 0, w3_ability_profiles,
                    .list = "AbilityBuffData", .code = "code", .shown = "useInEditor", .sort = "sort" },
    [W3O_UPGRADES] = { "war3map.w3q", W3F_W3Q, "Units\\UpgradeMetaData.slk", 'R', 0, w3_upgrade_profiles, .ext = true,
                       .levels = MAKEFOURCC('g', 'l', 'v', 'l'), .list = "UpgradeData",
                       .effects = "Units\\UpgradeEffectMetaData.slk" },
};

cstring_t const w3_profile_files[] = {
    "Units\\HumanUnitFunc.txt",
    "Units\\HumanUnitStrings.txt",
    "Units\\OrcUnitFunc.txt",
    "Units\\OrcUnitStrings.txt",
    "Units\\UndeadUnitFunc.txt",
    "Units\\UndeadUnitStrings.txt",
    "Units\\NightElfUnitFunc.txt",
    "Units\\NightElfUnitStrings.txt",
    "Units\\NeutralUnitFunc.txt",
    "Units\\NeutralUnitStrings.txt",
    "Units\\CampaignUnitFunc.txt",
    "Units\\CampaignUnitStrings.txt",
    "Units\\ItemFunc.txt",
    "Units\\ItemStrings.txt",
    NULL,
};

/* A *MetaData.slk row. The use* columns are UnitMetaData's and AbilityMetaData's (which has no useBuilding);
 * DoodadMetaData, UpgradeMetaData and AbilityMetaData have repeat, UpgradeMetaData alone appendIndex, effectType and
 * effectIndex, AbilityMetaData alone data, useSpecific and notSpecific. */
static slkField_t const w3_meta_schema[] = {
    { "", offsetof(w3ObjField_t, id), STB_SLK_FOURCC },
    { "field", offsetof(w3ObjField_t, field), STB_SLK_STR },
    { "slk", offsetof(w3ObjField_t, slk), STB_SLK_STR },
    { "category", offsetof(w3ObjField_t, category), STB_SLK_STR },
    { "displayName", offsetof(w3ObjField_t, display), STB_SLK_STR },
    { "sort", offsetof(w3ObjField_t, sort), STB_SLK_STR },
    { "type", offsetof(w3ObjField_t, type), STB_SLK_STR },
    { "minVal", offsetof(w3ObjField_t, minv), STB_SLK_STR },
    { "maxVal", offsetof(w3ObjField_t, maxv), STB_SLK_STR },
    { "index", offsetof(w3ObjField_t, index), STB_SLK_INT, .default_value = "-1" },
    { "repeat", offsetof(w3ObjField_t, repeat), STB_SLK_INT },
    { "data", offsetof(w3ObjField_t, data), STB_SLK_INT },
    { "useSpecific", offsetof(w3ObjField_t, specific), STB_SLK_STR },
    { "notSpecific", offsetof(w3ObjField_t, exclude), STB_SLK_STR },
    { "appendIndex", offsetof(w3ObjField_t, append), STB_SLK_INT },
    { "effectType", offsetof(w3ObjField_t, effect), STB_SLK_STR },
    { "effectIndex", offsetof(w3ObjField_t, slot), STB_SLK_INT },
    { "version", offsetof(w3ObjField_t, version), STB_SLK_INT },
    { "stringExt", offsetof(w3ObjField_t, stringExt), STB_SLK_INT },
    { "useHero", offsetof(w3ObjField_t, hero), STB_SLK_BOOL },
    { "useUnit", offsetof(w3ObjField_t, unit), STB_SLK_BOOL },
    { "useBuilding", offsetof(w3ObjField_t, building), STB_SLK_BOOL },
    { "useItem", offsetof(w3ObjField_t, item), STB_SLK_BOOL },
    { "canBeEmpty", offsetof(w3ObjField_t, empty), STB_SLK_BOOL },
    { NULL },
};

/* A Units\UpgradeEffectMetaData.slk row. */
static slkField_t const w3_effect_schema[] = {
    { "", offsetof(w3ObjEffect_t, id), STB_SLK_FOURCC },
    { "effectID", offsetof(w3ObjEffect_t, effect), STB_SLK_FOURCC },
    { "dataType", offsetof(w3ObjEffect_t, data), STB_SLK_STR },
    { "displayName", offsetof(w3ObjEffect_t, display), STB_SLK_STR },
    { "type", offsetof(w3ObjEffect_t, type), STB_SLK_STR },
    { "minVal", offsetof(w3ObjEffect_t, minv), STB_SLK_STR },
    { "maxVal", offsetof(w3ObjEffect_t, maxv), STB_SLK_STR },
    { NULL },
};

/* The field types a map stores as numbers, and as which; any other is a UnitEditorData.txt section or a text. */
static struct {
    cstring_t type;
    objType_t store;
} const w3_obj_numbers[] = {
    { "int", OBJ_INT },
    { "bool", OBJ_INT },
    { "real", OBJ_REAL },
    { "unreal", OBJ_UNREAL },
};

/* A file of the data as a NUL-ended text through a reader; NULL, logged, when the data lacks it. */
static char *W3O_Text(int (*read)(cstring_t, void **), void (*release)(void *), cstring_t name) {
    void *buf;
    int const size = read(name, &buf);
    char *text = size >= 0 ? malloc((size_t)size + 1) : NULL;
    if (text) memcpy(text, buf, (size_t)size), text[size] = '\0';
    if (size >= 0) release(buf);
    if (!text) fprintf(stderr, "objects: %s %s\n", name, size >= 0 ? "does not fit in memory" : "is not in the data");
    return text;
}

bool W3_LoadObjEnums(w3ObjEnums_t *e) {
    e->text = W3O_Text(e->read, e->release, "UI\\UnitEditorData.txt");
    if (e->text && Stb_IniCacheLoadBuffer(&e->ini, e->text)) return true;
    if (e->text) fprintf(stderr, "objects: UI\\UnitEditorData.txt does not parse\n");
    return false;
}

void W3_FreeObjEnums(w3ObjEnums_t *e) {
    FOR_EACH_ARRAY(w3ObjEnum_t, t, e->types) {
        FOR_EACH_ARRAY(w3ObjChoice_t, c, t->choices) free(c->data);
        free(t->choices), free(t->name);
    }
    free(e->types), Stb_IniCacheFree(&e->ini), free(e->text);
    *e = (w3ObjEnums_t){ .read = e->read, .release = e->release };
}

/* A section's choices "NN=data,WESTRING_KEY[,version]" for NN from 00 to NumValues - 1; a missing one is logged. The
 * _Alt keys are other spellings the game reads, not choices. */
static bool W3O_ReadEnum(w3ObjEnums_t *e, cstring_t type, w3ObjEnum_t *t) {
    cstring_t const num = Stb_IniCacheFind(&e->ini, type, "NumValues"), sort = Stb_IniCacheFind(&e->ini, type, "Sort");
    uint32_t const n = num ? (uint32_t)atoi(num) : 0;
    *t = (w3ObjEnum_t){ .name = strdup(type), .sort = sort && atoi(sort), .ints = n > 0 };
    if (!t->name || (n && !(t->choices = calloc(n, sizeof(*t->choices))))) return false;
    FOR_LOOP(i, n) {
        char key[12], *data, *comma, *end;
        snprintf(key, sizeof(key), "%02u", i);
        cstring_t const v = Stb_IniCacheFind(&e->ini, type, key);
        if (!v) {
            fprintf(stderr, "objects: UI\\UnitEditorData.txt's [%s] has no %s of its %u values\n", type, key, n);
            continue;
        }
        if (!(data = strdup(v))) return false;
        comma = strchr(data, ',');
        w3ObjChoice_t *c = &t->choices[ARRAY_COUNT(t->choices)++];
        *c = (w3ObjChoice_t){ .data = data, .key = comma ? comma + 1 : data + strlen(data) };
        if (comma) *comma = '\0';
        if ((comma = strchr(c->key, ','))) *comma = '\0', c->version = (uint32_t)atoi(comma + 1);
        strtol(data, &end, 10);
        t->ints &= *data && !*end;
        if (!c->key[0]) fprintf(stderr, "objects: UI\\UnitEditorData.txt's [%s] %s has no string\n", type, key);
    }
    return true;
}

w3ObjEnum_t const *W3_ObjEnum(w3ObjEnums_t *e, cstring_t type) {
    w3ObjEnum_t *grown;
    FOR_EACH_ARRAY(w3ObjEnum_t, t, e->types) if (!strcmp(t->name, type)) return ARRAY_COUNT(t->choices) ? t : NULL;
    if (!Stb_IniCacheFind(&e->ini, type, "NumValues")) return NULL;
    if (!(grown = realloc(e->types, (ARRAY_COUNT(e->types) + 1) * sizeof(*grown)))) return NULL;
    e->types = grown;
    w3ObjEnum_t *t = &e->types[ARRAY_COUNT(e->types)++];
    if (!W3O_ReadEnum(e, type, t)) fprintf(stderr, "objects: out of memory for [%s]'s choices\n", type);
    return ARRAY_COUNT(t->choices) ? t : NULL;
}

objType_t W3_ObjStorage(w3ObjEnums_t *e, cstring_t type) {
    FOR_LOOP(i, sizeof(w3_obj_numbers) / sizeof(*w3_obj_numbers))
        if (!strcmp(w3_obj_numbers[i].type, type)) return w3_obj_numbers[i].store;
    w3ObjEnum_t const *t = W3_ObjEnum(e, type);
    return t && t->ints ? OBJ_INT : OBJ_STRING;
}

/* Free the strings one metadata row holds. */
static void W3O_FreeField(w3ObjField_t *f) {
    for (slkField_t const *s = w3_meta_schema; s->column; s++)
        if (s->type == BZ_FIELD_CSTR) free(*(char **)((uint8_t *)f + s->offset));
}

/* The table a field's slk names, added to d's the first time; W3O_MAX_TABLES, logged, for one the data does not
 * know. */
static uint32_t W3O_Table(w3ObjData_t *d, cstring_t slk) {
    uint32_t s = 0;
    while (s < sizeof(w3_obj_sources) / sizeof(*w3_obj_sources) && strcasecmp(w3_obj_sources[s].slk, slk ? slk : ""))
        s++;
    if (s == sizeof(w3_obj_sources) / sizeof(*w3_obj_sources)) return W3O_MAX_TABLES;
    FOR_LOOP(t, d->num_tables) if (d->tables[t].source == s) return t;
    if (d->num_tables == W3O_MAX_TABLES) return W3O_MAX_TABLES;
    d->tables[d->num_tables] = (w3ObjTable_t){ .source = s, .version = -1, .code = -1, .shown = -1, .sort = -1 };
    return d->num_tables++;
}

/* A field reads one element of its cell when another field of the kind reads the same cell: Buttonpos's x and y,
 * the two weapons' Missileart. Name, Tip and Ubertip, index 0 alone, keep their commas. */
static uint8_t W3O_List(w3ObjData_t const *d, w3ObjField_t const *f) {
    if (f->index < 0) return 0;
    FOR_EACH_ARRAY(w3ObjField_t, o, d->fields)
        if (o != f && o->table == f->table && !strcasecmp(o->field, f->field)) return (uint8_t)(f->index + 1);
    return 0;
}

/* A doodad's repeat is its numbered columns; in a kind with levels a table's field has them (an ability's Cast1 to
 * Cast4), a profile field one key for every level. */
uint32_t W3_ObjColumns(w3ObjData_t const *d, w3ObjField_t const *f) {
    bool const slk = f->table < d->num_tables && w3_obj_sources[d->tables[f->table].source].path;
    return f->repeat && (slk || !w3_obj_kinds[d->kind].levels) ? f->repeat : 1;
}

bool W3_ObjLeveled(w3ObjData_t const *d, w3ObjField_t const *f) { return f->repeat && w3_obj_kinds[d->kind].levels; }

/* The name of a field's rth column of columns: the field's own, with the letter of its Data cell after it (data 1 to
 * 9 are DataA to DataI) and, when it has several, the column's number: a doodad's vertR01 with two digits, a leveled
 * field's Cast1 and DataA1 with the level. */
static void W3O_Column(w3ObjData_t const *d, w3ObjField_t const *f, uint32_t r, uint32_t columns, char *out) {
    char const letter[2] = { f->data ? (char)('A' + f->data - 1) : '\0' };
    if (columns == 1) snprintf(out, MAX_PATHLEN, "%s%s", f->field, letter);
    else snprintf(out, MAX_PATHLEN, w3_obj_kinds[d->kind].levels ? "%s%s%u" : "%s%s%02u", f->field, letter, r + 1);
}

/* The field before f that reads the same cells of the same table: every ability's own name for Data A reads DataA1
 * to DataA4, so the 650 specific fields of 1.29.2's AbilityMetaData.slk share 36 cells and a few UnitID ones. */
static w3ObjField_t const *W3O_Shared(w3ObjData_t const *d, w3ObjField_t const *f) {
    for (w3ObjField_t const *o = d->fields; o < f; o++)
        if (o->table == f->table && o->data == f->data && o->repeat == f->repeat && o->list == f->list &&
            !strcasecmp(o->field, f->field))
            return o;
    return NULL;
}

/* One of the list table's own columns as a cell of the rows; its index. */
static int32_t W3O_Extra(w3ObjTable_t *t, cstring_t column, uint32_t *cells) {
    snprintf(t->names + (size_t)*cells * MAX_PATHLEN, MAX_PATHLEN, "%s", column);
    return (int32_t)(*cells)++;
}

/* One SLK table's rows with the cells its fields name: a schema of the id and one CSTR per cell (a repeated field's
 * numbered columns each, fields of the same columns sharing them), and for the kind's list table its version, code,
 * shown and sort columns, read with Stb_SlkLoadBuffer and indexed by id. A column no row has is logged. */
static void W3O_LoadSlk(w3ObjData_t *d, uint32_t ti) {
    w3ObjTable_t *t = &d->tables[ti];
    w3ObjKindInfo_t const *k = &w3_obj_kinds[d->kind];
    uint32_t cells = 0, most = W3O_LIST_CELLS;
    FOR_EACH_ARRAY(w3ObjField_t, f, d->fields) most += f->table == ti ? W3_ObjColumns(d, f) : 0;
    t->schema = calloc(most + 2, sizeof(*t->schema)), t->names = calloc(most + 1, MAX_PATHLEN);
    char *text = W3O_Text(d->read, d->release, w3_obj_sources[t->source].path);
    if (!t->schema || !t->names || !text) return free(text);
    t->schema[0] = (slkField_t){ "", offsetof(w3ObjRow_t, id), STB_SLK_FOURCC };
    FOR_EACH_ARRAY(w3ObjField_t, f, d->fields) {
        uint32_t const columns = W3_ObjColumns(d, f);
        w3ObjField_t const *same = f->table == ti ? W3O_Shared(d, f) : NULL;
        if (f->table != ti) continue;
        f->cell = same ? same->cell : cells;
        FOR_LOOP(r, same ? 0 : columns) W3O_Column(d, f, r, columns, t->names + (size_t)cells++ * MAX_PATHLEN);
    }
    if (k->list && !strcasecmp(k->list, w3_obj_sources[t->source].slk)) {
        t->version = W3O_Extra(t, W3O_VERSION, &cells);
        if (k->code) t->code = W3O_Extra(t, k->code, &cells);
        if (k->shown) t->shown = W3O_Extra(t, k->shown, &cells);
        if (k->sort) t->sort = W3O_Extra(t, k->sort, &cells);
    }
    FOR_EACH_ARRAY(w3ObjField_t, f, d->fields) {
        FOR_LOOP(r, f->table == ti ? W3_ObjColumns(d, f) : 0) t->schema[1 + f->cell + r].list = f->list;
    }
    FOR_LOOP(c, cells) {
        t->schema[1 + c].column = t->names + (size_t)c * MAX_PATHLEN, t->schema[1 + c].type = STB_SLK_STR;
        t->schema[1 + c].offset = (ptrdiff_t)(offsetof(w3ObjRow_t, cells) + c * sizeof(char *));
    }
    t->cells = cells, t->stride = sizeof(w3ObjRow_t) + cells * sizeof(char *);
    t->count = Stb_SlkLoadBuffer(text, t->schema, &t->rows, (uint32_t)t->stride);
    free(text);
    if (!t->count) fprintf(stderr, "objects: %s has no rows\n", w3_obj_sources[t->source].path);
    FS_SLKBuildIndex(&t->index, t->rows, t->count, t->stride);
    FOR_LOOP(c, t->count ? cells : 0) {
        uint32_t r = 0;
        while (r < t->count && !((w3ObjRow_t *)((uint8_t *)t->rows + r * t->stride))->cells[c]) r++;
        if (r == t->count) fprintf(stderr, "objects: no row of %s has a value in column %s\n",
                                   w3_obj_sources[t->source].path, t->schema[1 + c].column);
    }
}

/* The kind's profile files as one INI text, each after the one before; a file the data lacks is logged by W3O_Text. */
static void W3O_LoadProfile(w3ObjData_t *d) {
    size_t len = 0;
    for (cstring_t const *p = w3_obj_kinds[d->kind].profiles; *p; p++) {
        char *text = W3O_Text(d->read, d->release, *p), *grown;
        size_t const n = text ? strlen(text) : 0;
        if (text && !(grown = realloc(d->ptext, len + n + 2))) fprintf(stderr, "objects: out of memory for %s\n", *p);
        else if (text) d->ptext = grown, memcpy(d->ptext + len, text, n), d->ptext[len + n] = '\n', len += n + 1,
                       d->ptext[len] = '\0';
        free(text);
    }
    if (d->ptext && !Stb_IniCacheLoadBuffer(&d->profile, d->ptext)) fprintf(stderr, "objects: the profile files do "
                                                                                    "not parse\n");
}

bool W3_LoadObjData(w3ObjData_t *d, w3ObjKind_t kind, w3ObjEnums_t *e) {
    w3ObjKindInfo_t const *k = &w3_obj_kinds[kind];
    w3ObjField_t *rows = NULL;
    *d = (w3ObjData_t){ .kind = kind, .read = d->read, .release = d->release };
    char *text = W3O_Text(d->read, d->release, k->meta);
    uint32_t const n = text ? Stb_SlkLoadBuffer(text, w3_meta_schema, (void **)&rows, sizeof(*rows)) : 0;
    free(text);
    if (!n) return fprintf(stderr, "objects: %s has no fields\n", k->meta), false;
    d->fields = rows;
    FOR_LOOP(i, n) {
        w3ObjField_t f = rows[i];
        f.use = (f.unit ? W3O_USE_UNIT : 0) | (f.building ? W3O_USE_BUILDING : 0) | (f.hero ? W3O_USE_HERO : 0) |
                (f.item ? W3O_USE_ITEM : 0);
        if (k->use && !(f.use & k->use)) {
            W3O_FreeField(&f);
            continue;
        }
        if ((f.table = W3O_Table(d, f.slk)) == W3O_MAX_TABLES)
            fprintf(stderr, "objects: %s's %.4s names table %s, which the editor does not read\n", k->meta,
                    (char const *)&f.id, f.slk ? f.slk : "(none)");
        f.store = W3_ObjStorage(e, f.type ? f.type : "");
        d->fields[ARRAY_COUNT(d->fields)++] = f;
    }
    FOR_EACH_ARRAY(w3ObjField_t, f, d->fields) f->list = W3O_List(d, f);
    FOR_LOOP(t, d->num_tables) {
        if (w3_obj_sources[d->tables[t].source].path) W3O_LoadSlk(d, t);
        else W3O_LoadProfile(d);
    }
    if (k->effects && (text = W3O_Text(d->read, d->release, k->effects))) {
        ARRAY_COUNT(d->effects) = Stb_SlkLoadBuffer(text, w3_effect_schema, (void **)&d->effects, sizeof(*d->effects));
        if (!ARRAY_COUNT(d->effects)) fprintf(stderr, "objects: %s has no rows\n", k->effects);
        free(text);
    }
    return true;
}

void W3_FreeObjData(w3ObjData_t *d) {
    FOR_LOOP(i, d->num_tables) {
        w3ObjTable_t *t = &d->tables[i];
        if (t->schema) FS_SLKFreeRows(t->schema, t->rows, t->count, t->stride);
        FS_SLKFreeIndex(&t->index), free(t->schema), free(t->names);
    }
    FOR_EACH_ARRAY(w3ObjField_t, f, d->fields) W3O_FreeField(f);
    if (d->effects) FS_SLKFreeRows(w3_effect_schema, d->effects, ARRAY_COUNT(d->effects), sizeof(*d->effects));
    free(d->fields), Stb_IniCacheFree(&d->profile), free(d->ptext);
    *d = (w3ObjData_t){ .kind = d->kind, .read = d->read, .release = d->release };
}

w3ObjField_t const *W3_ObjField(w3ObjData_t const *d, uint32_t id) {
    FOR_EACH_ARRAY(w3ObjField_t, f, d->fields) if (f->id == id) return f;
    return NULL;
}

bool W3_ObjFieldFor(w3ObjField_t const *f, uint32_t use) { return !use || (f->use & use); }

/* Where a comma list's first element ends: its comma or the text's end. A comma inside quotes is the element's own,
 * as in an upgrade's Ubertip="Improves ..., ...","Further improves ...". */
static cstring_t W3O_Comma(cstring_t v) {
    for (bool quoted = false; *v && (quoted || *v != ','); v++) quoted ^= *v == '"';
    return v;
}

/* A text copied without the quotes around it; the Nth comma element when list is N (the last when it has fewer). */
static void W3O_Copy(cstring_t v, uint32_t list, char *out, size_t size) {
    size_t len = strlen(v);
    for (; list; list--) {
        cstring_t const end = W3O_Comma(v);
        if (list == 1 || !*end) {
            len = (size_t)(end - v);
            break;
        }
        v = end + 1;
    }
    if (len >= 2 && v[0] == '"' && v[len - 1] == '"') v++, len -= 2;
    snprintf(out, size, "%.*s", (int)len, v);
}

bool W3_ObjBase(w3ObjData_t const *d, uint32_t id, w3ObjField_t const *f, uint32_t level, char *out, size_t size) {
    cstring_t v = NULL;
    out[0] = '\0';
    if (f->table >= d->num_tables) return false;
    w3ObjTable_t const *t = &d->tables[f->table];
    if (!t->schema) {
        char sec[5], key[MAX_PATHLEN];
        uint32_t const lvl = W3_ObjLeveled(d, f) ? level : 0;
        snprintf(sec, sizeof(sec), "%.4s", (char const *)&id);
        if (f->append && lvl > 1) snprintf(key, sizeof(key), "%s%u", f->field, lvl - 1);
        else snprintf(key, sizeof(key), "%s", f->field);
        if (!(v = Stb_IniCacheFind(&d->profile, sec, key))) return false;
        return W3O_Copy(v, f->append ? 0 : lvl ? lvl : f->list, out, size), true;
    }
    w3ObjRow_t const *row = FS_SLKLookup(&t->index, id);
    uint32_t const r = level ? MIN(level, W3_ObjColumns(d, f)) - 1 : 0;
    if (!row || !(v = row->cells[f->cell + r])) return false;
    snprintf(out, size, "%s", v);
    return true;
}

bool W3_ObjStandard(w3ObjData_t const *d, uint32_t id) {
    FOR_LOOP(t, d->num_tables) if (FS_SLKLookup(&d->tables[t].index, id)) return true;
    return false;
}

uint32_t W3_ObjListed(w3ObjData_t const *d, uint32_t i, bool *tft, bool *hidden) {
    FOR_LOOP(n, d->num_tables) {
        w3ObjTable_t const *t = &d->tables[n];
        if (t->version < 0 || i >= t->count) continue;
        w3ObjRow_t const *row = (w3ObjRow_t const *)((uint8_t const *)t->rows + i * t->stride);
        *tft = row->cells[t->version] && atoi(row->cells[t->version]) == 1;
        *hidden = t->shown >= 0 && row->cells[t->shown] && !atoi(row->cells[t->shown]);
        return row->id;
    }
    return 0;
}

uint32_t W3_ObjCode(w3ObjData_t const *d, uint32_t id) {
    FOR_LOOP(n, d->num_tables) {
        w3ObjTable_t const *t = &d->tables[n];
        w3ObjRow_t const *row = t->code >= 0 ? FS_SLKLookup(&t->index, id) : NULL;
        if (row && row->cells[t->code]) return FS_SLKKey(row->cells[t->code]);
    }
    return 0;
}

cstring_t W3_ObjSort(w3ObjData_t const *d, uint32_t id) {
    FOR_LOOP(n, d->num_tables) {
        w3ObjTable_t const *t = &d->tables[n];
        w3ObjRow_t const *row = t->sort >= 0 ? FS_SLKLookup(&t->index, id) : NULL;
        if (row) return row->cells[t->sort];
    }
    return NULL;
}

/* Whether a comma list of ids names id. */
static bool W3O_Names(cstring_t list, uint32_t id) {
    for (cstring_t v = list; id && v && *v;) {
        size_t const len = strcspn(v, ",");
        if (len == sizeof(id) && !memcmp(v, &id, sizeof(id))) return true;
        v += len + (v[len] == ',');
    }
    return false;
}

bool W3_ObjFieldOf(w3ObjData_t const *d, w3ObjField_t const *f, uint32_t base) {
    uint32_t const code = W3_ObjCode(d, base);
    if (f->specific && f->specific[0]) return W3O_Names(f->specific, base) || W3O_Names(f->specific, code);
    return !W3O_Names(f->exclude, base) && !W3O_Names(f->exclude, code);
}

w3ObjField_t const *W3_ObjEffectField(w3ObjData_t const *d, w3ObjField_t const *f) {
    if (!f->effect || !f->effect[0] || !strcmp(f->effect, W3O_EFFECT_ID)) return NULL;
    FOR_EACH_ARRAY(w3ObjField_t, o, d->fields)
        if (o->slot == f->slot && o->effect && !strcmp(o->effect, W3O_EFFECT_ID)) return o;
    return NULL;
}

w3ObjEffect_t const *W3_ObjEffect(w3ObjData_t const *d, w3ObjField_t const *f, uint32_t effect) {
    FOR_EACH_ARRAY(w3ObjEffect_t, e, d->effects)
        if (e->effect == effect && e->data && f->effect && !strcmp(e->data, f->effect)) return e;
    return NULL;
}

bool W3_ObjParse(objType_t store, cstring_t text, w3ObjValue_t *out) {
    char *end;
    *out = (w3ObjValue_t){ .type = store };
    if (store == OBJ_STRING) return out->v.s = text, true;
    if (store == OBJ_INT) out->v.i = (int32_t)strtol(text, &end, 10);
    else out->v.f = strtof(text, &end);
    while (*end == ' ') end++;
    return *text && !*end;
}

/* TODO: World Editor 1.29.2's digits for reals are not compared beyond the two decimals its fields show. */
void W3_ObjFormat(w3ObjValue_t const *v, char *out, size_t size) {
    float const h = v->type == OBJ_STRING || v->type == OBJ_INT ? 0.f : v->v.f * W3O_REAL_DIGITS;
    if (v->type == OBJ_STRING) snprintf(out, size, "%s", v->v.s ? v->v.s : "");
    else if (v->type == OBJ_INT) snprintf(out, size, "%d", v->v.i);
    else snprintf(out, size, fabsf(h - roundf(h)) < W3O_REAL_SLOP ? "%.2f" : "%.9g", (double)v->v.f);
}

objRecord_t *W3_ObjRecord(objFile_t const *f, uint32_t id) {
    FOR_EACH_ARRAY(objRecord_t, r, f->custom) if (r->id == id) return r;
    FOR_EACH_ARRAY(objRecord_t, r, f->original) if (r->base == id) return r;
    return NULL;
}

objMod_t *W3_ObjMod(objRecord_t const *r, uint32_t field, uint32_t level) {
    if (!r || IS_ARRAY_EMPTY(r->sets)) return NULL;
    FOR_EACH_ARRAY(objMod_t, m, r->sets[0].mods) if (m->id == field && m->level == level) return m;
    return NULL;
}

/* A record's strings, mods and sets freed; the record itself is its array's. */
static void W3O_FreeRecord(objRecord_t *r) {
    FOR_EACH_ARRAY(objSet_t, s, r->sets) {
        FOR_EACH_ARRAY(objMod_t, m, s->mods) if (m->type == OBJ_STRING) free(m->value.s);
        free(s->mods);
    }
    free(r->sets);
}

/* A record appended to one of a file's arrays with one empty set; NULL when memory runs out. */
static objRecord_t *W3O_Append(objRecord_t **arr, uint32_t *count, uint32_t base, uint32_t id) {
    objRecord_t *grown = realloc(*arr, (*count + 1) * sizeof(**arr));
    objSet_t *set = calloc(1, sizeof(*set));
    if (!grown || !set) return free(set), grown ? (*arr = grown, NULL) : NULL;
    *arr = grown;
    grown[*count] = (objRecord_t){ .base = base, .id = id, .sets = set };
    ARRAY_COUNT(grown[*count].sets) = 1;
    return &grown[(*count)++];
}

bool W3_ObjSet(objFile_t *f, w3ObjData_t const *d, uint32_t id, w3ObjField_t const *field, uint32_t level,
               w3ObjValue_t const *v) {
    objRecord_t *r = W3_ObjRecord(f, id);
    char *s = v->type == OBJ_STRING ? strdup(v->v.s ? v->v.s : "") : NULL;
    if (v->type == OBJ_STRING && !s) return false;
    if (!r && W3_ObjStandard(d, id)) r = W3O_Append(&f->original, &ARRAY_COUNT(f->original), id, 0);
    if (r && IS_ARRAY_EMPTY(r->sets) && (r->sets = calloc(1, sizeof(*r->sets)))) ARRAY_COUNT(r->sets) = 1;
    if (!r || IS_ARRAY_EMPTY(r->sets)) return free(s), false;
    objMod_t *m = W3_ObjMod(r, field->id, level), *grown;
    objSet_t *set = &r->sets[0];
    if (!m) {
        if (!(grown = realloc(set->mods, (ARRAY_COUNT(set->mods) + 1) * sizeof(*grown)))) return free(s), false;
        set->mods = grown, m = &grown[ARRAY_COUNT(set->mods)++];
        /* TODO: the end word of 1.29.2's maps is 0 in custom objects and 0 or the base id in standard ones; which
         * World Editor writes when is not settled, so a new modification ends with 0. */
        *m = (objMod_t){ .id = field->id, .level = level, .pointer = field->data };
    } else if (m->type == OBJ_STRING) free(m->value.s);
    m->type = (uint32_t)v->type;
    if (s) m->value.s = s;
    else if (v->type == OBJ_INT) m->value.i = v->v.i;
    else m->value.f = v->v.f;
    return true;
}

bool W3_ObjSetText(objFile_t *f, w3ObjData_t const *d, uint32_t id, w3ObjField_t const *field, uint32_t level,
                   cstring_t text, wtsFile_t *wts) {
    objMod_t const *m = W3_ObjMod(W3_ObjRecord(f, id), field->id, level);
    char *ref = m && m->type == OBJ_STRING && m->value.s ? strdup(m->value.s) : NULL;
    bool ok = (!m || ref) && W3_SetText(&ref, field->stringExt == 1 ? wts : NULL, text);
    w3ObjValue_t const v = { OBJ_STRING, .v.s = ref };
    ok = ok && W3_ObjSet(f, d, id, field, level, &v);
    free(ref);
    return ok;
}

bool W3_ObjReset(objFile_t *f, uint32_t id, uint32_t field, uint32_t level) {
    objRecord_t *r = W3_ObjRecord(f, id);
    objMod_t *m = W3_ObjMod(r, field, level);
    if (!m) return false;
    objSet_t *set = &r->sets[0];
    if (m->type == OBJ_STRING) free(m->value.s);
    memmove(m, m + 1, (size_t)(set->mods + ARRAY_COUNT(set->mods) - m - 1) * sizeof(*m));
    ARRAY_COUNT(set->mods)--;
    bool empty = true;
    FOR_EACH_ARRAY(objSet_t, s, r->sets) empty &= !ARRAY_COUNT(s->mods);
    if (!r->id && empty) W3_ObjRemove(f, id);
    return true;
}

uint32_t W3_ObjNewId(objFile_t const *f, w3ObjData_t const *d, uint32_t base) {
    static char const digits[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ";
    char const letter = w3_obj_kinds[d->kind].letter ? w3_obj_kinds[d->kind].letter : (char)(base & 0xff);
    uint32_t top = 1;
    FOR_LOOP(i, W3O_ID_DIGITS) top *= W3O_ID_BASE;
    FOR_LOOP(n, top) {
        char id[4] = { letter };
        for (uint32_t i = 0, v = n; i < W3O_ID_DIGITS; i++, v /= W3O_ID_BASE)
            id[W3O_ID_DIGITS - i] = digits[v % W3O_ID_BASE];
        uint32_t lo, up;
        memcpy(&lo, id, 4), id[0] ^= 0x20, memcpy(&up, id, 4);
        if (!W3_ObjRecord(f, lo) && !W3_ObjRecord(f, up) && !W3_ObjStandard(d, lo) && !W3_ObjStandard(d, up))
            return id[0] ^= 0x20, memcpy(&lo, id, 4), lo;
    }
    return 0;
}

bool W3_ObjAdd(objFile_t *f, uint32_t base, uint32_t id, objRecord_t const *copy) {
    objRecord_t *r = W3O_Append(&f->custom, &ARRAY_COUNT(f->custom), base, id);
    if (!r) return false;
    if (!copy || IS_ARRAY_EMPTY(copy->sets) || !ARRAY_COUNT(copy->sets[0].mods)) return true;
    objSet_t *set = &r->sets[0];
    set->flag = copy->sets[0].flag;
    if (!(set->mods = malloc(ARRAY_COUNT(copy->sets[0].mods) * sizeof(*set->mods)))) return W3_ObjRemove(f, id), false;
    FOR_EACH_ARRAY(objMod_t, m, copy->sets[0].mods) {
        objMod_t *o = &set->mods[ARRAY_COUNT(set->mods)++];
        *o = *m;
        if (m->type == OBJ_STRING && !(o->value.s = strdup(m->value.s ? m->value.s : "")))
            return ARRAY_COUNT(set->mods)--, W3_ObjRemove(f, id), false;
    }
    return true;
}

bool W3_ObjRemove(objFile_t *f, uint32_t id) {
    objRecord_t *r = W3_ObjRecord(f, id);
    if (!r) return false;
    bool const custom = r >= f->custom && r < f->custom + ARRAY_COUNT(f->custom);
    objRecord_t *arr = custom ? f->custom : f->original;
    uint32_t *count = custom ? &ARRAY_COUNT(f->custom) : &ARRAY_COUNT(f->original);
    W3O_FreeRecord(r);
    memmove(r, r + 1, (size_t)(arr + *count - r - 1) * sizeof(*r));
    (*count)--;
    return true;
}

objFile_t *W3_ObjNewFile(w3ObjKind_t kind) {
    objFile_t *f = calloc(1, sizeof(*f));
    if (f) f->version = 2, f->head.layout = w3_obj_kinds[kind].ext ? W3L_EXT : 0;
    return f;
}
