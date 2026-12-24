/*
 * menu_screen.h — Screen controller interface.
 *
 * Each UI screen (main menu, single player menu, etc.) is a self-contained
 * module with lifecycle callbacks and input handlers.
 */

#ifndef UI_SCREEN_H
#define UI_SCREEN_H

#include "menu_local.h"
#include "common/w3_campaign.h"

typedef struct uiScreen_s {
    cstring_t name;
    glueDest_t glue;
    cstring_t const *left; // Native FDF subtree names; remaining frames belong to the right side.
    bool (*load)(void);
    void (*init)(void);
    void (*shutdown)(void);
    void (*refresh)(int msec);
    void (*draw)(void);
    void (*key_event)(int key, bool down);
    /* Mouse wheel over screen-owned content; return true when consumed so it does not reach the hit frame. */
    bool (*scroll)(float fdf_x, float fdf_y, int delta);
} uiScreen_t;

/* Screen implementations */
extern uiScreen_t mainMenuScreen;
extern uiScreen_t singlePlayerMenuScreen;
extern uiScreen_t optionsMenuScreen;
/* menu_main.c: every route to a screen, with its glue transition and the panel to show once it is in place */
bool UI_RequestScreen(uiScreen_t *screen, glueDest_t glue, void (*configure)(void));
extern uiScreen_t creditsMenuScreen;
extern uiScreen_t mapSelectScreen;
extern uiScreen_t lanJoinScreen;
extern uiScreen_t lanCreateScreen;
extern uiScreen_t gameSetupScreen;
extern uiScreen_t quitConfirmScreen;
extern uiScreen_t mapBrowserScreen;
extern uiScreen_t onlineBrowserScreen;
extern uiScreen_t customCampaignScreen;
extern uiScreen_t viewReplayScreen;
extern uiScreen_t lanLoadScreen;

cstring_t LAN_SelectedMapPath(void);
cstring_t LAN_SelectedMapName(void);
uint32_t LAN_SelectedGameSpeed(void);

void M_ShowMainMenu(void);
void M_ShowSinglePlayerMenu(void);
void M_ShowOptionsMenu(void); /* options_menu.c: every command that opens a page of Options */
void OptionsMenu_NextSheet(void); /* menu_options_sheet: the page's next sheet */
void M_ShowCreditsMenu(void);
void M_ShowLanCreateMenu(void);
void M_ShowLanBrowserMenu(void);
void M_ShowSinglePlayerSkirmishMenu(void); /* Custom Game: the single-player lobby with its map list */
void M_ShowOnlineBrowserMenu(void);
void M_RememberAfterGame(bool lobby); /* menu_after_game.c: where menu_game_ended returns (#844) */
void M_GameEnded_f(void);
void M_ShowGameSetupMenu(void);

void MainMenu_ShowMainPanel(void);
void MainMenu_ShowRealmSelect(void);
void MainMenu_ShowQuitConfirm(void);
void MainMenu_ShowDisconnected(void);
void MainMenu_RegisterCommands(void); /* its edition switch and the disconnect notice's Rejoin */

void OptionsMenu_Hotkeys(void); /* menu_hotkeys <row> <value>: the Hotkeys page's picks and clicks (options_hotkeys.c) */
void OptionsMenu_SoundDevice(uint32_t value); /* menu_sound_device: the Output Device popup's pick (options_controls.c) */
void OptionsMenu_Apply(void);  /* menu_options_apply: OK keeps the visit's changes (options_menu.c) */
void OptionsMenu_Cancel(void); /* menu_options_cancel: Cancel and Escape put them back */

