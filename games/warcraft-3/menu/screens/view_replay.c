/*
 * view_replay.c — the View Replay screen (docs/architecture/replays.md#the-replay-list).
 *
 * Retail 1.29.2's ViewReplayScreen.fdf: the folders and replays of <home>/replays in its file list (folders first, as
 * retail lists its Autosaved folder; replays newest first) and the selected replay's map in the map info pane. A
 * double click or Return opens a folder, whose first row "(up one level)" goes back. Below Number of Players it shows
 * what retail does not: how long the game ran, when it was played, and every player with race and team. The engine
 * lists and reads the files (mi.ListReplays, mi.ReadReplay); View Replay, Return or a double click on a replay runs
 * `replay <name>`, which client/cl_replay.c plays.
 */
#include <math.h>
#include <time.h>

#include "../menu_local.h"
#include "../menu_screen.h"
#include "../generated/view_replay_screen.h"
#include "../generated/map_list_box.h"
#include "../generated/map_info_pane.h"

#define VR_KEY_ENTER 13 // the Return key (client/keys.h)
#define VR_KEY_ESCAPE 27 // the Escape key
#define VR_KEY_UP 140 // client/keys.h K_UPARROW
#define VR_KEY_DOWN 141 // client/keys.h K_DOWNARROW
#define VR_VISIBLE_ROWS 16 // rows; FileListFrame is 0.325 high and a MapListBox row 0.019, less its inset
#define VR_NAMES_BYTES 32768 // bytes of NUL-delimited replay names; more than UI_MAX_MAP_LIST_ITEMS names fit
#define VR_PLAYERS_HEIGHT 0.15f // FDF units; the player lines below the rows, down to the OK button
#define VR_ROW_GAP 0.002f // FDF units; between the info rows, as the map browser's rows

/* The rows below Number of Players: a label on the left, its value right-justified, as retail's own row; the player
 * lines follow them. */
enum { VR_ROW_LENGTH, VR_ROW_DATE, VR_NUM_ROWS };

/* The screen's frames (retail's ViewReplayScreen, with a MapListBox and a MapInfoPane in its containers) and the
 * replay shown. */
typedef struct {
    ViewReplayScreen_t f;
    MapListBox_t list_template, list_box;
    MapInfoPane_t pane_template, pane;
    frameDef_t *label[VR_NUM_ROWS], *value[VR_NUM_ROWS];
    frameDef_t *players;     /* one line per player: name, race and team */
    frameDef_t *note;        /* in the preview's box, why it is empty: no such map here, or another version's replay */
    uiMapListState_t list;
    PATHSTR dir;             /* the folder shown, in <home>/replays: "" or "Autosaved/Custom" */
    replayHeader_t hdr;      /* the selected replay's header */
    bool readable;           /* hdr holds the selected replay: its version is this game's */
    uiMapListItem_t map;     /* the selected replay's map, as the map pane shows it */
} viewReplay_t;

static cstring_t const vr_left[] = { "GameSettingsPanel", NULL };
/* The rows' labels, GlobalStrings keys: the game's length and when it was played. */
static cstring_t const vr_row_labels[VR_NUM_ROWS] = { "COLON_GAME_TIME", "COLON_GAME_CREATION_TIME" };
static cstring_t const vr_races[] = { "RANDOM", "HUMAN", "ORC", "UNDEAD", "NIGHT_ELF" }; /* by playerRace_t */

static viewReplay_t vr;

static bool ViewReplay_LoadScreen(void) {
    return UI_EnsureFDF("UI\\FrameDef\\GlobalStrings.fdf") &&
           UI_EnsureFDF("UI\\FrameDef\\Glue\\StandardTemplates.fdf") && ViewReplayScreen_Load(&vr.f) &&
           MapListBox_Load(&vr.list_template) && MapInfoPane_Load(&vr.pane_template);
}

static void ViewReplay_Text(frameDef_t *frame, cstring_t text) {
    if (frame) UI_SetText(frame, "%s", text && text[0] ? text : " ");
}

