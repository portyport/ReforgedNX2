/*
 * online_browser.c — the Internet game list (docs/internet-game-list.md).
 *
 * Warcraft III's own LAN game list (LocalMultiplayerJoin.fdf, cloned once so the LAN screen keeps its frames), made
 * a place to find a game: a search box beside the player's name, a list with Players, Game, Host and Age columns
 * that a click on a title sorts, open-slot and map filters, the selected game's map, host, speed, players, age and
 * whether this player has its map, and a list that refreshes itself. common/online_eos.c finds the games
 * (mi.Online_Game); online_list.c decides what the list shows of them.
 */
#include <math.h>
#include <stdarg.h>
#include <time.h>

#include "../menu_local.h"
#include "../menu_screen.h"
#include "../online_list.h"
#include "../generated/local_multiplayer_join.h"
#include "../generated/map_list_box.h"
#include "../generated/map_info_pane.h"

#define OB_KEY_ENTER 13 // the Return key
#define OB_KEY_ESCAPE 27 // the Escape key
#define OB_KEY_UP 140 // client/keys.h K_UPARROW
#define OB_KEY_DOWN 141 // client/keys.h K_DOWNARROW
#define OB_VISIBLE_ROWS 11 // rows below the column titles; LocalMultiplayerJoin's game list shows eleven
#define OB_REFRESH_MSEC 15000 // ms between automatic searches while the list is open; EOS throttles lobby searches
#define OB_INFO_ROWS 3 // label rows below Game Creator and Game Speed: players, age, the player's copy of the map
#define OB_DESC_HEIGHT 0.17f // FDF units; the description below the rows, down to the panel's lower edge (map browser's)
#define OB_POPUP_WIDTH 0.12f // FDF units; the two filter popups beside "Games:" fit the list's 0.37 width
#define OB_POPUP_HEIGHT 0.025f // FDF units; OptionsPopupMenuTemplate's height
#define OB_SEARCH_WIDTH 0.23f // FDF units; the search box, left of the player name, in PlayerNameEditBox's 0.37
#define OB_NAME_WIDTH 0.13f // FDF units; the player name box, right of the search box
#define OB_NAME_MAX 20 // characters of a player name, as on the LAN screen
#define OB_GREEN "|cff80ff80" // the player has this game's map

/* A filter popup (UI_ClonePopupMenu); its entries' value is the choice they make (1 on, 0 off). */
typedef struct {
    frameDef_t *popup, *menu;
    uiPopupChoice_t const *items;
    uint32_t count, chosen;
} obPopup_t;

/* The screen's frames, the player's view of the list and the rows it shows. */
typedef struct {
    LocalMultiplayerJoin_t join, f; /* the loaded original, and the browser's clone */
    MapListBox_t list_template, list_box;
    MapInfoPane_t pane_template, pane;
    frameDef_t *name_label, *name_box;
    frameDef_t *label[OB_INFO_ROWS], *value[OB_INFO_ROWS];
    frameDef_t *desc_label, *desc;  /* the pane's Map Description, below the rows: the compact pane hides its own */
    obPopup_t slots, maps;
    onlineListView_t view;
    uiMapListState_t list;
    menuLanGame_t games[ONLINE_LIST_MAX]; /* the service's rows as last read; list item flags index them */
    uint32_t num_games, shown;            /* games read, and how many of them the list shows (its rows hold notes too) */
    char selected[64];                    /* the selected game's address, kept across refreshes and re-sorts */
    uiMapListItem_t map;                  /* the selected game's map as read from disk (OnlineBrowser_Map) */
    PATHSTR map_path, preview;            /* the path map was read for ("" to read again), and its preview texture */
    uint8_t map_state;                    /* the menuGameMap_t it was read with */
    uint32_t refresh_msec;                /* until the next automatic search */
    bool built, ready, have_map;
} onlineBrowser_t;

static cstring_t const ob_left[] = {
    "GameListPanel",
    "CustomCreateTitle",
    "CustomCreateInfo",
    "CreateBackdrop",
    "LoadBackdrop",
    NULL,
};

