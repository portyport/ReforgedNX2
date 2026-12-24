/*
 * map_browser.c — the map browser's glue screen (docs/map-browser.md).
 *
 * epicwar.com's maps in Warcraft III's own LAN game list (LocalMultiplayerJoin.fdf, cloned once so the LAN screen
 * keeps its frames): the search box where the player name was, the maps where the games were, the map info pane,
 * and the author, game version, file size, downloads and whether it is on disk below it. client/cl_mapsite.c does the
 * fetching; this screen runs its mapsite_* commands and shows mi.MapSiteStatus and mi.MapSiteRow. It is opened
 * from the custom game and LAN create map lists (MapBrowser_OpenButton), and Use Map selects the stored map there.
 */
#include <math.h>
#include <stdarg.h>

#include "../menu_local.h"
#include "../menu_screen.h"
#include "../map_words.h"
#include "../generated/local_multiplayer_join.h"
#include "../generated/map_list_box.h"
#include "../generated/map_info_pane.h"

/* Menu key events carry engine key codes (client/keys.h), as in lan_join.c. */
#define MB_KEY_ENTER 13 // the Return key
#define MB_KEY_ESCAPE 27 // the Escape key
#define MB_KEY_UP 140 // client/keys.h K_UPARROW
#define MB_KEY_DOWN 141 // client/keys.h K_DOWNARROW
#define MB_VISIBLE_ROWS 11 // rows; LocalMultiplayerJoin's game list shows eleven
#define MB_QUERY_MAX 40 // characters of a search
#define MB_INFO_ROWS 3 // label rows below the author and game version: file size, downloads, on disk
#define MB_DESC_HEIGHT 0.072f // FDF units; the most the description below the rows takes, down to the panel's inner
                             // lower edge (measured in a 1600x1200 shot); cut to whole lines. 0.17 ran past the panel
#define MB_ON_DISK "|cff80ff80" // the green of a map that is on disk, in the list and the On Disk row
#define MB_POPUP_WIDTH 0.15f // FDF units; the sort and players popups beside "Maps:" fit the list's 0.37 width
#define MB_POPUP_HEIGHT 0.025f // FDF units; OptionsPopupMenuTemplate's height
#define MB_ROWS_MAX 200 // rows; client/cl_mapsite.c keeps no more (MS_ROWS_MAX)
#define MB_SEEN_MAX 256 // names of the site's maps kept for correcting a search: the last dozen pages, 20 maps each
#define MB_SEEN_NAME 64 // bytes of one of these names; the words that tell a map apart come first in it
#define MB_NEAR_MAX 64 // bytes of the corrected words: a search's text in client/cl_mapsite.c (mapSiteQuery_t)

/* Where the browser was opened from, and so where Back and Use Map return to. */
typedef enum {
    MB_FROM_SKIRMISH,   /* the single-player custom game */
    MB_FROM_LAN_CREATE, /* the LAN create-game screen */
} mbOrigin_t;

/* A filter popup (UI_ClonePopupMenu): its frames and the chosen entry. */
typedef struct {
    frameDef_t *popup, *menu;
    uiPopupChoice_t const *items;
    uint32_t count, chosen;
} mbPopup_t;

/* The screen's frames (a clone of LocalMultiplayerJoin) and what it shows. */
typedef struct {
    LocalMultiplayerJoin_t join, f; /* the loaded original, and the browser's clone */
    MapListBox_t list_template, list_box;
    MapInfoPane_t pane_template, pane;
    frameDef_t *label[MB_INFO_ROWS], *value[MB_INFO_ROWS];
    frameDef_t *desc_label, *desc;  /* the pane's Map Description, below the rows: the compact pane hides its own */
    frameDef_t *note;               /* over the preview's box: "Loading preview..." or "No preview" */
    mbPopup_t sort, players;        /* the site's order, and at least this many player slots */
    uiMapListState_t list;
    menuMapSiteRow_t row;      /* the selected row as last read */
    menuMapSite_t site;        /* the browser's state as last read */
    mbOrigin_t origin;
    bool built, searched;
    /* names of maps listed since the game started, the oldest overwritten first: known words for MapBrowser_Words */
    char seen[MB_SEEN_MAX][MB_SEEN_NAME];
    uint32_t num_seen;         /* names ever added; the next goes to num_seen % MB_SEEN_MAX */
} mapBrowser_t;

