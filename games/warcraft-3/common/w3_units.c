/*
 * w3_units.c - a unit, building, hero, item or start location as World Editor 1.29.2 places it
 * (docs/editor/units-and-items.md). The rules were read off the 30,516 placements of war3mapUnits.doo in the 187 maps
 * the 1.29.2 install ships; maptool -units counts how many keep each:
 *   - variation 0 and scale 1 on every axis;
 *   - facing: buildings, items and start locations Units\MiscData.txt's BuildingAngle (270 degrees), units and heroes
 *     a random angle from 0 to 2 pi;
 *   - grid: a building puts its UnitData.slk pathTex's lower-left corner on the 64-unit grid from the map's corner, as
 *     a doodad does (W3_PutOnGrid); a start location the same with UI\WorldEditData.txt's StartLocPathingTexture;
 *     units, heroes and items stay where they are clicked;
 *   - z: the ground between the cell's four vertices;
 *   - flags 2, life and mana -1 (the unit's own), gold 12500, acquire range Normal (-1) or Camp (-2) for a Neutral
 *     Hostile unit, level 1 with no attributes, no item table or sets, nothing carried, random 0 with the level word 1,
 *     no custom colour or waygate; an item and a start location take 0 for gold, acquire range and level, an item 0
 *     for life and mana too. Maps saved before 1.29 give a start location life and mana 0; 1.29's World Editor -1.
 */
#include "games/warcraft-3/common/w3_units.h"
#include <math.h>
#include <stdlib.h>
#include <ctype.h>


static slkField_t const w3_unitdata_schema[] = {
    { "", offsetof(w3UnitRow_t, id), STB_SLK_FOURCC },
    { "race", offsetof(w3UnitRow_t, race), STB_SLK_STR },
    { "pathTex", offsetof(w3UnitRow_t, pathTex), STB_SLK_STR },
    { "movetp", offsetof(w3UnitRow_t, movetp), STB_SLK_STR },
    { "version", offsetof(w3UnitRow_t, version), STB_SLK_INT },
    { NULL, 0, 0 },
};

static slkField_t const w3_unitui_schema[] = {
    { "", offsetof(w3UnitRow_t, id), STB_SLK_FOURCC },
    { "campaign", offsetof(w3UnitRow_t, campaign), STB_SLK_BOOL },
    { "special", offsetof(w3UnitRow_t, special), STB_SLK_BOOL },
    { "inEditor", offsetof(w3UnitRow_t, inEditor), STB_SLK_BOOL },
    { "hiddenInEditor", offsetof(w3UnitRow_t, hidden), STB_SLK_BOOL },
    { "hostilePal", offsetof(w3UnitRow_t, hostile), STB_SLK_INT },
    { "teamColor", offsetof(w3UnitRow_t, color), STB_SLK_INT, NULL, "-1" },
    { NULL, 0, 0 },
};

static slkField_t const w3_unitbalance_schema[] = {
    { "", offsetof(w3UnitRow_t, id), STB_SLK_FOURCC },
    { "isbldg", offsetof(w3UnitRow_t, building), STB_SLK_BOOL },
    { "tilesets", offsetof(w3UnitRow_t, tilesets), STB_SLK_STR },
    { "HP", offsetof(w3UnitRow_t, hp), STB_SLK_INT },
    { "manaN", offsetof(w3UnitRow_t, mana), STB_SLK_INT },
    { "level", offsetof(w3UnitRow_t, level), STB_SLK_INT },
    { "STR", offsetof(w3UnitRow_t, stats[0]), STB_SLK_INT },
    { "AGI", offsetof(w3UnitRow_t, stats[1]), STB_SLK_INT },
    { "INT", offsetof(w3UnitRow_t, stats[2]), STB_SLK_INT },
    { NULL, 0, 0 },
};

static slkField_t const w3_unitabil_schema[] = {
    { "", offsetof(w3UnitRow_t, id), STB_SLK_FOURCC },
    { "abilList", offsetof(w3UnitRow_t, abilities), STB_SLK_STR },
    { NULL, 0, 0 },
};