static uiPopupChoice_t const ob_slots[] = {
    { "Open Games", true },
    { "All Games", false },
};

static uiPopupChoice_t const ob_maps[] = {
    { "Any Map", false },
    { "Maps I Have", true },
};

static cstring_t const ob_info_labels[OB_INFO_ROWS] = { "Players:", "Created:", "Your Map:" };

/* The column edges (fractions of the row's width) for Players, Game, Host and Age. */
static float const ob_columns[] = { 0.0f, 0.17f, 0.63f, 0.85f };

static onlineBrowser_t ob = { .view = { .open_only = true, .sort = ONLINE_SORT_PLAYERS, .descending = true } };

static bool OnlineBrowser_LoadScreen(void) {
    return UI_EnsureFDF("UI\\FrameDef\\GlobalStrings.fdf") && UI_EnsureFDF("UI\\FrameDef\\Glue\\StandardTemplates.fdf") &&
           UI_EnsureFDF("UI\\FrameDef\\Glue\\OptionsMenu.fdf") &&
           LocalMultiplayerJoin_Load(&ob.join) && MapListBox_Load(&ob.list_template) && MapInfoPane_Load(&ob.pane_template);
}

static void OnlineBrowser_Text(frameDef_t *frame, cstring_t fmt, ...) {
    char text[512];
    va_list args;
    if (!frame) return;
    va_start(args, fmt);
    vsnprintf(text, sizeof(text), fmt, args);
    va_end(args);
    UI_SetText(frame, "%s", text[0] ? text : " ");
}

static uint32_t OnlineBrowser_Now(void) { return (uint32_t)time(NULL); }
static bool OnlineBrowser_Online(void) { return mi.Online_Ready && mi.Online_Ready(); }

/* A label and value row like GameCreatorLabel/Value, below the frame above. */
static void OnlineBrowser_AddInfoRow(uint32_t i, frameDef_t *above) {
    frameDef_t *label = UI_CloneFrameTree(ob.f.GameCreatorLabel, ob.f.GameSummaryPanel);
    frameDef_t *value = UI_CloneFrameTree(ob.f.GameCreatorValue, ob.f.GameSummaryPanel);
    if (!label || !value) return;
    snprintf(label->Name, sizeof(label->Name), "OnlineBrowserInfoLabel%u", i);
    snprintf(value->Name, sizeof(value->Name), "OnlineBrowserInfoValue%u", i);
    UI_SetPoint(label, FRAMEPOINT_TOP, above, FRAMEPOINT_BOTTOM, 0.0f, -0.002f);
    UI_SetPoint(value, FRAMEPOINT_TOPLEFT, label, FRAMEPOINT_TOPLEFT, 0.0f, 0.0f);
    OnlineBrowser_Text(label, "%s", ob_info_labels[i]);
    ob.label[i] = label, ob.value[i] = value;
}

/* The container's map list or info pane, from the template, filling it. */
static frameDef_t *OnlineBrowser_Child(frameDef_t *container, frameDef_t *template_root, cstring_t name) {
    frameDef_t *root = UI_FindChildFrame(container, name);
    if (!root && template_root) root = UI_CloneFrameTree(template_root, container);
    if (root) {
        UI_SetPoint(root, FRAMEPOINT_TOPLEFT, container, FRAMEPOINT_TOPLEFT, 0.0f, 0.0f);
        UI_SetPoint(root, FRAMEPOINT_BOTTOMRIGHT, container, FRAMEPOINT_BOTTOMRIGHT, 0.0f, 0.0f);
    }
    return root;
}

/* The chosen entry's text on the popup's title. */
static void OnlineBrowser_PopupTitle(obPopup_t *p) { UI_SetPopupTitle(p->popup, p->items[p->chosen].text); }

