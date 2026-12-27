#ifndef hud_local_h
#define hud_local_h

#include "../g_local.h"
#include "common/ui_constants.h"
#include "transmission_subtitles.h"

/* One svc_layout message replaces one client layer, so every server-authored
 * HUD surface that may be visible at the same time needs its own layer. */
_Static_assert(WC3_LAYER_MULTIBOARD != WC3_LAYER_COMMAND_ERROR &&
               WC3_LAYER_MULTIBOARD != WC3_LAYER_LEADERBOARD &&
               WC3_LAYER_MULTIBOARD != WC3_LAYER_TIMERDIALOG &&
               WC3_LAYER_LEADERBOARD != WC3_LAYER_TIMERDIALOG &&
               WC3_LAYER_COMMAND_ERROR != WC3_LAYER_LEADERBOARD &&
               WC3_LAYER_COMMAND_ERROR != WC3_LAYER_TIMERDIALOG,
               "WC3 game HUD layers must not share a LAYER_GAME_N slot");
#include "../generated/console_ui.h"
#include "../generated/resource_bar.h"
#include "../generated/upper_button_bar.h"
#include "../generated/info_panel_unit_detail.h"
#include "../generated/info_panel_building_detail.h"
#include "../generated/simple_info_panel.h"
#include "../generated/quest_dialog.h"
#include "../generated/log_dialog.h"
#include "../generated/esc_menu_main_panel.h"
#include "../generated/esc_menu_options_panel.h"
#include "../generated/esc_menu_save_game_panel.h"
#include "../generated/map_list_box.h"
#include "../generated/chat_dialog.h"
#include "../generated/alliance_dialog.h"
#include "../generated/game_result_dialog.h"
#include "../generated/score_screen.h"
#include "../generated/save_replay_panel.h"
#include "../generated/cinematic_panel.h"
#include "../generated/loading_screen.h"
#include "../generated/timer_dialog.h"
#include "../generated/leader_board.h"
#include "../generated/multi_board.h"

/* HUD font sizes */
#define HUD_FONT_SIZE 10
#define HUD_SMALL_FONT_SIZE 8
#define HUD_TITLE_FONT_SIZE 12
#define HUD_PORTRAIT_FONT_SIZE 11 // thousandths of the UI height; the hit point and mana texts under the portrait:
                                  // 1.29.2's digits step 9, 8, 9 px for 0, 3, 9 at 1024x768 as these do, where 10
                                  // stepped 8, 8, 8 and `20000 / 20000` fit the bar 1.29.2 drops it from (#1035)
#define HUD_TEXTAREA_FONT 13 // thousandths of the UI height; a TEXTAREA without FrameFont (EscMenuTextAreaTemplate):
                             // 1.29.2's Tips set about 5.9 px a character at 800x600 (probe ht2), which 0.013 matches
                             // and 0.011 (5.1 px) did not; its lines then break where retail's do (#929)

/* Persistent top-edge HUD controls share these authored screen offsets. */
#define HUD_HERO_SHORTCUT_EDGE_X 0.0060f
#define HUD_HERO_SHORTCUT_TOP_Y  0.0350f
/* 1.29.2 hangs the multiboard right under the resource bar (ResourceBar.fdf, 0.0218 tall), flush with its right edge,
 * and a shown leaderboard below it. Probes at 16:9 (docs/games/warcraft-3/multiboard-and-texttag.md#hud) put the
 * board's border 0.0261 down and 0.0111 above the leaderboard's; both values below match those borders to a pixel
 * at 1800 px a unit, the border art drawing about 0.003 inside each frame edge. */
#define HUD_MULTIBOARD_TOP_Y 0.0233f // FDF units; Multiboard frame's top, 1.29.2's border at 0.0261 less our art inset
#define HUD_BOARD_STACK_GAP 0.0044f // FDF units; multiboard frame bottom to leaderboard top, 0.0111 between borders
/* A 1.29.2 capture at 2560x1440 puts the idle-worker button's outer edge at x 12..102, y 942..1031 px (2400 px per
 * unit), clear of the console wall; 0.008, 0.4145 and 0.034 sat lower and smaller, over the wall. */
