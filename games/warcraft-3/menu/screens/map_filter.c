/*
 * map_filter.c — the search box, sort and players popups of the local map lists (docs/map-browser.md#finding-a-map-
 * on-disk). The LAN Create Game screen shows all three above its list, the single-player Custom Game screen the
 * search box beside its five rows. The box filters as the player types: lan_join.c lists the matches from every
 * folder (map_search.c), and an emptied box goes back to the folder of the map that was selected.
 *
 * The frames are found by name each time: M_Shutdown clears every frame when a game starts and the screens make
 * them again, so a kept pointer would name a cleared frame.
 */
#include "../menu_local.h"
#include "../menu_screen.h"
#include "../map_search.h"

#define MF_KEY_ENTER 13 // the Return key (client/keys.h)
#define MF_KEY_ESCAPE 27 // the Escape key
#define MF_KEY_UP 140 // client/keys.h K_UPARROW: moves the list's selection while typing
#define MF_KEY_DOWN 141 // client/keys.h K_DOWNARROW

/* The popups' entries: the text and the value LAN_SetMapSort / LAN_SetMapPlayers take. */
static uiPopupChoice_t const mf_sorts[] = {
    { "By Players", MAP_SORT_PLAYERS },
    { "By Name", MAP_SORT_NAME },
    { "Newest First", MAP_SORT_NEWEST },
};

/* At least this many player slots: the online map browser's popup has the same choices. */
uiPopupChoice_t const ui_player_choices[] = {
    { "Any Players", 0 },
    { "2+ Players", 2 },
    { "4+ Players", 4 },
    { "6+ Players", 6 },
    { "8+ Players", 8 },
    { "10+ Players", 10 },
    { "12+ Players", 12 },
};
uint32_t const ui_player_choice_count = sizeof(ui_player_choices) / sizeof(*ui_player_choices);

/* Every search box a screen made; MapFilter_ShowQuery empties them all. */
static cstring_t const mf_boxes[] = { "LanMapSearchBox", "SkirmishMapSearchBox" };

/* The popups' chosen entries, kept while their frames are made again. */
static uint32_t mf_sort, mf_players;

/* A popup cloned from the options screen's ModelDetailMenu (its art and font; OptionsMenu.fdf must be loaded), named
 * <name>Menu with its menu <name>PopupMenuMenu, empty, running command with the chosen entry's index. NULL, logged,
 * when the template is missing. */
frameDef_t *UI_ClonePopupMenu(frameDef_t *parent, cstring_t name, cstring_t command) {
    frameDef_t const *source = UI_FindFrame("ModelDetailMenu");
    frameDef_t *popup = source ? UI_CloneFrameTree(source, parent) : NULL, *menu = UI_PopupMenuOf(popup);
    if (!menu) return mi.Printf("UI: no ModelDetailMenu to make the %s popup from\n", name), NULL;
    snprintf(popup->Name, sizeof(popup->Name), "%sMenu", name);
    snprintf(menu->Name, sizeof(menu->Name), "%sPopupMenuMenu", name);
    snprintf(popup->Popup.MenuFrame, sizeof(popup->Popup.MenuFrame), "%s", menu->Name);
    popup->AnyPointsSet = false; /* the clone still hangs on ModelDetailBackdrop: its next point replaces them */
    UI_MenuClearItems(menu);
    UI_SetHidden(menu, true);
    UI_SetOnClick(menu, "%s %%u", command);
    return popup;
}

frameDef_t *UI_PopupMenuOf(frameDef_t *popup) { return popup ? UI_FindChildFrame(popup, popup->Popup.MenuFrame) : NULL; }

/* The chosen entry's text on the popup's title. */
void UI_SetPopupTitle(frameDef_t *popup, cstring_t text) {
    frameDef_t *title = popup ? UI_FindChildFrame(popup, popup->Popup.TitleFrame) : NULL;
    frameDef_t *label = title ? UI_FindChildFrame(title, "StandardPopupMenuTitleTextTemplate") : NULL;
    if (title) UI_SetText(label ? label : title, "%s", text);
}

/* A search box from StandardTemplates.fdf's StandardEditBoxTemplate, empty; the screen sizes and places it. */
frameDef_t *MapFilter_SearchBox(frameDef_t *parent, cstring_t name) {
    frameDef_t const *source = UI_FindFrame("StandardEditBoxTemplate");
    frameDef_t *box = source ? UI_CloneFrameTree(source, parent) : NULL;
    if (!box) return mi.Printf("UI: no StandardEditBoxTemplate for the map search box\n"), NULL;
    snprintf(box->Name, sizeof(box->Name), "%s", name);
    box->Edit.MaxChars = MAP_SEARCH_QUERY;
    snprintf(box->Edit.Placeholder, sizeof(box->Edit.Placeholder), "Search maps...");
    UI_SetEditValue(box, "");
    return box;
}