/* A filter popup (UI_ClonePopupMenu) with its own entries and command. */
static void OnlineBrowser_AddPopup(obPopup_t *p, cstring_t name, uiPopupChoice_t const *items, uint32_t count, cstring_t command) {
    char full[64];
    snprintf(full, sizeof(full), "OnlineBrowser%s", name);
    *p = (obPopup_t){ .items = items, .count = count, .popup = UI_ClonePopupMenu(ob.f.GameListPanel, full, command) };
    if (!(p->menu = UI_PopupMenuOf(p->popup))) return;
    UI_SetSize(p->popup, OB_POPUP_WIDTH, OB_POPUP_HEIGHT);
    FOR_LOOP(i, count) UI_MenuAddItem(p->menu, items[i].text, (int32_t)i);
    OnlineBrowser_PopupTitle(p);
}

/* The search box takes PlayerNameEditBox's place and the player's name moves to a narrower clone beside it: an
 * Internet player changes both here, and the name is the one the host's lobby shows. */
static void OnlineBrowser_BuildNameBox(void) {
    frameDef_t *box = ob.f.PlayerNameEditBox;
    if (!box || !ob.f.PlayerNameLabel) return;
    ob.name_label = UI_CloneFrameTree(ob.f.PlayerNameLabel, ob.f.GameListPanel);
    ob.name_box = UI_CloneFrameTree(box, ob.f.GameListPanel);
    UI_SetSize(box, OB_SEARCH_WIDTH, box->Height);
    box->Edit.MaxChars = ONLINE_LIST_QUERY;
    UI_SetEditValue(box, "");
    OnlineBrowser_Text(ob.f.PlayerNameLabel, "Search");
    if (!ob.name_label || !ob.name_box) return;
    snprintf(ob.name_label->Name, sizeof(ob.name_label->Name), "OnlineBrowserNameLabel");
    snprintf(ob.name_box->Name, sizeof(ob.name_box->Name), "OnlineBrowserNameEditBox");
    UI_SetPoint(ob.name_label, FRAMEPOINT_TOPLEFT, ob.f.PlayerNameLabel, FRAMEPOINT_TOPLEFT, OB_SEARCH_WIDTH + 0.01f, 0.0f);
    UI_SetPoint(ob.name_box, FRAMEPOINT_TOPLEFT, box, FRAMEPOINT_TOPRIGHT, 0.01f, 0.0f);
    UI_SetSize(ob.name_box, OB_NAME_WIDTH, box->Height);
    ob.name_box->Edit.MaxChars = OB_NAME_MAX;
    OnlineBrowser_Text(ob.name_label, "%s", UI_GetString("PLAYER_NAME"));
}

/* Clone LocalMultiplayerJoin once and give its frames the browser's words and commands. M_Shutdown clears every
 * frame (UI_ClearTemplates) when a game starts, so the clone is made again when its root no longer holds it. */