#define WC3_HUD_IDLE_WORKER_X     0.0050f
#define WC3_HUD_IDLE_WORKER_Y     0.3925f
#define WC3_HUD_IDLE_WORKER_SIZE  0.0375f
#define WC3_HUD_COMMAND_ERROR_X   0.2110f // UI units from the left; the refusal text's left edge
#define WC3_HUD_COMMAND_ERROR_Y   0.3985f // UI units from top; Holy Light refusal baseline at y 527 on a 768-line screen
#define BZ_WC3_HUD_TIMER_DIALOG_STACK_GAP 0.0040f // normalized UI units; separates a leaderboard from a visible timer
#define WC3_MESSAGE_LOG_TEXT_SIZE \
    (WC3_MESSAGE_LOG_MAX_ENTRIES * (WC3_MESSAGE_LOG_ENTRY_SIZE + 4) + 1)
#define HUD_DEFERRED_IMAGES 16 // handles; fits deferred console chrome and EscMenu background/state keys
#define HUD_DEFERRED_IMAGE_BASE MAX_IMAGES // handle base; deferred handles never alias a live CS_IMAGES slot

typedef struct {
    bool resolved;
    PATHSTR texture;
} infoPanelIconCache_t;

typedef struct {
    frameDef_t const *frame;
    frameDef_t const *parent;
    cstring_t measure_text;
    uint32_t font;
    float padding_x;
    float min_width;
} uiSizeToTextParams_t;

/* Process-lifetime HUD bindings. memset(&hud, 0, sizeof(hud)) on map load. */
typedef struct {
    LoadingScreen_t loading;
    ConsoleUI_t console;
    PATHSTR deferred_key[HUD_DEFERRED_IMAGES]; /* symbolic keys behind HUD_DEFERRED_IMAGE_BASE handles */
    ResourceBar_t res;
    UpperButtonBar_t upper;
    UINAME upper_cmds[4];
    InfoPanelUnitDetail_t unit;
    InfoPanelBuildingDetail_t building;
    SimpleInfoPanel_t simple;
    FRAMEDEF bottom, attack1, attack2, armor, rank, hero, food, gold;
    FRAMEDEF buff_label, buff_icon[MAX_UNIT_STATUSES], buff_tex[MAX_UNIT_STATUSES];
    frameDef_t *attack2_icon, *attack2_icon_backdrop, *attack2_icon_level, *attack2_icon_label, *attack2_icon_value;
    infoPanelIconCache_t icon_cache[2][8][2];
    QuestDialog_t quest;
    frameDef_t *quest_row, *quest_item;
    float quest_main_list_width, quest_optional_list_width;
    frameDef_t *required_rows[MAX_UI_CLASSES], *optional_rows[MAX_UI_CLASSES], *quest_item_rows[MAX_UI_CLASSES];
    uint32_t required_row_count, optional_row_count, quest_item_row_count;
    LogDialog_t log;
    ChatDialog_t chat; /* a multiplayer game's Messaging dialog (hud_chat.c), F12's instead of the Log */
    char log_text[WC3_MESSAGE_LOG_TEXT_SIZE]; /* the Log's text, or the Messaging dialog's history (hud_log.c) */
    EscMenuMainPanelGame_t menu;
    EscMenuOptionsPanel_t options;
    bool client_modern[MAX_CLIENTS]; /* runtime-only per-client Modern HUD flag (ui_hud command; not saved) */
    transmissionSubtitles_t subtitles[MAX_CLIENTS];
    /* Runtime-only, by player number: the player whose economy that client's resource bar last showed (an observer's
     * selected unit's owner, MAX_PLAYERS for none), so selecting another player's unit re-authors the bar. A load
     * re-authors every bar anyway, so gameClient_t and the save stay as they are. */
    uint8_t res_view[MAX_CLIENTS];
    /* Runtime-only, by client slot: the Game Menu tip (from 0) that client's Tips page shows, kept while the menu is
     * closed as 1.29.2 keeps it (UI_ShowGameMenuTips). */
    uint16_t menu_tip[MAX_CLIENTS];
    /* Runtime-only, by client slot: the command of the back button on the Game Menu page that client has open, which
     * Escape runs as 1.29.2's does (UI_GameMenuEscape, #966); "" on the main panel, where Escape closes the menu. */
    char menu_back[MAX_CLIENTS][32];
    uint32_t pack_unit[MAX_CLIENTS]; /* runtime-only, by client slot: whose backpack window is open (hud_equipment.c) */
    EscMenuSaveGamePanel_t save_menu;
    MapListBox_t save_list_art;
    FRAMEDEF save_list;
    SaveReplayPanel_t replay_panel; /* the score screen's Save Replay panel (hud_save_replay.c), bound on first use */
    MapListBox_t replay_list_art;
    FRAMEDEF replay_list;
    AllianceDialog_t allies;
    GameResultDialog_t result;
    /* ScoreScreen.fdf authors chrome; player rows/cells are dynamic. */
    ScoreScreen_t score;
    struct {
        frameDef_t *root, *backdrop, *border, *icon, *team, *name;
        frameDef_t *cells[5];
        frameDef_t *hero_icons[WC3_SCORE_HERO_PORTRAITS];
        frameDef_t *hero_levels[WC3_SCORE_HERO_PORTRAITS];
        frameDef_t *hero_overflow;
    } score_rows[WC3_SCORE_VISIBLE_ROWS];
    frameDef_t *score_elapsed;
    frameDef_t *game_result_reduce_button;
    frameDef_t *game_result_reduce_text;
    float game_result_original_height;
    CinematicPanel_t cinematic;
    TimerDialog_t timer_dialog;
    /* Full-width top-right anchor the timer dialog hangs from, at the screen's edge as in 1.29.2. */
    FRAMEDEF corner;
    /* The multiboard and leaderboard column's anchor, written per viewer by UI_WriteBoardColumn: the 4:3 HUD in the
     * Classic HUD, the whole screen in the Modern one; both put the boards under the resource bar. */
    FRAMEDEF boards;
    /* Runtime-only, by client slot: where the multiboard last written for that viewer ends (0 for none), so a board
     * that grew, shrank or went re-anchors the leaderboard below it. */
    float multiboard_bottom[MAX_CLIENTS];
    /* Runtime-only: client slots whose timer dialogs were last written into the multiboard's layer, over the board,
     * and the board into theirs (UI_TimerDialogsOnTop). */
    uint32_t timers_on_top_clients;
    LeaderBoard_t leaderboard;
    color32_t leaderboard_default_title_color;
    color32_t leaderboard_default_item_color;
    float leaderboard_width; /* LeaderBoard.fdf's, which a board hung from the dialog row gives up (#521) */
    MultiBoard_t multiboard;
    /* Native frame the client sizes to the multiboard title; MultiboardTitleBackdrop's left edge follows it. */
    FRAMEDEF multiboard_width;
    char timer_dialog_default_title[MAX_TRIGSTR_LENGTH];
    color32_t timer_dialog_default_title_color;
    color32_t timer_dialog_default_time_color;
    FRAMEDEF msg_root, msg_box, msg_text; /* game messages: overlay root, retail's UnitMessage box, one message */
    PATHSTR image_key[MAX_IMAGES];
    PATHSTR image_name[MAX_IMAGES];
    bool image_decorated[MAX_IMAGES];
    PATHSTR font_spec[MAX_FONTSTYLES];
} hud_t;

