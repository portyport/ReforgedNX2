/*
 * ui/screens/lan_join.c - LAN browser and create-game map selection screens.
 */

#include <stdlib.h>

#ifndef _WIN32
#include <strings.h>
#endif

#ifndef SDLK_RETURN
#define SDLK_RETURN 13
#define SDLK_KP_ENTER 1073741912
#endif

#include "../menu_local.h"
#include "../map_search.h"

/* Menu key events carry engine key codes (client/keys.h), not SDL keycodes. */
#define LAN_KEY_UP 140
#define LAN_KEY_DOWN 141
#define LAN_KEY_PAGEUP 144
#define LAN_KEY_PAGEDOWN 145
#define LAN_KEY_HOME 146
#define LAN_KEY_END 147
#define LAN_KEY_ESCAPE 27
#include "../menu_screen.h"
#include "../menu_dialog.h"
#include "../generated/local_multiplayer_join.h"
#include "../generated/local_multiplayer_create.h"
#include "../generated/map_list_box.h"
#include "../generated/map_info_pane.h"
#include "../generated/advanced_options_display.h"
#include "common/game_options.h"

#define LAN_VISIBLE_MAPS 12 // rows; the original client's 14 less the search row above them (LAN_BuildMapFilter)
#define LAN_VISIBLE_GAMES 11
#define LAN_FILTER_HEIGHT 0.03f // FDF units; the search row along the top of the LAN create list
#define LAN_FILTER_POPUP_WIDTH 0.105f // FDF units; the sort and players popups fit "Newest First" and "12+ Players"
#define LAN_PLAYER_NAME_DEFAULT "Player"
#define LAN_PLAYER_NAME_MAX_CHARS 20
#define LAN_REFRESH_MSEC 2000 // milliseconds; how often an open LAN game list re-queries the network
#define LAN_WATCH_SLOTS 24 // slots; 1.29.2 counts a LAN game with Full Observers or Referees out of 24, the most
                          // players it has, whatever its rows ("(13/24)" with the host alone, measured #730)
#define LAN_TAG_GOLD "|cfffcd312" // the glue gold (FontColor 0.99 0.827 0.0705) of a LAN row's tags, as 1.29.2's

typedef enum {
    LAN_MODE_BROWSER,
    LAN_MODE_CREATE,
    LAN_MODE_SINGLE_PLAYER_CREATE,
} lanMode_t;

typedef struct lan_join_state_s {
    LocalMultiplayerJoin_t join_frames;
    LocalMultiplayerCreate_t create_frames;
    lanMode_t mode;
    uiMapListState_t games;
    uiMapListState_t maps;      /* rows of the folder being browsed, or the search's matches from every folder */
    mapSearchView_t view;       /* the search box, sort and players filter of both map lists (lan_map_filter.c) */
    PATHSTR dir;                /* browsed folder relative to Maps, backslash separated */
    PATHSTR last_dir;           /* folder and map of the LAN create list, kept between visits */
    PATHSTR last_map;
    PATHSTR preview_map;        /* the map whose preview `preview` names ("" if none); reset on entry and rescan */
    PATHSTR preview;
    bool game_map_known;
    PATHSTR pick;               /* a map to open the next list at (the map browser's Use Map), then cleared */
    frameDef_t *browse_button;  /* Online Maps, above the LAN create list */
    frameDef_t *folder_button;  /* Maps Folder, below the LAN create list */
    bool ready;
    frameDef_t *root;
    frameDef_t *join_button;
    frameDef_t *play_button;
    MapListBox_t map_list_template;
    MapListBox_t game_list_box;
    MapListBox_t create_map_list_box;
    MapInfoPane_t map_info_template;
    MapInfoPane_t game_map_info_pane;
    AdvancedOptionsDisplay_t summary;
    MapInfoPane_t create_map_info_pane;
    frameDef_t *game_speed_slider;
    frameDef_t *game_speed_value;
    uint32_t refresh_msec;      /* milliseconds until the next automatic LAN info query */
    uint32_t network;           /* LAN_Addresses's serial at the last query: a changed network is searched at once */
    char selected_game[64];     /* address of the selected LAN game, kept across refreshes */
} lan_join_state_t;

static cstring_t const lan_left[] = {
    "GameListPanel",
    "GameSettingsPanel",
    "CustomCreateTitle",
    "CustomCreateInfo",
    "CreateBackdrop",
    "LoadBackdrop",
    NULL,
};

static lan_join_state_t lan;
/* The box a LAN guest finds on the game list after its lobby closed (LAN_ShowLobbyClosed). DialogWar3.fdf's frame
 * exists once; the main menu takes it back when it is shown. */
static uiDialogWar3_t lan_dialog;

/* The single-player custom-game screen shows five map rows, like the original client. */
#define LAN_VISIBLE_SKIRMISH_MAPS 5

static uint32_t LAN_MapRows(void) {
    return lan.mode == LAN_MODE_SINGLE_PLAYER_CREATE ? LAN_VISIBLE_SKIRMISH_MAPS : LAN_VISIBLE_MAPS;
}

/* The map list can be used without the LAN frames (the skirmish screen hosts it in the game-setup screen). */
static bool LAN_MapsAvailable(void) {
    return lan.ready || MapCatalog_Count() > 0;
}

static bool LANJoin_LoadScreen(void) {
    bool ok = true;

    ok = UI_EnsureFDF("UI\\FrameDef\\GlobalStrings.fdf") && ok;
    ok = UI_EnsureFDF("UI\\FrameDef\\NetworkStrings.fdf") && ok;
    ok = UI_EnsureFDF("UI\\FrameDef\\Glue\\StandardTemplates.fdf") && ok;
    ok = UI_EnsureFDF("UI\\FrameDef\\Glue\\OptionsMenu.fdf") && ok; /* the map filter's popups clone its ModelDetailMenu */
    ok = LocalMultiplayerJoin_Load(&lan.join_frames) && ok;
    ok = LocalMultiplayerCreate_Load(&lan.create_frames) && ok;
    ok = MapListBox_Load(&lan.map_list_template) && ok;
    ok = MapInfoPane_Load(&lan.map_info_template) && ok;
    ok = AdvancedOptionsDisplay_Load(&lan.summary) && ok;
    ok = AdvancedOptions_Load() && ok;
    return ok;
}

/* The map list and lobby badges both show the map's User slots. */
uint32_t LAN_CountMapPlayers(mapInfo_t const *info) {
    uint32_t count = 0;

    FOR_LOOP(i, MAX_PLAYERS) {
        if (info && info->players[i].used && info->players[i].playerType == kPlayerTypeHuman) {
            count++;
        }
    }
    return count;
}

/* Folder of a path relative to Maps, e.g. "Maps\Download\x.w3m" -> "Download". */
static void LAN_ParentDir(cstring_t path, string_t out, size_t out_size) {
    cstring_t const rest = !strncasecmp(path, "Maps\\", 5) ? path + 5 : path;
    cstring_t const slash = strrchr(rest, '\\');
    size_t const len = slash ? (size_t)(slash - rest) : 0;

    snprintf(out, out_size, "%.*s", (int)len, rest);
}

/* True when `dir` is `base` itself or lies below it; `child` receives the first component below `base`. */
static bool LAN_DirChild(cstring_t dir, cstring_t base, string_t child, size_t child_size) {
    size_t const base_len = strlen(base);
    cstring_t rest = dir;
    size_t len;

    if (base_len) {
        if (strncasecmp(dir, base, base_len) || (dir[base_len] != '\\' && dir[base_len] != '\0')) {
            return false;
        }
        rest = dir[base_len] ? dir + base_len + 1 : dir + base_len;
    }
    if (!*rest) {
        return false;
    }
    len = strcspn(rest, "\\");
    snprintf(child, child_size, "%.*s", (int)len, rest);
    return true;
}