static bool OnlineBrowser_Build(void) {
    frameDef_t *root;
    if (ob.built && ob.f.LocalMultiplayerJoin && !strcmp(ob.f.LocalMultiplayerJoin->Name, "OnlineBrowser")) return true;
    ob.built = false;
    memset(&ob.f, 0, sizeof(ob.f)), memset(&ob.list_box, 0, sizeof(ob.list_box)), memset(&ob.pane, 0, sizeof(ob.pane));
    ob.name_label = ob.name_box = ob.desc_label = ob.desc = NULL;
    memset(ob.label, 0, sizeof(ob.label)), memset(ob.value, 0, sizeof(ob.value));
    if (!ob.join.LocalMultiplayerJoin || !(root = UI_CloneFrameTree(ob.join.LocalMultiplayerJoin, NULL)) ||
        !LocalMultiplayerJoin_Bind(&ob.f, root)) {
        mi.Printf("OnlineBrowser: LocalMultiplayerJoin could not be cloned\n");
        return false;
    }
    snprintf(root->Name, sizeof(root->Name), "OnlineBrowser");
    UI_SetAllPoints(root);
    if ((root = OnlineBrowser_Child(ob.f.GameListContainer, ob.list_template.MapListBox, "MapListBox")) && MapListBox_Bind(&ob.list_box, root)) {
        uiMapListControl_t *control = &root->MapListControl;
        UI_BindMapList(root, &ob.list, ob.f.GameListLabel, OB_VISIBLE_ROWS, "menu_online_select %u");
        FOR_LOOP(i, sizeof(ob_columns) / sizeof(*ob_columns)) control->Columns[i] = ob_columns[i];
        snprintf(control->HeaderCommand, sizeof(control->HeaderCommand), "menu_online_sort %%u");
        snprintf(control->ActivateCommand, sizeof(control->ActivateCommand), "menu_online_join");
    }
    if ((root = OnlineBrowser_Child(ob.f.MapInfoPaneContainer, ob.pane_template.MapInfoPane, "MapInfoPane")) && MapInfoPane_Bind(&ob.pane, root))
        UI_LayoutMapInfoPane(root);
    FOR_LOOP(i, OB_INFO_ROWS) OnlineBrowser_AddInfoRow(i, i ? ob.label[i - 1] : ob.f.GameSpeedLabel);
    if (ob.pane.MapDescLabel && ob.label[OB_INFO_ROWS - 1] && (ob.desc_label = UI_CloneFrameTree(ob.pane.MapDescLabel, ob.f.GameSummaryPanel)) &&
        (ob.desc = UI_CloneFrameTree(ob.pane.MapDescValue, ob.f.GameSummaryPanel))) {
        snprintf(ob.desc_label->Name, sizeof(ob.desc_label->Name), "OnlineBrowserDescLabel");
        snprintf(ob.desc->Name, sizeof(ob.desc->Name), "OnlineBrowserDesc");
        UI_SetHidden(ob.desc_label, false), UI_SetHidden(ob.desc, false);
        UI_SetPoint(ob.desc_label, FRAMEPOINT_TOPLEFT, ob.label[OB_INFO_ROWS - 1], FRAMEPOINT_BOTTOMLEFT, 0.0f, -0.012f);
        UI_SetSize(ob.desc, ob.f.GameCreatorLabel->Width, OB_DESC_HEIGHT);
        UI_SetPoint(ob.desc, FRAMEPOINT_TOPLEFT, ob.desc_label, FRAMEPOINT_BOTTOMLEFT, 0.0f, -0.002f);
    }
    OnlineBrowser_AddPopup(&ob.maps, "Maps", ob_maps, sizeof(ob_maps) / sizeof(*ob_maps), "menu_online_maps");
    OnlineBrowser_AddPopup(&ob.slots, "Slots", ob_slots, sizeof(ob_slots) / sizeof(*ob_slots), "menu_online_slots");
    /* a rebuilt screen shows the choices the player made before the game */
    if (ob.slots.popup) ob.slots.chosen = ob.view.open_only ? 0 : 1, OnlineBrowser_PopupTitle(&ob.slots);
    if (ob.maps.popup) ob.maps.chosen = ob.view.have_map ? 1 : 0, OnlineBrowser_PopupTitle(&ob.maps);
    if (ob.maps.popup) UI_SetPoint(ob.maps.popup, FRAMEPOINT_BOTTOMRIGHT, ob.f.GameListContainer, FRAMEPOINT_TOPRIGHT, 0.0f, 0.004f);
    if (ob.slots.popup && ob.maps.popup) UI_SetPoint(ob.slots.popup, FRAMEPOINT_RIGHT, ob.maps.popup, FRAMEPOINT_LEFT, -0.004f, 0.0f);
    OnlineBrowser_BuildNameBox();
    UI_SetHidden(ob.f.AdvancedOptionsContainer, true);
    OnlineBrowser_Text(ob.f.GameListTitle, "Internet Games");
    OnlineBrowser_Text(ob.f.CustomCreateTitle, "Internet Game Setup");
    OnlineBrowser_Text(ob.f.LoadButtonText, "Refresh");
    OnlineBrowser_Text(ob.f.CancelButtonText, "%s", UI_GetString("KEY_BACK"));
    UI_SetOnClick(ob.f.LoadButton, "menu_online_refresh");
    UI_SetOnClick(ob.f.CreateButton, "menu_startserver");
    UI_SetOnClick(ob.f.JoinButton, "menu_online_join");
    UI_SetOnClick(ob.f.CancelButton, "menu_main");
    return ob.built = true;
}