/* The container's list or pane: the copy made on an earlier visit, else a new one from the template. */
static frameDef_t *ViewReplay_Child(frameDef_t *container, frameDef_t *template_root, cstring_t name) {
    frameDef_t *root = UI_FindChildFrame(container, name);
    if (!root && template_root) root = UI_CloneFrameTree(template_root, container);
    if (root) {
        UI_SetPoint(root, FRAMEPOINT_TOPLEFT, container, FRAMEPOINT_TOPLEFT, 0.0f, 0.0f);
        UI_SetPoint(root, FRAMEPOINT_BOTTOMRIGHT, container, FRAMEPOINT_BOTTOMRIGHT, 0.0f, 0.0f);
    }
    return root;
}

/* A row like NumPlayersLabel and NumPlayersValue, below the frame above; made once per loaded screen. */
static void ViewReplay_AddRow(uint32_t i, frameDef_t *above) {
    char name[64];
    snprintf(name, sizeof(name), "ViewReplayRowLabel%u", i);
    if (!(vr.label[i] = UI_FindChildFrame(vr.f.ViewReplayScreen, name)) &&
        (vr.label[i] = UI_CloneFrameTree(vr.f.NumPlayersLabel, vr.f.ViewReplayScreen)))
        snprintf(vr.label[i]->Name, sizeof(vr.label[i]->Name), "%s", name);
    snprintf(name, sizeof(name), "ViewReplayRowValue%u", i);
    if (!(vr.value[i] = UI_FindChildFrame(vr.f.ViewReplayScreen, name)) &&
        (vr.value[i] = UI_CloneFrameTree(vr.f.NumPlayersValue, vr.f.ViewReplayScreen)))
        snprintf(vr.value[i]->Name, sizeof(vr.value[i]->Name), "%s", name);
    if (!vr.label[i] || !vr.value[i]) return (void)mi.Printf("ViewReplay: no copy of NumPlayersLabel for a row\n");
    UI_SetPoint(vr.label[i], FRAMEPOINT_TOPLEFT, above, FRAMEPOINT_BOTTOMLEFT, 0.0f, -VR_ROW_GAP);
    UI_SetPoint(vr.value[i], FRAMEPOINT_TOPLEFT, vr.label[i], FRAMEPOINT_TOPLEFT, 0.0f, 0.0f);
    ViewReplay_Text(vr.label[i], UI_GetString(vr_row_labels[i]));
}

/* Bind the loaded screen and give it its list, pane, rows and commands. M_Shutdown clears every frame when a replay
 * starts, so this runs on each visit and finds the copies of the same visit only. */
static bool ViewReplay_Build(void) {
    frameDef_t *root;
    if (!vr.f.ViewReplayScreen) return false;
    if ((root = ViewReplay_Child(vr.f.FileListFrame, vr.list_template.MapListBox, "MapListBox")) &&
        MapListBox_Bind(&vr.list_box, root)) {
        UI_BindMapList(root, &vr.list, NULL, VR_VISIBLE_ROWS, "menu_replay_select %u");
        snprintf(root->MapListControl.ActivateCommand, sizeof(root->MapListControl.ActivateCommand),
                 "menu_replay_open");
    }
    vr.note = NULL;
    if ((root = ViewReplay_Child(vr.f.MapInfoPaneContainer, vr.pane_template.MapInfoPane, "MapInfoPane")) &&
        MapInfoPane_Bind(&vr.pane, root)) {
        UI_LayoutMapInfoPane(root);
        vr.note = UI_MapPreviewNote(&vr.pane, "ViewReplayNote");
    }
    FOR_LOOP(i, VR_NUM_ROWS) ViewReplay_AddRow(i, i ? vr.label[i - 1] : vr.f.NumPlayersLabel);
    if (!(vr.players = UI_FindChildFrame(vr.f.ViewReplayScreen, "ViewReplayPlayers")) &&
        (vr.players = UI_CloneFrameTree(vr.f.NumPlayersLabel, vr.f.ViewReplayScreen)))
        snprintf(vr.players->Name, sizeof(vr.players->Name), "ViewReplayPlayers");
    if (vr.players && vr.label[VR_NUM_ROWS - 1]) {
        UI_SetSize(vr.players, vr.f.NumPlayersLabel->Width, VR_PLAYERS_HEIGHT);
        vr.players->Font.Justification.Vertical = FONT_JUSTIFYTOP; /* the lines start below the rows, as game_setup's */
        UI_SetPoint(vr.players, FRAMEPOINT_TOPLEFT, vr.label[VR_NUM_ROWS - 1], FRAMEPOINT_BOTTOMLEFT, 0.0f, -VR_ROW_GAP);
    }
    ViewReplay_Text(vr.f.OKButtonText, UI_GetString("KEY_VIEW_REPLAY")); /* the FDF's own texts */
    ViewReplay_Text(vr.f.CancelButtonText, UI_GetString("KEY_BACK"));
    UI_SetOnClick(vr.f.OKButton, "menu_replay_watch");
    UI_SetOnClick(vr.f.CancelButton, "menu_game");
    return true;
}