static int LAN_CompareFolders(void const *a, void const *b) {
    return strcasecmp(((uiMapListItem_t const *)a)->name, ((uiMapListItem_t const *)b)->name);
}

static bool LAN_FolderListed(uiMapListState_t const *list, cstring_t name) {
    for (uint32_t i = 0; i < list->count; i++) {
        if (list->items[i].kind == UI_MAP_ITEM_FOLDER && !strcasecmp(list->items[i].name, name)) {
            return true;
        }
    }
    return false;
}

static void LAN_UpdateControls(void);
static void LAN_ClearConnectTarget(void);

/* The LAN create list reopens at the last folder and map, as the original client does. */
static void LAN_RememberSelection(void) {
    if (lan.mode != LAN_MODE_CREATE) {
        return;
    }
    snprintf(lan.last_dir, sizeof(lan.last_dir), "%s", lan.dir);
    if (lan.maps.selected < lan.maps.count && lan.maps.items[lan.maps.selected].kind == UI_MAP_ITEM_MAP) {
        snprintf(lan.last_map, sizeof(lan.last_map), "%s", lan.maps.items[lan.maps.selected].path);
    }
}

void LAN_ResetMapMemory(void) {
    lan.last_dir[0] = '\0';
    lan.last_map[0] = '\0';
}

/* Reign of Chaos lists only .w3m maps; .w3x maps (Frozen Throne format) appear when the expansion is mounted.
 * Their folders stay visible, as in the original client. */
static bool LAN_MapListed(uiMapListItem_t const *map) {
    cstring_t const dot = strrchr(map->path, '.');
    cstring_t const expansion = mi.Cvar_String ? mi.Cvar_String("fs_expansion", "0") : NULL;

    return (expansion && atoi(expansion) != 0) || !dot || strcasecmp(dot, ".w3x") != 0;
}

/* A folder row for child of lan.dir, unless it is listed or its path is past the map path limit (it could never be
 * opened). */
static void LAN_AddFolderRow(uiMapListState_t *view, cstring_t child) {
    uiMapListItem_t *item = &view->items[view->count];
    if (view->count >= UI_MAX_MAP_LIST_ITEMS || LAN_FolderListed(view, child)) return;
    memset(item, 0, sizeof(*item));
    item->kind = UI_MAP_ITEM_FOLDER;
    snprintf(item->name, sizeof(item->name), "%s", child);
    if (snprintf(item->path, sizeof(item->path), "Maps\\%s%s%s", lan.dir, lan.dir[0] ? "\\" : "", child) < (int)sizeof(item->path))
        view->count++;
}

/* A found map's row: the matched part of its name marked, and at its right the folder it is in, after the part of the
 * map that has the words when neither the name nor the folder shows them. */
static void LAN_ShowHit(uiMapListItem_t *item, mapSearchHit_t hit) {
    cstring_t const reason = MapSearch_Reason(hit.parts & ~(1u << MSF_PATH));
    char dir[sizeof(item->folder)];
    LAN_ParentDir(item->path, dir, sizeof(dir));
    int const room = (int)(sizeof(dir) - sizeof(" - ") - strlen(reason)); /* a long path is cut, not the reason */
    if (reason[0]) snprintf(item->folder, sizeof(item->folder), "%s%s%.*s", reason, dir[0] ? " - " : "", room, dir);
    else snprintf(item->folder, sizeof(item->folder), "%s", dir);
    MapSearch_Mark(lan.view.query, item, 0);
}

/* Fill lan.maps: without a search, "[..]", the folders of lan.dir by name and its maps; with one, the matching maps
 * of every folder (map_search.c), a note above those found other than by name. The players filter and the sort apply
 * to both. `select_path` picks the row to select; without it the first map (or, failing that, the first row) is
 * selected, as the original client does. */
static void LAN_BuildMapView(cstring_t select_path) {
    uiMapListState_t *view = &lan.maps;
    mapCatalogEntry_t const *entries = MapCatalog_Entries();
    uint32_t const total = MapCatalog_Count(), generation = view->generation + 1;
    bool const search = MapSearch_Active(lan.view.query);
    mapSearchList_t list = { .entries = entries, .ids = total ? mi.MemAlloc((long)(sizeof(uint32_t) * total)) : NULL };
    uint32_t selected = UINT32_MAX, first_map = UINT32_MAX, folders;
    char dir[MAX_PATHLEN], child[128];

    memset(view, 0, sizeof(*view));
    view->generation = generation;
    if (lan.dir[0] && !search) {
        uiMapListItem_t *item = &view->items[view->count++];
        item->kind = UI_MAP_ITEM_PARENT;
        snprintf(item->name, sizeof(item->name), "[..]");
    }
    folders = view->count;
    FOR_LOOP(i, list.ids ? total : 0) {
        LAN_ParentDir(entries[i].item.path, dir, sizeof(dir));
        if (search || !strcasecmp(dir, lan.dir)) {
            if (LAN_MapListed(&entries[i].item)) list.ids[list.count++] = i;
        } else if (LAN_DirChild(dir, lan.dir, child, sizeof(child))) {
            LAN_AddFolderRow(view, child);
        }
    }
    qsort(view->items + folders, view->count - folders, sizeof(view->items[0]), LAN_CompareFolders);
    /* the Custom Game screen shows no sort or players popup: a choice made on the LAN screen must not hide its maps */
    mapSearchView_t const single = { .sort = MAP_SORT_PLAYERS };
    mapSearchView_t chosen = lan.mode == LAN_MODE_SINGLE_PLAYER_CREATE ? single : lan.view;
    snprintf(chosen.query, sizeof(chosen.query), "%s", lan.view.query);
    MapSearch_Order(&chosen, &list);
    mapSearchNotes_t notes = { .query = lan.view.query, .what = "map", .places = "Found in other details:" };
    for (uint32_t i = 0; i < list.count && view->count + 1 < UI_MAX_MAP_LIST_ITEMS; i++) { /* room for a note too */
        mapCatalogEntry_t const *entry = &entries[list.ids[i]];
        mapSearchHit_t const hit = MapSearch_Entry(lan.view.query, entry);
        view->count += MapSearch_Note(&notes, hit.match, &view->items[view->count]);
        view->items[view->count++] = entry->item;
        if (search) LAN_ShowHit(&view->items[view->count - 1], hit);
    }
    if (list.ids) mi.MemFree(list.ids);

    for (uint32_t i = 0; i < view->count; i++) {
        if (select_path && !strcasecmp(view->items[i].path, select_path)) {
            selected = i;
            break;
        }
        if (first_map == UINT32_MAX && view->items[i].kind == UI_MAP_ITEM_MAP) {
            first_map = i;
        }
    }
    if (selected == UINT32_MAX) {
        selected = first_map;
    }
    view->selected = selected == UINT32_MAX ? 0 : selected;
    UI_MapListReveal(view, LAN_MapRows());
    view->visualScroll = (float)view->scroll;
}

