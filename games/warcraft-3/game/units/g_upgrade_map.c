/*
 * g_upgrade_map.c - a map's own upgrades (war3map.w3q, docs/games/warcraft-3/research-and-upgrades.md): the custom
 * upgrades a map makes from a standard one and the standard ones it changes, as World Editor's Object Editor writes
 * them. CM reads the file into mapInfo_t (originalUpgrades, userCreatedUpgrades) and owns the records while the map is
 * loaded; here each gets a stable UpgradeData_t row, its base's with the map's numbers on it, which G_UpgradeData
 * returns before the table's, and its profile texts (Name, Tip, Art ... one value per level), which FindConfigValue
 * returns before the profile files'. A field the map leaves alone is the base's. The list and position composers
 * (G_MapLevelList, G_MapPosText) serve the map's abilities too (g_ability_map.c).
 */
#include "g_local.h"
#include "g_unitrow.h"

#define MAP_LIST_MAX 8192     // bytes; one text's levels as a comma list: UpgradeMetaData's 100 levels of an icon
                              // path of about 70 bytes; a longer list is cut (logged); abilities' lists too
#define UPGRADE_POS_MAX 24    // bytes; "x,y" of two integers
#define UPGRADE_LIST_KEYS 6   // upgrade_texts rows that are lists: each keeps its composed text
#define G(a, b, c, d) MAKEFOURCC(a, b, c, d)

/* A number or rawcode of UpgradeMetaData.slk the game keeps in UpgradeData_t: the modification's id, the member and
 * how it is stored. A rawcode (an effect, its code) is a string in the map. */
typedef struct {
    uint32_t mod;
    size_t offset;
    bzFieldType_t type;
} upgradeField_t;

/* A profile key the game asks an upgrade's texts by and the modification that holds it. list: the key holds every
 * level's value as one comma list (Name=Iron,Steel,Mithril); else a level past the first has a key of its own, the
 * name and the level less one (Requires, Requires1 ...), UpgradeMetaData's appendIndex. */
typedef struct {
    cstring_t key;
    uint32_t mod;
    bool list;
} upgradeText_t;

/* One upgrade of the map: its row, its base (its own id for a standard upgrade the map changes), the map's record,
 * and the texts composed from it the first time they are asked, kept until the map goes. */
typedef struct {
    UpgradeData_t row;
    uint32_t base;
    unitData_t const *record;
    char *lists[UPGRADE_LIST_KEYS];
    char pos[UPGRADE_POS_MAX];
} mapUpgrade_t;