extern hud_t hud;

/* Frame-write primitives (hud_write.c) */
extern uint32_t ui_next_frame_number;
extern gameClient_t *ui_current_client;
extern bool ui_window_writing;

void UI_SetCurrentClient(gameClient_t *client);
bool UI_ClientModernHud(gameClient_t const *client);
bool UI_SetClientModernHud(gameClient_t const *client, bool modern);
bool UI_IsModernHud(void);
uint32_t UI_WideRootNumber(void);
void UI_SetWideRootNumber(uint32_t number);
uint32_t UI_EnsureWideRoot(void);
void UI_WriteModernPortraitBacking(gameClient_t const *client);
void UI_SetFramePoint(uiFramePoint_t *point, uiFramePointPos_t target, uint32_t relative, float offset, bool y_axis);
void UI_SetFrameRect(uiFrame_t *frame, float x, float y, float w, float h);
void UI_WriteProxyFrame(uiFrame_t *frame, handle_t data, uint32_t data_size);
void UI_WriteProxyFrameToParent(uiFrame_t *frame, handle_t data, uint32_t data_size, uint32_t parent);
void UI_SetFramePointRelative(uiFramePoint_t *point, uiFramePointPos_t target, uint32_t relative, float offset, bool y_axis);
void UI_WriteTextFrame(float x, float y, float w, float h, cstring_t text, color32_t color, uiFontJustificationH_t align);
void UI_WriteTextureFrame(float x, float y, float w, float h, cstring_t art);
/* One inventory button's square on the console, in UI units from the top left (hud_inventory_grid.c); the panel
 * (hud_infopanel.c) draws and hit-tests slot `slot` of a `capacity`-slot inventory there. */
