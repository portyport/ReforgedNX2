#include "../menu_local.h"
#include "../menu_screen.h"
#include "../generated/map_list_box.h"
#include "../generated/custom_campaign_menu.h"
#include "common/w3_campaign.h"
#include "common/difficulty.h"
#include "common/stb_slk.h"
#include <stdlib.h>
#include <strings.h>

/* The Custom Campaign screen (UI\FrameDef\Glue\CustomCampaignMenu.fdf, #575, #659): the .w3n files of every Campaigns
 * folder in the glue MapListBox that fills the FDF's empty FileListFrame, as retail fills it at runtime, each under its
 * HM3W header's name; the selected campaign's name, picture, author, difficulty, mission count and description from its
 * war3campaign.w3f, with the difficulty pop-up for a campaign whose player picks it; and OK, which opens its missions
 * on the campaign screen (single_player.c) before the scene the w3f names. docs/games/warcraft-3/file-docs/w3n.md. */

#define CUSTOM_CAMPAIGN_ROWS 15 // rows; FileListFrame's 0.3 height / 0.019 per row, less the MapListBox insets
#define CUSTOM_CAMPAIGN_KEY_ENTER 13 // client/keys.h K_ENTER
#define CUSTOM_CAMPAIGN_KEY_ESCAPE 27 // client/keys.h K_ESCAPE
#define CUSTOM_CAMPAIGN_KEY_UP 140 // client/keys.h K_UPARROW
#define CUSTOM_CAMPAIGN_KEY_DOWN 141 // client/keys.h K_DOWNARROW
#define CUSTOM_CAMPAIGN_LIST_BYTES 16384 // bytes; the NUL-separated names FS_GetFileList returns
#define CUSTOM_CAMPAIGN_NAME_Y 0.0075f // UI units below the pane top: the name row's centre in 1.29.2 at 800x600
#define CUSTOM_CAMPAIGN_ICON_GAP 0.0025f // UI units; the FDF's AuthIcon offset right of the name
#define CUSTOM_CAMPAIGN_SEAL "UI\\Widgets\\Glues\\Icon-Map-Authenticated.blp" // the plain scroll 1.29.2 puts by the name

static CustomCampaignMenu_t cc_frames;
static MapListBox_t cc_list_art;
static frameDef_t *cc_file_list;
static uiMapListState_t cc_files;
static uint32_t cc_difficulty; /* the pop-up's pick, Normal each time the screen opens */
static bool cc_variable; /* the selected campaign's player picks its difficulty */
static bool cc_playable; /* selected campaign has a valid w3f with at least one mission button */

/* A campaign's war3campaign.w3f, its texts through war3campaign.wts into `strings` (the caller frees both with
 * W3N_FreeInfo and UI_FreeMapInfo); NULL, logged, when the file is no campaign. */
w3nInfo_t *UI_ReadCustomCampaign(cstring_t campaign, mapInfo_t *strings) {
    PATHSTR path;
    char err[160];
    void *data = NULL;
    w3nInfo_t *info = NULL;
    int size;

    memset(strings, 0, sizeof(*strings));
    snprintf(path, sizeof(path), "%s\\%s", campaign, W3N_STRINGS_FILE);
    if ((size = mi.FS_ReadFile(path, &data)) > 0 && data) {
        string_t text = mi.MemAlloc((size_t)size + 1);
        memcpy(text, data, (size_t)size), text[size] = '\0';
        UI_ParseTrigStrings(text, strings);
        mi.MemFree(text);
    }
    if (data) mi.FS_FreeFile(data), data = NULL;
    snprintf(path, sizeof(path), "%s\\%s", campaign, W3N_INFO_FILE);
    if ((size = mi.FS_ReadFile(path, &data)) <= 0 || !data)
        fprintf(stderr, "Custom campaign: %s has no %s\n", campaign, W3N_INFO_FILE);
    else if (!(info = W3N_DecodeInfo(data, (uint32_t)size, err, sizeof(err))))
        fprintf(stderr, "Custom campaign: %s: %s\n", path, err);
    if (data) mi.FS_FreeFile(data);
    return info;
}