static upgradeField_t const upgrade_fields[] = {
    { G('g','l','v','l'), offsetof(UpgradeData_t, maxLevel), BZ_FIELD_U32 },
    { G('g','g','l','b'), offsetof(UpgradeData_t, goldBase), BZ_FIELD_U32 },
    { G('g','g','l','m'), offsetof(UpgradeData_t, goldMod), BZ_FIELD_U32 },
    { G('g','l','m','b'), offsetof(UpgradeData_t, lumberBase), BZ_FIELD_U32 },
    { G('g','l','m','m'), offsetof(UpgradeData_t, lumberMod), BZ_FIELD_U32 },
    { G('g','t','i','b'), offsetof(UpgradeData_t, timeBase), BZ_FIELD_U32 },
    { G('g','t','i','m'), offsetof(UpgradeData_t, timeMod), BZ_FIELD_U32 },
    { G('g','i','n','h'), offsetof(UpgradeData_t, inherit), BZ_FIELD_BOOL },
    { G('g','l','o','b'), offsetof(UpgradeData_t, global), BZ_FIELD_BOOL },
    { G('g','c','l','s'), offsetof(UpgradeData_t, upgradeClass), BZ_FIELD_CSTR },
    { G('g','r','a','c'), offsetof(UpgradeData_t, race), BZ_FIELD_CSTR },
    { G('g','e','f','1'), offsetof(UpgradeData_t, effect[0]), BZ_FIELD_FOURCC },
    { G('g','e','f','2'), offsetof(UpgradeData_t, effect[1]), BZ_FIELD_FOURCC },
    { G('g','e','f','3'), offsetof(UpgradeData_t, effect[2]), BZ_FIELD_FOURCC },
    { G('g','e','f','4'), offsetof(UpgradeData_t, effect[3]), BZ_FIELD_FOURCC },
    { G('g','b','a','1'), offsetof(UpgradeData_t, effectBase[0]), BZ_FIELD_FLOAT },
    { G('g','b','a','2'), offsetof(UpgradeData_t, effectBase[1]), BZ_FIELD_FLOAT },
    { G('g','b','a','3'), offsetof(UpgradeData_t, effectBase[2]), BZ_FIELD_FLOAT },
    { G('g','b','a','4'), offsetof(UpgradeData_t, effectBase[3]), BZ_FIELD_FLOAT },
    { G('g','m','o','1'), offsetof(UpgradeData_t, effectMod[0]), BZ_FIELD_FLOAT },
    { G('g','m','o','2'), offsetof(UpgradeData_t, effectMod[1]), BZ_FIELD_FLOAT },
    { G('g','m','o','3'), offsetof(UpgradeData_t, effectMod[2]), BZ_FIELD_FLOAT },
    { G('g','m','o','4'), offsetof(UpgradeData_t, effectMod[3]), BZ_FIELD_FLOAT },
    { G('g','c','o','1'), offsetof(UpgradeData_t, effectCode[0]), BZ_FIELD_FOURCC },
    { G('g','c','o','2'), offsetof(UpgradeData_t, effectCode[1]), BZ_FIELD_FOURCC },
    { G('g','c','o','3'), offsetof(UpgradeData_t, effectCode[2]), BZ_FIELD_FOURCC },
    { G('g','c','o','4'), offsetof(UpgradeData_t, effectCode[3]), BZ_FIELD_FOURCC },
};

/* The lists come first: mapUpgrade_t.lists is indexed as they are. */
static upgradeText_t const upgrade_texts[] = {
    { "Name", G('g','n','a','m'), true },
    { "EditorSuffix", G('g','n','s','f'), true },
    { "Tip", G('g','t','p','1'), true },
    { "Ubertip", G('g','u','b','1'), true },
    { "Hotkey", G('g','h','k','1'), true },
    { "Art", G('g','a','r','1'), true },
    { "Requiresamount", G('g','r','q','c'), false },
    { "Requires", G('g','r','e','q'), false },
};

static cstring_t const upgrade_pos_key = "Buttonpos"; /* "x,y", the modifications gbpx and gbpy */
static uint32_t const upgrade_pos_mods[2] = { G('g','b','p','x'), G('g','b','p','y') };

static mapUpgrade_t *map_upgrades;
static uint32_t map_upgrade_count;
static uint32_t map_upgrade_asking; /* the standard upgrade whose own profile text is being read: the map's is not */

static mapUpgrade_t *FindMapUpgrade(uint32_t id) {
    FOR_LOOP(i, map_upgrade_count) if (map_upgrades[i].row.id == id) return &map_upgrades[i];
    return NULL;
}

UpgradeData_t const *G_MapUpgradeData(uint32_t id) {
    mapUpgrade_t const *u = FindMapUpgrade(id);
    return u ? &u->row : NULL;
}

/* A record's modification of one field at one level, at any level for lvl -1; upgrades and abilities alike. */
unitModification_t const *G_MapObjectMod(unitData_t const *record, uint32_t id, int32_t lvl) {
    FOR_LOOP(i, record->numbeOfModifications) {
        unitModification_t const *m = &record->modifications[i];
        if (m->modID == id && (lvl < 0 || m->level == (uint32_t)lvl) && m->data) return m;
    }
    return NULL;
}

/* One modification onto the row; false when it is no field of upgrade_fields. A value stored as another type than
 * the field's is logged and left out. */