void SinglePlayerMenu_ShowMain(void);
glueDest_t SinglePlayerMenu_Glue(void);
void SinglePlayerMenu_ToggleProfiles(void);
void SinglePlayerMenu_SelectProfile(uint32_t index);
void SinglePlayerMenu_CreateProfile(void);
void SinglePlayerMenu_ChooseProfile(void);
void SinglePlayerMenu_ConfirmDeleteProfile(void);
void SinglePlayerMenu_DeleteProfile(void);
void SinglePlayerMenu_ShowCampaign(void);
void SinglePlayerMenu_ShowSavedGames(void);
void SinglePlayerMenu_SelectSavedGame(uint32_t index);
bool SinglePlayerMenu_PrepareSavedGameMap(cstring_t map);
void SinglePlayerMenu_LoadSelectedSave(void);
void SinglePlayerMenu_ConfirmDeleteSave(void);
void SinglePlayerMenu_DeleteSelectedSave(void);
void SinglePlayerMenu_BackCampaign(void);
void SinglePlayerMenu_LaunchCampaign(cstring_t name);
void SinglePlayerMenu_LaunchCampaignIndex(uint32_t index);
void SinglePlayerMenu_LaunchMissionIndex(uint32_t index);
void SinglePlayerMenu_SetDifficulty(uint32_t difficulty);
void SinglePlayerMenu_SetPlayMode(uint32_t mode); /* how a mission's button plays: 0 alone, 1 hosted on LAN */
void SinglePlayerMenu_SetCampaignMaps(uint32_t maps); /* the campaign screen's maps pop-up: 0 classic, 1 reforged */
void SinglePlayerMenu_SetCustomCampaign(cstring_t campaign); /* the .w3n ShowCustomCampaign opens */
void SinglePlayerMenu_ShowCustomCampaign(void);
void SinglePlayerMenu_BindDifficulty(frameDef_t *select, cstring_t command, uint32_t difficulty); /* items, title */
void SinglePlayerMenu_ShowDifficulty(frameDef_t *select, uint32_t difficulty); /* the pop-up's title */

/* custom_campaign.c: the Custom Campaign screen (#575) */
w3nInfo_t *UI_ReadCustomCampaign(cstring_t campaign, mapInfo_t *strings);
void CustomCampaign_SelectIndex(uint32_t index);
cstring_t CustomCampaign_Selected(void);
bool CustomCampaign_Playable(void);
void CustomCampaign_SetMissionDifficulty(void); /* what the selected campaign's missions play at, for the game */
void CustomCampaign_RegisterCommands(void); /* its list's and difficulty pop-up's */
bool CustomCampaign_Scene(w3nInfo_t const *info, string_t out, uint32_t size); /* its campaign screen's model */
void CustomCampaign_Ambient(w3nInfo_t const *info, cstring_t campaign, PATHSTR out);
void M_ShowCustomCampaignMenu(void);

void LAN_ShowCreate(void);
void LAN_ShowSinglePlayerCreate(void);
void LAN_ShowBrowser(void);
void LAN_ShowAdvancedOptions(uint32_t show);
void LAN_ShowLobbyClosed(void);
void LAN_RefreshMaps(void);
void LAN_RefreshLocalMaps(void);
void LAN_OpenMapsFolder(void);
frameDef_t *LAN_MapsFolderButton(frameDef_t *parent);
void LAN_SelectMapIndex(uint32_t index);
void LAN_OpenSelectedFolder(void);
void LAN_ActivateSelectedMap(void);
void LAN_ResetMapMemory(void);
void LAN_PrepareSkirmish(void);
uiMapListState_t *LAN_MapListState(void);
bool LAN_MapListKeyEvent(int key);
void LAN_AnimateMapList(int msec);
void LAN_StartSelectedMap(void);
void LAN_HostSavedGame(void);
void LAN_HostCampaignMission(cstring_t map_path);
void LAN_JoinSelectedGame(void);
void LAN_ApplyPlayerName(void);
bool LAN_IsSinglePlayerCreate(void);
void LAN_PickMap(cstring_t map_path);
uint32_t LAN_CountMapPlayers(mapInfo_t const *info);
bool LAN_ParseMapInfo(uiMapListItem_t *item);
void LAN_SetMapSearch(cstring_t text);
void LAN_SetMapSort(uint32_t sort);       /* a mapSort_t */
void LAN_SetMapPlayers(uint32_t players); /* at least this many player slots, 0 for any */

/* map_filter.c: the map lists' search box, sort and players popups (docs/map-browser.md#finding-a-map-on-disk) */
typedef struct {
    cstring_t text;  /* the popup entry's words */
    uint32_t value;  /* what choosing it sets */
} uiPopupChoice_t;
extern uiPopupChoice_t const ui_player_choices[]; /* Any Players, 2+ ... 12+: the local and online map lists' filter */
extern uint32_t const ui_player_choice_count;
frameDef_t *MapFilter_SearchBox(frameDef_t *parent, cstring_t name);
void MapFilter_Popups(frameDef_t *parent, frameDef_t **sort, frameDef_t **players);
void MapFilter_Follow(frameDef_t *box);
void MapFilter_ShowQuery(cstring_t text);
bool MapFilter_KeyEvent(int key);
void MapFilter_RegisterCommands(void); /* menu_maps_search, menu_maps_sort, menu_maps_players */
frameDef_t *UI_ClonePopupMenu(frameDef_t *parent, cstring_t name, cstring_t command);
frameDef_t *UI_PopupMenuOf(frameDef_t *popup);
void UI_SetPopupTitle(frameDef_t *popup, cstring_t text);