static cstring_t const mb_left[] = {
    "GameListPanel",
    "CustomCreateTitle",
    "CustomCreateInfo",
    "CreateBackdrop",
    "LoadBackdrop",
    NULL,
};

/* The site's orders, in mapSiteSort_t's order, with the names mapsite_search takes. */
static uiPopupChoice_t const mb_sorts[] = {
    { "Newest First", 0 },
    { "Most Downloaded", 1 },
    { "Best Rated", 2 },
};
static cstring_t const mb_sort_names[] = { "newest", "downloads", "rating" };

static cstring_t const mb_info_labels[MB_INFO_ROWS] = { "File Size:", "Downloads:", "On Disk:" };

/* Words a search may have meant before any map was listed or is on disk: kinds of custom maps, then names every
 * player of them knows. Only the words count (MapWords_Learn); the maps themselves come from the site. */
static cstring_t const mb_known_names[] = {
    "Tower Defense",
    "Hero Defense",
    "Hero Arena",
    "Footmen Wars",
    "Altered Melee",
    "Battle Tanks",
    "Battle Ships",
    "Castle Fight",
    "Civilization Wars",
    "DotA Allstars",
    "Element TD",
    "Enfos Team Survival",
    "Footmen Frenzy",
    "Gem TD",
    "Green TD",
    "Hero Line Wars",
    "Hero Siege",
    "Island Defense",
    "Legion TD",
    "Line Tower Wars",
    "Lost Temple",
    "Night of the Dead",
    "Pudge Wars",
    "Run Kitty Run",
    "Sheep Tag",
    "Tree Tag",
    "Uther Party",
    "Vampirism Fire",
    "Wintermaul Wars",
};

static mapBrowser_t mb;

static bool MapBrowser_LoadScreen(void) {
    return UI_EnsureFDF("UI\\FrameDef\\GlobalStrings.fdf") && UI_EnsureFDF("UI\\FrameDef\\Glue\\StandardTemplates.fdf") &&
           UI_EnsureFDF("UI\\FrameDef\\Glue\\OptionsMenu.fdf") && UI_EnsureFDF("UI\\FrameDef\\Glue\\GameChatroom.fdf") &&
           LocalMultiplayerJoin_Load(&mb.join) && MapListBox_Load(&mb.list_template) && MapInfoPane_Load(&mb.pane_template);
}

/* One console command: the browser's requests go to client/cl_mapsite.c as commands, as a script would send them. */
static void MapBrowser_Run(cstring_t fmt, ...) {
    char text[256]; /* a search with its corrected words takes up to 210; 160 would have cut it */
    va_list args;
    va_start(args, fmt);
    vsnprintf(text, sizeof(text), fmt, args);
    va_end(args);
    mi.Cmd_ExecuteText(text);
}

static void MapBrowser_Text(frameDef_t *frame, cstring_t text) {
    if (frame) UI_SetText(frame, "%s", text && text[0] ? text : " ");
}

/* A label and value row like GameCreatorLabel/Value, below the frame above. */
static void MapBrowser_AddInfoRow(uint32_t i, frameDef_t *above) {
    frameDef_t *label = UI_CloneFrameTree(mb.f.GameCreatorLabel, mb.f.GameSummaryPanel);
    frameDef_t *value = UI_CloneFrameTree(mb.f.GameCreatorValue, mb.f.GameSummaryPanel);
    if (!label || !value) return;
    snprintf(label->Name, sizeof(label->Name), "MapBrowserInfoLabel%u", i);
    snprintf(value->Name, sizeof(value->Name), "MapBrowserInfoValue%u", i);
    UI_SetPoint(label, FRAMEPOINT_TOP, above, FRAMEPOINT_BOTTOM, 0.0f, -0.002f);
    UI_SetPoint(value, FRAMEPOINT_TOPLEFT, label, FRAMEPOINT_TOPLEFT, 0.0f, 0.0f);
    MapBrowser_Text(label, mb_info_labels[i]);
    mb.label[i] = label, mb.value[i] = value;
}