static bool ApplyUpgradeField(UpgradeData_t *row, mapInfo_t const *info, unitModification_t const *mod) {
    FOR_LOOP(i, sizeof(upgrade_fields) / sizeof(*upgrade_fields)) {
        upgradeField_t const *f = &upgrade_fields[i];
        uint8_t *dest = (uint8_t *)row + f->offset;
        bool const number = mod->type == mod_int || mod->type == mod_real || mod->type == mod_unreal;
        bool const boolean = mod->type == mod_int || mod->type == mod_bool;
        if (f->mod != mod->modID) continue;
        if (!mod->data || (f->type == BZ_FIELD_CSTR || f->type == BZ_FIELD_FOURCC ? !UnitModificationString(mod)
                           : f->type == BZ_FIELD_FLOAT ? !number
                           : f->type == BZ_FIELD_BOOL ? !boolean : mod->type != mod_int)) {
            fprintf(stderr, "G_SetMapUpgradeOverrides: %.4s's %.4s is stored as type %d, not its field's\n",
                    (char const *)&row->id, (char const *)&mod->modID, (int)mod->type);
            return true;
        }
        if (f->type == BZ_FIELD_U32) *(int32_t *)dest = *(int32_t const *)mod->data;
        else if (f->type == BZ_FIELD_BOOL)
            *(bool *)dest = (mod->type == mod_bool ? *(uint8_t const *)mod->data : *(int32_t const *)mod->data) != 0;
        else if (f->type == BZ_FIELD_FLOAT)
            *(float *)dest = mod->type == mod_int ? (float)*(int32_t const *)mod->data : *(float const *)mod->data;
        else if (f->type == BZ_FIELD_CSTR) *(cstring_t *)dest = G_MapString(info, (cstring_t)mod->data);
        else {
            /* A rawcode: four characters, or nothing (World Editor's None). World Editor may store
             * war3map.w3q strings indirectly as TRIGSTR_NNN references into war3map.wts. */
            cstring_t const text = G_MapString(info, (cstring_t)mod->data);
            uint32_t code = 0;
            if (text && strlen(text) == sizeof(code)) memcpy(&code, text, sizeof(code));
            *(uint32_t *)dest = code;
        }
        return true;
    }
    return false;
}

static bool UpgradeTextMod(uint32_t id) {
    FOR_LOOP(i, sizeof(upgrade_texts) / sizeof(*upgrade_texts)) if (upgrade_texts[i].mod == id) return true;
    return id == upgrade_pos_mods[0] || id == upgrade_pos_mods[1];
}

/* One upgrade of the map: base's row with the record's numbers on it. A modification that is neither a number nor a
 * text the game reads is logged. */
static void AddMapUpgrade(mapInfo_t const *info, unitData_t const *record, uint32_t id, uint32_t base_id) {
    /* Retail 1.29.2: custom upgrades start from the stock UpgradeData row rather than an edited original (#2825). */
    UpgradeData_t const *base = G_StandardUpgradeData(base_id);
    if (!base) base = G_MapUpgradeData(base_id);
    if (!base) {
        fprintf(stderr, "G_SetMapUpgradeOverrides: no UpgradeData row %.4s for the map's %.4s\n",
                (char const *)&base_id, (char const *)&id);
        return;
    }
    mapUpgrade_t *u = &map_upgrades[map_upgrade_count++];
    *u = MAKE(mapUpgrade_t, .row = *base, .base = base_id, .record = record);
    u->row.id = id;
    FOR_LOOP(i, record->numbeOfModifications) {
        unitModification_t const *mod = &record->modifications[i];
        if (!ApplyUpgradeField(&u->row, info, mod) && !UpgradeTextMod(mod->modID))
            fprintf(stderr, "G_SetMapUpgradeOverrides: %.4s's %.4s is no upgrade field the game reads\n",
                    (char const *)&id, (char const *)&mod->modID);
    }
}

/* The map's upgrades from its object data, the standard ones it changes first so a custom upgrade of one starts from
 * the changed row, as custom units do (G_SetMapUnitOverrides). NULL lets them go. */