/* Both campaign scene and sound presets use the last field of the numbered WorldEditData row. */
static bool campaign_preset(cstring_t section, int index, string_t out, uint32_t size) {
    stbIniCache_t ini = { 0 };
    void *buffer = NULL;
    char key[16];
    cstring_t row = NULL, value;

    if (mi.FS_ReadFile("UI\\WorldEditData.txt", &buffer) > 0 && buffer) {
        Stb_IniCacheLoadBuffer(&ini, buffer);
        snprintf(key, sizeof(key), "%02d", index);
        row = Stb_IniCacheFind(&ini, section, key);
    }
    value = row ? strrchr(row, ',') : NULL;
    if (strlcpy(out, value ? value + 1 : "", size) >= size) out[0] = 0;
    Stb_IniCacheFree(&ini);
    if (buffer) mi.FS_FreeFile(buffer);
    if (!out[0]) fprintf(stderr, "Custom campaign: invalid [%s] row %d in UI\\WorldEditData.txt\n", section, index);
    return out[0] != '\0';
}

bool CustomCampaign_Scene(w3nInfo_t const *info, string_t out, uint32_t size) {
    if (info->background >= 0) return campaign_preset("CampaignScreens", info->background, out, size);
    snprintf(out, size, "%s", info->bgpath);
    if (!out[0]) fprintf(stderr, "Custom campaign: missing imported background\n");
    return out[0] != '\0';
}

/* The mission screen used to ignore the w3f sound. Even zero names a preset (Tutorial, measured #857).
 * A -1 selects an audio file in this campaign, resolved through the same nested path as its maps. */
void CustomCampaign_Ambient(w3nInfo_t const *info, cstring_t campaign, PATHSTR out) {
    if (info->ambient != -1) {
        campaign_preset("AmbientSounds", info->ambient, out, MAX_PATHLEN);
        return;
    }
    out[0] = 0;
    if (!info->sound[0]) return;
    if (snprintf(out, MAX_PATHLEN, "%s\\%s", campaign, info->sound) >= MAX_PATHLEN) {
        fprintf(stderr, "Custom campaign: sound path too long in %s\n", campaign);
        out[0] = 0;
    }
}

/* The selected campaign's pane, as 1.29.2 shows it: "Variable" for a campaign whose player picks the difficulty, the
 * only kind with the difficulty pop-up; OK only with a campaign to open. */
void CustomCampaign_SelectIndex(uint32_t index) {
    mapInfo_t strings;
    w3nInfo_t *info;
    char text[1024];
    bool variable;

    if (index >= cc_files.count) return;
    cc_files.selected = index;
    if (index < cc_files.scroll) cc_files.scroll = index;
    if (index >= cc_files.scroll + CUSTOM_CAMPAIGN_ROWS) cc_files.scroll = index - CUSTOM_CAMPAIGN_ROWS + 1;
    cc_files.visualScroll = (float)cc_files.scroll;
    info = UI_ReadCustomCampaign(cc_files.items[index].path, &strings);
    cc_variable = variable = info && info->flags & W3N_VARIABLE_DIFFICULTY;
    UI_ResolveMapInfoString(&strings, info ? info->name : cc_files.items[index].name, text, sizeof(text));
    UI_SetText(cc_frames.CampaignNameValue, "%s", text);
    UI_ResolveMapInfoString(&strings, info ? info->author : "", text, sizeof(text));
    UI_SetText(cc_frames.AuthorValue, "%s", text);
    UI_ResolveMapInfoString(&strings, info ? info->difficulty : "", text, sizeof(text));
    UI_SetText(cc_frames.DifficultyValue, "%s", variable ? UI_GetString("VARIABLE") : text);
    UI_SetHidden(cc_frames.DifficultyPanel, !variable);
    /* World Editor writes the picture without the .blp UI_LoadTexture adds ("...\\Minimap-CustomCampaign-Orc") */
    UI_ShowMapPreview(cc_frames.MinimapImage, info && info->minimap[0] ? info->minimap : BZ_MAP_UNKNOWN);
    UI_SetText(cc_frames.NumMissionsValue, "%u", info ? (unsigned)ARRAY_COUNT(info->buttons) : 0u);
    UI_ResolveMapInfoString(&strings, info ? info->description : "", text, sizeof(text));
    UI_SetText(cc_frames.MapDescValue, "%s", text);
    cc_playable = info && !IS_ARRAY_EMPTY(info->buttons);
    UI_SetEnabled(cc_frames.OKButton, cc_playable);
    W3N_FreeInfo(info);
    UI_FreeMapInfo(&strings);
}