/* The Map Description below the rows: the lobby chat's TEXTAREA (GameChatroom's ChatTextArea, its scrollbar the map
 * list's StandardScrollBarTemplate) with the pane's small text, wrapped and scrolled by its scrollbar or the wheel. It
 * was the pane's TEXT, and a long description ran past the panel's bottom. */
static void MapBrowser_AddDescription(void) {
    frameDef_t const *area = UI_FindFrame("ChatTextArea");
    if (!mb.pane.MapDescLabel || !mb.pane.MapDescValue || !area || !(mb.desc_label = UI_CloneFrameTree(mb.pane.MapDescLabel, mb.f.GameSummaryPanel)) ||
        !(mb.desc = UI_CloneFrameTree(area, mb.f.GameSummaryPanel)))
        return (void)mi.Printf("MapBrowser: no ChatTextArea for the map description\n");
    snprintf(mb.desc_label->Name, sizeof(mb.desc_label->Name), "MapBrowserDescLabel");
    snprintf(mb.desc->Name, sizeof(mb.desc->Name), "MapBrowserDesc");
    mb.desc->Font = mb.pane.MapDescValue->Font;
    /* the chat's own step is 0.01 + 0.0015 for its 0.011 font; the gap keeps the last line's descenders inside the
     * area's clip, which cut them at one font height a line */
    mb.desc->TextArea.LineHeight = mb.desc->Font.Size, mb.desc->TextArea.LineGap = mb.desc->Font.Size * 0.15f;
    mb.desc->TextArea.MaxLines = 0, mb.desc->AnyPointsSet = false; /* its chat anchors came with the clone */
    UI_SetHidden(mb.desc_label, false), UI_SetHidden(mb.desc, false);
    UI_SetPoint(mb.desc_label, FRAMEPOINT_TOPLEFT, mb.label[MB_INFO_ROWS - 1], FRAMEPOINT_BOTTOMLEFT, 0.0f, -0.012f);
    float const step = mb.desc->TextArea.LineHeight + mb.desc->TextArea.LineGap;
    UI_SetSize(mb.desc, mb.f.GameCreatorLabel->Width, floorf(MB_DESC_HEIGHT / step) * step);
    UI_SetPoint(mb.desc, FRAMEPOINT_TOPLEFT, mb.desc_label, FRAMEPOINT_BOTTOMLEFT, 0.0f, -0.002f);
}

/* The container's map list or info pane: the copy LocalMultiplayerJoin already holds when the LAN screen was built
 * before the clone was made, else a new one from the template. */
static frameDef_t *MapBrowser_Child(frameDef_t *container, frameDef_t *template_root, cstring_t name) {
    frameDef_t *root = UI_FindChildFrame(container, name);
    if (!root && template_root) root = UI_CloneFrameTree(template_root, container);
    if (root) {
        UI_SetPoint(root, FRAMEPOINT_TOPLEFT, container, FRAMEPOINT_TOPLEFT, 0.0f, 0.0f);
        UI_SetPoint(root, FRAMEPOINT_BOTTOMRIGHT, container, FRAMEPOINT_BOTTOMRIGHT, 0.0f, 0.0f);
    }
    return root;
}

/* The chosen entry's text on the popup's title. */
static void MapBrowser_PopupTitle(mbPopup_t *p) { UI_SetPopupTitle(p->popup, p->items[p->chosen].text); }

/* A filter popup (UI_ClonePopupMenu) with its own entries and command. */
static void MapBrowser_AddPopup(mbPopup_t *p, cstring_t name, uiPopupChoice_t const *items, uint32_t count, cstring_t command) {
    char full[64];
    snprintf(full, sizeof(full), "MapBrowser%s", name);
    *p = (mbPopup_t){ .items = items, .count = count, .popup = UI_ClonePopupMenu(mb.f.GameListPanel, full, command) };
    if (!(p->menu = UI_PopupMenuOf(p->popup))) return;
    UI_SetSize(p->popup, MB_POPUP_WIDTH, MB_POPUP_HEIGHT);
    FOR_LOOP(i, count) UI_MenuAddItem(p->menu, items[i].text, (int32_t)i);
    MapBrowser_PopupTitle(p);
}

/* Clone LocalMultiplayerJoin once and give its frames the browser's words and commands. M_Shutdown clears every
 * frame (UI_ClearTemplates) when a game starts, so the clone is made again when its root no longer holds it: the
 * browser used to keep the cleared frames and crash on its next visit. */