static void ViewReplay_FormatLength(string_t out, uint32_t size, uint32_t msec) {
    uint32_t const s = msec / 1000;
    if (s >= 3600) snprintf(out, size, "%u:%02u:%02u", s / 3600, s / 60 % 60, s % 60);
    else snprintf(out, size, "%u:%02u", s / 60, s % 60);
}

/* Every player of the replay on a line: name, race, team. */
static void ViewReplay_FormatPlayers(string_t out, uint32_t size) {
    uint32_t used = 0;
    out[0] = '\0';
    FOR_LOOP(i, MIN(vr.hdr.num_players, BZ_REPLAY_MAX_PLAYERS)) {
        replayPlayer_t const *pl = &vr.hdr.players[i];
        cstring_t const race = vr_races[pl->race < sizeof(vr_races) / sizeof(*vr_races) ? pl->race : 0];
        char team[64];
        int n;
        snprintf(team, sizeof(team), UI_GetString("TEAM_FORMAT"), (int)pl->team + 1); /* as the lobby's rows */
        n = snprintf(out + used, size - used, "%s%s, %s, %s", used ? "\n" : "", pl->name, UI_GetString(race), team);
        if (n < 0 || (uint32_t)n >= size - used) break;
        used += (uint32_t)n;
    }
}

/* The selected replay into the pane and the rows: its map as the custom game shows a map, then what was played. A
 * folder shows nothing, as in retail. */
static void ViewReplay_Show(void) {
    uiMapListItem_t const *sel = vr.list.selected < vr.list.count ? &vr.list.items[vr.list.selected] : NULL;
    uiMapListItem_t const *row = sel && sel->kind == UI_MAP_ITEM_MAP ? sel : NULL;
    cstring_t note = NULL;
    char text[4096], when[64] = "";
    PATHSTR preview = "";
    vr.readable = row && mi.ReadReplay(row->path, &vr.hdr);
    memset(&vr.map, 0, sizeof(vr.map));
    if (vr.readable) snprintf(vr.map.path, sizeof(vr.map.path), "%s", vr.hdr.map);
    if (vr.readable && !LAN_ParseMapInfo(&vr.map)) /* retail's words for a map not on this computer */
        note = UI_GetString("UNKNOWNMAP_DESCRIPTION");
    if (vr.readable && !vr.map.name[0]) snprintf(vr.map.name, sizeof(vr.map.name), "%s", vr.hdr.map_name);
    if (row && !vr.readable) /* another version, or not a replay: retail's title for a replay it cannot run */
        note = UI_GetString("REPLAY_CONFIRM");
    ViewReplay_Text(vr.note, note);
    if (vr.readable) UI_FindMapPreviewTexture(vr.hdr.map, preview, sizeof(preview));
    UI_ShowMapPreview(vr.pane.MinimapImage, preview);
    snprintf(text, sizeof(text), "%u", vr.map.players);
    ViewReplay_Text(vr.pane.MaxPlayersValue, vr.map.players ? text : NULL);
    if (vr.pane.MaxPlayersIcon) UI_SetHidden(vr.pane.MaxPlayersIcon, !vr.readable); /* retail: no icon without a map */
    ViewReplay_Text(vr.pane.MapNameValue, vr.map.name);
    UI_ShowMapInfoAuth(&vr.pane, vr.map.strongSigned);
    ViewReplay_Text(vr.pane.SuggestedPlayersValue, vr.map.suggestedPlayers);
    ViewReplay_Text(vr.pane.MapSizeValue, vr.map.mapSize);
    ViewReplay_Text(vr.pane.MapTilesetValue, vr.map.tileset);
    ViewReplay_Text(vr.pane.MapDescValue, vr.map.description);
    snprintf(text, sizeof(text), "%u", vr.hdr.num_players);
    ViewReplay_Text(vr.f.NumPlayersValue, vr.readable ? text : NULL);
    ViewReplay_FormatLength(text, sizeof(text), vr.hdr.duration);
    ViewReplay_Text(vr.value[VR_ROW_LENGTH], vr.readable ? text : NULL);
    /* localtime() has no answer for a date billions of years away, as a damaged file may hold; the game crashed on it. */
    time_t const date = (time_t)vr.hdr.date;
    struct tm const *const local = vr.readable ? localtime(&date) : NULL;
    if (local) strftime(when, sizeof(when), "%Y-%m-%d %H:%M", local);
    ViewReplay_Text(vr.value[VR_ROW_DATE], when);
    ViewReplay_FormatPlayers(text, sizeof(text));
    ViewReplay_Text(vr.players, vr.readable ? text : NULL);
    UI_SetEnabled(vr.f.OKButton, vr.readable);
}