cstring_t CustomCampaign_Selected(void) {
    return cc_files.selected < cc_files.count ? cc_files.items[cc_files.selected].path : NULL;
}

bool CustomCampaign_Playable(void) {
    return cc_playable && CustomCampaign_Selected() != NULL;
}

static int CustomCampaign_Compare(void const *a, void const *b) {
    return strcasecmp(((uiMapListItem_t const *)a)->name, ((uiMapListItem_t const *)b)->name);
}

/* Every Campaigns folder's .w3n files under their HM3W header's names, sorted by them, as 1.29.2 lists them: a .w3n
 * without the header is left out there, logged here. A name comes back from the filesystem with or without its folder. */
static void CustomCampaign_List(void) {
    char names[CUSTOM_CAMPAIGN_LIST_BYTES];
    uint32_t const generation = cc_files.generation + 1;
    int count = mi.FS_GetFileList(W3N_CAMPAIGNS_DIR, ".w3n", names, sizeof(names));

    memset(&cc_files, 0, sizeof(cc_files));
    cc_files.generation = generation;
    cc_playable = false;
    for (cstring_t name = names; count-- > 0 && *name; name += strlen(name) + 1) {
        uiMapListItem_t *item = &cc_files.items[cc_files.count];
        if (cc_files.count == UI_MAX_MAP_LIST_ITEMS) {
            fprintf(stderr, "Custom campaign: more than %u campaigns; the rest are not listed\n", UI_MAX_MAP_LIST_ITEMS);
            break;
        }
        if (snprintf(item->path, sizeof(item->path), "%s%s", strpbrk(name, "\\/") ? "" : W3N_CAMPAIGNS_DIR "\\", name) >=
            (int)sizeof(item->path)) {
            fprintf(stderr, "Custom campaign: %s is too long a path; it is not listed\n", name);
            continue;
        }
        if (!mi.MapHeaderName(item->path, item->name, sizeof(item->name))) {
            fprintf(stderr, "Custom campaign: %s has no HM3W header; 1.29.2 does not list it\n", item->path);
            continue;
        }
        item->kind = UI_MAP_ITEM_FILE, cc_files.count++;
    }
    qsort(cc_files.items, cc_files.count, sizeof(cc_files.items[0]), CustomCampaign_Compare);
}

/* The MapListBox clone survives navigation (the FDF tree outlives the screen), so it is found again by name. */
static bool CustomCampaign_Load(void) {
    MapListBox_t box = { 0 };

    if (!CustomCampaignMenu_Load(&cc_frames) || !MapListBox_Load(&box)) return false;
    if (!(cc_file_list = UI_FindChildFrame(cc_frames.FileListFrame, "CustomCampaignList")) &&
        (cc_file_list = UI_CloneFrameTree(box.MapListBox, cc_frames.FileListFrame))) {
        snprintf(cc_file_list->Name, sizeof(cc_file_list->Name), "CustomCampaignList");
        UI_SetPoint(cc_file_list, FRAMEPOINT_TOPLEFT, cc_frames.FileListFrame, FRAMEPOINT_TOPLEFT, 0, 0);
        UI_SetPoint(cc_file_list, FRAMEPOINT_BOTTOMRIGHT, cc_frames.FileListFrame, FRAMEPOINT_BOTTOMRIGHT, 0, 0);
    }
    if (!cc_file_list) fprintf(stderr, "Custom campaign: MapListBox did not load; the campaign list is empty\n");
    /* CustomCampaignMenu.fdf gives the campaign's name no anchor: 1.29.2 centres the name and the AuthIcon right of it
     * as one row under the pane's top (measured at 800x600, #659), and draws the plain scroll there, not the FDF's
     * Battle.net logo, for a campaign it cannot check, as for every .w3n measured. */
    UI_SetPoint(cc_frames.CampaignNameValue, FRAMEPOINT_CENTER, cc_frames.CampaignInfoPane, FRAMEPOINT_TOP,
                -(cc_frames.AuthIcon->Width + CUSTOM_CAMPAIGN_ICON_GAP) * 0.5f, -CUSTOM_CAMPAIGN_NAME_Y);
    cc_frames.AuthIcon->Backdrop.Background = UI_LoadTexture(CUSTOM_CAMPAIGN_SEAL, false);
    return cc_file_list && MapListBox_Bind(&cc_list_art, cc_file_list);
}