static slkField_t const w3_item_schema[] = {
    { "", offsetof(w3ItemRow_t, id), STB_SLK_FOURCC },
    { "class", offsetof(w3ItemRow_t, cls), STB_SLK_STR },
    { "Level", offsetof(w3ItemRow_t, level), STB_SLK_INT },
    { "version", offsetof(w3ItemRow_t, version), STB_SLK_INT },
    { NULL, 0, 0 },
};

/* The pathing flags that refuse a movement type (UnitData.slk's movetp) a cell when the cell has all of them: a
 * flyer goes where the air is open, a ship where there is water, an amphibian where there is ground or water. Any
 * other type, and an item, walks. */
static struct {
    cstring_t name;
    uint8_t mask;
} const w3_moves[] = {
    { "fly", WC3_PATH_UNFLYABLE },
    { "float", WC3_PATH_UNSWIMMABLE },
    { "amph", WC3_PATH_UNWALKABLE | WC3_PATH_UNSWIMMABLE },
};

/* The unit tables: UnitData.slk's rows are the units, the other two add their columns to the row of the same id. */
static w3TableDef_t const w3_unit_tables[] = {
    { "Units\\UnitData.slk", w3_unitdata_schema, sizeof(w3UnitRow_t) },
    { "Units\\UnitUI.slk", w3_unitui_schema, sizeof(w3UnitRow_t) },
    { "Units\\UnitBalance.slk", w3_unitbalance_schema, sizeof(w3UnitRow_t) },
    { "Units\\UnitAbilities.slk", w3_unitabil_schema, sizeof(w3UnitRow_t) },
};

static w3TableDef_t const w3_item_table = { "Units\\ItemData.slk", w3_item_schema, sizeof(w3ItemRow_t) };

/* The INI values World Editor places with: the file, section and key. */
static struct {
    cstring_t file, section, key;
} const w3_unit_values[] = {
    { "Units\\MiscData.txt", "Misc", "BuildingAngle" },
    { "UI\\WorldEditData.txt", "WorldEditMisc", "StartLocPathingTexture" },
};

static cstring_t const w3_unit_rule_names[W3_UR_COUNT] = {
    [W3_UR_VARIATION] = "variation",
    [W3_UR_FACING] = "facing",
    [W3_UR_SCALE] = "scale",
    [W3_UR_GRID] = "grid",
    [W3_UR_Z] = "z",
    [W3_UR_FLAGS] = "flags",
    [W3_UR_LIFE] = "life",
    [W3_UR_GOLD] = "gold",
    [W3_UR_ACQUIRE] = "acquire",
    [W3_UR_LEVEL] = "level",
    [W3_UR_DROPS] = "drops",
    [W3_UR_INVENTORY] = "inventory",
    [W3_UR_RANDOM] = "random",
    [W3_UR_INDEX] = "index",
};

/* The bytes a schema field takes in its row. */
static size_t W3_FieldSize(bzFieldType_t type) {
    return type == BZ_FIELD_CSTR ? sizeof(char *) : type == BZ_FIELD_BOOL ? sizeof(bool) : sizeof(uint32_t);
}

/* Move the columns schema reads (but the id) from src's rows to the row of the same id in t's units; a row the units
 * lack is logged. */
static void W3_JoinUnits(w3UnitTables_t *t, w3TableDef_t const *def, w3UnitRow_t *src, uint32_t count) {
    uint32_t lost = 0;
    FOR_LOOP(i, count) {
        w3UnitRow_t *dst = FS_SLKLookup(&t->uindex, src[i].id);
        lost += !dst;
        for (slkField_t const *f = def->schema + 1; dst && f->column; f++) {
            memcpy((uint8_t *)dst + f->offset, (uint8_t *)&src[i] + f->offset, W3_FieldSize(f->type));
            memset((uint8_t *)&src[i] + f->offset, 0, W3_FieldSize(f->type));
        }
    }
    if (lost) fprintf(stderr, "tables: %s has %u units Units\\UnitData.slk lacks\n", def->file, lost);
}