/* vr.dir's folders and replays into the list, below "(up one level)" in a folder; the row whose path is `keep` is
 * selected, else the first, as retail selects its first row. */
static void ViewReplay_Fill(cstring_t keep) {
    static char names[VR_NAMES_BYTES];
    uint32_t const generation = vr.list.generation + 1;
    memset(&vr.list, 0, sizeof(vr.list));
    vr.list.generation = generation;
    if (vr.dir[0]) {
        vr.list.items[0].kind = UI_MAP_ITEM_PARENT;
        snprintf(vr.list.items[vr.list.count++].name, sizeof(vr.list.items[0].name), "%s", UI_GetString("UP_ONE_LEVEL"));
    }
    mi.ListReplays(vr.dir, names, sizeof(names));
    for (cstring_t name = names; *name && vr.list.count < UI_MAX_MAP_LIST_ITEMS; name += strlen(name) + 1) {
        uiMapListItem_t *item = &vr.list.items[vr.list.count];
        int const len = (int)strlen(name), folder = name[len - 1] == '/'; /* a folder ends with '/' */
        if (strchr(name, '"') || len - folder >= (int)sizeof(item->name) || /* `replay "<name>"` must hold it */
            snprintf(item->path, sizeof(item->path), "%s%s%.*s", vr.dir, vr.dir[0] ? "/" : "", len - folder, name) >=
                (int)sizeof(item->path))
            continue;
        snprintf(item->name, sizeof(item->name), "%.*s", len - folder, name);
        item->kind = folder ? UI_MAP_ITEM_FOLDER : UI_MAP_ITEM_MAP; /* retail's map icon, with no player count */
        if (keep && !strcmp(item->path, keep)) vr.list.selected = vr.list.count;
        vr.list.count++;
    }
    if (vr.list.selected >= VR_VISIBLE_ROWS) vr.list.scroll = vr.list.selected - VR_VISIBLE_ROWS + 1;
    vr.list.visualScroll = (float)vr.list.scroll;
}

/* Each visit starts in the replays folder, keeping the replay selected last time selected. */
static void ViewReplay_Init(void) {
    PATHSTR keep;
    if (!ViewReplay_Build()) return;
    snprintf(keep, sizeof(keep), "%s", vr.list.selected < vr.list.count ? vr.list.items[vr.list.selected].path : "");
    vr.dir[0] = '\0';
    ViewReplay_Fill(keep);
    ViewReplay_Show();
}

