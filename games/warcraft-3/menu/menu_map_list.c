/*
 * menu_map_list.c — what the screens with a MapListBox share about its rows: putting a row in only when it changed,
 * and moving the selection past the notes between groups of search results (map_search.c makes those). The control
 * itself is drawn by controls/menu_control_map_list.h and clicked through menu_render.c.
 */
#include <string.h>

#include "menu_local.h"

/* item as the list's row `index`; true when that changed what the row shows. A screen that rebuilds its list each
 * frame moves the list's generation only then: a double click needs both clicks on one generation. */
bool UI_SetMapListRow(uiMapListState_t *list, uint32_t index, uiMapListItem_t const *item) {
    if (index >= UI_MAX_MAP_LIST_ITEMS) return false;
    if (index < list->count && !memcmp(&list->items[index], item, sizeof(*item))) return false;
    memcpy(&list->items[index], item, sizeof(*item));
    return true;
}

/* The row a selection meant for `index` takes: a note is passed over in the direction the selection moves, and the
 * other way at the list's end. The selected row stays when there is no other. */
uint32_t UI_MapListStep(uiMapListState_t const *list, uint32_t index) {
    bool const up = index < list->selected;
    for (uint32_t i = index; i < list->count; i += up ? UINT32_MAX : 1)
        if (list->items[i].kind != UI_MAP_ITEM_NOTE) return i;
    for (uint32_t i = index; i < list->count; i += up ? 1 : UINT32_MAX)
        if (list->items[i].kind != UI_MAP_ITEM_NOTE) return i;
    return list->selected;
}

/* Scrolls so the selected row shows, with the note above it when the list moves up to it. */
void UI_MapListReveal(uiMapListState_t *list, uint32_t visible_rows) {
    uint32_t const note = list->selected && list->selected < list->count && list->items[list->selected - 1].kind == UI_MAP_ITEM_NOTE;
    if (list->selected - note < list->scroll) list->scroll = list->selected - note;
    if (list->selected >= list->scroll + visible_rows) list->scroll = list->selected - visible_rows + 1;
}