/* Enter on a folder row opens it; on "[..]" goes up and keeps the folder just left selected. */
void LAN_OpenSelectedFolder(void) {
    uiMapListItem_t const *item;
    char left[sizeof(lan.dir)];

    if (lan.maps.count == 0 || lan.maps.selected >= lan.maps.count) {
        return;
    }
    item = &lan.maps.items[lan.maps.selected];
    if (item->kind == UI_MAP_ITEM_FOLDER) {
        snprintf(lan.dir, sizeof(lan.dir), "%s", item->path + 5);
        LAN_BuildMapView(NULL);
        lan.maps.selected = 0; /* "[..]" */
        UI_MapListReveal(&lan.maps, LAN_MapRows());
        lan.maps.visualScroll = (float)lan.maps.scroll;
    } else if (item->kind == UI_MAP_ITEM_PARENT) {
        char *slash;

        if (snprintf(left, sizeof(left), "Maps\\%s", lan.dir) >= (int)sizeof(left))
            left[0] = '\0'; /* too long to match a listed folder; keep the default selection */
        slash = strrchr(lan.dir, '\\');
        if (slash) *slash = '\0'; else lan.dir[0] = '\0';
        LAN_BuildMapView(left);
    }
    LAN_RememberSelection();
    LAN_UpdateControls();
    GameSetup_MapSelectionChanged();
}

/* The search, the sort or the players filter changed: list again, keeping the selected map while it is listed.
 * A search cleared with a map selected opens that map's folder, so the player sees where the map they found is. */
static void LAN_ApplyView(bool cleared) {
    PATHSTR keep = "";
    uiMapListItem_t const *item = lan.maps.selected < lan.maps.count ? &lan.maps.items[lan.maps.selected] : NULL;
    if (item) snprintf(keep, sizeof(keep), "%s", item->path);
    if (cleared && item && item->kind == UI_MAP_ITEM_MAP) LAN_ParentDir(item->path, lan.dir, sizeof(lan.dir));
    LAN_BuildMapView(keep[0] ? keep : NULL);
    LAN_RememberSelection();
    LAN_UpdateControls();
    GameSetup_MapSelectionChanged();
}

mapSearchView_t const *LAN_MapView(void) { return &lan.view; }

/* The search box's text, as typed (screens/map_filter.c follows the box each frame). */
void LAN_SetMapSearch(cstring_t text) {
    bool const was = MapSearch_Active(lan.view.query);
    if (!strcmp(lan.view.query, text ? text : "")) return;
    snprintf(lan.view.query, sizeof(lan.view.query), "%s", text ? text : "");
    if (LAN_MapsAvailable()) LAN_ApplyView(was && !MapSearch_Active(lan.view.query));
}

void LAN_SetMapSort(uint32_t sort) {
    lan.view.sort = sort < MAP_SORT_COUNT ? (mapSort_t)sort : MAP_SORT_PLAYERS;
    if (LAN_MapsAvailable()) LAN_ApplyView(false);
}

void LAN_SetMapPlayers(uint32_t players) {
    lan.view.players = players;
    if (LAN_MapsAvailable()) LAN_ApplyView(false);
}

/* Forget the search without listing again (the caller lists), and empty the search boxes. */
static void LAN_ClearSearch(void) {
    lan.view.query[0] = '\0';
    MapFilter_ShowQuery("");
}

/* Scan the maps (the catalog reads only new and changed files) and list them, selecting keep, or the map picked
 * in the map browser, which also clears the search so the picked map shows in its folder. */
static void LAN_LoadMapsSelecting(cstring_t keep) {
    lan.preview_map[0] = '\0'; /* a map may have changed on disk */
    MapCatalog_Scan();
    if (lan.pick[0]) LAN_ParentDir(lan.pick, lan.dir, sizeof(lan.dir)), LAN_ClearSearch();
    cstring_t const target = lan.pick[0] ? lan.pick : keep && keep[0] ? keep : lan.mode == LAN_MODE_CREATE && lan.last_map[0] ? lan.last_map : NULL;
    LAN_BuildMapView(target);
    if (lan.pick[0]) lan.pick[0] = '\0', LAN_RememberSelection();
}

static void LAN_LoadMaps(void) { LAN_LoadMapsSelecting(NULL); }

static void LAN_SetTextIfPresent(frameDef_t *frame, cstring_t format, ...) {
    va_list argptr;
    char text[1024];

    if (!frame || !format) {
        return;
    }
    va_start(argptr, format);
    vsnprintf(text, sizeof(text), format, argptr);
    va_end(argptr);
    UI_SetText(frame, "%s", text);
}

static cstring_t LAN_GameSpeedValueText(uint32_t value) {
    switch (value) {
        case 0:
            return UI_GetString("SLOW");
        case 1:
            return UI_GetString("NORMAL");
        case 2:
        default:
            return UI_GetString("FAST");
    }
}

static cstring_t LAN_PlayerName(void) {
    cstring_t name = mi.Cvar_String
        ? mi.Cvar_String("name", LAN_PLAYER_NAME_DEFAULT)
        : LAN_PLAYER_NAME_DEFAULT;
    return name && name[0] ? name : LAN_PLAYER_NAME_DEFAULT;
}

static bool LAN_HasVisibleText(cstring_t text) {
    if (!text) {
        return false;
    }
    while (*text) {
        if (*text > ' ') {
            return true;
        }
        text++;
    }
    return false;
}

static void LAN_InitPlayerNameEditBox(void) {
    if (!lan.join_frames.PlayerNameEditBox) {
        return;
    }
    lan.join_frames.PlayerNameEditBox->Edit.MaxChars = LAN_PLAYER_NAME_MAX_CHARS;
    UI_SetEditValue(lan.join_frames.PlayerNameEditBox, LAN_PlayerName());
}

void LAN_ApplyPlayerName(void) {
    cstring_t text;

    if (!lan.join_frames.PlayerNameEditBox) {
        return;
    }
    text = UI_EditValue(lan.join_frames.PlayerNameEditBox);
    if (!LAN_HasVisibleText(text)) {
        text = LAN_PLAYER_NAME_DEFAULT;
        UI_SetEditValue(lan.join_frames.PlayerNameEditBox, text);
    }
    if (mi.Cvar_Set) {
        mi.Cvar_Set("name", text);
    }
}

static cstring_t LAN_GameSpeedText(void) {
    int value;

    if (!lan.game_speed_slider) {
        return UI_GetString("FAST");
    }

    value = (int)floorf(lan.game_speed_slider->Slider.InitialValue + 0.5f);
    return LAN_GameSpeedValueText((uint32_t)value);
}

static void LAN_UpdateGameSpeed(void) {
    LAN_SetTextIfPresent(lan.game_speed_value, "%s", LAN_GameSpeedText());
}

/* Whether `clone`, a template's copy this screen made in `container`, is still there. M_Shutdown clears every frame
 * at a map load (CL_SuspendMenu); a pointer kept from before then names a cleared slot, and the screens skipped
 * cloning anew on it, so after a game the LAN list and Create Game came back without their lists and map panes. */
static bool LAN_Cloned(frameDef_t const *clone, frameDef_t const *container, cstring_t name) {
    return clone && clone->Parent == container && !strcmp(clone->Name, name);
}

static void LAN_BindMapInfoPane(frameDef_t *container, MapInfoPane_t *pane) {
    frameDef_t *root;

    if (!pane || !container || LAN_Cloned(pane->MapInfoPane, container, "MapInfoPane")) {
        return;
    }

    if (!lan.map_info_template.MapInfoPane) {
        mi.Printf("LAN_BindMapInfoPane: MapInfoPane missing\n");
        return;
    }

    root = UI_CloneFrameTree(lan.map_info_template.MapInfoPane, container);
    if (!root || !MapInfoPane_Bind(pane, root)) {
        return;
    }
    UI_SetPoint(pane->MapInfoPane, FRAMEPOINT_TOPLEFT, container, FRAMEPOINT_TOPLEFT, 0.0f, 0.0f);
    UI_SetPoint(pane->MapInfoPane, FRAMEPOINT_BOTTOMRIGHT, container, FRAMEPOINT_BOTTOMRIGHT, 0.0f, 0.0f);
    UI_LayoutMapInfoPane(pane->MapInfoPane);
}