static bool MapBrowser_Build(void) {
    uint32_t const sort = mb.sort.chosen, players = mb.players.chosen;
    frameDef_t *root;
    if (mb.built && mb.f.LocalMultiplayerJoin && !strcmp(mb.f.LocalMultiplayerJoin->Name, "MapBrowser")) return true;
    mb.built = false;
    memset(&mb.f, 0, sizeof(mb.f)), memset(&mb.list_box, 0, sizeof(mb.list_box)), memset(&mb.pane, 0, sizeof(mb.pane));
    memset(mb.label, 0, sizeof(mb.label)), memset(mb.value, 0, sizeof(mb.value));
    mb.desc_label = mb.desc = mb.note = NULL;
    if (!mb.join.LocalMultiplayerJoin || !(root = UI_CloneFrameTree(mb.join.LocalMultiplayerJoin, NULL)) ||
        !LocalMultiplayerJoin_Bind(&mb.f, root)) {
        mi.Printf("MapBrowser: LocalMultiplayerJoin could not be cloned\n");
        return false;
    }
    snprintf(root->Name, sizeof(root->Name), "MapBrowser");
    UI_SetAllPoints(root);
    if ((root = MapBrowser_Child(mb.f.GameListContainer, mb.list_template.MapListBox, "MapListBox")) && MapListBox_Bind(&mb.list_box, root)) {
        UI_BindMapList(root, &mb.list, mb.f.GameListLabel, MB_VISIBLE_ROWS, "menu_mapsite_select %u");
        snprintf(root->MapListControl.ActivateCommand, sizeof(root->MapListControl.ActivateCommand), "menu_mapsite_get");
    }
    if ((root = MapBrowser_Child(mb.f.MapInfoPaneContainer, mb.pane_template.MapInfoPane, "MapInfoPane")) &&
        MapInfoPane_Bind(&mb.pane, root)) {
        UI_LayoutMapInfoPane(root);
        mb.note = UI_MapPreviewNote(&mb.pane, "MapBrowserPreviewNote");
    }
    FOR_LOOP(i, MB_INFO_ROWS) MapBrowser_AddInfoRow(i, i ? mb.label[i - 1] : mb.f.GameSpeedLabel);
    MapBrowser_AddDescription();
    MapBrowser_AddPopup(&mb.players, "Players", ui_player_choices, ui_player_choice_count, "menu_mapsite_players");
    MapBrowser_AddPopup(&mb.sort, "Sort", mb_sorts, sizeof(mb_sorts) / sizeof(*mb_sorts), "menu_mapsite_sort");
    mb.players.chosen = players, mb.sort.chosen = sort; /* a rebuilt screen shows the choices made before the game */
    MapBrowser_PopupTitle(&mb.players), MapBrowser_PopupTitle(&mb.sort);
    if (mb.players.popup) UI_SetPoint(mb.players.popup, FRAMEPOINT_BOTTOMRIGHT, mb.f.GameListContainer, FRAMEPOINT_TOPRIGHT, 0.0f, 0.004f);
    if (mb.sort.popup && mb.players.popup) UI_SetPoint(mb.sort.popup, FRAMEPOINT_RIGHT, mb.players.popup, FRAMEPOINT_LEFT, -0.004f, 0.0f);
    UI_SetHidden(mb.f.AdvancedOptionsContainer, true);
    MapBrowser_Text(mb.f.GameListTitle, "Maps on epicwar.com");
    MapBrowser_Text(mb.f.PlayerNameLabel, "Map Name");
    MapBrowser_Text(mb.f.GameListLabel, "Maps:");
    MapBrowser_Text(mb.f.GameCreatorLabel, "Author:");
    MapBrowser_Text(mb.f.GameSpeedLabel, "Game Version:");
    MapBrowser_Text(mb.f.CustomCreateTitle, "epicwar.com");
    MapBrowser_Text(mb.f.LoadButtonText, "Search");
    MapBrowser_Text(mb.f.CreateButtonText, "More Maps");
    MapBrowser_Text(mb.f.CancelButtonText, UI_GetString("KEY_BACK"));
    if (mb.f.PlayerNameEditBox) mb.f.PlayerNameEditBox->Edit.MaxChars = MB_QUERY_MAX, UI_SetEditValue(mb.f.PlayerNameEditBox, "");
    UI_SetOnClick(mb.f.LoadButton, "menu_mapsite_search");
    UI_SetOnClick(mb.f.CreateButton, "menu_mapsite_more");
    UI_SetOnClick(mb.f.JoinButton, "menu_mapsite_get");
    UI_SetOnClick(mb.f.CancelButton, "menu_mapsite_back");
    return mb.built = true;
}