typedef struct {
    float x, y, size;
} invSlotRect_t;
invSlotRect_t HUD_InventorySlotRect(uint32_t slot, uint32_t capacity);
void UI_WriteTextFrameSized(float x, float y, float w, float h, cstring_t text, color32_t color, uiFontJustificationH_t align, uint32_t font_size);
void UI_WriteCommandTextFrame(float x, float y, float w, float h, cstring_t text, cstring_t command, color32_t color, uiFontJustificationH_t align, uint32_t font_size);
void UI_WriteBackdropFrame(float x, float y, float w, float h, cstring_t background, cstring_t edge);
void UI_WriteTextAreaFrame(float x, float y, float w, float h, cstring_t text, color32_t color, uint32_t font_size, float inset);
void UI_WriteTooltipFrame(void);
void UI_AppendMessageText(string_t out, uint32_t out_size, cstring_t text);
cstring_t UI_FormatMessageText(cstring_t text);
cstring_t UI_LevelStringSafe(cstring_t text);
void UI_WriteStart(uint32_t layer);
void UI_WriteEnd(edict_t *ent);
void UI_WriteWindow(edict_t *ent, frameDef_t const *root, uiWindowDef_t const *def);
void UI_WriteWindowStart(uiWindowDef_t const *def);
void UI_WriteWindowEnd(edict_t *ent);
void UI_CloseWindow(edict_t *ent, uint32_t id);
/* A panel's file chooser (hud_file_list.c): the game menu's Save/Load and the score screen's Save Replay. */
typedef struct {
    FRAMEDEF *list;    /* the caller's frame, made the FT_LISTBOX */
    MapListBox_t *art; /* MapListBox.fdf's chooser, cloned for this list */
    frameDef_t *slot;  /* the panel's empty list frame the chooser fills */
    frameDef_t *edit;  /* the name box a click on a row fills */
    frameDef_t *text;  /* the name box's text, whose font the rows take; may be NULL */
    cstring_t name;    /* the list's frame name, which a command's {name} placeholder reads */
} uiFileList_t;
bool UI_MakeFileList(uiFileList_t const *in);
bool UI_FileNameSafe(cstring_t name);
uint32_t UI_WindowTextOffset(cstring_t text);
void UI_ResetFrameWriteList(void);
void UI_CenterFrame(frameDef_t *frame);
uint32_t UI_LiveImage(uint32_t image);
cstring_t UI_ImageKey(uint32_t image);
bool UI_IsWideChromeKey(cstring_t key);
cstring_t UI_ThemeImagePath(cstring_t key);
bool UI_TextureAssetExists(cstring_t resolved);
uint32_t UI_LiveFont(uint32_t font);
void UI_ResetHud(void);
void UI_LoadHud(void);
void UI_LoadHudLoading(void);
void UI_WriteLoadingLayout(edict_t *ent, mapInfo_t const *info);
void UI_LoadHudConsole(void);
void UI_LoadHudInfoPanel(void);
void UI_LoadHudQuests(void);
void UI_LoadHudLog(void);
void UI_LoadHudMenu(void);
void UI_LoadHudAllies(void);
void UI_LoadHudGameResult(void);
void UI_LoadHudScoreScreen(void);
bool UI_ShowScoreScreen(edict_t *ent, wc3ScoreSnapshot_t const *snapshot,
                       uint32_t tab, uint32_t scroll,
                       struct wc3ScoreView_s const *view);
void UI_LoadHudCinematic(void);
void UI_LoadHudMessage(void);
float UI_TimerDialogRowWidth(uint32_t player_num);
void UI_LoadHudTimerDialogs(void);
void UI_WriteTimerDialogs(edict_t *ent);
float UI_TimerDialogLeaderboardOffset(uint32_t client_num);
float UI_BoardsBelowTimerOffset(gameClient_t const *client);
bool UI_TimerDialogsOnTop(edict_t *ent, bool from_dialogs);
/* The four 0.085-wide upper buttons end at x=0.342.  The resource bar starts
 * at x=0.46171875, leaving the retail clock/mouse-listener strip between them. */