static void LAN_CreateMapListFrame(frameDef_t *container,
                                   frameDef_t *label,
                                   MapListBox_t *list_box,
                                   uiMapListState_t *state,
                                   uint32_t visible_rows) {
    frameDef_t *root;

    if (!list_box || !state || !container || LAN_Cloned(list_box->MapListBox, container, "MapListBox")) {
        return;
    }
    if (!lan.map_list_template.MapListBox) {
        mi.Printf("LAN_CreateMapListFrame: MapListBox missing\n");
        return;
    }
    root = UI_CloneFrameTree(lan.map_list_template.MapListBox, container);
    if (!root || !MapListBox_Bind(list_box, root)) {
        return;
    }
    UI_SetPoint(list_box->MapListBox, FRAMEPOINT_TOPLEFT, container, FRAMEPOINT_TOPLEFT, 0.0f, 0.0f);
    UI_SetPoint(list_box->MapListBox, FRAMEPOINT_BOTTOMRIGHT, container, FRAMEPOINT_BOTTOMRIGHT, 0.0f, 0.0f);
    UI_BindMapList(list_box->MapListBox, state, label, visible_rows, "menu_lan_select %u");
}

static void LAN_UpdateMapInfo(MapInfoPane_t *pane, uiMapListItem_t const *item) {
    if (!item || item->kind != UI_MAP_ITEM_MAP) {
        /* Blank an empty selection or a folder. A selected game without a local map has unknown values. */
        bool const unknown = !item && (pane == &lan.create_map_info_pane || lan.games.selected < lan.games.count);
        UI_ShowMapPreview(pane->MinimapImage, unknown && pane == &lan.game_map_info_pane ? BZ_MAP_UNKNOWN : "");
        LAN_SetTextIfPresent(pane->MaxPlayersValue, " ");
        LAN_SetTextIfPresent(pane->MapNameValue, " ");
        UI_ShowMapInfoAuth(pane, false);
        LAN_SetTextIfPresent(pane->SuggestedPlayersValue, "%s",
                             unknown ? UI_GetString("UNKNOWNMAP_SUGGESTEDPLAYERS") : " ");
        LAN_SetTextIfPresent(pane->MapSizeValue, "%s", unknown ? UI_GetString("UNKNOWNMAP_MAPSIZE") : " ");
        LAN_SetTextIfPresent(pane->MapTilesetValue, "%s", unknown ? UI_GetString("UNKNOWNMAP_TILESET") : " ");
        LAN_SetTextIfPresent(pane->MapDescValue, "%s", unknown ? UI_GetString("UNKNOWNMAP_DESCRIPTION") : " ");
        return;
    }
    if (pane->MinimapImage) {
        /* Finding the preview reads the whole map file, and the LAN screens refresh every frame: look it up when the
         * selected map changes. It used to read the map 30 times a second. */
        if (strcmp(lan.preview_map, item->path)) {
            snprintf(lan.preview_map, sizeof(lan.preview_map), "%s", item->path);
            UI_FindMapPreviewTexture(item->path, lan.preview, sizeof(lan.preview));
        }
        UI_ShowMapPreview(pane->MinimapImage, lan.preview); /* "" when the W3I hides it (UI_FindMapPreviewTexture) */
    }
    LAN_SetTextIfPresent(pane->MaxPlayersValue, "%u", (unsigned)item->players);
    LAN_SetTextIfPresent(pane->MapNameValue, "%s", item->name[0] ? item->name : item->path);
    UI_ShowMapInfoAuth(pane, item->strongSigned);
    LAN_SetTextIfPresent(pane->SuggestedPlayersValue, "%s", item->suggestedPlayers);
    LAN_SetTextIfPresent(pane->MapSizeValue, "%s", item->mapSize);
    LAN_SetTextIfPresent(pane->MapTilesetValue, "%s", item->tileset);
    LAN_SetTextIfPresent(pane->MapDescValue, "%s", item->description);
}

/* The row reports lobby occupancy. Only the guest's map supplies the badge and suggested players.
 * The old fallback showed the transport capacity (1/28) for a map still to be downloaded. */
static void LAN_ShowGameMap(cstring_t path) {
    MapInfoPane_t *pane = &lan.game_map_info_pane;
    uiMapListItem_t map = { 0 };
    if (!pane->MaxPlayersIcon || (path[0] && !strcmp(lan.preview_map, path))) return;
    strlcpy(map.path, path, sizeof(map.path));
    bool const known = LAN_ParseMapInfo(&map);
    lan.game_map_known = known;
    pane->MaxPlayersIcon->Backdrop.Background = known ? lan.map_info_template.MaxPlayersIcon->Backdrop.Background
        : UI_LoadTexture("UI\\Widgets\\Glues\\Icon-Map-Unknown.blp", false);
    LAN_UpdateMapInfo(pane, known ? &map : NULL);
    if (!known) strlcpy(lan.preview_map, path, sizeof(lan.preview_map));
}

/* 1.29.2 ends a LAN game's row with what its Observers option lets people do, measured: Full Observers
 * GAMELIST_OBSERVERS, Referees GAMELIST_REFEREES; Observers on Defeat and No Observers nothing. */
static cstring_t LAN_ObserverTag(uint32_t options) {
    return options & WC3_MAP_REFEREES ? "GAMELIST_REFEREES" : options & WC3_MAP_OBSERVERS ? "GAMELIST_OBSERVERS" : NULL;
}

/* 1.29.2 writes after a LAN game's name how many of its slots are taken, in gold: all but the Open rows, out of the
 * lobby's rows; under Full Observers or Referees out of LAN_WATCH_SLOTS, the slots beyond the twelve rows taken
 * ("(13/24)" with the host alone; measured, issue #730). GlobalStrings has no key for it. A running game listed for a
 * rejoin has no lobby to count. */
static void LAN_CountText(menuLanGame_t const *game, string_t out, uint32_t size) {
    uint32_t const total = LAN_ObserverTag(game->options) ? LAN_WATCH_SLOTS : game->slots;
    out[0] = '\0';
    if (game->slots && !game->game[0])
        snprintf(out, size, LAN_TAG_GOLD " (%u/%u)|r", (unsigned)(total - MIN(game->open, total)), (unsigned)total);
}

static void LAN_CopyGame(uiMapListItem_t *item, menuLanGame_t const *game, uint32_t index) {
    cstring_t const key = LAN_ObserverTag(game->options);
    char tag[96] = "", name[sizeof(item->name)];
    if (!item || !game) {
        return;
    }

    strlcpy(item->path, game->mapname, sizeof(item->path));
    for (char *p = item->path; *p; p++) {
        if (*p == '/') {
            *p = '\\';
        }
    }

    /* A running game is only listed to a player who can rejoin it (client/cl_rejoin.c), or to everyone when its host
     * lets people join it to watch (Join In Progress, issue #557); the row says which. */
    LAN_CountText(game, tag, sizeof(tag));
    if (key) snprintf(tag + strlen(tag), sizeof(tag) - strlen(tag), LAN_TAG_GOLD "%s|r", UI_GetString(key));
    /* 1.29.2 names a LAN game after its host, GlobalStrings' GAMENAME ("Local Game (hosty)", measured, issue #730); a
     * host that does not say its name (before the LAN reply's "host" key) keeps the game's own. */
    if (game->host[0]) snprintf(name, sizeof(name), UI_GetString("GAMENAME"), game->host);
    else snprintf(name, sizeof(name), "%s", game->hostname[0] ? game->hostname : game->address);
    snprintf(item->name, sizeof(item->name), game->rejoin ? "%s (in progress - rejoin)%s" :
             game->observe ? "%s (in progress - observe)%s" : "%s%s", name, tag);
    item->kind = UI_MAP_ITEM_TEXT;
    item->flags = index;
}