/* The selected map's row in the client's list, which its commands take: the screen's list has it elsewhere, grouped
 * and with notes between (MapBrowser_FillList). */
static uint32_t MapBrowser_ClientRow(void) {
    return mb.list.selected < mb.list.count && mb.list.items[mb.list.selected].kind == UI_MAP_ITEM_MAP ? mb.list.items[mb.list.selected].flags : UINT32_MAX;
}

/* The selected row into the info pane and the rows below it. */
static void MapBrowser_ShowRow(void) {
    menuMapSiteRow_t *r = &mb.row;
    PATHSTR preview;
    char text[160];
    bool const have = mi.MapSiteRow && mi.MapSiteRow(MapBrowser_ClientRow(), r);
    cstring_t const tileset = have && r->tileset ? UI_MapTilesetName((uint8_t)r->tileset) : NULL;
    if (!have) memset(r, 0, sizeof(*r));
    /* the map's own preview when it is on disk, else the site's picture once the client has it */
    bool const shown = (r->on_disk && UI_FindMapPreviewTexture(r->path, preview, sizeof(preview))) ||
                       (r->preview[0] && snprintf(preview, sizeof(preview), "%s", r->preview) > 0);
    UI_ShowMapPreview(mb.pane.MinimapImage, shown ? preview : "");
    MapBrowser_Text(mb.note, !have || shown ? NULL : r->no_preview ? "No preview" : "Loading preview...");
    snprintf(text, sizeof(text), "%u", r->players);
    MapBrowser_Text(mb.pane.MaxPlayersValue, have ? text : NULL);
    MapBrowser_Text(mb.pane.MapNameValue, r->name);
    UI_ShowMapInfoAuth(&mb.pane, false); /* a site row carries no signature */
    MapBrowser_Text(mb.pane.SuggestedPlayersValue, r->suggested[0] ? r->suggested : have ? "?" : NULL);
    MapBrowser_Text(mb.pane.MapSizeValue, r->width ? UI_MapSizeName(r->width, r->height) : have ? "?" : NULL);
    MapBrowser_Text(mb.pane.MapTilesetValue, tileset ? tileset : have ? "?" : NULL);
    if (mb.desc) UI_TextAreaSetText(mb.desc, r->desc[0] ? r->desc : have && !r->detailed ? "Loading the map's page..." : "");
    MapBrowser_Text(mb.f.GameCreatorValue, r->author);
    MapBrowser_Text(mb.f.GameSpeedValue, r->version);
    snprintf(text, sizeof(text), r->too_big ? "|cffff6060%s, too large|r" : "%s", r->size);
    MapBrowser_Text(mb.value[0], have ? text : NULL);
    snprintf(text, sizeof(text), "%u", r->downloads);
    MapBrowser_Text(mb.value[1], have ? text : NULL);
    snprintf(text, sizeof(text), r->on_disk ? MB_ON_DISK "Yes|r" : r->newer ? "No (the site has a newer version)" : "No");
    MapBrowser_Text(mb.value[2], have ? text : NULL);
}

/* Keeps a listed map's name once, for the words of later searches. */
static void MapBrowser_Remember(cstring_t name) {
    char cut[MB_SEEN_NAME];
    snprintf(cut, sizeof(cut), "%.*s", MB_SEEN_NAME - 1, name);
    FOR_LOOP(i, MIN(mb.num_seen, MB_SEEN_MAX))
        if (!strcmp(mb.seen[i], cut)) return;
    snprintf(mb.seen[mb.num_seen++ % MB_SEEN_MAX], MB_SEEN_NAME, "%s", cut);
}