/* The difficulty pop-up is the screen's own, apart from the Campaign screen's, and opens at Normal, as 1.29.2's does
 * (measured, #859). */
static void CustomCampaign_SetDifficulty(uint32_t difficulty) {
    if (difficulty > WC3_CAMPAIGN_DIFFICULTY_HARD) return;
    cc_difficulty = difficulty;
    SinglePlayerMenu_ShowDifficulty(cc_frames.DifficultySelect, difficulty);
}

/* Play Campaign: the selected campaign's missions play at the pick for a campaign of variable difficulty and at
 * Normal for one of fixed difficulty, whatever was picked on another (1.29.2, measured #859); the game reads it when
 * a mission starts (G_StartDifficulty), and it lasts while the player plays on from the campaign screen. */
void CustomCampaign_SetMissionDifficulty(void) {
    char value[8];
    snprintf(value, sizeof(value), "%u", (unsigned)(cc_variable ? cc_difficulty : WC3_CAMPAIGN_DIFFICULTY_NORMAL));
    mi.Cvar_Set(WC3_CUSTOM_CAMPAIGN_DIFFICULTY_CVAR, value);
}

static void CustomCampaign_Select_f(void) { UI_MenuIndex(CustomCampaign_SelectIndex); }
static void CustomCampaign_Difficulty_f(void) { UI_MenuIndex(CustomCampaign_SetDifficulty); }

/* The list's and the difficulty pop-up's commands, registered once per process by UI_RegisterMenuCommands. */
void CustomCampaign_RegisterCommands(void) {
    mi.Cmd_AddCommand("menu_custom_campaign_select", CustomCampaign_Select_f);
    mi.Cmd_AddCommand("menu_custom_campaign_difficulty", CustomCampaign_Difficulty_f);
}

static void CustomCampaign_Init(void) {
    CustomCampaign_List();
    UI_BindMapList(cc_file_list, &cc_files, NULL, CUSTOM_CAMPAIGN_ROWS, "menu_custom_campaign_select %u");
    /* Match 1.29.2 CustomCampaignMenu (0x5582c4): double-clicking a campaign opens it like OKButton. */
    if (cc_file_list) {
        snprintf(cc_file_list->MapListControl.ActivateCommand,
                 sizeof(cc_file_list->MapListControl.ActivateCommand), "menu_custom_campaign_play");
    }
    cc_difficulty = WC3_CAMPAIGN_DIFFICULTY_NORMAL;
    SinglePlayerMenu_BindDifficulty(cc_frames.DifficultySelect, "menu_custom_campaign_difficulty %u", cc_difficulty);
    UI_SetOnClick(cc_frames.OKButton, "menu_custom_campaign_play");
    UI_SetOnClick(cc_frames.CancelButton, "menu_game");
    UI_SetEnabled(cc_frames.OKButton, false);
    CustomCampaign_SelectIndex(0);
}

static void CustomCampaign_KeyEvent(int key, bool down) {
    if (!down || !cc_frames.CustomCampaignMenu) return;
    if (key == CUSTOM_CAMPAIGN_KEY_ENTER && cc_playable) mi.Cmd_ExecuteText("menu_custom_campaign_play\n");
    else if (key == CUSTOM_CAMPAIGN_KEY_ESCAPE) mi.Cmd_ExecuteText("menu_game\n");
    else if (key == CUSTOM_CAMPAIGN_KEY_UP && cc_files.selected > 0) CustomCampaign_SelectIndex(cc_files.selected - 1);
    else if (key == CUSTOM_CAMPAIGN_KEY_DOWN) CustomCampaign_SelectIndex(cc_files.selected + 1);
}

static void CustomCampaign_Draw(void) { UI_DrawFrame(cc_frames.CustomCampaignMenu); }

static cstring_t const custom_campaign_lft[] = {
    "GameSettingsPanel",
    NULL,
};

uiScreen_t customCampaignScreen = {
    .name = "custom-campaign",
    .left = custom_campaign_lft,
    /* Create lowers one pane behind FileListFrame. Skirmish split it across the campaign rows (#977). */
    .glue = { .panel = UI_GLUE_BATTLENET_CUSTOM, .tab = 1 },
    .load = CustomCampaign_Load,
    .init = CustomCampaign_Init,
    .draw = CustomCampaign_Draw,
    .key_event = CustomCampaign_KeyEvent,
};