/* The selected game, or NULL. */
static menuLanGame_t const *OnlineBrowser_Selected(void) {
    uiMapListItem_t const *item = ob.list.selected < ob.list.count ? &ob.list.items[ob.list.selected] : NULL;
    return item && item->kind != UI_MAP_ITEM_NOTE ? &ob.games[item->flags] : NULL;
}

/* The selected game's map, read from disk when the selection moves to another map or the player's copy of it
 * changed (a rescan found it), not every frame: the W3I and the preview mean reading the map file. */
static uiMapListItem_t const *OnlineBrowser_Map(menuLanGame_t const *g) {
    if (!g) return ob.map_path[0] = '\0', NULL;
    if (strcmp(ob.map_path, g->mapname) || ob.map_state != g->map) {
        snprintf(ob.map_path, sizeof(ob.map_path), "%s", g->mapname);
        ob.map_state = g->map;
        memset(&ob.map, 0, sizeof(ob.map));
        snprintf(ob.map.path, sizeof(ob.map.path), "%s", g->mapname);
        ob.have_map = (g->map == MENU_GAME_MAP_SAME || g->map == MENU_GAME_MAP_DIFFERENT) && LAN_ParseMapInfo(&ob.map);
        ob.preview[0] = '\0';
        if (ob.have_map) UI_FindMapPreviewTexture(ob.map.path, ob.preview, sizeof(ob.preview));
    }
    return ob.have_map ? &ob.map : NULL;
}

/* The selected game into the info pane and the rows below Game Creator: the map's own preview, size, tileset and
 * description when this player has it, else what the host published and that the map is missing. */
static void OnlineBrowser_ShowGame(void) {
    menuLanGame_t const *g = OnlineBrowser_Selected();
    uiMapListItem_t const *map = OnlineBrowser_Map(g);
    char age[16] = "", created[24] = "", players[48] = "", max[16] = "";
    if (g) {
        OnlineList_Age(g->created, OnlineBrowser_Now(), age, sizeof(age));
        if (!g->created) snprintf(created, sizeof(created), "?");
        else if (!strcmp(age, "new")) snprintf(created, sizeof(created), "just now");
        else snprintf(created, sizeof(created), "%s ago", age);
        snprintf(players, sizeof(players), "%u of %u, %u open", g->players, g->slots, g->slots > g->players ? g->slots - g->players : 0);
        snprintf(max, sizeof(max), "%u", map && map->players ? map->players : g->slots);
    }
    UI_ShowMapPreview(ob.pane.MinimapImage, map ? ob.preview : "");
    OnlineBrowser_Text(ob.pane.MaxPlayersValue, "%s", max);
    OnlineBrowser_Text(ob.pane.MapNameValue, "%s", g ? g->hostname : "");
    UI_ShowMapInfoAuth(&ob.pane, map && map->strongSigned);
    OnlineBrowser_Text(ob.pane.SuggestedPlayersValue, "%s", map ? map->suggestedPlayers : g ? "?" : "");
    OnlineBrowser_Text(ob.pane.MapSizeValue, "%s", map ? map->mapSize : g ? "?" : "");
    OnlineBrowser_Text(ob.pane.MapTilesetValue, "%s", map ? map->tileset : g ? "?" : "");
    OnlineBrowser_Text(ob.desc, "%s", map ? map->description : !g ? "" : g->map == MENU_GAME_MAP_UNSAFE ?
                       "This game's map cannot be downloaded: its path is outside the Maps folder." :
                       "You do not have this map. It downloads from the host when you join.");
    OnlineBrowser_Text(ob.f.GameCreatorValue, "%s", g ? (g->host[0] ? g->host : "?") : "");
    OnlineBrowser_Text(ob.f.GameSpeedValue, "%s", g ? UI_GetString(g->speed == 0 ? "SLOW" : g->speed == 1 ? "NORMAL" : "FAST") : "");
    OnlineBrowser_Text(ob.value[0], "%s", players);
    OnlineBrowser_Text(ob.value[1], "%s", created);
    OnlineBrowser_Text(ob.value[2], "%s", !g ? "" : g->map == MENU_GAME_MAP_SAME ? OB_GREEN "Yes|r" :
                       g->map == MENU_GAME_MAP_DIFFERENT ? "|cffffa040Another version|r" :
                       g->map == MENU_GAME_MAP_UNSAFE ? "|cffffa040Cannot download|r" : "|cff99ccffDownloads on join|r");
}