/* How close a site's map is to what was typed, whichever words the site was asked for. Its description and the other
 * details are left out: they arrive one map at a time, and each would move its row under the player's pointer. */
static mapSearchHit_t MapBrowser_Match(menuMapSiteRow_t const *r) {
    mapSearchText_t const text = { .part = { [MSF_NAME] = r->name, [MSF_PATH] = r->file, [MSF_AUTHOR] = r->author, [MSF_CATEGORY] = r->category } };
    return MapSearch_Text(mb.site.query, &text);
}

/* A map's row: green when it is on disk, the letters the search found marked, and at the right the detail that has
 * them when the name does not. flags is the client's row (MapBrowser_ClientRow). */
static void MapBrowser_Item(menuMapSiteRow_t const *r, uint32_t row, mapSearchHit_t hit, uiMapListItem_t *item) {
    memset(item, 0, sizeof(*item));
    snprintf(item->name, sizeof(item->name), "%s%.110s%s", r->on_disk ? MB_ON_DISK : "", r->name, r->on_disk ? "|r" : "");
    snprintf(item->path, sizeof(item->path), "%s", r->path);
    snprintf(item->folder, sizeof(item->folder), "%s", MapSearch_Reason(hit.parts));
    item->players = MIN(r->players, 24);
    item->kind = UI_MAP_ITEM_MAP, item->flags = row;
    MapSearch_Mark(mb.site.query, item, 0);
}

/* The client's rows into the list in groups of closeness to the search, a note above each but the first kind (the
 * words in the name) and the site's order within one. The selected map stays selected, and the map at the list's top
 * stays there: More Maps may add maps to a group above it. A map's page arriving rebuilds the list too, so only bump
 * generation when a row's visible entry changed (otherwise background detail/preview responses break
 * UI_MapListIsDoubleClick between clicks). */
static void MapBrowser_FillList(void) {
    static mapSearchHit_t hits[MB_ROWS_MAX];
    mapSearchNotes_t notes = { .query = mb.site.query, .what = "map", .places = "Found in other details:" };
    uint32_t const keep = mb.row.id, scroll = mb.list.scroll;
    uint32_t total = 0, count = 0, selected = UINT32_MAX, top = scroll, top_row = UINT32_MAX, top_now = UINT32_MAX;
    bool kept = false, changed = false;
    uiMapListItem_t item;
    menuMapSiteRow_t r;
    while (top < mb.list.count && mb.list.items[top].kind != UI_MAP_ITEM_MAP) top++; /* past a note */
    if (top < mb.list.count) top_row = mb.list.items[top].flags;
    for (; total < MB_ROWS_MAX && mi.MapSiteRow && mi.MapSiteRow(total, &r); total++) hits[total] = MapBrowser_Match(&r), MapBrowser_Remember(r.name);
    for (int match = MAP_MATCH_NAME; match >= MAP_MATCH_NONE; match--)
        FOR_LOOP(i, total) {
            if ((int)hits[i].match != match || !mi.MapSiteRow(i, &r)) continue;
            if (MapSearch_Note(&notes, hits[i].match, &item)) changed |= UI_SetMapListRow(&mb.list, count++, &item);
            if (keep && r.id == keep) selected = count, kept = true;
            else if (selected == UINT32_MAX) selected = count;
            if (i == top_row) top_now = count;
            MapBrowser_Item(&r, i, hits[i], &item);
            changed |= UI_SetMapListRow(&mb.list, count++, &item);
        }
    if (mb.list.count > count) memset(&mb.list.items[count], 0, sizeof(mb.list.items[0]) * (mb.list.count - count));
    mb.list.generation += changed || mb.list.count != count;
    mb.list.count = count;
    mb.list.selected = count ? selected : 0;
    if (kept && top_now != UINT32_MAX) {
        mb.list.scroll = top_now - MIN(top - scroll, top_now);
        mb.list.visualScroll = MAX(mb.list.visualScroll + (float)mb.list.scroll - (float)scroll, 0.0f);
    } else {
        mb.list.scroll = 0;
        UI_MapListReveal(&mb.list, MB_VISIBLE_ROWS);
        mb.list.visualScroll = (float)mb.list.scroll;
    }
}