void G_SetMapUpgradeOverrides(mapInfo_t const *info) {
    FOR_LOOP(i, map_upgrade_count) FOR_LOOP(t, UPGRADE_LIST_KEYS) free(map_upgrades[i].lists[t]);
    free(map_upgrades), map_upgrades = NULL, map_upgrade_count = 0;
    uint32_t const n = info ? info->num_originalUpgrades + info->num_userCreatedUpgrades : 0;
    if (!n) return;
    if (!(map_upgrades = calloc(n, sizeof(*map_upgrades)))) {
        fprintf(stderr, "G_SetMapUpgradeOverrides: could not allocate %u map upgrades\n", (unsigned)n);
        return;
    }
    FOR_LOOP(i, info->num_originalUpgrades)
        AddMapUpgrade(info, &info->originalUpgrades[i], info->originalUpgrades[i].originalUnitID,
                      info->originalUpgrades[i].originalUnitID);
    FOR_LOOP(i, info->num_userCreatedUpgrades)
        AddMapUpgrade(info, &info->userCreatedUpgrades[i], info->userCreatedUpgrades[i].newUnitID,
                      info->userCreatedUpgrades[i].originalUnitID);
}

/* The base's value of a profile key: a custom upgrade's base's (the map's, when the map changes the base too), a
 * changed standard upgrade's own from the profile files. It is composed with the map's edits for every player, so
 * the player's own CustomKeys.txt is not read (G_DataConfigValue). */
static cstring_t UpgradeBaseText(mapUpgrade_t const *u, cstring_t key) {
    char code[5] = { 0 };
    uint32_t const was = map_upgrade_asking;
    memcpy(code, &u->base, 4);
    /* Custom upgrades read stock profile text when based on a stock upgrade (skipping originalUpgrades edits). */
    if (u->base == u->row.id || G_StandardUpgradeData(u->base)) map_upgrade_asking = u->base;
    cstring_t const value = G_DataConfigValue(code, key);
    map_upgrade_asking = was;
    return value;
}

/* The nth element (1 on) of a comma list, the last when it has fewer, without the quotes around it; a comma inside
 * quotes is the element's own, as in Ubertip="Improves ..., ...","Further improves ...". */
static void MapListItem(cstring_t list, uint32_t n, char *out, size_t size) {
    cstring_t v = list, end;
    for (;; v = end + 1) {
        bool quoted = false;
        for (end = v; *end && (quoted || *end != ','); end++) quoted ^= *end == '"';
        if (n-- <= 1 || !*end) break;
    }
    size_t len = (size_t)(end - v);
    if (len >= 2 && v[0] == '"' && v[len - 1] == '"') v++, len -= 2;
    snprintf(out, size, "%.*s", (int)len, v);
}

/* A list key's value over an object's levels: each level's own modification (a war3map.wts reference as its text),
 * else the base's element of that level; an element with a comma in quotes. Composed into *cache, kept until the map
 * goes; the caller has checked the map sets a level. */
cstring_t G_MapLevelList(mapText_t const *text, char **cache) {
    char list[MAP_LIST_MAX], item[MAP_LIST_MAX];
    size_t at = 0;
    for (uint32_t lvl = 1; lvl <= MAX(1, text->levels); lvl++) {
        unitModification_t const *mod = G_MapObjectMod(text->record, text->mod[0], (int32_t)lvl);
        if (mod && UnitModificationString(mod)) snprintf(item, sizeof(item), "%s", G_LevelString((cstring_t)mod->data));
        else if (mod && mod->type == mod_char) item[0] = *(char const *)mod->data, item[1] = '\0';
        else MapListItem(text->base ? text->base : "", lvl, item, sizeof(item));
        cstring_t const quote = strchr(item, ',') ? "\"" : "";
        int const wrote = snprintf(list + at, sizeof(list) - at, "%s%s%s%s", at ? "," : "", quote, item, quote);
        if (wrote < 0 || (size_t)wrote >= sizeof(list) - at) {
            fprintf(stderr, "G_MapLevelList: %.4s's %s is cut at level %u of %u\n", (char const *)&text->id, text->key, (unsigned)lvl, (unsigned)text->levels);
            list[at] = '\0';
            break;
        }
        at += (size_t)wrote;
    }
    if (!(*cache = strdup(list)))
        fprintf(stderr, "G_MapLevelList: out of memory for %.4s's %s\n", (char const *)&text->id, text->key);
    return *cache;
}