void OnlineBrowser_Select(uint32_t index);
void OnlineBrowser_Sort(uint32_t column);
void OnlineBrowser_SetSlots(uint32_t index);
void OnlineBrowser_SetMaps(uint32_t index);
void OnlineBrowser_RefreshNow(void);
void OnlineBrowser_Join(void);

void MapBrowser_Prepare(void);
void MapBrowser_Search(void);
void MapBrowser_More(void);
void MapBrowser_Back(void);
void MapBrowser_Select(uint32_t index);
void MapBrowser_SetSort(uint32_t index);
void MapBrowser_SetPlayers(uint32_t index);
void MapBrowser_Get(void);
frameDef_t *MapBrowser_OpenButton(frameDef_t *parent);

void ViewReplay_RegisterCommands(void); /* menu_view_replay's list commands and menu_replay_ended */
void LanLoad_Select(uint32_t index);
void LanLoad_Accept(void);

bool GameSetup_StartGame(void);
bool GameSetup_IsSkirmish(void);
/* One lobby row as Start counts it (game_setup_start.c): held by a player or a computer, and its team. */
typedef struct {
    bool taken;
    uint32_t team; /* LOBBY_TEAM_OBSERVER for a row that watches */
} lobbyStartRow_t;
cstring_t GameSetup_StartRefusal(lobbyStartRow_t const *rows, uint32_t count, bool free_teams);
void GameSetup_RefuseStart(frameDef_t *root, cstring_t key);
void GameSetup_StartOk_f(void);
frameDef_t const *GameSetup_StartBox(void);
void GameSetup_ResetNetwork(void);
void GameSetup_FollowNetwork(void); /* tell a LAN host where the game can be found (game_setup_network.c) */
bool GameSetup_IsLanLobby(void);
bool GameSetup_IsLanGuest(void);
bool GameSetup_IsLobbyGuest(void);
void GameSetup_MapSelectionChanged(void);
void GameSetup_LoadMap(cstring_t map_path);
void GameSetup_SetLoad(cstring_t name, saveLobby_t const *lobby);
void GameSetup_SetCampaign(cstring_t map_path); /* the next host's lobby plays this mission as its campaign */
void GameSetup_UpdateLobbySetup(lobbyState_t const *state);
void GameSetup_AddChatMessage(cstring_t text, bool own);
void GameSetup_SetSlotType(uint32_t slot, uint32_t row);
void GameSetup_SetSlotHandicap(uint32_t slot, uint32_t row);
void GameSetup_SetSlotRace(uint32_t slot, uint32_t value);
void GameSetup_OpenTeamMenu(uint32_t slot);
void GameSetup_SetSlotTeam(uint32_t slot, uint32_t team);
void GameSetup_SelectForce(uint32_t team);
void GameSetup_CycleSlotColor(uint32_t slot);
void GameSetup_ShowAdvancedOptions(uint32_t show);
void GameSetup_RegisterCommands(void);

// advanced_options.c: the Advanced Options pane of the custom game and LAN/Internet create screens
bool AdvancedOptions_Load(void);
struct AdvancedOptionsDisplay_s;
void AdvancedOptions_Summary(struct AdvancedOptionsDisplay_s const *display, uint32_t bits);
void AdvancedOptions_Bind(frameDef_t *container, bool multiplayer);
uint32_t AdvancedOptions_Bits(void);
void AdvancedOptions_Check(uint32_t index);
void AdvancedOptions_SetObservers(uint32_t row);
void AdvancedOptions_SetVisibility(uint32_t row);
void AdvancedOptions_SetDelay(uint32_t row);
void AdvancedOptions_SetEdition(uint32_t row); /* single player's custom game: 0 The Frozen Throne, 1 Reign of Chaos */
void AdvancedOptions_Edition_f(void);
/* The pane's console commands (menu_advanced_check, _observers, _visibility, _delay): their one row argument. */
void AdvancedOptions_Check_f(void);
void AdvancedOptions_Observers_f(void);
void AdvancedOptions_Visibility_f(void);
void AdvancedOptions_Delay_f(void);

#endif /* UI_SCREEN_H */