/* A value of an INI file of the data; NULL, logged, when the data lacks it. The cache is the caller's to free. */
static cstring_t W3_IniValue(w3PathTables_t const *t, uint32_t which, stbIniCache_t *ini, char **text) {
    void *buf;
    int const size = t->read(w3_unit_values[which].file, &buf);
    *text = size >= 0 ? malloc((size_t)size + 1) : NULL;
    if (*text) memcpy(*text, buf, (size_t)size), (*text)[size] = '\0';
    if (size >= 0) t->release(buf);
    cstring_t const value = *text && Stb_IniCacheLoadBuffer(ini, *text) ?
                            Stb_IniCacheFind(ini, w3_unit_values[which].section, w3_unit_values[which].key) : NULL;
    if (!value) fprintf(stderr, "tables: %s has no %s in [%s]\n", w3_unit_values[which].file, w3_unit_values[which].key,
                        w3_unit_values[which].section);
    return value;
}

bool W3_LoadUnitTables(w3UnitTables_t *t) {
    w3UnitRow_t *rows;
    stbIniCache_t ini = { 0 };
    char *text;
    ARRAY_COUNT(t->units) = W3_ReadTable(t->path, &w3_unit_tables[0], (void **)&t->units);
    FS_SLKBuildIndex(&t->uindex, t->units, ARRAY_COUNT(t->units), sizeof(w3UnitRow_t));
    bool all = ARRAY_COUNT(t->units) > 0;
    for (uint32_t i = 1; i < sizeof(w3_unit_tables) / sizeof(*w3_unit_tables); i++) {
        uint32_t const n = W3_ReadTable(t->path, &w3_unit_tables[i], (void **)&rows);
        W3_JoinUnits(t, &w3_unit_tables[i], rows, n);
        FS_SLKFreeRows(w3_unit_tables[i].schema, rows, n, sizeof(w3UnitRow_t));
        all &= n > 0;
    }
    ARRAY_COUNT(t->items) = W3_ReadTable(t->path, &w3_item_table, (void **)&t->items);
    FS_SLKBuildIndex(&t->iindex, t->items, ARRAY_COUNT(t->items), sizeof(w3ItemRow_t));
    cstring_t const angle = W3_IniValue(t->path, 0, &ini, &text);
    t->facing = (float)DEG2RAD(angle ? atof(angle) : 0);
    Stb_IniCacheFree(&ini), free(text);
    cstring_t const start = W3_IniValue(t->path, 1, &ini, &text);
    /* StartLocPathingTexture names PathTextures\16x16Simple.blp, which no 1.29.2 archive holds; W3_PathFoot reads
     * its .tga, as retail reads every .blp pathing texture (asset_names.h). It puts 1,030 of the 1,031 start locations
     * of the 1.29.2 maps on their grid. */
    t->start = start ? W3_FootNamed(t->path, start) : NULL;
    Stb_IniCacheFree(&ini), free(text);
    return all && ARRAY_COUNT(t->items) && angle && t->start;
}

void W3_FreeUnitTables(w3UnitTables_t *t) {
    /* The joined columns' strings moved into the units, so a unit owns all three tables' strings. */
    FOR_EACH_ARRAY(w3UnitRow_t, u, t->units) free(u->race), free(u->pathTex), free(u->movetp), free(u->tilesets), free(u->abilities);
    free(t->units);
    FS_SLKFreeRows(w3_item_schema, t->items, ARRAY_COUNT(t->items), sizeof(w3ItemRow_t));
    FS_SLKFreeIndex(&t->uindex), FS_SLKFreeIndex(&t->iindex);
    t->units = NULL, t->items = NULL, ARRAY_COUNT(t->units) = ARRAY_COUNT(t->items) = 0, t->start = NULL;
}

w3UnitRow_t const *W3_UnitRow(w3UnitTables_t const *t, uint32_t id) { return FS_SLKLookup(&t->uindex, id); }
w3ItemRow_t const *W3_ItemRow(w3UnitTables_t const *t, uint32_t id) { return FS_SLKLookup(&t->iindex, id); }

bool W3_UnitHas(w3UnitRow_t const *u, uint32_t ability) {
    for (cstring_t s = u ? u->abilities : NULL; s && *s; s += strcspn(s, ","), s += *s == ',')
        if (strcspn(s, ",") == 4 && FS_SLKKey(s) == ability) return true;
    return false;
}