static bool LAN_Internet(void) {
    return lan.mode != LAN_MODE_SINGLE_PLAYER_CREATE && mi.Cvar_String &&
        !strcmp(mi.Cvar_String("online_mode", "0"), "1");
}

/* The browser lists LAN games only: Internet games have their own screen (online_browser.c). */
static bool LAN_Game(uint32_t index, menuLanGame_t *out) {
    return mi.LAN_Server && mi.LAN_Server(index, out);
}

static void LAN_LoadGames(void) {
    uint32_t count, selected = UINT32_MAX;
    bool changed;

    if (!mi.LAN_NumServers) {
        return;
    }

    count = MIN(mi.LAN_NumServers(), UI_MAX_MAP_LIST_ITEMS);
    changed = lan.games.count != count;
    /* once per change, so a driver (tools/lan_pair.py) selects a row only after discovery listed it */
    if (changed) fprintf(stderr, "LAN_LoadGames: %u games\n", (unsigned)count);
    FOR_LOOP(i, count) {
        menuLanGame_t game;
        uiMapListItem_t *item;
        char prev_name[sizeof(item->name)];
        PATHSTR prev_path;
        uint32_t prev_flags;

        if (!LAN_Game(i, &game)) continue;
        if (i >= lan.games.count) {
            item = &lan.games.items[lan.games.count++];
            memset(item, 0, sizeof(*item));
            changed = true;
        } else {
            item = &lan.games.items[i];
        }
        snprintf(prev_name, sizeof(prev_name), "%s", item->name);
        snprintf(prev_path, sizeof(prev_path), "%s", item->path);
        prev_flags = item->flags;
        LAN_CopyGame(item, &game, i);
        changed |= strcmp(prev_name, item->name) != 0 || strcmp(prev_path, item->path) != 0 || prev_flags != item->flags;
        /* Keep the player's selection on the same host across refreshes even if earlier rows drop. */
        if (lan.selected_game[0] && !strcmp(game.address, lan.selected_game)) selected = i;
    }
    if (lan.games.count > count) {
        memset(&lan.games.items[count], 0, sizeof(lan.games.items[0]) * (lan.games.count - count));
        lan.games.count = count;
    }
    lan.games.generation += changed;
    /* Discovery never chooses a game for the player, even if a different host replaces the same row. */
    lan.games.selected = selected;
    if (selected == UINT32_MAX) {
        lan.selected_game[0] = '\0';
        lan.games.scroll = 0;
        return;
    }
    UI_MapListReveal(&lan.games, LAN_VISIBLE_GAMES);
}

static void LAN_UpdateBrowserControls(void) {
    bool const selected = lan.games.selected < lan.games.count;
    UI_SetHidden(lan.join_frames.AdvancedOptionsContainer, !selected);
    UI_SetHidden(lan.game_map_info_pane.MaxPlayersIcon, !selected);
    if (!selected) {
        lan.preview_map[0] = '\0';
        LAN_SetTextIfPresent(lan.join_frames.GameCreatorValue, " ");
        LAN_SetTextIfPresent(lan.join_frames.GameSpeedValue, " ");
        LAN_UpdateMapInfo(&lan.game_map_info_pane, NULL);
        return;
    }

    uiMapListItem_t const *item = &lan.games.items[lan.games.selected];
    menuLanGame_t game;
    if (!LAN_Game(item->flags, &game)) return;
    LAN_ShowGameMap(item->path);
    /* Host options are known even before download. For an unknown map 1.29.2 titles the pane with its file. */
    AdvancedOptions_Summary(&lan.summary, game.options);
    cstring_t const title = game.hostname[0] ? game.hostname : game.address;
    cstring_t const slash = strrchr(item->path, '\\');
    cstring_t const file = slash ? slash + 1 : item->path;
    LAN_SetTextIfPresent(lan.join_frames.GameCreatorValue, "%s", game.host[0] ? game.host : title);
    LAN_SetTextIfPresent(lan.game_map_info_pane.MapNameValue, "%s", lan.game_map_known || !*file ? title : file);
    LAN_SetTextIfPresent(lan.join_frames.GameSpeedValue, "%s", LAN_GameSpeedValueText(game.speed));
}

static void LAN_UpdateControls(void) {
    if (!lan.ready) {
        return;
    }

    if (lan.mode == LAN_MODE_BROWSER) {
        LAN_UpdateBrowserControls();
        return;
    }

    if (lan.play_button) {
        bool const available = LAN_SelectedMapPath() != NULL && (!LAN_Internet() || (mi.Online_Ready && mi.Online_Ready()));
        UI_SetEnabled(lan.play_button, available);
        if (available) {
            UI_SetOnClick(lan.play_button, "menu_lan_start");
        } else {
            lan.play_button->OnClick[0] = '\0';
        }
    }
    LAN_UpdateGameSpeed();
    LAN_UpdateMapInfo(&lan.create_map_info_pane,
                      lan.maps.selected < lan.maps.count ? &lan.maps.items[lan.maps.selected] : NULL);
}

static void LAN_RequestServerRefresh(void) {
    lan.refresh_msec = LAN_REFRESH_MSEC;
    if (mi.LAN_Addresses) lan.network = mi.LAN_Addresses(NULL, 0);
    if (mi.LAN_RefreshServers) mi.LAN_RefreshServers();
}

static bool LAN_BuildBrowserFrames(void) {
    lan.ready = false;
    lan.root = lan.join_frames.LocalMultiplayerJoin;
    if (!lan.root) {
        mi.Printf("LAN_BuildBrowserFrames: LocalMultiplayerJoin missing\n");
        return false;
    }
    UI_SetAllPoints(lan.root);

    lan.join_button = lan.join_frames.JoinButton;
    if (!lan.join_button) {
        mi.Printf("LAN_BuildBrowserFrames: JoinButton missing\n");
        return false;
    }

    LAN_CreateMapListFrame(lan.join_frames.GameListContainer,
                           lan.join_frames.GameListLabel,
                           &lan.game_list_box,
                           &lan.games,
                           LAN_VISIBLE_GAMES);
    /* Double-clicking a listed LAN game joins it like JoinButton and Enter (1.29.2 CLocalMultiplayerJoin 0x559815,
     * #2765); without ActivateCommand, UI_MapListSelectRow fell through to menu_lan_open because rows are TEXT. */
    if (lan.game_list_box.MapListBox) {
        snprintf(lan.game_list_box.MapListBox->MapListControl.ActivateCommand,
                 sizeof(lan.game_list_box.MapListBox->MapListControl.ActivateCommand), "menu_lan_join");
    }
    LAN_BindMapInfoPane(lan.join_frames.MapInfoPaneContainer, &lan.game_map_info_pane);
    UI_SetParent(lan.summary.AdvancedOptionsDisplay, lan.join_frames.AdvancedOptionsContainer);
    UI_SetAllPoints(lan.summary.AdvancedOptionsDisplay);

    LAN_InitPlayerNameEditBox();
    UI_SetOnClick(lan.join_frames.CreateButton, "menu_startserver");
    UI_SetOnClick(lan.join_frames.LoadButton, "menu_lan_load"); /* LocalMultiplayerLoad.fdf, screens/lan_load.c */
    UI_SetOnClick(lan.join_button, "menu_lan_join");
    UI_SetOnClick(lan.join_frames.CancelButton, "menu_main");
    return true;
}

/* The search box and the sort and players popups along the top of the LAN create list, which moves below them:
 * twelve rows stay of the fourteen. */