#define TIME_OF_DAY_HOVER_X 0.342f // FDF units; the clock strip's left edge, the clock's listener and the game timer
#define TIME_OF_DAY_HOVER_Y 0.0f // FDF units down from the top; the strip starts at the screen's top
#define TIME_OF_DAY_HOVER_W 0.11971875f // FDF units; up to the resource bar's 0.46171875
#define TIME_OF_DAY_HOVER_H 0.060f // FDF units; the clock dial's height; the game timer hangs below it
/* hud_game_timer.c: the optional elapsed-game timer under the clock (issue #564), after the clock's frames */
void UI_WriteGameTimer(gameClient_t const *client, uint32_t parent);
void UI_LoadHudLeaderboards(void);
void UI_WriteLeaderboard(edict_t *ent);
void UI_LoadHudCorner(void);
void UI_WriteBoardColumn(gameClient_t const *client);
void UI_LoadHudMultiboard(void);
float UI_MultiboardBottom(gameClient_t *client);
void UI_WriteFrameValue(frameDef_t const *frame, float value);
void UI_WriteFrameWithChildrenSizedToText(uiSizeToTextParams_t const *params);
uint32_t UI_GetWrittenFrameNumber(frameDef_t const *frame);
uint32_t UI_WrittenTarget(frameDef_t const *frame, frameDef_t const *target); /* hud_gates.c */
color32_t UI_ButtonDisabledText(frameDef_t const *button); /* hud_gates.c */

/* Theme (hud_write.c) */
cstring_t Theme_String(cstring_t key, cstring_t def);
cstring_t Theme_PlayerString(gameClient_t *client, cstring_t key, cstring_t def);
float Theme_Float(cstring_t key, cstring_t def);

/* Console (hud_console.c) */
void UI_WriteConsoleBackdrop(gameClient_t *, int32_t, int32_t);
void UI_WriteMinimapFrame(void);

/* Minimap buttons (hud_minimap_buttons.c) */
void UI_LoadMinimapButtons(void);
void UI_WriteMinimapButtons(gameClient_t *client);

/* World hover (hud_hover.c) */
void UI_WriteHoverLayout(edict_t *ent);

/* Command buttons (hud_commands.c) */
void UI_WriteCommandButton(cstring_t code, bool research, uint32_t level);
void UI_WriteCommandButtonFrame(gameCommandButton_t const *button);
void UI_WriteCountBox(uint32_t parent, uint32_t count);
bool UI_WritePack(edict_t *unit, bool locked); /* hud_equipment.c */
void UI_SetDisabledIcon(uiFrame_t *frame, cstring_t art);
void UI_SetGamepadBuildMenu(bool active);
cstring_t G_CommandButtonValue(cstring_t normal, cstring_t alternate, bool toggle_on);
cstring_t G_UIArtPath(cstring_t art);
cstring_t G_CleanTooltipString(cstring_t text, uint32_t level);
bool G_CommandButtonToggleOn(edict_t *ent, abilityitem_t const *item, bool research, int toggle_state);
void UI_FormatTooltip(cstring_t code, cstring_t tip, cstring_t ubertip, float manacost, string_t out, uint32_t out_size);
void UI_FormatCommandTooltip(gameCommandButton_t const *button, string_t out, uint32_t out_size);
void UI_AppendAutocastHint(gameCommandButton_t *button, cstring_t hint);
uint32_t UI_ClassIdFromCode(cstring_t code);
void UI_WriteBuildQueue(edict_t *ent, gameClient_t *viewer);
void UI_AddCancelButton(edict_t *ent);
void UI_AddCommandButton(cstring_t code);
void UI_AddCommandButtonExtended(cstring_t code, bool research, uint32_t level);

/* Info panel (hud_infopanel.c) */
void UI_WriteSingleInfo(edict_t *ent, gameClient_t *viewer);
void HUD_UnitClassLine(edict_t const *ent, string_t out, uint32_t size); /* hud_class_line.c: under a unit's name */
uint32_t UI_WriteBuildingQueueShell(edict_t *ent, cstring_t action_key, bool show_queue_slots);
void UI_WriteMultiselect(edict_t * *ents, uint32_t count, gameClient_t *viewer);
void UI_SeedInfoPanelCache(edict_t *ent, edict_t * *selected, uint32_t count);
void UI_SendInfoPanel(edict_t *ent, edict_t * *selected, uint32_t count);
void UI_WriteSelectedPortraitLayer(edict_t *ent);
#ifdef BZ_TESTS
bool UI_TestUsesBuildingQueuePanel(gameClient_t *viewer, edict_t *unit);
void UI_TestWriteHeroLevelBar(frameDef_t *bar, edict_t *ent);
#endif