/* The list glides to where the wheel or the keys scrolled it, as the map browser's does. */
static void ViewReplay_Refresh(int msec) {
    float const target = (float)vr.list.scroll, diff = target - vr.list.visualScroll;
    vr.list.visualScroll = fabsf(diff) < 0.001f ? target : vr.list.visualScroll + diff * MIN((float)msec / 90.0f, 1.0f);
}

static void ViewReplay_Draw(void) {
    if (vr.f.ViewReplayScreen) UI_DrawFrame(vr.f.ViewReplayScreen);
}

static void ViewReplay_Select(uint32_t index) {
    if (index >= vr.list.count) return;
    vr.list.selected = index;
    if (index < vr.list.scroll) vr.list.scroll = index;
    if (index >= vr.list.scroll + VR_VISIBLE_ROWS) vr.list.scroll = index - VR_VISIBLE_ROWS + 1;
    ViewReplay_Show();
}

/* Watch the selected replay: the client leaves the menu for it. */
static void ViewReplay_Watch(void) {
    char command[sizeof(vr.list.items[0].path) + 16];
    if (!vr.readable || vr.list.selected >= vr.list.count) return;
    snprintf(command, sizeof(command), "replay \"%s\"\n", vr.list.items[vr.list.selected].path);
    mi.Cmd_ExecuteText(command);
}

/* A double click or Return: a folder opens with "(up one level)" selected, "(up one level)" goes back with the
 * folder left selected, a replay is watched. */
static void ViewReplay_Open(void) {
    uiMapListItem_t const *item = vr.list.selected < vr.list.count ? &vr.list.items[vr.list.selected] : NULL;
    PATHSTR left;
    string_t slash;
    if (!item || item->kind == UI_MAP_ITEM_MAP) {
        ViewReplay_Watch();
        return;
    }
    if (item->kind == UI_MAP_ITEM_FOLDER) {
        snprintf(vr.dir, sizeof(vr.dir), "%s", item->path);
        ViewReplay_Fill(NULL);
    } else {
        snprintf(left, sizeof(left), "%s", vr.dir);
        if ((slash = strrchr(vr.dir, '/'))) *slash = '\0';
        else vr.dir[0] = '\0';
        ViewReplay_Fill(left);
    }
    ViewReplay_Show();
}

static void ViewReplay_Select_f(void) { UI_MenuIndex(ViewReplay_Select); }

/* The list's commands, registered once per process by UI_RegisterMenuCommands; menu_replay_ended is the client's
 * after a replay (CL_DisconnectMenu), which returns to retail's Single Player menu. */
void ViewReplay_RegisterCommands(void) {
    mi.Cmd_AddCommand("menu_replay_select", ViewReplay_Select_f);
    mi.Cmd_AddCommand("menu_replay_open", ViewReplay_Open);
    mi.Cmd_AddCommand("menu_replay_watch", ViewReplay_Watch);
    mi.Cmd_AddCommand("menu_replay_ended", M_ShowSinglePlayerMenu);
}

static void ViewReplay_KeyEvent(int key, bool down) {
    if (!down || !vr.f.ViewReplayScreen) return;
    if (key == VR_KEY_ENTER) ViewReplay_Open();
    else if (key == VR_KEY_ESCAPE) mi.Cmd_ExecuteText("menu_game\n");
    else if (key == VR_KEY_UP && vr.list.selected > 0) ViewReplay_Select(vr.list.selected - 1);
    else if (key == VR_KEY_DOWN) ViewReplay_Select(vr.list.selected + 1);
}

uiScreen_t viewReplayScreen = {
    .name = "view-replay",
    .left = vr_left,
    /* LocalMultiplayerJoin.fdf anchors its list and map pane where ViewReplayScreen.fdf does; its pose frames them */
    .glue = { .panel = UI_GLUE_BATTLENET_CUSTOM },
    .load = ViewReplay_LoadScreen,
    .init = ViewReplay_Init,
    .refresh = ViewReplay_Refresh,
    .draw = ViewReplay_Draw,
    .key_event = ViewReplay_KeyEvent,
};