/* A list key's value for the upgrade's levels. NULL when the map sets no level. */
static cstring_t UpgradeList(mapUpgrade_t *u, uint32_t t) {
    upgradeText_t const *text = &upgrade_texts[t];
    if (u->lists[t]) return u->lists[t];
    if (!G_MapObjectMod(u->record, text->mod, -1)) return NULL;
    mapText_t const list = { .record = u->record, .id = u->row.id, .mod = { text->mod },
                             .levels = (uint32_t)MAX(1, u->row.maxLevel), .key = text->key,
                             .base = UpgradeBaseText(u, text->key) };
    return G_MapLevelList(&list, &u->lists[t]);
}

/* "x,y" of two modifications at level 0 (Buttonpos: gbpx and gbpy, abpx and abpy), the one the map leaves alone from
 * the base's "x,y". */
void G_MapPosText(mapText_t const *text, char *out, size_t size) {
    int32_t pos[2] = { 0, 0 };
    if (text->base && sscanf(text->base, "%d,%d", &pos[0], &pos[1]) < 1)
        fprintf(stderr, "G_MapPosText: %.4s's base %s %s is not x,y\n", (char const *)&text->id, text->key, text->base);
    FOR_LOOP(i, 2) {
        unitModification_t const *mod = G_MapObjectMod(text->record, text->mod[i], -1);
        if (mod && mod->type == mod_int) pos[i] = *(int32_t const *)mod->data;
    }
    snprintf(out, size, "%d,%d", (int)pos[0], (int)pos[1]);
}

/* Buttonpos as "x,y". NULL when the map sets neither gbpx nor gbpy. */
static cstring_t UpgradePos(mapUpgrade_t *u) {
    if (!G_MapObjectMod(u->record, upgrade_pos_mods[0], 0) && !G_MapObjectMod(u->record, upgrade_pos_mods[1], 0))
        return NULL;
    mapText_t const pos = { .record = u->record, .id = u->row.id, .mod = { upgrade_pos_mods[0], upgrade_pos_mods[1] },
                            .key = upgrade_pos_key, .base = UpgradeBaseText(u, upgrade_pos_key) };
    G_MapPosText(&pos, u->pos, sizeof(u->pos));
    return u->pos;
}

/* A profile text of one of the map's upgrades, as FindConfigValue is asked for it; NULL for any other object, and
 * for a standard upgrade's field the map leaves alone (the profile files have it). */
cstring_t G_MapUpgradeText(cstring_t category, cstring_t field) {
    uint32_t id;
    mapUpgrade_t *u;
    cstring_t value = NULL;
    if (!map_upgrade_count || !category || !field || strlen(category) != sizeof(id)) return NULL;
    memcpy(&id, category, sizeof(id));
    if (id == map_upgrade_asking || !(u = FindMapUpgrade(id))) return NULL;
    if (!strcasecmp(field, upgrade_pos_key)) value = UpgradePos(u);
    FOR_LOOP(t, value ? 0 : sizeof(upgrade_texts) / sizeof(*upgrade_texts)) {
        upgradeText_t const *text = &upgrade_texts[t];
        size_t const len = strlen(text->key);
        char *end;
        if (text->list && !strcasecmp(field, text->key)) value = UpgradeList(u, t);
        if (text->list || strncasecmp(field, text->key, len)) continue;
        /* Requires is level 1's key, Requires1 level 2's: the number after the name is the level less one. */
        uint32_t const lvl = (uint32_t)strtoul(field + len, &end, 10) + 1;
        unitModification_t const *mod = *end ? NULL : G_MapObjectMod(u->record, text->mod, (int32_t)lvl);
        if (mod && UnitModificationString(mod)) value = (cstring_t)mod->data;
    }
    if (value || u->base == id) return value;
    char parent[5] = { 0 };
    uint32_t const was = map_upgrade_asking;
    memcpy(parent, &u->base, 4);
    if (G_StandardUpgradeData(u->base)) map_upgrade_asking = u->base;
    value = FindConfigValue(parent, field);
    map_upgrade_asking = was;
    return value;
}