/* The buttons and the info line follow the state: Download, or Use Map when the map is on disk. */
static void MapBrowser_UpdateControls(void) {
    menuMapSite_t const *s = &mb.site;
    char info[200];
    bool const row = mb.row.id != 0, busy = s->getting != 0;
    MapBrowser_Text(mb.f.JoinButtonText, row && mb.row.on_disk ? "Use Map" : "Download");
    UI_SetEnabled(mb.f.JoinButton, row && !busy && s->available && (mb.row.on_disk || !mb.row.too_big));
    UI_SetEnabled(mb.f.LoadButton, s->available && !s->busy);
    UI_SetEnabled(mb.f.CreateButton, s->available && !s->busy && s->page && s->page < s->pages);
    if (busy) snprintf(info, sizeof(info), "%s... %u%%", s->status, s->percent);
    else snprintf(info, sizeof(info), "%s", s->status[0] ? s->status : "Search by map name, or browse the newest maps.");
    MapBrowser_Text(mb.f.CustomCreateInfo, info);
}

/* Read the client's state; rebuild what changed. */
static void MapBrowser_Sync(void) {
    menuMapSite_t now;
    if (!mi.MapSiteStatus) return;
    mi.MapSiteStatus(&now);
    if (now.serial != mb.site.serial || !mb.list.count != !now.count) {
        bool const fresh = now.count && mb.list.count == 0;
        mb.site = now;
        MapBrowser_FillList();
        MapBrowser_ShowRow();
        if (fresh) MapBrowser_Run("mapsite_select %u\n", MapBrowser_ClientRow());
    }
    mb.site.percent = now.percent;
    MapBrowser_UpdateControls();
}

void MapBrowser_Search(void);

static void MapBrowser_Init(void) {
    if (!MapBrowser_Build()) return;
    if (!mb.searched) {
        mb.searched = true;
        MapBrowser_Search(); /* the newest maps: opening the browser asks for one page */
    }
    mb.site.serial = UINT32_MAX;
    MapBrowser_Sync();
}

static void MapBrowser_Refresh(int msec) {
    float const target = (float)mb.list.scroll, diff = target - mb.list.visualScroll;
    MapBrowser_Sync();
    mb.list.visualScroll = fabsf(diff) < 0.001f ? target : mb.list.visualScroll + diff * MIN((float)msec / 90.0f, 1.0f);
}

static void MapBrowser_Draw(void) {
    if (mb.built) UI_DrawFrame(mb.f.LocalMultiplayerJoin);
}

/* Back to the screen the browser was opened from; with a map path, that map is selected there. */
static void MapBrowser_Return(cstring_t map) {
    if (map && map[0]) LAN_PickMap(map);
    mi.Cmd_ExecuteText(mb.origin == MB_FROM_SKIRMISH ? "menu_single_player_skirmish\n" : "menu_startserver\n");
}

/* The words the site is asked for when it has little for the typed ones: each typed word's closest among the names
 * known here, and one of them alone (map_words.c). The site lists only maps that have every word whole. */
static void MapBrowser_Words(cstring_t query, string_t meant, string_t part) {
    mapWords_t words;
    mapCatalogEntry_t const *disk = MapCatalog_Entries();
    MapWords_Begin(&words, query);
    FOR_LOOP(i, sizeof(mb_known_names) / sizeof(*mb_known_names)) MapWords_Learn(&words, mb_known_names[i]);
    FOR_LOOP(i, MapCatalog_Count()) MapWords_Learn(&words, disk[i].item.name);
    FOR_LOOP(i, MIN(mb.num_seen, MB_SEEN_MAX)) MapWords_Learn(&words, mb.seen[i]);
    MapWords_Near(&words, meant, MB_NEAR_MAX), MapWords_Part(&words, part, MAP_SEARCH_WORD);
}

void MapBrowser_Search(void) {
    char query[MB_QUERY_MAX + 1], meant[MB_NEAR_MAX], part[MAP_SEARCH_WORD], *p;
    snprintf(query, sizeof(query), "%s", mb.f.PlayerNameEditBox ? UI_EditValue(mb.f.PlayerNameEditBox) : "");
    for (p = query; *p; p++)
        if (*p == '"' || *p == ';' || (unsigned char)*p < ' ') *p = ' '; /* one console command, its words as typed */
    UI_ClearEditFocus();
    mb.row.id = 0;
    MapBrowser_Words(query, meant, part);
    MapBrowser_Run("mapsite_search -sort %s -players %u%s%s%s%s %s\n", mb_sort_names[mb.sort.chosen], mb.players.items[mb.players.chosen].value,
                   meant[0] ? " -near " : "", meant, part[0] ? " -part " : "", part, query);
}