bool W3_UnitKind(w3UnitTables_t const *t, uint32_t id, w3UnitKind_t *kind) {
    w3UnitRow_t const *u = W3_UnitRow(t, id);
    *kind = id == (uint32_t)W3_START_LOCATION ? W3_UK_START : W3_ItemRow(t, id) ? W3_UK_ITEM : !u ? W3_UK_COUNT :
            u->building ? W3_UK_BUILDING : isupper((uint8_t)id) ? W3_UK_HERO : W3_UK_UNIT;
    return *kind != W3_UK_COUNT;
}

bool W3_UnitSiteOf(w3UnitTables_t *t, uint32_t id, w3UnitSite_t *site) {
    if (!W3_UnitKind(t, id, &site->kind)) return false;
    w3UnitRow_t const *u = W3_UnitRow(t, id);
    site->id = id, site->facing = t->facing, site->move = WC3_PATH_UNWALKABLE;
    FOR_LOOP(i, sizeof(w3_moves) / sizeof(*w3_moves))
        if (u && u->movetp && !strcasecmp(u->movetp, w3_moves[i].name)) site->move = w3_moves[i].mask;
    site->foot = site->kind == W3_UK_START ? t->start : site->kind == W3_UK_BUILDING ? W3_FootNamed(t->path, u->pathTex)
                                                                                      : NULL;
    return true;
}

uint32_t W3_NeutralSlot(w3iFile_t const *w3i) {
    if (!w3i) return MAP_CLASSIC_PLAYER_SLOTS;
    bool wide = w3i->format >= MAP_WIDE_INFO_FORMAT || w3i->editor >= MAP_WIDE_EDITOR;
    FOR_EACH_ARRAY(w3iPlayer_t, p, w3i->playerList) wide |= p->number >= MAP_CLASSIC_PLAYER_SLOTS;
    return wide ? MAP_WIDE_PLAYER_SLOTS : MAP_CLASSIC_PLAYER_SLOTS;
}

/* Whether a kind takes a unit's life, gold, acquire range and level, or 0 as an item and a start location do. */
static bool W3_Living(w3UnitKind_t kind) { return kind != W3_UK_ITEM && kind != W3_UK_START; }
bool W3_FixedFacing(w3UnitKind_t kind) { return kind != W3_UK_UNIT && kind != W3_UK_HERO; }

/* The acquire range a new placement takes. TODO: of the 21,485 Neutral Hostile units of the 1.29.2 maps 12,764 are
 * Camp and 8,721 Normal, camp by camp; which World Editor gives a new one the maps cannot tell, Camp is the more. */
static float W3_Acquire(w3UnitSite_t const *site) {
    return !W3_Living(site->kind) ? 0 : site->hostile && site->kind == W3_UK_UNIT ? W3_ACQUIRE_CAMP : W3_ACQUIRE_NORMAL;
}

dooUnit_t W3_NewUnit(w3UnitSite_t const *site, float const pos[2], uint32_t *seed) {
    bool const living = W3_Living(site->kind);
    float const drawn = W3_FixedFacing(site->kind) ? site->facing : W3_Fraction(seed, false) * 2 * (float)M_PI;
    float const angle = site->turn ? *site->turn : drawn;
    dooUnit_t u = {
        .id = site->id,
        .pos = { pos[0], pos[1], 0 },
        .angle = angle,
        .scale = { 1, 1, 1 },
        .skin = site->id,
        .flags = W3_PLACE_FLAGS,
        .player = site->player,
        .life = site->kind != W3_UK_ITEM ? W3_UNIT_OWN : 0,
        .mana = site->kind != W3_UK_ITEM ? W3_UNIT_OWN : 0,
        .dropTable = site->subver >= 11 ? (uint32_t)W3_NO_INDEX : 0,
        .gold = living ? W3_UNIT_GOLD : 0,
        .acquire = W3_Acquire(site),
        .level = living ? W3_UNIT_LEVEL : 0,
        .randLevel = W3_UNIT_RANDLEVEL,
        .color = (uint32_t)W3_NO_INDEX,
        .waygate = (uint32_t)W3_NO_INDEX,
    };
    if (site->foot) W3_PutOnGrid(site->w3e, site->foot, angle, u.pos);
    u.pos[2] = W3_GroundZ(site->w3e, NULL, u.pos);
    return u;
}