/* Quests (hud_quests.c) */
uint32_t UI_QuestIndex(quest_t const *quest);
bool UI_QuestsAvailable(void);
void UI_ShowQuest(edict_t *ent, quest_t const *quest);
void UI_ShowQuests(edict_t *ent);

/* Message log (hud_log.c) */
void UI_MessageLogAppend(edict_t *ent, cstring_t text);
cstring_t UI_MessageLogText(gameClient_t const *client);
void UI_ShowLog(edict_t *ent);
void UI_ShowAllies(edict_t *ent);
void UI_AlliesToggle(edict_t *ent, uint32_t target, PLAYERALLIANCE type);
void UI_AlliesToggleVictory(edict_t *ent);
void UI_AlliesTrade(edict_t *ent, uint32_t target, bool is_lumber, bool large);
void UI_AlliesAccept(edict_t *ent);
void UI_AlliesCancel(edict_t *ent);
void UI_ShowMainMenu(edict_t *ent);
/* In-game Options: its pages in the order of options_pages[] (common/options_pages.h), then the two in the narrow dialog:
 * the one that Video's Calibrate opens, and the cheats. hud_menu_options.h has the rest. */
typedef enum {
    MENU_OPTIONS_GAMEPLAY,
    MENU_OPTIONS_INTERFACE,
    MENU_OPTIONS_CONTROLLER,
    MENU_OPTIONS_MULTIPLAYER,
    MENU_OPTIONS_VIDEO,
    MENU_OPTIONS_QUALITY,
    MENU_OPTIONS_SOUND,
    MENU_OPTIONS_HDR,
    MENU_OPTIONS_CHEATS,
} menuOptionsPanel_t;
void UI_SetGameMenuOptionsPage(EscMenuOptionsPanel_t *options, menuOptionsPanel_t page);
void UI_SetGameMenuOptionsSheet(EscMenuOptionsPanel_t *options, menuOptionsPanel_t page, uint32_t sheet);
struct optionsControl_s; /* common/options_controls.h */
/* hud_menu_options.c: a control's action, naming the cvar it sets on the client, and a pop-up's list. */
void UI_SetGameMenuOptionsControl(frameDef_t *frame, struct optionsControl_s const *control);
/* hud_menu_gameplay.c: the Gameplay page's rows about the game that runs, from `y` down */
struct optionsWide_s; /* common/options_wide.h */
void UI_ConfigureGameMenuGameplay(EscMenuOptionsPanel_t *options, struct optionsWide_s const *wide, float y);
void UI_ShowGameMenuCustomKeys(EscMenuOptionsPanel_t *options, gameClient_t const *client);
void UI_ShowGameMenuDifficulty(EscMenuOptionsPanel_t *options);
void UI_ShowGameMenuGameSpeed(EscMenuOptionsPanel_t *options); /* hud_menu_speed.c: the Game Speed slider */

/* Game result dialog (hud_game_result.c) */
void UI_ShowGameResult(edict_t *ent, uint32_t result);
void UI_HideGameResult(edict_t *ent);

/* Cinematic / interface (hud_cinematic.c) */
void UI_ShowInterface(edict_t *ent, bool flag, float duration);
void UI_ShowGameInterface(edict_t *ent);
void UI_ShowText(edict_t *ent, vec2_t const *pos, cstring_t text, float duration);
void UI_ShowTransientText(edict_t *ent, vec2_t const *pos, cstring_t text, float duration);
void UI_ShowTransmissionText(edict_t *ent, float duration);
void UI_ClearTextMessages(edict_t *ent);
bool UI_FadeTextMessages(gameClient_t *client);
float UI_MessageDuration(cstring_t text);
void UI_InvalidateDialoguePresentation(edict_t *ent);
void UI_WriteDialoguePresentation(edict_t *ent);
void UI_WriteCinematicLayer(edict_t *ent);
void UI_ClearLayer(edict_t *ent, uint32_t layer);

#endif /* hud_local_h */