static void LAN_BuildMapFilter(void) {
    frameDef_t *container = lan.create_frames.MapListContainer, *box, *sort, *players;
    if (!container || UI_FindChildFrame(container, "LanMapSearchBox")) return;
    box = MapFilter_SearchBox(container, "LanMapSearchBox");
    MapFilter_Popups(container, &sort, &players);
    if (players) UI_SetSize(players, LAN_FILTER_POPUP_WIDTH, LAN_FILTER_HEIGHT - 0.004f);
    if (players) UI_SetPoint(players, FRAMEPOINT_TOPRIGHT, container, FRAMEPOINT_TOPRIGHT, 0.0f, -0.002f);
    if (sort) UI_SetSize(sort, LAN_FILTER_POPUP_WIDTH, LAN_FILTER_HEIGHT - 0.004f);
    if (sort && players) UI_SetPoint(sort, FRAMEPOINT_RIGHT, players, FRAMEPOINT_LEFT, -0.004f, 0.0f);
    if (box) UI_SetSize(box, container->Width - 2.0f * LAN_FILTER_POPUP_WIDTH - 0.012f, LAN_FILTER_HEIGHT);
    if (box) UI_SetPoint(box, FRAMEPOINT_TOPLEFT, container, FRAMEPOINT_TOPLEFT, 0.0f, 0.0f);
    if (lan.create_map_list_box.MapListBox)
        UI_SetPoint(lan.create_map_list_box.MapListBox, FRAMEPOINT_TOPLEFT, container, FRAMEPOINT_TOPLEFT, 0.0f, -LAN_FILTER_HEIGHT - 0.004f);
}

static bool LAN_BuildCreateFrames(void) {
    lan.ready = false;
    lan.root = lan.create_frames.LocalMultiplayerCreate;
    if (!lan.root) {
        mi.Printf("LAN_BuildCreateFrames: LocalMultiplayerCreate missing\n");
        return false;
    }
    UI_SetAllPoints(lan.root);

    lan.play_button = lan.create_frames.PlayButton;
    if (!lan.play_button) {
        mi.Printf("LAN_BuildCreateFrames: PlayButton missing\n");
        return false;
    }
    lan.game_speed_slider = lan.create_frames.GameSpeedSlider;
    lan.game_speed_value = lan.create_frames.GameSpeedValue;

    LAN_CreateMapListFrame(lan.create_frames.MapListContainer,
                           lan.create_frames.MapListLabel,
                           &lan.create_map_list_box,
                           &lan.maps,
                           LAN_VISIBLE_MAPS);
    LAN_BuildMapFilter();
    LAN_BindMapInfoPane(lan.create_frames.MapInfoPaneContainer, &lan.create_map_info_pane);
    if (!UI_FindChildFrame(lan.create_frames.GameSettingsPanel, "MapBrowserOpenButton")) lan.browse_button = NULL;
    if (!lan.browse_button && (lan.browse_button = MapBrowser_OpenButton(lan.create_frames.GameSettingsPanel))) {
        UI_SetSize(lan.browse_button, 0.122f, 0.031f);
        UI_SetPoint(lan.browse_button, FRAMEPOINT_BOTTOMRIGHT, lan.create_frames.MapListContainer, FRAMEPOINT_TOPRIGHT, 0.0f, 0.003f);
    }
    if (!UI_FindChildFrame(lan.create_frames.GameSettingsPanel, "MapsFolderButton")) lan.folder_button = NULL;
    if (!lan.folder_button && (lan.folder_button = LAN_MapsFolderButton(lan.create_frames.GameSettingsPanel))) {
        UI_SetSize(lan.folder_button, 0.122f, 0.031f);
        UI_SetPoint(lan.folder_button, FRAMEPOINT_RIGHT, lan.browse_button, FRAMEPOINT_LEFT, -0.005f, 0.0f);
    }

    /* MapInfoPanel's button reads KEY_ADVANCED_OPTIONS and AdvancedOptionsPanel's KEY_MAP_INFO: they swap the two in
     * place, as Skirmish.fdf's do. The LAN and Internet create screens enable every Advanced Option. */
    LAN_ShowAdvancedOptions(0);
    if (lan.mode != LAN_MODE_SINGLE_PLAYER_CREATE) AdvancedOptions_Bind(lan.create_frames.AdvancedOptionsPaneContainer, true);
    UI_SetOnClick(lan.create_frames.MapInfoButton,
                  lan.mode == LAN_MODE_SINGLE_PLAYER_CREATE ? "menu_single_player_skirmish" : "menu_lan_advanced 1");
    UI_SetOnClick(lan.create_frames.AdvancedOptionsButton,
                  lan.mode == LAN_MODE_SINGLE_PLAYER_CREATE ? "menu_single_player_skirmish" : "menu_lan_advanced 0");
    UI_SetOnClick(lan.play_button, "menu_lan_start");
    UI_SetOnClick(lan.create_frames.CancelButton,
                  lan.mode == LAN_MODE_SINGLE_PLAYER_CREATE ? "menu_game" : (LAN_Internet() ? "menu_online" : "menu_multiplayer"));
    return true;
}

static void LAN_BuildFrames(lanMode_t mode) {
    lan.mode = mode;
    if (mode == LAN_MODE_BROWSER) {
        lan.ready = LAN_BuildBrowserFrames();
    } else {
        lan.ready = LAN_BuildCreateFrames();
    }
}

static void LANJoin_Init(void) {
    mi.Printf("LANJoin_Init\n");
    UI_DialogWar3Hide(&lan_dialog);
    lan.preview_map[0] = '\0'; /* a game's map may have been downloaded since */
    LAN_BuildFrames(lan.mode);
    if (!lan.ready) {
        return;
    }
    if (lan.mode == LAN_MODE_BROWSER) {
        lan.selected_game[0] = '\0';
        /* Probe only once this screen is installed: UI_RequestScreen runs init before a leaving host's queued
         * "disconnect" shuts down its local server, which would otherwise answer our own probe (#2780). */
        if (UI_GetCurrentScreen() == &lanJoinScreen) LAN_RequestServerRefresh();
        LAN_LoadGames();
    } else {
        LAN_LoadMaps();
    }
    LAN_UpdateControls();
}

static void LANJoin_Shutdown(void) {
}

static void LANJoin_Refresh(int msec) {
    uiMapListState_t *list;
    float target;
    float diff;
    float alpha;

    if (!lan.ready) {
        return;
    }

    list = lan.mode == LAN_MODE_BROWSER ? &lan.games : &lan.maps;
    if (lan.mode == LAN_MODE_BROWSER) {
        if (msec > 0) {
            lan.refresh_msec = lan.refresh_msec > (uint32_t)msec ? lan.refresh_msec - (uint32_t)msec : 0;
            if (!lan.refresh_msec || (mi.LAN_Addresses && mi.LAN_Addresses(NULL, 0) != lan.network))
                LAN_RequestServerRefresh();
        }
        LAN_LoadGames();
    } else {
        MapFilter_Follow(UI_FindChildFrame(lan.create_frames.MapListContainer, "LanMapSearchBox"));
    }
    LAN_UpdateControls();

    target = (float)list->scroll;
    diff = target - list->visualScroll;
    alpha = (float)msec / 90.0f;

    if (alpha > 1.0f) {
        alpha = 1.0f;
    }
    if (diff > -0.001f && diff < 0.001f) {
        list->visualScroll = target;
    } else {
        list->visualScroll += diff * alpha;
    }
}

static void LANJoin_Draw(void) {
    frameDef_t const *roots[] = { lan.root, lan_dialog.modal };

    if (!lan.ready) {
        return;
    }

    if (lan.mode != LAN_MODE_BROWSER) {
        LAN_UpdateGameSpeed();
    }
    UI_DrawFrames(roots, UI_DialogWar3Visible(&lan_dialog) ? 2 : 1);
}