/* A listed game's row, its name and host marked where the search found them. */
static void OnlineBrowser_Item(uint32_t game, uiMapListItem_t *item) {
    menuLanGame_t const *g = &ob.games[game];
    memset(item, 0, sizeof(*item));
    OnlineList_Row(g, OnlineBrowser_Now(), item->name, sizeof(item->name));
    snprintf(item->path, sizeof(item->path), "%s", g->mapname);
    item->kind = UI_MAP_ITEM_TEXT;
    item->flags = game;
    MapSearch_Mark(ob.view.query, item, ONLINE_SORT_GAME), MapSearch_Mark(ob.view.query, item, ONLINE_SORT_HOST);
}

/* The service's rows through the player's search, filters and sort into the list, a note above the games found other
 * than by name, keeping the selected game selected and the list where the player scrolled it. The list's generation
 * moves only when a row changed: a double click (UI_MapListIsDoubleClick) needs both clicks on the same generation,
 * and this runs every frame. */
static void OnlineBrowser_FillList(void) {
    mapSearchNotes_t notes = { .query = ob.view.query, .what = "game", .places = "Found by host or map file:" };
    uint32_t order[ONLINE_LIST_MAX], rows = 0, first = UINT32_MAX, selected = UINT32_MAX;
    uiMapListItem_t item;
    bool changed = false;
    ob.num_games = 0;
    for (uint32_t i = 0; mi.Online_NumGames && mi.Online_Game && i < MIN(mi.Online_NumGames(), ONLINE_LIST_MAX); i++)
        if (mi.Online_Game(i, &ob.games[ob.num_games])) ob.num_games++;
    ob.shown = OnlineList_Order(&ob.view, ob.games, ob.num_games, order);
    FOR_LOOP(i, ob.shown) {
        menuLanGame_t const *g = &ob.games[order[i]];
        if (MapSearch_Note(&notes, OnlineList_Match(&ob.view, g), &item)) changed |= UI_SetMapListRow(&ob.list, rows++, &item);
        if (first == UINT32_MAX) first = rows;
        if (selected == UINT32_MAX && ob.selected[0] && !strcmp(g->address, ob.selected)) selected = rows;
        OnlineBrowser_Item(order[i], &item);
        changed |= UI_SetMapListRow(&ob.list, rows++, &item);
    }
    ob.list.generation += changed || rows != ob.list.count;
    ob.list.count = rows;
    if (selected == UINT32_MAX) ob.list.scroll = 0, ob.list.visualScroll = 0.0f;
    ob.list.selected = selected != UINT32_MAX ? selected : ob.shown ? first : 0;
    ob.list.scroll = MIN(ob.list.scroll, rows > OB_VISIBLE_ROWS ? rows - OB_VISIBLE_ROWS : 0);
    UI_MapListReveal(&ob.list, OB_VISIBLE_ROWS);
    snprintf(ob.selected, sizeof(ob.selected), "%s", OnlineBrowser_Selected() ? OnlineBrowser_Selected()->address : "");
    if (ob.list_box.MapListBox) OnlineList_Header(&ob.view, ob.list_box.MapListBox->MapListControl.Header, sizeof(ob.list_box.MapListBox->MapListControl.Header));
    OnlineBrowser_ShowGame();
}

/* What the label above the list says: the service's state until games are listed, then how many show of how many
 * were found, so a search or filter that hides every game says so instead of looking like an empty service. */
