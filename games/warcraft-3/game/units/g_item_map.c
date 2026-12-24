/*
 * g_item_map.c - a map's own item profile texts and button positions (war3map.w3t).
 *
 * Only numeric ItemData.slk fields land in map_item_data_overrides (g_metadata.c); item presentation
 * fields (Art, Tip, Ubertip, Description, Name, Hotkey, Buttonpos via ubpx/ubpy) and instant-restock
 * markers live on the map's w3t records. Single-axis ubpx/ubpy overrides compose over the base item's
 * Buttonpos (defaulting omitted stock Buttonpos to 0,0), matching Warcraft III 1.29.2 (#2815).
 */
#include "g_local.h"

#define ITEM_MAP_DEPTH 16 // maximum custom-to-base inheritance hops before guarding against loops
#define ITEM_POS_MAX 24   // bytes; "x,y" of two integers

static uint32_t map_item_asking; /* standard item whose own stock profile text is being read */

static unitData_t const *FindMapCustomItemRecord(mapInfo_t const *info, uint32_t id) {
    FOR_LOOP(i, info->num_userCreatedItems)
        if (info->userCreatedItems[i].newUnitID == id) return info->userCreatedItems + i;
    return NULL;
}

static unitData_t const *FindMapItemRecord(mapInfo_t const *info, uint32_t id, bool custom_only) {
    unitData_t const *custom = FindMapCustomItemRecord(info, id);
    if (custom || custom_only) return custom;
    FOR_LOOP(i, info->num_originalItems)
        if (info->originalItems[i].originalUnitID == id) return info->originalItems + i;
    return NULL;
}

static cstring_t MapItemModString(uint32_t id, uint32_t mod_id) {
    mapInfo_t const *info = level.mapinfo;
    if (!info) return NULL;
    /* Retail 1.29.2: custom items inherit from custom-to-custom parents and then the stock base,
     * never from edits on the original item row (depth > 0 checks userCreatedItems only). */
    FOR_LOOP(depth, ITEM_MAP_DEPTH) {
        unitData_t const *found = FindMapItemRecord(info, id, depth > 0);
        if (!found) return NULL;
        FOR_LOOP(m, found->numbeOfModifications) {
            unitModification_t const *mod = found->modifications + m;
            if (mod->modID != mod_id || !mod->data) continue;
            if (UnitModificationString(mod)) return G_LevelString((cstring_t)mod->data);
            if (mod->type == mod_char) return G_InternAnimationName((char[2]){ *(char const *)mod->data, '\0' });
        }
        if (!found->newUnitID || found->originalUnitID == id) return NULL;
        id = found->originalUnitID;
    }
    return NULL;
}

/* Compose a map item's Buttonpos from war3map.w3t ubpx/ubpy over its base item's Buttonpos.
 * Previously G_MapItemText ignored ubpx/ubpy, so custom and edited shop items kept their base
 * ItemFunc.txt position instead of honoring map overrides as 1.29.2 does (#2815). */
static cstring_t MapItemButtonPos(uint32_t id) {
    static char item_pos[ITEM_POS_MAX];
    static uint32_t const mods[2] = { MAKEFOURCC('u','b','p','x'), MAKEFOURCC('u','b','p','y') };
    mapInfo_t const *info = level.mapinfo;
    unitData_t const *record;
    char base_code[5] = { 0 }, composed[ITEM_POS_MAX];
    uint32_t const was = map_item_asking;

    if (!info || id == map_item_asking || !(record = FindMapItemRecord(info, id, false))) return NULL;
    if (!G_MapObjectMod(record, mods[0], -1) && !G_MapObjectMod(record, mods[1], -1)) return NULL;

    uint32_t const base_id = record->originalUnitID;
    memcpy(base_code, &base_id, 4);
    /* Custom items compose single-axis overrides over a custom parent if any, else the stock base. */
    if (!FindMapCustomItemRecord(info, base_id)) map_item_asking = base_id;
    mapText_t const text = {
        .record = record, .id = id, .mod = { mods[0], mods[1] },
        .key = STR_BUTTONPOS, .base = G_DataConfigValue(base_code, STR_BUTTONPOS),
    };
    map_item_asking = was;
    G_MapPosText(&text, composed, sizeof(composed));
    memcpy(item_pos, composed, sizeof(item_pos));
    return item_pos;
}

bool G_MapItemHasInstantRestock(uint32_t id) {
    mapInfo_t const *info = level.mapinfo;
    if (!info) return false;
    FOR_LOOP(depth, ITEM_MAP_DEPTH) {
        unitData_t const *found = FindMapItemRecord(info, id, depth > 0);
        if (!found) return false;
        FOR_LOOP(m, found->numbeOfModifications) {
            unitModification_t const *mod = found->modifications + m;
            if (mod->modID == MAKEFOURCC('i','s','t','r') && mod->type == mod_int && mod->data)
                return *(int32_t const *)mod->data == 0;
        }
        if (!found->newUnitID || found->originalUnitID == id) return false;
        id = found->originalUnitID;
    }
    return false;
}

cstring_t G_MapItemText(cstring_t category, cstring_t field) {
    static struct { cstring_t field; uint32_t mod_id; } const fields[] = {
        { "Art", MAKEFOURCC('i','i','c','o') }, { "Tip", MAKEFOURCC('u','t','i','p') },
        { "Ubertip", MAKEFOURCC('u','t','u','b') }, { "Description", MAKEFOURCC('i','d','e','s') },
        { "Name", MAKEFOURCC('u','n','a','m') }, { "Hotkey", MAKEFOURCC('u','h','o','t') },
        { "Requires", MAKEFOURCC('u','r','e','q') }, { "Requiresamount", MAKEFOURCC('u','r','q','a') },
    };
    uint32_t id;
    cstring_t value = NULL;
    if (!category || !field || strlen(category) != 4 || !level.mapinfo) return NULL;
    memcpy(&id, category, 4);
    if (id == map_item_asking) return NULL;
    if (!strcasecmp(field, STR_BUTTONPOS)) value = MapItemButtonPos(id);
    else FOR_LOOP(i, sizeof(fields) / sizeof(*fields))
        if (!strcasecmp(fields[i].field, field)) { value = MapItemModString(id, fields[i].mod_id); break; }
    if (value) return value;
    /* A custom item that leaves a profile key unset reads from its custom parent chain or stock base,
     * skipping edits on the original item row (measured in retail 1.29.2, #2825). */
    unitData_t const *custom = FindMapCustomItemRecord(level.mapinfo, id);
    if (!custom || custom->originalUnitID == id) return NULL;
    uint32_t const base = G_ItemBaseID(id), was = map_item_asking;
    if (base == id) return NULL;
    char parent[5] = { 0 };
    memcpy(parent, &base, 4);
    map_item_asking = base;
    value = FindConfigValue(parent, field);
    map_item_asking = was;
    return value;
}