static frameDef_t *MapFilter_AddPopup(frameDef_t *parent, cstring_t name, uiPopupChoice_t const *items, uint32_t count) {
    char command[64];
    frameDef_t *popup, *menu;
    snprintf(command, sizeof(command), "menu_maps_%s", items == mf_sorts ? "sort" : "players");
    if (!(popup = UI_ClonePopupMenu(parent, name, command)) || !(menu = UI_PopupMenuOf(popup))) return popup;
    FOR_LOOP(i, count) UI_MenuAddItem(menu, items[i].text, (int32_t)i);
    UI_SetPopupTitle(popup, items[items == mf_sorts ? mf_sort : mf_players].text);
    return popup;
}

/* The sort and players popups, titled with the choices made before; the screen sizes and places them. */
void MapFilter_Popups(frameDef_t *parent, frameDef_t **sort, frameDef_t **players) {
    *sort = MapFilter_AddPopup(parent, "MapFilterSort", mf_sorts, sizeof(mf_sorts) / sizeof(*mf_sorts));
    *players = MapFilter_AddPopup(parent, "MapFilterPlayers", ui_player_choices, ui_player_choice_count);
}

/* Every frame: the box's text into the lists' search (LAN_SetMapSearch lists again only when it changed). */
void MapFilter_Follow(frameDef_t *box) {
    if (box) LAN_SetMapSearch(UI_EditValue(box));
}

/* text into every search box, as when a picked map clears the search or a command sets it. */
void MapFilter_ShowQuery(cstring_t text) {
    FOR_LOOP(i, sizeof(mf_boxes) / sizeof(*mf_boxes)) {
        frameDef_t *box = UI_FindFrame(mf_boxes[i]);
        if (box) UI_SetEditValue(box, text);
    }
}

/* Keys while a search box has the focus: Return leaves the box (it never starts the selected map), Escape empties
 * it and then leaves it; Up and Down still move the list's selection. True when the key was used. */
bool MapFilter_KeyEvent(int key) {
    frameDef_t *box = NULL;
    FOR_LOOP(i, sizeof(mf_boxes) / sizeof(*mf_boxes))
        if (!box && UI_EditHasFocus(UI_FindFrame(mf_boxes[i]))) box = UI_FindFrame(mf_boxes[i]);
    if (!box || key == MF_KEY_UP || key == MF_KEY_DOWN) return false;
    if (key == MF_KEY_ESCAPE && UI_EditValue(box)[0]) UI_SetEditValue(box, ""), LAN_SetMapSearch("");
    else if (key == MF_KEY_ENTER || key == MF_KEY_ESCAPE) UI_ClearEditFocus();
    return true;
}

static void MapFilter_SetSort(uint32_t index) {
    if (index >= sizeof(mf_sorts) / sizeof(*mf_sorts)) return;
    mf_sort = index;
    UI_SetPopupTitle(UI_FindFrame("MapFilterSortMenu"), mf_sorts[index].text);
    LAN_SetMapSort(mf_sorts[index].value);
}

static void MapFilter_SetPlayers(uint32_t index) {
    if (index >= ui_player_choice_count) return;
    mf_players = index;
    UI_SetPopupTitle(UI_FindFrame("MapFilterPlayersMenu"), ui_player_choices[index].text);
    LAN_SetMapPlayers(ui_player_choices[index].value);
}

/* menu_maps_search [words]: search as if typed into the box (scripts and tests); no words go back to the folder. */
static void MapFilter_Search_f(void) {
    char text[MAP_SEARCH_QUERY + 1];
    snprintf(text, sizeof(text), "%s", mi.Cmd_Argc() > 1 ? mi.Cmd_ArgsFrom(1) : "");
    MapFilter_ShowQuery(text);
    LAN_SetMapSearch(text);
}

static void MapFilter_Sort_f(void) { UI_MenuIndex(MapFilter_SetSort); }
static void MapFilter_Players_f(void) { UI_MenuIndex(MapFilter_SetPlayers); }

/* The search, sort and players commands, registered once per process by UI_RegisterMenuCommands. */
void MapFilter_RegisterCommands(void) {
    mi.Cmd_AddCommand("menu_maps_search", MapFilter_Search_f);
    mi.Cmd_AddCommand("menu_maps_sort", MapFilter_Sort_f);
    mi.Cmd_AddCommand("menu_maps_players", MapFilter_Players_f);
}