uint32_t W3_UnitCheck(w3UnitSite_t const *site, dooUnit_t const *u) {
    bool const living = W3_Living(site->kind);
    bool facing = u->angle >= 0 && u->angle < 2 * (float)M_PI;
    if (W3_FixedFacing(site->kind)) facing = fabsf(u->angle - site->facing) <= W3_UNIT_EPSILON;
    bool scale = true;
    FOR_LOOP(i, 3) scale &= fabsf(u->scale[i] - 1) <= W3_UNIT_EPSILON;
    bool const keeps[W3_UR_COUNT] = {
        [W3_UR_VARIATION] = !u->variation,
        [W3_UR_FACING] = facing,
        [W3_UR_SCALE] = scale,
        [W3_UR_GRID] = !site->foot || W3_OnGrid(site->w3e, site->foot, u->angle, u->pos),
        [W3_UR_Z] = fabsf(u->pos[2] - W3_GroundZ(site->w3e, NULL, u->pos)) <= W3_UNIT_EPSILON,
        [W3_UR_FLAGS] = u->flags == W3_PLACE_FLAGS && !u->unknown[0] && !u->unknown[1],
        [W3_UR_LIFE] = u->life == (site->kind != W3_UK_ITEM ? W3_UNIT_OWN : 0) && u->mana == u->life,
        [W3_UR_GOLD] = u->gold == (living ? W3_UNIT_GOLD : 0u),
        [W3_UR_ACQUIRE] = u->acquire == W3_Acquire(site),
        [W3_UR_LEVEL] = u->level == (living ? W3_UNIT_LEVEL : 0u) && !u->stats[0] && !u->stats[1] && !u->stats[2],
        [W3_UR_DROPS] = (site->subver < 11 || u->dropTable == (uint32_t)W3_NO_INDEX) && IS_ARRAY_EMPTY(u->drops),
        [W3_UR_INVENTORY] = IS_ARRAY_EMPTY(u->items) && IS_ARRAY_EMPTY(u->abilities),
        [W3_UR_RANDOM] = !u->random && u->randLevel == W3_UNIT_RANDLEVEL,
        [W3_UR_INDEX] = u->color == (uint32_t)W3_NO_INDEX && u->waygate == (uint32_t)W3_NO_INDEX,
    };
    uint32_t broken = 0;
    FOR_LOOP(i, W3_UR_COUNT) broken |= keeps[i] ? 0 : 1u << i;
    return broken;
}

cstring_t W3_UnitRuleName(w3UnitRule_t rule) { return rule < W3_UR_COUNT ? w3_unit_rule_names[rule] : "?"; }

static cstring_t const w3_unit_fields[W3_UF_COUNT] = {
    [W3_UF_OWNER] = "owner",
    [W3_UF_FACING] = "facing",
    [W3_UF_LIFE] = "life",
    [W3_UF_MANA] = "mana",
    [W3_UF_LEVEL] = "level",
    [W3_UF_GOLD] = "gold",
};

w3UnitField_t W3_UnitFieldByName(cstring_t name) {
    FOR_LOOP(f, W3_UF_COUNT) if (!strcmp(w3_unit_fields[f], name)) return f;
    return W3_UF_COUNT;
}

/* The one writer of the dialog's numbers, shared with maptool -units -set so its maps keep what the dialog writes. */
void W3_SetUnitField(dooUnit_t *u, w3UnitRow_t const *row, w3UnitSet_t const *set) {
    double const v = set->value;
    int32_t const n = (int32_t)v;
    switch (set->field) {
    case W3_UF_OWNER: u->player = (uint32_t)MAX(n, 0); break;
    case W3_UF_FACING: u->angle = W3_Radians(v); break;
    case W3_UF_LIFE: u->life = n >= W3_UNIT_FULL ? W3_UNIT_OWN : MAX(n, 1); break;
    case W3_UF_MANA: u->mana = row && n == (int32_t)row->mana ? W3_UNIT_OWN : MAX(n, 0); break;
    case W3_UF_LEVEL: u->level = (uint32_t)MAX(1, set->max_level ? MIN(n, (int32_t)set->max_level) : n); break;
    case W3_UF_GOLD: u->gold = (uint32_t)MAX(n, 0); break;
    default: break;
    }
}