/* A popup's entry chosen: its title shows it, and the search runs again with it. */
static void MapBrowser_Choose(mbPopup_t *p, uint32_t index) {
    if (!p->items || index >= p->count) return;
    p->chosen = index;
    MapBrowser_PopupTitle(p);
    MapBrowser_Search();
}

void MapBrowser_SetSort(uint32_t index) { MapBrowser_Choose(&mb.sort, index); }
void MapBrowser_SetPlayers(uint32_t index) { MapBrowser_Choose(&mb.players, index); }

void MapBrowser_More(void) { mi.Cmd_ExecuteText("mapsite_more\n"); }
void MapBrowser_Back(void) { MapBrowser_Return(NULL); }

void MapBrowser_Select(uint32_t index) {
    if (index >= mb.list.count) return;
    mb.list.selected = UI_MapListStep(&mb.list, index);
    UI_MapListReveal(&mb.list, MB_VISIBLE_ROWS);
    MapBrowser_ShowRow();
    MapBrowser_UpdateControls();
    MapBrowser_Run("mapsite_select %u\n", MapBrowser_ClientRow());
}

/* Download, or on disk: Use Map. */
void MapBrowser_Get(void) {
    if (!mb.row.id || (mb.row.too_big && !mb.row.on_disk)) return;
    if (mb.row.on_disk) MapBrowser_Return(mb.row.path);
    else MapBrowser_Run("mapsite_get %u\n", MapBrowser_ClientRow());
}

static void MapBrowser_KeyEvent(int key, bool down) {
    bool const typing = UI_EditHasFocus(mb.f.PlayerNameEditBox);
    if (!down || !mb.built) return;
    if (key == MB_KEY_ENTER) typing ? MapBrowser_Search() : MapBrowser_Get();
    else if (key == MB_KEY_ESCAPE) typing ? UI_ClearEditFocus() : MapBrowser_Back();
    else if (!typing && key == MB_KEY_UP && mb.list.selected > 0) MapBrowser_Select(mb.list.selected - 1);
    else if (!typing && key == MB_KEY_DOWN) MapBrowser_Select(mb.list.selected + 1);
}

/* menu_map_browser, before the screen opens: Back returns to the custom game's or the LAN create screen's list. */
void MapBrowser_Prepare(void) { mb.origin = LAN_IsSinglePlayerCreate() ? MB_FROM_SKIRMISH : MB_FROM_LAN_CREATE; }

/* A Warcraft III glue button that opens the browser, for a map list's screen to place. */
frameDef_t *MapBrowser_OpenButton(frameDef_t *parent) {
    frameDef_t const *button_template = UI_FindFrame("StandardButtonTemplate");
    frameDef_t const *text_template = UI_FindFrame("StandardButtonTextTemplate");
    frameDef_t *button = button_template ? UI_CloneFrameTree(button_template, parent) : NULL;
    frameDef_t *text = button && text_template ? UI_CloneFrameTree(text_template, button) : NULL;
    if (!text) return mi.Printf("MapBrowser: no StandardButtonTemplate for the Online Maps button\n"), button;
    snprintf(button->Name, sizeof(button->Name), "MapBrowserOpenButton");
    snprintf(text->Name, sizeof(text->Name), "MapBrowserOpenButtonText");
    button->Text = text->Name;
    UI_SetSize(button, 0.14f, 0.031f);
    UI_SetText(text, "Online Maps");
    UI_SetOnClick(button, "menu_map_browser");
    return button;
}

uiScreen_t mapBrowserScreen = {
    .name = "map-browser",
    .left = mb_left,
    .glue = { .panel = UI_GLUE_BATTLENET_CUSTOM },
    .load = MapBrowser_LoadScreen,
    .init = MapBrowser_Init,
    .refresh = MapBrowser_Refresh,
    .draw = MapBrowser_Draw,
    .key_event = MapBrowser_KeyEvent,
};
