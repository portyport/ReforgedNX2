#include "g_local.h"
#include "player/widget_selection.h"
#include "script/jass_item_text.h"

typedef struct itemTextOverride_s {
    struct itemTextOverride_s *next;
    uint32_t type;
    string_t fields[ITEM_TEXT_COUNT];
} itemTextOverride_t;

static itemTextOverride_t *item_text_overrides;

static itemTextOverride_t *FindItemTextOverride(uint32_t type) {
    FOR_EACH_LIST(itemTextOverride_t, entry, item_text_overrides)
        if (entry->type == type) return entry;
    return NULL;
}

cstring_t G_ItemTextOverride(uint32_t type, itemTextField_t field) {
    itemTextOverride_t const *entry = FindItemTextOverride(type);
    return entry ? entry->fields[field] : NULL;
}

cstring_t G_ItemScriptText(uint32_t type, itemTextField_t field) {
    static cstring_t const keys[ITEM_TEXT_COUNT] = { "Name", "Description", STR_TIP, STR_UBERTIP, STR_ART };
    cstring_t const override = G_ItemTextOverride(type, field);
    if (override) return override;
    cstring_t const authored = G_DataConfigValue(GetClassName(type), keys[field]);
    if (field == ITEM_TEXT_NAME && (!authored || !*authored)) return G_ObjectName(type);
    return G_ScriptTooltipString(authored, 0);
}

static void RefreshItemTextPanels(uint32_t type) {
    FOR_LOOP(i, game.max_clients) {
        edict_t const *widget = game.clients[i].connected ? G_SelectedWidget(game.clients + i) : NULL;
        if (widget && widget->class_id == type) game.clients[i].selection_dirty = true;
    }
}

static void RefreshItemTextInventories(uint32_t type) {
    FOR_LOOP(i, game.max_clients) {
        gameClient_t *client = game.clients + i;
        if (!client->connected) continue;
        edict_t const *selected = G_GetMainSelectedUnit(client);
        if (!selected) continue;
        FOR_LOOP(slot, G_InventoryCapacity(selected)) {
            edict_t const *item = G_InventoryItem(selected, slot);
            if (!item || item->class_id != type) continue;
            G_RefreshInventoryLayer(g_edicts + i);
            break;
        }
    }
}

void G_SetItemTextOverride(uint32_t type, itemTextField_t field, cstring_t text) {
    itemTextOverride_t *entry = FindItemTextOverride(type);
    if (!entry) {
        entry = gi.MemAlloc(sizeof(*entry));
        *entry = MAKE(itemTextOverride_t, .next = item_text_overrides, .type = type);
        item_text_overrides = entry;
    }
    string_t const old = entry->fields[field];
    if (old && !strcmp(old, text)) return;
    size_t const size = strlen(text) + 1;
    entry->fields[field] = gi.MemAlloc(size);
    memcpy(entry->fields[field], text, size);
    if (old) gi.MemFree(old);
    if (field == ITEM_TEXT_NAME || field == ITEM_TEXT_DESCRIPTION) RefreshItemTextPanels(type);
    if (field == ITEM_TEXT_NAME || field == ITEM_TEXT_EXTENDED || field == ITEM_TEXT_ICON)
        RefreshItemTextInventories(type);
}

void G_ClearItemTextOverrides(void) {
    while (item_text_overrides) {
        itemTextOverride_t *entry = item_text_overrides;
        item_text_overrides = entry->next;
        FOR_LOOP(i, ITEM_TEXT_COUNT) if (entry->fields[i]) gi.MemFree(entry->fields[i]);
        gi.MemFree(entry);
    }
}