static void LANJoin_KeyEvent(int key, bool down) {
    if (!down || (lan.ready && lan.mode != LAN_MODE_BROWSER && MapFilter_KeyEvent(key))) {
        return;
    }
    if ((key == SDLK_RETURN || key == SDLK_KP_ENTER) &&
        UI_EditHasFocus(lan.join_frames.PlayerNameEditBox)) {
        LAN_ApplyPlayerName();
        UI_ClearEditFocus();
        return;
    }
    if (!lan.ready || UI_DialogWar3Visible(&lan_dialog) || UI_EditHasFocus(lan.join_frames.PlayerNameEditBox)) {
        return;
    }
    if (!LAN_MapListKeyEvent(key) && key == LAN_KEY_ESCAPE && lan.mode == LAN_MODE_CREATE) {
        mi.Cmd_ExecuteText(LAN_Internet() ? "menu_online\n" : "menu_multiplayer\n");
    }
}

/* Accept the selected map or game (double click or Return): browser joins, skirmish starts, create opens lobby. */
void LAN_ActivateSelectedMap(void) {
    if (lan.mode == LAN_MODE_BROWSER) {
        LAN_JoinSelectedGame();
        return;
    }
    if (!LAN_SelectedMapPath()) {
        return;
    }
    if (lan.mode == LAN_MODE_SINGLE_PLAYER_CREATE) {
        mi.Cmd_ExecuteText("menu_game_setup_start\n");
    } else if (lan.mode == LAN_MODE_CREATE) {
        mi.Cmd_ExecuteText("menu_lan_start\n"); /* on to the lobby, like the Create Game button */
    }
}

/* Enter opens a folder or accepts a map, Up/Down move the selection. Returns true when the key was used. */
bool LAN_MapListKeyEvent(int key) {
    bool const browser = lan.mode == LAN_MODE_BROWSER;
    uiMapListState_t const *list = browser ? &lan.games : &lan.maps;
    uint32_t const rows = browser ? LAN_VISIBLE_GAMES : LAN_MapRows();
    if (!LAN_MapsAvailable() || list->selected >= list->count) {
        return false;
    }
    if (key == SDLK_RETURN || key == SDLK_KP_ENTER) {
        if (browser) LAN_JoinSelectedGame();
        else if (list->items[list->selected].kind == UI_MAP_ITEM_MAP) LAN_ActivateSelectedMap();
        else LAN_OpenSelectedFolder();
        return true;
    }
    if (key == LAN_KEY_UP) {
        if (list->selected > 0) LAN_SelectMapIndex(list->selected - 1);
        return true;
    }
    if (key == LAN_KEY_DOWN) {
        LAN_SelectMapIndex(list->selected + 1);
        return true;
    }
    if (key == LAN_KEY_HOME) {
        LAN_SelectMapIndex(0);
        return true;
    }
    if (key == LAN_KEY_END) {
        LAN_SelectMapIndex(list->count - 1);
        return true;
    }
    if (key == LAN_KEY_PAGEUP) {
        LAN_SelectMapIndex(list->selected > rows ? list->selected - rows : 0);
        return true;
    }
    if (key == LAN_KEY_PAGEDOWN) {
        LAN_SelectMapIndex(MIN(list->selected + rows, list->count - 1));
        return true;
    }
    return false;
}

/* Ease the visible scroll offset toward the target row, as the LAN screen does every frame. */
void LAN_AnimateMapList(int msec) {
    float const target = (float)lan.maps.scroll;
    float const diff = target - lan.maps.visualScroll;
    float const alpha = MIN((float)msec / 90.0f, 1.0f);

    if (diff > -0.001f && diff < 0.001f) {
        lan.maps.visualScroll = target;
    } else {
        lan.maps.visualScroll += diff * alpha;
    }
}

uiMapListState_t *LAN_MapListState(void) {
    return &lan.maps;
}

/* Entering the single-player custom-game screen: scan the maps and start at the Maps root. */
void LAN_PrepareSkirmish(void) {
    LAN_ClearConnectTarget(); /* a remote lobby left earlier must not keep the host controls locked */
    lan.mode = LAN_MODE_SINGLE_PLAYER_CREATE;
    lan.dir[0] = '\0';
    LAN_LoadMaps();
}

cstring_t LAN_SelectedMapPath(void) {
    if (!LAN_MapsAvailable()) {
        return NULL;
    }
    if (lan.maps.count == 0 || lan.maps.selected >= lan.maps.count ||
        lan.maps.items[lan.maps.selected].kind != UI_MAP_ITEM_MAP) {
        return NULL;
    }
    return lan.maps.items[lan.maps.selected].path;
}

cstring_t LAN_SelectedMapName(void) {
    if (!LAN_MapsAvailable()) {
        return NULL;
    }
    if (lan.maps.count == 0 || lan.maps.selected >= lan.maps.count ||
        lan.maps.items[lan.maps.selected].kind != UI_MAP_ITEM_MAP) {
        return NULL;
    }
    return lan.maps.items[lan.maps.selected].name[0]
        ? lan.maps.items[lan.maps.selected].name
        : lan.maps.items[lan.maps.selected].path;
}

uint32_t LAN_SelectedGameSpeed(void) {
    int value;

    if (!lan.ready || !lan.game_speed_slider) {
        return 2;
    }
    value = (int)floorf(lan.game_speed_slider->Slider.InitialValue + 0.5f);
    if (value < 0) {
        return 0;
    }
    if (value > 2) {
        return 2;
    }
    return (uint32_t)value;
}

static void LAN_ClearConnectTarget(void) {
    if (mi.Cvar_Set) {
        mi.Cvar_Set("connect", "");
    } else if (mi.Cmd_ExecuteText) {
        mi.Cmd_ExecuteText("seta connect \"\"\n");
    }
}

/* Host a lobby made from a multiplayer save (screens/lan_load.c, which has given it to GameSetup_SetLoad). */
void LAN_HostSavedGame(void) {
    LAN_ClearConnectTarget();
    M_ShowGameSetupMenu();
}

/* Host a LAN lobby on a campaign mission from the campaign screen (#1320): no map list, the mission is the map, and
 * the lobby plays it as the host's campaign (GameSetup_SetCampaign). */
void LAN_HostCampaignMission(cstring_t map_path) {
    if (mi.Online_Leave) mi.Online_Leave();
    if (mi.Cvar_Set) mi.Cvar_Set("online_mode", "0");
    lan.mode = LAN_MODE_CREATE; /* a network lobby, not the single-player Custom Game it may have been last */
    LAN_ClearConnectTarget();
    GameSetup_SetCampaign(map_path);
    M_ShowGameSetupMenu();
}

void LAN_StartSelectedMap(void) {
    if (!LAN_SelectedMapPath() || (LAN_Internet() && (!mi.Online_Ready || !mi.Online_Ready()))) {
        return;
    }
    GameSetup_SetLoad(NULL, NULL); /* a new game, whatever lobby was loaded before */
    LAN_ClearConnectTarget();
    M_ShowGameSetupMenu();
}

void LAN_SelectMapIndex(uint32_t index) {
    uiMapListState_t *list;
    uint32_t visible_rows;

    if (!LAN_MapsAvailable()) {
        return;
    }
    list = lan.mode == LAN_MODE_BROWSER ? &lan.games : &lan.maps;
    visible_rows = lan.mode == LAN_MODE_BROWSER ? LAN_VISIBLE_GAMES : LAN_MapRows();
    if (index >= list->count) {
        return;
    }
    list->selected = index = UI_MapListStep(list, index);
    if (lan.mode == LAN_MODE_BROWSER) {
        menuLanGame_t game;
        snprintf(lan.selected_game, sizeof(lan.selected_game), "%s", LAN_Game(list->items[index].flags, &game) ? game.address : "");
    }
    UI_MapListReveal(list, visible_rows);
    LAN_RememberSelection();
    LAN_UpdateControls();
    GameSetup_MapSelectionChanged();
}