static void OnlineBrowser_UpdateControls(void) {
    menuLanGame_t const *g = OnlineBrowser_Selected();
    bool const online = OnlineBrowser_Online();
    cstring_t const status = mi.Online_Status ? mi.Online_Status() : "Internet play is not available.";
    if (!online || !ob.num_games) OnlineBrowser_Text(ob.f.GameListLabel, "%s", status);
    else if (ob.shown == ob.num_games) OnlineBrowser_Text(ob.f.GameListLabel, "Games: %u", ob.num_games);
    else OnlineBrowser_Text(ob.f.GameListLabel, "Games: %u of %u", ob.shown, ob.num_games);
    OnlineBrowser_Text(ob.f.CustomCreateInfo, "%s", status);
    UI_SetEnabled(ob.f.JoinButton, online && g && OnlineList_Joinable(g));
    UI_SetEnabled(ob.f.CreateButton, online);
    UI_SetEnabled(ob.f.LoadButton, online);
}

/* A new search with the slot filter's choice; rescan reads the listed maps from disk again (Refresh, not the timer). */
static void OnlineBrowser_Search(bool rescan) {
    ob.refresh_msec = OB_REFRESH_MSEC;
    if (mi.Online_Refresh) mi.Online_Refresh(!ob.view.open_only, rescan);
}

static void OnlineBrowser_Init(void) {
    if (!OnlineBrowser_Build()) return;
    if (ob.name_box && mi.Cvar_String) UI_SetEditValue(ob.name_box, mi.Cvar_String("name", "Player"));
    ob.map_path[0] = '\0'; /* a game's map may have been added since */
    ob.ready = OnlineBrowser_Online();
    if (ob.ready) OnlineBrowser_Search(false);
    OnlineBrowser_FillList();
    OnlineBrowser_UpdateControls();
}

/* The search box's text, applied as it is typed. */
static void OnlineBrowser_FollowSearch(void) {
    cstring_t const text = ob.f.PlayerNameEditBox ? UI_EditValue(ob.f.PlayerNameEditBox) : "";
    if (!text || !strcmp(text, ob.view.query)) return;
    snprintf(ob.view.query, sizeof(ob.view.query), "%s", text);
    OnlineBrowser_FillList();
}

/* Every frame: the typed search, the service's results, and a new search when signing in finished or the timer
 * ran out. The list is rebuilt from the service's rows each frame; there are at most 64. */
static void OnlineBrowser_Refresh(int msec) {
    float const target = (float)ob.list.scroll, diff = target - ob.list.visualScroll;
    bool const online = OnlineBrowser_Online();
    if (!ob.built) return;
    if (online && !ob.ready) OnlineBrowser_Search(false); /* signed in: the first search */
    ob.ready = online;
    if (online && (ob.refresh_msec = ob.refresh_msec > (uint32_t)msec ? ob.refresh_msec - (uint32_t)msec : 0) == 0)
        OnlineBrowser_Search(false);
    OnlineBrowser_FollowSearch();
    OnlineBrowser_FillList();
    OnlineBrowser_UpdateControls();
    ob.list.visualScroll = fabsf(diff) < 0.001f ? target : ob.list.visualScroll + diff * MIN((float)msec / 90.0f, 1.0f);
}

static void OnlineBrowser_Draw(void) {
    if (ob.built) UI_DrawFrame(ob.f.LocalMultiplayerJoin);
}

/* The name box's text into the name cvar the lobby and the service show; a blank name is Player, as on LAN. */
static void OnlineBrowser_ApplyName(void) {
    cstring_t text = ob.name_box ? UI_EditValue(ob.name_box) : NULL;
    bool blank = true;
    if (!text || !mi.Cvar_Set) return;
    for (cstring_t p = text; *p; p++) if (*p > ' ') blank = false;
    if (blank) UI_SetEditValue(ob.name_box, text = "Player");
    mi.Cvar_Set("name", text);
}