void LAN_JoinSelectedGame(void) {
    if (!lan.ready || lan.mode != LAN_MODE_BROWSER) {
        return;
    }
    /* Read the list as the client holds it now: a row that left since the last frame used to be joined by its old
     * index, which the client ignored or gave to the game that took that index (issue #2238). LAN_LoadGames keeps
     * the selection, at the index the client holds it now, only while its host is listed. */
    LAN_LoadGames();
    if (lan.games.count == 0 || lan.games.selected >= lan.games.count) {
        uiDialogWar3Init_t const init = { .modal_name = "LanJoinErrorModal", .template_name = "DialogWar3" };
        uiDialogWar3Config_t const config = {
            .message = UI_GetString("NETERROR_NOGAMESPECIFIED"),
            .icon = UI_DIALOG_WAR3_ICON_ERROR,
            .buttons = UI_DIALOG_WAR3_BUTTONS_OK,
            .ok_command = "menu_multiplayer",
        };
        if (UI_DialogWar3Init(&lan_dialog, lan.root, &init)) UI_DialogWar3Show(&lan_dialog, &config);
        return;
    }
    LAN_ApplyPlayerName();
    if (mi.LAN_ConnectServer) mi.LAN_ConnectServer(lan.games.items[lan.games.selected].flags);
}

/* Same-screen navigation still changes chrome. With animation ownership in
 * menu_main, rebuilding controls can reuse the normal initialization path. */
static void LAN_ShowMode(lanMode_t mode) {
    /* The single-player list starts at the Maps root; the LAN create list returns to where it was left. */
    snprintf(lan.dir, sizeof(lan.dir), "%s", mode == LAN_MODE_CREATE ? lan.last_dir : "");
    lan.mode = mode;
    if (UI_GetCurrentScreen() == &lanJoinScreen) LANJoin_Init();
}

void LAN_ShowBrowser(void) {
    LAN_ShowMode(LAN_MODE_BROWSER);
}

/* A LAN guest disconnected from a lobby (kicked by the host overwriting their slot, host canceled, or connection lost)
 * returns to the game list with a modal notice. Clearing connect here also covers kicks during the lobby entry
 * transition before GameSetup_Shutdown runs, so late lobby packets cannot pull the guest back in. */
void LAN_ShowLobbyClosed(void) {
    uiDialogWar3Init_t const init = { .modal_name = "LanLobbyClosedModal", .template_name = "DialogWar3" };
    uiDialogWar3Config_t const config = {
        .message = "You were removed from the game, the game creator canceled it, or the connection was lost.",
        .icon = UI_DIALOG_WAR3_ICON_MESSAGE,
        .buttons = UI_DIALOG_WAR3_BUTTONS_OK,
        .ok_command = "menu_multiplayer",
    };

    LAN_ClearConnectTarget();
    LAN_ShowBrowser();
    if (lan.ready && UI_DialogWar3Init(&lan_dialog, lan.root, &init)) UI_DialogWar3Show(&lan_dialog, &config);
}

void LAN_ShowCreate(void) {
    LAN_ShowMode(LAN_MODE_CREATE);
}

void LAN_ShowSinglePlayerCreate(void) {
    LAN_ShowMode(LAN_MODE_SINGLE_PLAYER_CREATE);
}

/* The next map list opens at this map's folder with it selected (the map browser's Use Map). */
void LAN_PickMap(cstring_t map_path) { snprintf(lan.pick, sizeof(lan.pick), "%s", map_path ? map_path : ""); }

bool LAN_IsSinglePlayerCreate(void) {
    return lan.mode == LAN_MODE_SINGLE_PLAYER_CREATE;
}

/* The create screen's Advanced Options button (menu_lan_advanced 1) and its Map Info button (0). */
void LAN_ShowAdvancedOptions(uint32_t show) {
    UI_SetHidden(lan.create_frames.MapInfoPanel, show != 0);
    UI_SetHidden(lan.create_frames.AdvancedOptionsPanel, show == 0);
}

void LAN_RefreshMaps(void) {
    if (!lan.ready) {
        return;
    }
    if (lan.mode == LAN_MODE_BROWSER) {
        LAN_RequestServerRefresh();
        LAN_LoadGames();
    } else {
        LAN_LoadMaps();
    }
    LAN_UpdateControls();
}

/* Rescan local maps without disturbing LAN server queries, keeping the browsed folder and selection. */
void LAN_RefreshLocalMaps(void) {
    uiScreen_t const *screen = UI_GetCurrentScreen();
    bool const skirmish = screen == &gameSetupScreen && GameSetup_IsSkirmish();
    bool const create = screen == &lanJoinScreen && lan.ready && lan.mode != LAN_MODE_BROWSER;
    PATHSTR keep = "";
    if (!skirmish && !create) return;
    if (lan.maps.selected < lan.maps.count) snprintf(keep, sizeof(keep), "%s", lan.maps.items[lan.maps.selected].path);
    LAN_LoadMapsSelecting(keep);
    if (create) LAN_UpdateControls();
    if (skirmish) GameSetup_MapSelectionChanged();
}

/* Open the writable user Maps folder (following the active map list's subfolder when browsing one). */
void LAN_OpenMapsFolder(void) {
    uiScreen_t const *screen = UI_GetCurrentScreen();
    bool const on_list = (screen == &gameSetupScreen && GameSetup_IsSkirmish()) ||
                         (screen == &lanJoinScreen && lan.ready && lan.mode != LAN_MODE_BROWSER);
    char cmd[MAX_PATHLEN + 32];
    if (on_list && lan.dir[0] && snprintf(cmd, sizeof(cmd), "open_maps_folder \"%s\"\n", lan.dir) < (int)sizeof(cmd))
        mi.Cmd_ExecuteText(cmd);
    else mi.Cmd_ExecuteText("open_maps_folder\n");
}

/* A Warcraft III glue button that opens the user Maps folder in the system file manager. */
frameDef_t *LAN_MapsFolderButton(frameDef_t *parent) {
#if defined(__EMSCRIPTEN__) || defined(__ANDROID__)
    (void)parent;
    return NULL;
#else
    frameDef_t const *button_template = UI_FindFrame("StandardButtonTemplate");
    frameDef_t const *text_template = UI_FindFrame("StandardButtonTextTemplate");
    frameDef_t *button = button_template ? UI_CloneFrameTree(button_template, parent) : NULL;
    frameDef_t *text = button && text_template ? UI_CloneFrameTree(text_template, button) : NULL;
    if (!text) return mi.Printf("LAN: no StandardButtonTemplate for the Maps Folder button\n"), button;
    snprintf(button->Name, sizeof(button->Name), "MapsFolderButton");
    snprintf(text->Name, sizeof(text->Name), "MapsFolderButtonText");
    button->Text = text->Name;
    UI_SetSize(button, 0.14f, 0.031f);
    UI_SetText(text, "Maps Folder");
    UI_SetOnClick(button, "menu_open_maps_folder");
    return button;
#endif
}

uiScreen_t lanJoinScreen = {
    .name = "lan",
    .left = lan_left,
    .glue = { .panel = UI_GLUE_BATTLENET_CUSTOM },
    .load = LANJoin_LoadScreen,
    .init = LANJoin_Init,
    .shutdown = LANJoin_Shutdown,
    .refresh = LANJoin_Refresh,
    .draw = LANJoin_Draw,
    .key_event = LANJoin_KeyEvent,
};