void OnlineBrowser_Select(uint32_t index) {
    if (index >= ob.list.count) return;
    ob.list.selected = UI_MapListStep(&ob.list, index);
    UI_MapListReveal(&ob.list, OB_VISIBLE_ROWS);
    snprintf(ob.selected, sizeof(ob.selected), "%s", ob.games[ob.list.items[ob.list.selected].flags].address);
    OnlineBrowser_ShowGame();
    OnlineBrowser_UpdateControls();
}

/* A column title clicked: sort by it, or reverse it when it already sorts the list. */
void OnlineBrowser_Sort(uint32_t column) {
    if (column >= ONLINE_SORT_COUNT) return;
    ob.view.descending = column == (uint32_t)ob.view.sort ? !ob.view.descending : column == ONLINE_SORT_PLAYERS;
    ob.view.sort = (onlineSort_t)column;
    OnlineBrowser_FillList();
}

static void OnlineBrowser_Choose(obPopup_t *p, uint32_t index, bool *choice) {
    if (!p->items || index >= p->count) return;
    p->chosen = index;
    *choice = p->items[index].value != 0;
    OnlineBrowser_PopupTitle(p);
}

/* Open Games or All Games: the service filters rooms by free slots, so the choice is a new search. */
void OnlineBrowser_SetSlots(uint32_t index) {
    OnlineBrowser_Choose(&ob.slots, index, &ob.view.open_only);
    OnlineBrowser_Search(false);
    OnlineBrowser_FillList();
}

void OnlineBrowser_SetMaps(uint32_t index) {
    OnlineBrowser_Choose(&ob.maps, index, &ob.view.have_map);
    OnlineBrowser_FillList();
}

void OnlineBrowser_RefreshNow(void) { OnlineBrowser_Search(true); }

/* Join the selected game: the name first, as the host's lobby shows it. Join stays off for a game this player
 * cannot join (OnlineList_Joinable: another version of its map, a map that cannot download, a full room); the
 * service refuses those too. A missing map downloads from the host after joining. */
void OnlineBrowser_Join(void) {
    menuLanGame_t const *g = OnlineBrowser_Selected();
    if (!g || !OnlineBrowser_Online()) return;
    OnlineBrowser_ApplyName();
    if (mi.Online_Join) mi.Online_Join(ob.list.items[ob.list.selected].flags);
}

/* Return, Escape and the arrows: typing in a box, Return leaves it (a name is applied); otherwise it joins. */
static void OnlineBrowser_KeyEvent(int key, bool down) {
    bool const search = UI_EditHasFocus(ob.f.PlayerNameEditBox), name = ob.name_box && UI_EditHasFocus(ob.name_box);
    if (!down || !ob.built) return;
    if (name && (key == OB_KEY_ENTER || key == OB_KEY_ESCAPE)) OnlineBrowser_ApplyName(), UI_ClearEditFocus();
    else if (search && (key == OB_KEY_ENTER || key == OB_KEY_ESCAPE)) UI_ClearEditFocus();
    else if (name) return;
    else if (key == OB_KEY_ENTER) OnlineBrowser_Join();
    else if (key == OB_KEY_ESCAPE) mi.Cmd_ExecuteText("menu_main\n");
    else if (key == OB_KEY_UP && ob.list.selected > 0) OnlineBrowser_Select(ob.list.selected - 1);
    else if (key == OB_KEY_DOWN) OnlineBrowser_Select(ob.list.selected + 1);
}

static void OnlineBrowser_Shutdown(void) { OnlineBrowser_ApplyName(); }

uiScreen_t onlineBrowserScreen = {
    .name = "online",
    .left = ob_left,
    .glue = { .panel = UI_GLUE_BATTLENET_CUSTOM },
    .load = OnlineBrowser_LoadScreen,
    .init = OnlineBrowser_Init,
    .shutdown = OnlineBrowser_Shutdown,
    .refresh = OnlineBrowser_Refresh,
    .draw = OnlineBrowser_Draw,
    .key_event = OnlineBrowser_KeyEvent,
};
