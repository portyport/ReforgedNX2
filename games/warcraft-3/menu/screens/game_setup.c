/*
 * ui/screens/game_setup.c - LAN game lobby/player setup screen.
 */

#include <ctype.h>
#include <stdlib.h>

#ifndef _WIN32
#include <strings.h>
#endif
#if defined(__has_include)
#if __has_include(<SDL2/SDL_keycode.h>)
#include <SDL2/SDL_keycode.h>
#endif
#endif

#ifndef SDLK_RETURN
#define SDLK_RETURN 13
#define SDLK_KP_ENTER 1073741912
#endif

#include "../menu_local.h"
#include "../menu_screen.h"
#include "../generated/game_chatroom.h"
#include "../generated/advanced_options_display.h"
#include "../generated/map_info_pane.h"
#include "../generated/map_list_box.h"
#include "../generated/player_slot.h"
#include "../generated/skirmish.h"
#include "../generated/team_setup.h"
#include "common/difficulty.h"
#include "common/game_options.h"

#define GAME_SETUP_CHAT_LINE 384 // bytes; one chat line with colour tags (64-byte speaker + 256-byte text + |c/|r);
                                 // ChatTextArea's TextAreaMaxLines decides how many lines it keeps
#define GAME_SETUP_COLORS MAP_WIDE_PLAYER_SLOTS // team colours; a slot steps through TeamColor00-23, one per player of a
                                                // 1.29 map; the neutrals' 24-27 are not offered
#define GAME_SETUP_WATCH_ROWS 12 // lobby rows; 1.29.2's LAN lobby under Full Observers or Referees has 12, the map's
                                 // players' and then rows for observers (measured on 2- and 4-player maps)
#define GAME_SETUP_WATCH_ICON "UI\\Widgets\\EscMenu\\Human\\observer-icon.blp" // an observer's colour button: the eye

typedef struct {
    PlayerSlot_t frames;
    frameDef_t *name_text;
    frameDef_t *race_text;
    frameDef_t *handicap_text;
} gameSetupSlotRow_t;

typedef enum {
    GAME_SETUP_SLOT_OPEN,
    GAME_SETUP_SLOT_HUMAN,
    GAME_SETUP_SLOT_COMPUTER,
    GAME_SETUP_SLOT_CLOSED,
} gameSetupSlotType_t;

/* GlobalStrings.fdf names of a slot, by gameSetupSlotType_t and, for a computer, by wc3AiDifficulty_t. */
static cstring_t const slot_type_keys[] = { "OPEN", "PLAYER", NULL, "CLOSED" };
static cstring_t const computer_keys[WC3_AI_DIFFICULTY_COUNT] = { "COMPUTER_NEWBIE", "COMPUTER_NORMAL", "COMPUTER_INSANE" };

/* The name popup's rows in retail's order: Open, Closed, then a computer per AI level. The row index is what the
 * popup's command carries (menu_game_setup_slot_type <slot> <row>). */
static struct {
    gameSetupSlotType_t type;
    wc3AiDifficulty_t difficulty;
} const slot_rows[] = {
    { GAME_SETUP_SLOT_OPEN, WC3_AI_DIFFICULTY_NORMAL },
    { GAME_SETUP_SLOT_CLOSED, WC3_AI_DIFFICULTY_NORMAL },
    { GAME_SETUP_SLOT_COMPUTER, WC3_AI_DIFFICULTY_NEWBIE },
    { GAME_SETUP_SLOT_COMPUTER, WC3_AI_DIFFICULTY_NORMAL },
    { GAME_SETUP_SLOT_COMPUTER, WC3_AI_DIFFICULTY_INSANE },
};

#define GAME_SETUP_HANDICAP_NONE 100 // percent; a slot's handicap before its player picks one, as retail starts it

typedef struct {
    bool visible;
    uint32_t map_player;
    gameSetupSlotType_t type;
    playerRace_t race;
    uint32_t team;
    uint32_t color;
    wc3AiDifficulty_t difficulty; /* a computer's AI level; Normal for the other types */
    uint32_t handicap;            /* percent, read from the chosen HandicapPopupMenuMenu row */
    uint32_t picks;               /* a guest's: what the server says the slot's own player may change (LOBBY_PICK_*) */
    UINAME name;
} gameSetupSlotConfig_t;

/* One line of the lobby's slot list, top to bottom (GameSetup_BuildLines): the name of a W3I force, or the row of a
 * player slot under it. The list scrolls by lines; GameSetup_PlaceLine puts a line's frame where it shows. */
typedef struct {
    bool header;
    uint32_t index; /* the force in mapInfo_t.teams for a header, else the slot in setup.slots and setup.configs */
} gameSetupLine_t;

typedef struct {
    GameChatroom_t frames;
    TeamSetup_t team_setup; /* TeamSetup.fdf over TeamSetupContainer: its scrollbar moves the slot list */
    PlayerSlot_t slot_template;
    MapInfoPane_t map_info_template;
    AdvancedOptionsDisplay_t summary;
    MapInfoPane_t map_info_pane;
    MapListBox_t list_template;
    MapListBox_t list_box;
    frameDef_t *settings_label;
    frameDef_t *browse_button; /* Online Maps (screens/map_browser.c), below Game Settings */
    frameDef_t *folder_button; /* Maps Folder (screens/lan_join.c), below Online Maps */
    frameDef_t *search_box;    /* the map list's search (screens/map_filter.c), below Game Settings */
    /* Skirmish.fdf's MapInfoPanel/AdvancedOptionsPanel: the button under the map description swaps the map info for
     * AdvancedOptionsPane.fdf (advanced_options.c) in the same place; drawn beside GameChatroom on the custom game. */
    Skirmish_t skirmish_frames;
    bool skirmish; /* single-player custom game: map list on top, slots below */
    bool ready;
    PATHSTR map_path;
    UINAME map_name;
    UINAME host;         /* a guest's: the host player's name, the lobby's client-0 row (svc_lobby_setup); "" for none */
    mapInfo_t map_info;
    bool have_map_info;
    frameDef_t *root;
    frameDef_t *game_name;
    frameDef_t *start_button;
    frameDef_t *cancel_button;
    frameDef_t *team_container;
    bool applying_lobby;
    bool focus_chat;       /* focus ChatEditBox on first draw after entering a network lobby (GameChatroom TabFocusDefault) */
    bool have_lobby_state; /* false until the first svc_lobby_setup snapshot seeds seated[] without spurious join lines */
    struct {
        bool present;
        UINAME name;
    } seated[MAX_CLIENTS]; /* human clients present in the last svc_lobby_setup snapshot, keyed by client slot */
    bool starting;       /* the server's start countdown runs (svc_lobby_setup): the screen is locked */
    uint32_t countdown;  /* its last line, BZ_LOBBY_COUNTDOWN_FROM..1; 0 before the first */
    uint32_t local_slot; /* row of this player's own slot (no name popup), MAX_PLAYERS for none */
    uint32_t scroll;     /* first line shown at the top of TeamSetupContainer (GameSetup_Scroll, the scrollbar) */
    uint32_t teams;      /* a guest's: how many teams the host's lobby offers (svc_lobby_setup) */
    uint32_t options;    /* a guest's lobby options from svc_lobby_setup; the host reads its own (advanced_options.c) */
    char online_status[GAME_SETUP_CHAT_LINE]; /* the Internet service's state last written into the chat */
    uint32_t watch_at;   /* the host's first observer row (GameSetup_PopulateSlots appends them after the map's, so
                          * never row 0), 0: none */
    gameSetupLine_t lines[MAX_PLAYERS * 2]; /* every slot, each force with a slot under its name */
    uint32_t num_lines;
    frameDef_t *headers[MAX_PLAYERS]; /* a force's name over its slots, by force; spawned when first shown */
    gameSetupSlotRow_t slots[MAX_PLAYERS];
    gameSetupSlotConfig_t configs[MAX_PLAYERS];
} gameSetupState_t;

static cstring_t const setup_lf[] = {
    "TeamSetupContainer",
    "ChatTextArea",
    "ChatEditBox",
    NULL,
};

static gameSetupState_t setup;
/* The host's pick from Load Game (screens/lan_load.c), made before the screen loads: apart from `setup`, which
 * GameSetup_LoadScreen clears when a game cleared its frames. */
static struct {
    PATHSTR name;      /* the multiplayer save this lobby loads, "" for a new game */
    saveLobby_t lobby; /* its rows and options, fixed (GameSetup_PopulateSavedSlots) */
    PATHSTR campaign;  /* the campaign mission the campaign screen hosts (#1320), "" for a map from the list */
} setload;

extern uiScreen_t gameSetupScreen;
static void GameSetup_ApplyLayout(void);

static uint32_t GameSetup_CountPlayers(mapInfo_t const *info);
static void GameSetup_PublishLobby(void);
static void GameSetup_AppendText(string_t out, size_t out_size, size_t *used, cstring_t text);
static bool GameSetup_FixedPlayerSettings(void);
static bool GameSetup_GroupsByForce(void);
static bool GameSetup_MayPick(uint32_t slot, uint32_t pick);
static bool GameSetup_FixedComputer(uint32_t slot);
static void GameSetup_AppendLobbyPicks(string_t command, size_t command_size, size_t *used, uint32_t slot_count);
static cstring_t GameSetup_SlotTypeName(gameSetupSlotType_t type, wc3AiDifficulty_t difficulty, cstring_t human_name);

static bool GameSetup_LoadScreen(void) {
    bool ok = true;

    /* Frame trees survive a reload of the screen, so keep the built rows and bindings: rebuilding them on every
     * visit would exhaust the frame pool. Drop the state only when the trees it points into have been reset. */
    /* A game clears every frame (M_Shutdown) and the reload often puts GameChatroom where it was, so the rows cloned
     * into it are checked too: before, the host's next lobby after a game came up with no rows and no map pane. */
    if ((setup.frames.GameChatroom && UI_FindFrame("GameChatroom") != setup.frames.GameChatroom) ||
        (setup.slots[0].frames.PlayerSlot && UI_FindFrame("CreateGamePlayerSlot0") != setup.slots[0].frames.PlayerSlot)) {
        memset(&setup, 0, sizeof(setup));
    }
    ok = UI_EnsureFDF("UI\\FrameDef\\NetworkStrings.fdf") && ok;
    ok = GameChatroom_Load(&setup.frames) && ok;
    ok = AdvancedOptionsDisplay_Load(&setup.summary) && ok;
    ok = TeamSetup_Load(&setup.team_setup) && ok;
    ok = PlayerSlot_Load(&setup.slot_template) && ok;
    ok = MapInfoPane_Load(&setup.map_info_template) && ok;
    ok = MapListBox_Load(&setup.list_template) && ok;
    ok = Skirmish_Load(&setup.skirmish_frames) && ok;
    ok = AdvancedOptions_Load() && ok;
    return ok;
}

static void GameSetup_CopyString(string_t out, size_t out_size, cstring_t value) {
    if (!out || out_size == 0) {
        return;
    }
    snprintf(out, out_size, "%s", value ? value : "");
}

static cstring_t GameSetup_BaseName(cstring_t path) {
    cstring_t base = path;

    if (!path) {
        return "";
    }
    for (cstring_t p = path; *p; p++) {
        if (*p == '\\' || *p == '/') {
            base = p + 1;
        }
    }
    return base;
}

static frameDef_t *GameSetup_FindPopupTitleText(frameDef_t *popup) {
    frameDef_t *title;
    frameDef_t *text;

    if (!popup) {
        return NULL;
    }
    title = UI_FindChildFrame(popup, popup->Popup.TitleFrame);
    text = title ? UI_FindChildFrame(title, "StandardPopupMenuTitleTextTemplate") : NULL;
    return text ? text : title;
}

static void GameSetup_PositionPopupMenuParts(frameDef_t *popup) {
    frameDef_t *title;
    frameDef_t *arrow;
    float const inset = popup ? popup->Popup.ButtonInset : 0.0f;
    float arrow_width;
    float title_width;

    if (!popup) {
        return;
    }

    title = UI_FindChildFrame(popup, popup->Popup.TitleFrame);
    arrow = UI_FindChildFrame(popup, popup->Popup.ArrowFrame);
    arrow_width = arrow && arrow->Width > 0.0f ? arrow->Width : 0.011f;
    title_width = popup->Width - arrow_width - inset * 2.0f;

    if (title) {
        UI_SetSize(title, MAX(0.0f, title_width), popup->Height);
        UI_SetPoint(title, FRAMEPOINT_LEFT, popup, FRAMEPOINT_LEFT, inset, 0.0f);
    }
    if (arrow) {
        UI_SetPoint(arrow, FRAMEPOINT_RIGHT, popup, FRAMEPOINT_RIGHT, -inset, 0.0f);
    }
}

static void GameSetup_SetBackdropTexture(frameDef_t *frame, cstring_t name, bool decorate) {
    if (!frame) {
        return;
    }
    frame->Backdrop.Background = UI_LoadTexture(name, decorate);
    frame->Backdrop.BlendAll = true;
    frame->Color = COLOR32_WHITE;
}

static void GameSetup_SetTextIfPresent(frameDef_t *frame, cstring_t format, ...) {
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

static bool GameSetup_IsHost(void) {
    cstring_t connect = mi.Cvar_String("connect", "");

    return !connect || !connect[0];
}

/* A LAN lobby is a session: the host's own server, or a guest's connection to one. Leaving its screen ends it
 * (UI_RequestScreen). A single-player custom game has no session before Start, and an Internet room is left through
 * Online_Leave (menu_main, menu_online, menu_startserver). */
bool GameSetup_IsLanLobby(void) {
    return setup.ready && !setup.skirmish && strcmp(mi.Cvar_String("online_mode", "0"), "1");
}

/* A LAN guest's lobby exits (Cancel, Escape) return to the game list; the host's lead where they always did. */
bool GameSetup_IsLanGuest(void) { return GameSetup_IsLanLobby() && !GameSetup_IsHost(); }

/* Any network lobby guest (LAN or Internet): used on disconnect so Internet guests return to the online browser. */
bool GameSetup_IsLobbyGuest(void) { return setup.ready && !setup.skirmish && !GameSetup_IsHost(); }

/* 1.29.2 names a LAN game after its host, GlobalStrings' GAMENAME ("Local Game (ahosty)" in its lobby, measured, issue
 * #730). The host is its own player; a guest reads the host from the lobby's client-0 row, the host's loopback client
 * (sv_init.c). Without a host to name (a dedicated server) the game keeps the map's name, as before. */
static void GameSetup_ShowGameName(void) {
    cstring_t const host = GameSetup_IsHost() ? mi.Cvar_String("name", "Player") : setup.host;
    if (host[0]) GameSetup_SetTextIfPresent(setup.game_name, UI_GetString("GAMENAME"), host);
    else GameSetup_SetTextIfPresent(setup.game_name, "%s", setup.map_name[0] ? setup.map_name : "Local Game");
}

static bool GameSetup_CanStart(void) {
    bool const internet = !strcmp(mi.Cvar_String("online_mode", "0"), "1");
    /* A LAN host starts when every joined player has the map (sv_lobby_waiting, kept by the server). */
    bool const maps_ready = setup.skirmish || atoi(mi.Cvar_String("sv_lobby_waiting", "0")) == 0;
    return GameSetup_IsHost() && maps_ready && !setup.starting &&
           (!internet || (mi.Online_HostReady && mi.Online_HostReady()));
}

/* From the countdown's line `lock` on, as retail 1.29.2 does: Cancel at BZ_LOBBY_COUNTDOWN_CANCEL_LOCK, the race
 * popups at BZ_LOBBY_COUNTDOWN_RACE_LOCK (the server refuses a later race change itself). */
static bool GameSetup_CountdownLocks(uint32_t lock) { return setup.starting && setup.countdown && setup.countdown <= lock; }

/* One line of the server's start countdown, as retail writes it into the chat (GlobalStrings' TIMER_COUNTDOWN) with
 * UISounds' ChatroomTimerTick, the sound the retail executable names right after that string. */
static void GameSetup_CountdownLine(uint32_t number) {
    char text[GAME_SETUP_CHAT_LINE];

    snprintf(text, sizeof(text), UI_GetString("TIMER_COUNTDOWN"), (int)number);
    GameSetup_AddChatMessage(text, false);
    if (mi.PlaySoundByName) mi.PlaySoundByName("ChatroomTimerTick");
}

static void GameSetup_UpdateStartButton(void) {
    if (!setup.start_button) {
        return;
    }
    if (GameSetup_CanStart() && (!setup.skirmish || setup.map_path[0])) {
        UI_SetOnClick(setup.start_button, "menu_game_setup_start");
        UI_SetEnabled(setup.start_button, true);
    } else {
        setup.start_button->OnClick[0] = '\0';
        UI_SetEnabled(setup.start_button, false);
    }
}

/* The lobby's Random Races: 1.29.2's lobby then shows every slot's race as Random, without the popup's arrow. */
static uint32_t GameSetup_Options(void) {
    if (!GameSetup_IsHost()) return setup.options;
    return setload.name[0] ? setload.lobby.options : AdvancedOptions_Bits() | (setload.campaign[0] ? WC3_MAP_CAMPAIGN_SESSION : 0);
}
static bool GameSetup_RandomRaces(void) { return GameSetup_Options() & WC3_MAP_RANDOM_RACES; }

/* Full Observers and Referees seat players who watch (Observers on Defeat seats nobody in the lobby): the lobby grows
 * to GAME_SETUP_WATCH_ROWS rows and a player's team button gains the observers' entry, named for the option. */
static bool GameSetup_Watches(void) { return GameSetup_Options() & (WC3_MAP_OBSERVERS | WC3_MAP_REFEREES); }
static cstring_t GameSetup_WatcherName(void) {
    return UI_GetString(GameSetup_Options() & WC3_MAP_REFEREES ? "REFEREE" : "OBSERVER");
}

/* A row the host's lobby appended past the map's players: whoever takes it only watches. Counted from the rows the
 * lobby made, not from the map's players, so a lobby without map info has none. */
static bool GameSetup_WatchRow(uint32_t slot) { return setup.watch_at && slot >= setup.watch_at; }

/* A row that plays another row's map player with it (LOBBY_TEAM_SHARED, co-op campaign #558): it has no race, team,
 * colour or handicap of its own, and its team button reads retail's Allies column "Share Units". */
static bool GameSetup_SharedRow(uint32_t slot) {
    return slot < MAX_PLAYERS && setup.configs[slot].team == LOBBY_TEAM_SHARED;
}

/* 1.29.2 draws a popup the player cannot change as a plain box, without its arrow (measured, #827): its own name, the
 * other players' rows and the Open rows on a guest's screen, every row of a saved game's lobby; and a race under
 * Random Races or an observer's. `arrow` is the popup's own (PopupArrowFrame) when NULL. */
static void GameSetup_UpdateArrow(frameDef_t *popup, frameDef_t *arrow, bool hide) {
    if (popup) UI_SetHidden(arrow ? arrow : UI_FindChildFrame(popup, popup->Popup.ArrowFrame), popup->disabled || hide);
}

/* A row's popups as 1.29.2's LAN lobby enables them (measured, issue #572): each player its own race, team, colour
 * and handicap where the map leaves them open (GameSetup_MayPick), the host also every computer's and the name popup
 * of every slot but its own (open, close, kick). Another player's choices are disabled for the host too. */
static void GameSetup_UpdateSlotControlState(gameSetupSlotRow_t *row) {
    /* read once: GCC 15's -O2 re-read it after UI_SetEnabled and warned of a NULL frame (stringop-overread) */
    frameDef_t *name = row ? row->frames.NameMenu : NULL;
    uint32_t index;
    bool local;

    if (!row || !row->frames.PlayerSlot || !name) {
        return;
    }
    index = (uint32_t)(row - setup.slots), local = index == setup.local_slot;
    /* Retail shows the player's own slot as a plain name field: the disabled backdrop without the arrow. */
    bool const fixed = setload.name[0] || GameSetup_FixedComputer(index);
    UI_SetEnabled(name, GameSetup_IsHost() && !setup.starting && !local && !fixed);
    UI_SetEnabled(row->frames.RaceMenu, GameSetup_MayPick(index, LOBBY_PICK_RACE));
    UI_SetEnabled(row->frames.TeamButton, GameSetup_MayPick(index, LOBBY_PICK_TEAM));
    UI_SetEnabled(row->frames.ColorButton, GameSetup_MayPick(index, LOBBY_PICK_COLOR));
    UI_SetEnabled(row->frames.HandicapMenu, GameSetup_MayPick(index, LOBBY_PICK_HANDICAP));
    GameSetup_UpdateArrow(name, NULL, false);
    GameSetup_UpdateArrow(row->frames.RaceMenu, NULL,
                          GameSetup_RandomRaces() || setup.configs[index].team == LOBBY_TEAM_OBSERVER);
    GameSetup_UpdateArrow(row->frames.TeamButton, row->frames.TeamButtonArrow, false);
    GameSetup_UpdateArrow(row->frames.ColorButton, row->frames.ColorButtonArrow, false);
    GameSetup_UpdateArrow(row->frames.HandicapMenu, NULL, false);
}

/* Resolve a WC3 chat colour prefix from NetworkStrings.fdf, falling back only when a minimal fixture omits it. */
static cstring_t GameSetup_ChatColor(cstring_t key, cstring_t fallback) {
    cstring_t const value = UI_GetString(key);
    return value && value[0] == '|' && (value[1] == 'c' || value[1] == 'C') ? value : fallback;
}

static bool GameSetup_HasLeadingColor(cstring_t text) {
    if (!text || text[0] != '|' || (text[1] != 'c' && text[1] != 'C')) return false;
    FOR_LOOP(i, 8) if (!isxdigit((unsigned char)text[2 + i])) return false;
    return true;
}

/* Clears ChatTextArea history, any unsent ChatEditBox draft, and prior lobby occupancy tracking across sessions
 * (#2781: frame trees survive across lobby visits, so stale chat lines persisted into the next lobby). */
static void GameSetup_ClearChat(void) {
    UI_TextAreaClear(setup.frames.ChatTextArea);
    if (setup.frames.ChatEditBox) UI_SetEditValue(setup.frames.ChatEditBox, "");
    setup.have_lobby_state = false;
    memset(setup.seated, 0, sizeof(setup.seated));
    setup.online_status[0] = '\0';
}

/* Retail 1.29.2 CGameChatroom emits NETMESSAGE_PLAYERJOINED/LEFT (grey #AAAAAA) as players join or leave a lobby.
 * Track occupancy by client index rather than slot row so moving seats between forces emits no spurious notice. */
static void GameSetup_AnnounceLobbyOccupancy(lobbyState_t const *state) {
    struct { bool present; UINAME name; } now[MAX_CLIENTS] = { 0 };
    uint32_t const local_client = state->local_slot < state->slot_count ? state->slots[state->local_slot].client : MAX_CLIENTS;
    char line[GAME_SETUP_CHAT_LINE];

    FOR_LOOP(i, MIN(state->slot_count, (uint32_t)MAX_PLAYERS)) {
        lobbySlot_t const *slot = &state->slots[i];
        if (!slot->visible || !slot->occupied || slot->type != LOBBY_SLOT_HUMAN || slot->client >= MAX_CLIENTS)
            continue;
        now[slot->client].present = true;
        GameSetup_CopyString(now[slot->client].name, sizeof(now[slot->client].name),
                             slot->name[0] ? slot->name : UI_GetString("PLAYER"));
    }
    if (setup.have_lobby_state) {
        cstring_t const joined = UI_GetString("NETMESSAGE_PLAYERJOINED");
        cstring_t const left = UI_GetString("NETMESSAGE_PLAYERLEFT");
        cstring_t const join_fmt = strstr(joined, "%s") ? joined : "|CFFAAAAAA%s has joined the game.";
        cstring_t const leave_fmt = strstr(left, "%s") ? left : "|CFFAAAAAA%s has left the game.";

        FOR_LOOP(c, MAX_CLIENTS) {
            if (c == local_client) continue;
            if (!setup.seated[c].present && now[c].present) {
                snprintf(line, sizeof(line), join_fmt, now[c].name);
                GameSetup_AddChatMessage(line, false);
            } else if (setup.seated[c].present && !now[c].present) {
                snprintf(line, sizeof(line), leave_fmt, setup.seated[c].name);
                GameSetup_AddChatMessage(line, false);
            }
        }
    }
    memcpy(setup.seated, now, sizeof(setup.seated));
    setup.have_lobby_state = true;
}

/* One line into GameChatroom's TEXTAREA, matching retail 1.29.2 CGameChatroom colours (#2822):
 * - player chat (both own and remote, "<speaker>: <message>"): gold speaker+colon (CHATCOLOR_TALK_USER, |CFFFED312)
 *   followed by |R and white message body (ChatTextArea base colour);
 * - pre-coloured lines (TIMER_COUNTDOWN, NETMESSAGE_PLAYERJOINED/LEFT): kept as authored;
 * - unprefixed system/status notices (e.g. map transfer): CHATCOLOR_INFO_MESSAGE (|CFF80D8FF).
 * Previously wrapped every line in own ? |cffffffff : |cffffcc00. Trailing |r prevents colour bleed across lines. */
void GameSetup_AddChatMessage(cstring_t text, bool own) {
    char clean[GAME_SETUP_CHAT_LINE], line[GAME_SETUP_CHAT_LINE + 32];
    cstring_t colon;
    (void)own;

    if (setup.skirmish || !text || !text[0] || !setup.frames.ChatTextArea) return;
    snprintf(clean, sizeof(clean), "%s", text);
    for (char *p = clean; *p; p++)
        if (*p == '\r' || *p == '\n') *p = ' ';
    if (GameSetup_HasLeadingColor(clean)) {
        snprintf(line, sizeof(line), "%s|r", clean);
    } else if ((colon = strstr(clean, ": ")) && colon > clean && (size_t)(colon - clean) < sizeof(UINAME) &&
               !memchr(clean, '|', (size_t)(colon - clean))) {
        snprintf(line, sizeof(line), "%.10s%.*s:|R %s|r", GameSetup_ChatColor("CHATCOLOR_TALK_USER", "|CFFFED312"),
                 (int)(colon - clean), clean, colon + 2);
    } else {
        snprintf(line, sizeof(line), "%.10s%s|r", GameSetup_ChatColor("CHATCOLOR_INFO_MESSAGE", "|CFF80D8FF"), clean);
    }
    UI_TextAreaAddText(setup.frames.ChatTextArea, line);
}

/* The Internet service's state (hosting, how a guest reaches the host, an error) as a chat notice, once per change. It
 * replaced the Game Name each frame, and a longer one ran over that row's label (issue #2910). The notice brings its
 * colour, as an error such as "create game: ..." would otherwise read as a player's line. */
static void GameSetup_ShowOnlineStatus(void) {
    char line[GAME_SETUP_CHAT_LINE];
    cstring_t const status = mi.Online_Status && !strcmp(mi.Cvar_String("online_mode", "0"), "1") ? mi.Online_Status() : NULL;
    if (!status || !strcmp(status, setup.online_status)) return;
    GameSetup_CopyString(setup.online_status, sizeof(setup.online_status), status);
    snprintf(line, sizeof(line), "%.10s%s", GameSetup_ChatColor("CHATCOLOR_INFO_MESSAGE", "|CFF80D8FF"), status);
    GameSetup_AddChatMessage(line, false);
}

/* PlayerSlot.fdf lays the row out (DownloadValue, then name, race, team, colour and handicap at their authored
 * widths); the screen only fills the popups. Their rows are the FDF's own where it has them: the race rows are
 * RANDOM, HUMAN, ORC, UNDEAD, NIGHT_ELF, the playerRace_t order the row index carries. */
static void GameSetup_SetupSlotRow(gameSetupSlotRow_t *slot) {
    uint32_t const index = (uint32_t)(slot - setup.slots);
    frameDef_t *const button = slot ? slot->frames.TeamButton : NULL;
    frameDef_t *team;

    if (!slot || !slot->frames.PlayerSlot) {
        return;
    }

    slot->name_text = GameSetup_FindPopupTitleText(slot->frames.NameMenu);
    slot->race_text = GameSetup_FindPopupTitleText(slot->frames.RaceMenu);

    GameSetup_PositionPopupMenuParts(slot->frames.NameMenu);
    GameSetup_PositionPopupMenuParts(slot->frames.RaceMenu);
    if (slot->frames.NamePopupMenuMenu) {
        UI_MenuClearItems(slot->frames.NamePopupMenuMenu);
        FOR_LOOP(i, sizeof(slot_rows) / sizeof(*slot_rows))
            UI_MenuAddItem(slot->frames.NamePopupMenuMenu,
                           GameSetup_SlotTypeName(slot_rows[i].type, slot_rows[i].difficulty, NULL), (int32_t)i);
        UI_SetOnClick(slot->frames.NamePopupMenuMenu, "menu_game_setup_slot_type %u", (unsigned)index);
        UI_SetHidden(slot->frames.NamePopupMenuMenu, true);
    }
    if (slot->frames.RacePopupMenuMenu) {
        UI_SetOnClick(slot->frames.RacePopupMenuMenu, "menu_game_setup_slot_race %u", (unsigned)index);
        UI_SetHidden(slot->frames.RacePopupMenuMenu, true);
    }
    if (slot->frames.HandicapPopupMenuMenu) {
        /* The FDF's own rows (PERCENT_100 ... PERCENT_50); the command carries the row, its text the percentage. */
        slot->handicap_text = GameSetup_FindPopupTitleText(slot->frames.HandicapMenu);
        UI_SetOnClick(slot->frames.HandicapPopupMenuMenu, "menu_game_setup_slot_handicap %u", (unsigned)index);
        UI_SetHidden(slot->frames.HandicapPopupMenuMenu, true);
    }
    /* PlayerSlot.fdf's TeamButton is a BUTTON; 1.29.2 opens a list of the teams from it (#1204). Its list is a copy of
     * the name popup's menu, owned by the button (Popup.MenuFrame), and its rows carry the team. */
    if (button && slot->frames.NamePopupMenuMenu && (team = UI_CloneFrameTree(slot->frames.NamePopupMenuMenu, button))) {
        snprintf(team->Name, sizeof(team->Name), "TeamPopupMenuMenu");
        snprintf(button->Popup.MenuFrame, sizeof(button->Popup.MenuFrame), "%s", team->Name);
        UI_SetOnClick(team, "menu_game_setup_slot_team %u %%u", (unsigned)index);
    }
    UI_SetOnClick(button, "menu_game_setup_slot_team_menu %u", (unsigned)index);
    UI_SetOnClick(slot->frames.ColorButton, "menu_game_setup_slot_color_next %u", (unsigned)index);
}

/* Rows are placed by GameSetup_DrawSlotConfig, which knows the scroll position. */
static void GameSetup_BuildSlotRows(void) {
    if (!setup.team_container || !setup.slot_template.PlayerSlot || setup.slots[0].frames.PlayerSlot) {
        return;
    }

    FOR_LOOP(i, MAX_PLAYERS) {
        gameSetupSlotRow_t *slot = &setup.slots[i];
        frameDef_t *row;

        row = UI_CloneFrameTree(setup.slot_template.PlayerSlot, setup.team_container);
        if (!row || !PlayerSlot_Bind(&slot->frames, row)) {
            return;
        }
        snprintf(slot->frames.PlayerSlot->Name, sizeof(slot->frames.PlayerSlot->Name), "CreateGamePlayerSlot%u", (unsigned)i);
        UI_SetSize(slot->frames.PlayerSlot, 0.46375f, slot->frames.PlayerSlot->Height > 0.0f ? slot->frames.PlayerSlot->Height : 0.025f);
        GameSetup_SetupSlotRow(slot);
        UI_SetHidden(slot->frames.PlayerSlot, true);
    }
}

static void GameSetup_ClearSlots(void) {
    FOR_LOOP(i, MAX_PLAYERS) {
        if (setup.slots[i].frames.PlayerSlot) {
            UI_SetHidden(setup.slots[i].frames.PlayerSlot, true);
        }
    }
}

/* The race popup's own FDF row for a race (its rows follow playerRace_t). */
static cstring_t GameSetup_RaceName(gameSetupSlotRow_t const *row, playerRace_t race) {
    frameDef_t const *menu = row->frames.RacePopupMenuMenu;

    if (!menu || (uint32_t)race >= menu->Menu.ItemCount) {
        fprintf(stderr, "GameSetup_RaceName: RacePopupMenuMenu has no row %u\n", (unsigned)race);
        return "";
    }
    return menu->Menu.Items[race].text;
}

/* The percentage a handicap row stands for, read from its GlobalStrings text ("70%"; the fixture's "Fixture 70%"),
 * so the FDF and the strings stay the only source of the offered values. 0 when the row has no number. */
static uint32_t GameSetup_HandicapRowPercent(frameDef_t const *menu, uint32_t row) {
    cstring_t digits = menu && row < menu->Menu.ItemCount ? strpbrk(menu->Menu.Items[row].text, "0123456789") : NULL;
    return digits ? (uint32_t)atoi(digits) : 0;
}

/* The handicap popup's row for a percentage, which titles the closed popup. */
static cstring_t GameSetup_HandicapName(gameSetupSlotRow_t const *row, uint32_t handicap) {
    frameDef_t const *menu = row->frames.HandicapPopupMenuMenu;

    FOR_LOOP(i, menu ? menu->Menu.ItemCount : 0)
        if (GameSetup_HandicapRowPercent(menu, i) == handicap) return menu->Menu.Items[i].text;
    fprintf(stderr, "GameSetup_HandicapName: HandicapPopupMenuMenu has no %u%% row\n", (unsigned)handicap);
    return "";
}

static cstring_t GameSetup_SlotTypeName(gameSetupSlotType_t type, wc3AiDifficulty_t difficulty, cstring_t human_name) {
    if (type == GAME_SETUP_SLOT_HUMAN && human_name && human_name[0]) {
        return human_name;
    }
    if (type == GAME_SETUP_SLOT_COMPUTER) {
        return UI_GetString(computer_keys[difficulty < WC3_AI_DIFFICULTY_COUNT ? difficulty : WC3_AI_DIFFICULTY_NORMAL]);
    }
    return UI_GetString(slot_type_keys[type <= GAME_SETUP_SLOT_CLOSED ? type : GAME_SETUP_SLOT_OPEN]);
}

static void GameSetup_AppendText(string_t out, size_t out_size, size_t *used, cstring_t text) {
    size_t len;

    if (!out || !used || !text || *used >= out_size) {
        return;
    }
    len = strlen(text);
    if (len >= out_size - *used) {
        len = out_size - *used - 1;
    }
    memcpy(out + *used, text, len);
    *used += len;
    out[*used] = '\0';
}

static void GameSetup_AppendQuotedValue(string_t out, size_t out_size, size_t *used, cstring_t value) {
    GameSetup_AppendText(out, out_size, used, "\"");
    for (cstring_t p = value ? value : ""; *p; p++) {
        char ch[2] = { *p, '\0' };

        if (*p == '\n' || *p == '\r') {
            GameSetup_AppendText(out, out_size, used, " ");
            continue;
        }
        if (*p == '"' || *p == '\\') {
            GameSetup_AppendText(out, out_size, used, "\\");
        }
        GameSetup_AppendText(out, out_size, used, ch);
    }
    GameSetup_AppendText(out, out_size, used, "\"");
}

static void GameSetup_AppendMapCommand(string_t out, size_t out_size, size_t *used, cstring_t map_path) {
    GameSetup_AppendText(out, out_size, used, "map ");
    GameSetup_AppendQuotedValue(out, out_size, used, map_path);
    GameSetup_AppendText(out, out_size, used, "\n");
}

static uint32_t GameSetup_LobbySlotCount(void) {
    uint32_t slot_count = 0;

    FOR_LOOP(i, MAX_PLAYERS) {
        if (setup.configs[i].visible) {
            slot_count++;
        }
    }
    return slot_count;
}

static void GameSetup_AppendLobbyConfig(string_t command, size_t command_size, size_t *used) {
    uint32_t slot_count = GameSetup_LobbySlotCount();
    char text[128];

    snprintf(text, sizeof(text), "lobby_config %u %u ",
             (unsigned)LAN_SelectedGameSpeed(),
             (unsigned)slot_count);
    GameSetup_AppendText(command, command_size, used, text);
    GameSetup_AppendQuotedValue(command, command_size, used,
                                setup.map_name[0] ? setup.map_name : setup.map_path);
    /* The host's Advanced Options (advanced_options.c) as 1.29.2's map flags; every guest's lobby carries them. */
    snprintf(text, sizeof(text), "\nlobby_options 0x%x\n", (unsigned)GameSetup_Options());
    GameSetup_AppendText(command, command_size, used, text);
}

static void GameSetup_AppendLobbySlot(string_t command, size_t command_size, size_t *used, uint32_t slot) {
    gameSetupSlotConfig_t const *config;
    char text[256];

    if (slot >= MAX_PLAYERS) {
        return;
    }
    config = &setup.configs[slot];
    snprintf(text, sizeof(text),
             "lobby_slot %u %u %u %u %u %u %u %u %u ",
             (unsigned)slot,
             (unsigned)(config->visible ? 1 : 0),
             (unsigned)config->map_player,
             (unsigned)config->type,
             (unsigned)(GameSetup_RandomRaces() ? kPlayerRaceNone : config->race), /* Random Races: every slot Random */
             (unsigned)config->team,
             (unsigned)config->color,
             (unsigned)config->difficulty,
             (unsigned)config->handicap);
    GameSetup_AppendText(command, command_size, used, text);
    GameSetup_AppendQuotedValue(command, command_size, used, config->name[0] ? config->name :
                                GameSetup_SlotTypeName(config->type, config->difficulty, NULL));
    GameSetup_AppendText(command, command_size, used, "\n");
}

static void GameSetup_PublishSlot(uint32_t slot) {
    char command[512];
    size_t used = 0;

    if (!GameSetup_IsHost() || setup.skirmish || setup.applying_lobby || !setup.map_path[0]) {
        return;
    }
    command[0] = '\0';
    GameSetup_AppendLobbySlot(command, sizeof(command), &used, slot);
    mi.Cmd_ExecuteText(command);
}

static void GameSetup_PublishLobby(void) {
    char command[8192]; /* as GameSetup_StartGame's: 24 slot lines with 79-character names outgrow 2048 bytes */
    size_t used = 0;
    uint32_t slot_count;

    /* Single-player browsing stays local; the lobby is created by Start (GameSetup_StartGame). */
    if (!GameSetup_IsHost() || setup.skirmish || setup.applying_lobby || !setup.map_path[0]) {
        return;
    }
    command[0] = '\0';
    GameSetup_AppendText(command, sizeof(command), &used, "lobby_prepare ");
    GameSetup_AppendQuotedValue(command, sizeof(command), &used, setup.map_path);
    GameSetup_AppendText(command, sizeof(command), &used, "\n");
    GameSetup_AppendLobbyConfig(command, sizeof(command), &used);
    slot_count = GameSetup_LobbySlotCount();
    FOR_LOOP(i, slot_count) {
        GameSetup_AppendLobbySlot(command, sizeof(command), &used, i);
    }
    GameSetup_AppendLobbyPicks(command, sizeof(command), &used, slot_count);
    if (setload.name[0]) { /* after lobby_prepare, which starts a new lobby: the save it loads (server/sv_lobby_load.c) */
        GameSetup_AppendText(command, sizeof(command), &used, "lobby_load ");
        GameSetup_AppendQuotedValue(command, sizeof(command), &used, setload.name);
        GameSetup_AppendText(command, sizeof(command), &used, "\n");
    }
    mi.Cmd_ExecuteText(command);
}

static void GameSetup_SubmitChat(void) {
    cstring_t text;
    char command[512];
    size_t used = 0;

    if (setup.skirmish || !UI_EditHasFocus(setup.frames.ChatEditBox)) {
        return; /* the solo screen has no lobby yet to talk to */
    }
    text = UI_EditValue(setup.frames.ChatEditBox);
    if (!text || !text[0]) {
        return;
    }

    command[0] = '\0';
    GameSetup_AppendText(command, sizeof(command), &used, "lobby_say ");
    GameSetup_AppendQuotedValue(command, sizeof(command), &used, text);
    GameSetup_AppendText(command, sizeof(command), &used, "\n");
    if (GameSetup_IsHost()) {
        mi.Cmd_ExecuteText(command);
    } else if (mi.ServerCommand) {
        mi.ServerCommand(command);
    }
    /* Retail 1.29.2 CGameChatroom clears ChatEditBox text on Enter but keeps focus so consecutive messages
     * can be typed without re-clicking (#2822; previously called UI_ClearEditFocus here). */
    UI_SetEditValue(setup.frames.ChatEditBox, "");
}

static void GameSetup_ResolveMapString(cstring_t raw, string_t out, uint32_t out_size) {
    if (!out || out_size == 0) {
        return;
    }
    out[0] = '\0';
    if (!raw || !raw[0]) {
        return;
    }
    UI_ResolveMapInfoString(&setup.map_info, raw, out, out_size);
    UI_SanitizeMapInfoText(out);
}

static void GameSetup_UseResolvedMapTitle(void) {
    UINAME title;

    if (!setup.have_map_info || !setup.map_info.mapName) {
        return;
    }
    GameSetup_ResolveMapString(setup.map_info.mapName, title, sizeof(title));
    if (title[0]) {
        snprintf(setup.map_name, sizeof(setup.map_name), "%s", title);
    }
}

/* The local player is named by the profile (the `name` cvar the Single Player profile screen sets); an open slot
 * keeps the W3I player name; other slots are named after their type, as retail names a computer "Computer (Normal)". */
static void GameSetup_SlotName(mapPlayer_t const *player, gameSetupSlotConfig_t const *config, string_t out,
                               uint32_t out_size) {
    gameSetupSlotType_t const type = config->type;
    cstring_t name;

    if (type == GAME_SETUP_SLOT_HUMAN) {
        name = mi.Cvar_String("name", "");
        snprintf(out, out_size, "%s", name && name[0] ? name : UI_GetString("PLAYER"));
        return;
    }
    out[0] = '\0';
    if (type == GAME_SETUP_SLOT_OPEN && player) {
        GameSetup_ResolveMapString(player->playerName, out, out_size);
    }
    if (!out[0]) {
        snprintf(out, out_size, "%s", GameSetup_SlotTypeName(type, config->difficulty, NULL));
    }
}

static uint32_t GameSetup_ForceForPlayer(mapInfo_t const *info, uint32_t player_index) {
    if (!info || !info->teams) {
        return player_index;
    }

    FOR_LOOP(i, info->num_teams) {
        if (info->teams[i].playerMasks & (1u << player_index)) {
            return i;
        }
    }
    return player_index;
}

static bool GameSetup_FixedPlayerSettings(void) {
    return setup.have_map_info &&
           (setup.map_info.flags & fixed_player_setting_for_custom_forces) != 0;
}

/* Only a computer supplied by the map locks the name. The host can replace one added to a User slot. */
static bool GameSetup_FixedComputer(uint32_t slot) {
    uint32_t const p = setup.configs[slot].map_player;
    return GameSetup_FixedPlayerSettings() && p < MAX_PLAYERS &&
           setup.map_info.players[p].playerType == kPlayerTypeComputer;
}

/* The map's player rows: a lobby's observer rows add no team (1.29.2: "Team 1..4, Referee" on 4 + 8 rows). */
static uint32_t GameSetup_PlayerRowCount(void) {
    uint32_t count = 0;

    FOR_LOOP(i, MAX_PLAYERS) count += setup.configs[i].visible && !GameSetup_WatchRow(i) && !GameSetup_SharedRow(i);
    return count;
}

/* A map with custom forces lists its slots under each force's name, as the original does; a melee map, and a map
 * without forces, is one plain list whose players pick their teams. */
static bool GameSetup_GroupsByForce(void) {
    return setup.have_map_info && (setup.map_info.flags & use_custom_forces) && !(setup.map_info.flags & melee_map);
}

static uint32_t GameSetup_DefaultTeamForSlot(mapInfo_t const *info, uint32_t map_player, uint32_t row_index) {
    return GameSetup_GroupsByForce() ? GameSetup_ForceForPlayer(info, map_player) : row_index;
}

/* The slot list from top to bottom: each force that has a slot, its name first, then the slots of no force (none
 * in a map's own lobby; a plain list is all of them). Under forces the observer rows come last under "Observers:", as
 * 1.29.2's WarChasers lobby shows them (2026-12-13), whichever force the W3I's masks give their map players; their
 * header is line group `forces`, which the slots of no force never head. A free map's observer rows have no header. */
static void GameSetup_BuildLines(void) {
    uint32_t const forces = GameSetup_GroupsByForce() ? MIN(setup.map_info.num_teams, MAX_PLAYERS) : 0;

    setup.num_lines = 0;
    FOR_LOOP(force, forces + 2) {
        bool headed = force == forces;

        FOR_LOOP(i, MAX_PLAYERS) {
            uint32_t const mask = 1u << setup.configs[i].map_player;
            bool const watch = forces && forces < MAX_PLAYERS && setup.configs[i].team == LOBBY_TEAM_OBSERVER;
            uint32_t own = 0;

            while (own < forces && !(setup.map_info.teams[own].playerMasks & mask)) own++;
            if (!setup.configs[i].visible || (watch ? forces + 1 : own) != force)
                continue;
            if (!headed)
                setup.lines[setup.num_lines++] = MAKE(gameSetupLine_t, .header = true, .index = MIN(force, forces));
            headed = true;
            setup.lines[setup.num_lines++] = MAKE(gameSetupLine_t, .index = i);
        }
    }
}

static uint32_t GameSetup_SlotLine(uint32_t slot) {
    FOR_LOOP(i, setup.num_lines)
        if (!setup.lines[i].header && setup.lines[i].index == slot) return i;
    return setup.num_lines;
}

/* The teams there are: a plain list's one per player row, a map's forces where it groups its slots by them. */
static uint32_t GameSetup_SelectableTeamCount(void) {
    uint32_t count = GameSetup_GroupsByForce() ? MIN(setup.map_info.num_teams, MAX_PLAYERS) : GameSetup_PlayerRowCount();

    if (count == 0 && setup.have_map_info) {
        count = GameSetup_CountPlayers(&setup.map_info);
    }
    return MAX(1, count);
}

/* The teams a player picks from: the host's screen counts the map's, a guest's has the host's count from the server. */
static uint32_t GameSetup_TeamCount(void) { return GameSetup_IsHost() ? GameSetup_SelectableTeamCount() : MAX(1, setup.teams); }

/* What a slot's own player may change (LOBBY_PICK_*), as 1.29.2 decides it from the map: everything on a free map;
 * under Fixed Player Settings the handicap, and the race where the W3I marks the player race-selectable (as
 * amended by config), except that a fixed computer has no handicap pick. Random Races locks every race. The team is the
 * slot's force, and picking another moves the player to an open slot of it (LOBBY_PICK_SEAT; 1.29.2 on WarChasers,
 * fixed settings or not, issue #634). Under Full Observers or Referees a player who picks its team or force may also
 * watch. Under forces watching is a seat too: 1.29.2 on WarChasers (2026-12-13, issue #556) moves the player to the
 * first open observer row, whose team popup lists the forces again; on a free map's observer row the player only
 * watches. The host's screen works it out and publishes it (lobby_picks) for whoever takes the slot; a guest's has it
 * from the server. */
static uint32_t GameSetup_SlotPicks(uint32_t slot) {
    gameSetupSlotConfig_t const *config = &setup.configs[slot];
    mapPlayer_t const *player = config->map_player < MAX_PLAYERS ? &setup.map_info.players[config->map_player] : NULL;
    bool const fixed = GameSetup_FixedPlayerSettings(), seat = GameSetup_GroupsByForce();
    bool const race = !GameSetup_RandomRaces() && (!fixed || (player && player->flags & race_selectable));
    bool const team = !fixed && !seat;

    if (!GameSetup_IsHost()) return config->picks;
    if (setload.name[0] || GameSetup_SharedRow(slot)) return 0; /* 1.29.2's load lobby locks every row */
    if (GameSetup_WatchRow(slot)) return seat ? LOBBY_PICK_TEAM | LOBBY_PICK_SEAT | LOBBY_PICK_OBSERVE : 0;
    if (GameSetup_FixedComputer(slot)) return race ? LOBBY_PICK_RACE : 0;
    return LOBBY_PICK_HANDICAP | (race ? LOBBY_PICK_RACE : 0) | (fixed ? 0 : LOBBY_PICK_COLOR) |
           (team || seat ? LOBBY_PICK_TEAM : 0) | (seat ? LOBBY_PICK_SEAT : 0) |
           ((team || seat) && GameSetup_Watches() ? LOBBY_PICK_OBSERVE : 0);
}

/* Whether this player makes the slot's choices: each player its own slot, the host also every computer's. Nobody
 * picks for an Open or a Closed slot (1.29.2, measured #930; the host here once set an Open slot's handicap and race):
 * its player, once one takes it, picks for it. */
static bool GameSetup_ChoosesFor(uint32_t slot) {
    return slot == setup.local_slot || (GameSetup_IsHost() && setup.configs[slot].type == GAME_SETUP_SLOT_COMPUTER);
}

/* Whether this player may change the slot's `pick` now: its choice, left open by the map, and not yet locked by the
 * start countdown (everything at Start, the race from the BZ_LOBBY_COUNTDOWN_RACE_LOCK line). An observer has only
 * its team button (1.29.2: race, colour and handicap show Observer, the eye and N/A). */
static bool GameSetup_MayPick(uint32_t slot, uint32_t pick) {
    if (slot >= MAX_PLAYERS || !setup.configs[slot].visible) return false;
    gameSetupSlotType_t const type = setup.configs[slot].type;
    bool const fixed = GameSetup_FixedPlayerSettings();
    /* A User slot keeps its published picks for the next player. The host used to be able to handicap
     * a computer there, even while the slot was Closed (#1028, #1052). Only humans pick under fixed settings. */
    if (pick == LOBBY_PICK_HANDICAP && (type == GAME_SETUP_SLOT_OPEN || (fixed && type != GAME_SETUP_SLOT_HUMAN)))
        return false;
    bool const locked = pick == LOBBY_PICK_RACE ? GameSetup_CountdownLocks(BZ_LOBBY_COUNTDOWN_RACE_LOCK) : setup.starting;
    bool const watching = setup.configs[slot].team == LOBBY_TEAM_OBSERVER;
    /* A fixed User row offers its scripted race choice only once someone takes the seat. */
    if (pick == LOBBY_PICK_RACE && fixed && (type == GAME_SETUP_SLOT_OPEN || type == GAME_SETUP_SLOT_CLOSED))
        return false;
    /* A move between forces needs a player in the slot: an open slot or a computer has nobody to move. */
    bool const seated = pick != LOBBY_PICK_TEAM || !(GameSetup_SlotPicks(slot) & LOBBY_PICK_SEAT) ||
                        type == GAME_SETUP_SLOT_HUMAN;
    return !locked && GameSetup_ChoosesFor(slot) &&
           (GameSetup_SlotPicks(slot) & pick) && (!watching || pick == LOBBY_PICK_TEAM) && seated;
}

/* Whether another playing slot (a player's or a computer's) shows the colour; an observer plays no colour. */
static bool GameSetup_ColorHeld(uint32_t slot, uint32_t color) {
    FOR_LOOP(i, MAX_PLAYERS) {
        gameSetupSlotConfig_t const *other = &setup.configs[i];
        if (i != slot && other->visible && other->color == color && other->team != LOBBY_TEAM_OBSERVER &&
            !GameSetup_SharedRow(i) &&
            (other->type == GAME_SETUP_SLOT_HUMAN || other->type == GAME_SETUP_SLOT_COMPUTER))
            return true;
    }
    return false;
}

/* The next colour after the slot's own that no other playing slot shows: 1.29.2 refuses a colour in use, for the host
 * as for a guest. The slot keeps its colour when every other one is taken. */
static uint32_t GameSetup_NextFreeColor(uint32_t slot) {
    FOR_LOOP(step, GAME_SETUP_COLORS) {
        uint32_t const color = (setup.configs[slot].color + 1 + step) % GAME_SETUP_COLORS;
        if (!GameSetup_ColorHeld(slot, color)) return color;
    }
    return setup.configs[slot].color;
}

/* The first colour no other playing slot shows, for a slot that gets a new player; its own when all are taken. */
static uint32_t GameSetup_FreeColor(uint32_t slot) {
    FOR_LOOP(color, GAME_SETUP_COLORS)
        if (!GameSetup_ColorHeld(slot, color)) return color;
    return setup.configs[slot].color;
}

/* Whether the slot's team popup lists the observers' too, last: 1.29.2 offers them to a human and never to a computer. */
static bool GameSetup_ListsWatch(uint32_t slot) {
    return setup.configs[slot].type == GAME_SETUP_SLOT_HUMAN && (GameSetup_SlotPicks(slot) & LOBBY_PICK_OBSERVE);
}

/* lobby_picks: the teams there are and what each slot's own player may change, for the server to check a guest's
 * lobby_pick against and every guest's screen to enable its popups by. */
static void GameSetup_AppendLobbyPicks(string_t command, size_t command_size, size_t *used, uint32_t slot_count) {
    char part[24];

    snprintf(part, sizeof(part), "lobby_picks %u", (unsigned)GameSetup_SelectableTeamCount());
    GameSetup_AppendText(command, command_size, used, part);
    FOR_LOOP(i, slot_count) {
        snprintf(part, sizeof(part), " 0x%x", (unsigned)GameSetup_SlotPicks(i));
        GameSetup_AppendText(command, command_size, used, part);
    }
    GameSetup_AppendText(command, command_size, used, "\n");
}

/* Lines TeamSetupContainer shows at once: its height over a PlayerSlot row's (15 of 0.025 in retail's 0.39). The
 * further lines of a long list scroll in with TeamSetupScrollBar and the wheel (GameSetup_Scroll). */
static uint32_t GameSetup_ShownRows(void) {
    float const height = setup.slots[0].frames.PlayerSlot ? setup.slots[0].frames.PlayerSlot->Height : 0.0f;
    return height > 0.0f && setup.team_container ? (uint32_t)(setup.team_container->Height / height + 0.001f) : MAX_PLAYERS;
}

/* The first shown line that still fills the container to the last line. */
static uint32_t GameSetup_MaxScroll(void) {
    uint32_t const shown = GameSetup_ShownRows();
    return setup.num_lines > shown ? setup.num_lines - shown : 0;
}

/* Puts a frame on its line of the list; a line scrolled out of the container hides it. */
static bool GameSetup_PlaceLine(frameDef_t *frame, uint32_t line) {
    bool const shown = line >= setup.scroll && line < MIN(setup.num_lines, setup.scroll + GameSetup_ShownRows());
    float const height = setup.slots[0].frames.PlayerSlot->Height;

    UI_SetHidden(frame, !shown);
    if (shown)
        UI_SetPoint(frame, FRAMEPOINT_TOPLEFT, setup.team_container, FRAMEPOINT_TOPLEFT, 0.0f, -(float)(line - setup.scroll) * height);
    return shown;
}

/* Whether the local player may move to `team` (a force or LOBBY_TEAM_OBSERVER) by clicking its header. */
static bool GameSetup_CanSelectForce(uint32_t team) {
    if (setup.local_slot >= MAX_PLAYERS || !(GameSetup_SlotPicks(setup.local_slot) & LOBBY_PICK_SEAT) ||
        !GameSetup_MayPick(setup.local_slot, LOBBY_PICK_TEAM))
        return false;
    return team == LOBBY_TEAM_OBSERVER ? GameSetup_ListsWatch(setup.local_slot) : team < GameSetup_TeamCount();
}

/* Measured width of a force header's text, clamped below the scrollbar so an interactive header matches retail
 * 1.29.2's text-only hit box and never steals clicks from TeamSetupScrollBar. */
static float GameSetup_HeaderWidth(frameDef_t const *text, float limit) {
    refExport_t *renderer = mi.GetRenderer();
    drawText_t dt = UI_FrameText(text, &MAKE(rect_t, 0, 0, limit, text->Height));

    dt.textWidth = 0.0f, dt.flags = 0;
    if (!renderer || !renderer->GetTextSize || !dt.font) return limit;
    float const width = renderer->GetTextSize(&dt).x;
    return width > 0.0f ? MIN(width, limit) : limit;
}

/* A force's name over its slots, as the W3I names it, or "Observers:"/"Referees:" over the observer rows
 * (GameSetup_BuildLines). Previously a plain non-interactive FT_TEXT spanning the full row; in 1.29.2 hovering a
 * header turns its text white (StandardLabelTextTemplate's FontHighlightColor) over the text width and clicking it
 * moves the local player to the group's first open slot (or next open slot, wrapping, for the own group). */
static void GameSetup_DrawHeader(uint32_t line) {
    uint32_t const force = setup.lines[line].index;
    frameDef_t const *template = UI_FindFrame("StandardLabelTextTemplate"), *row = setup.slots[0].frames.PlayerSlot;
    frameDef_t const *bar = setup.team_setup.TeamSetupScrollBar;
    float const limit = MAX(0.0f, row->Width - (bar ? bar->Width : 0.0f));
    uint32_t const team = force < setup.map_info.num_teams ? force : LOBBY_TEAM_OBSERVER;
    frameDef_t *text = setup.headers[force];
    UINAME name;

    if (!text) {
        if (!template || !(text = setup.headers[force] = UI_Spawn(FT_TEXT, setup.team_container))) {
            fprintf(stderr, "GameSetup_DrawHeader: no text frame for force %u\n", (unsigned)force);
            return;
        }
        snprintf(text->Name, sizeof(text->Name), "CreateGameForce%u", (unsigned)force);
        text->DecorateFileNames = template->DecorateFileNames;
        text->Font = template->Font;
        text->Font.Justification.Horizontal = FONT_JUSTIFYLEFT;
        text->Font.Justification.Vertical = FONT_JUSTIFYMIDDLE;
    }
    if (!GameSetup_PlaceLine(text, line))
        return;
    if (force < setup.map_info.num_teams)
        GameSetup_ResolveMapString(setup.map_info.teams[force].name, name, sizeof(name));
    else
        snprintf(name, sizeof(name), "%s", UI_GetString(GameSetup_Options() & WC3_MAP_REFEREES ? "COLON_REFEREES" : "COLON_OBSERVERS"));
    UI_SetText(text, "%s", name);
    UI_SetSize(text, GameSetup_HeaderWidth(text, limit), row->Height);
    UI_SetOnClick(text, "menu_game_setup_force %u", (unsigned)team);
    UI_SetEnabled(text, GameSetup_CanSelectForce(team));
}

static void GameSetup_DrawSlotConfig(uint32_t row_index) {
    gameSetupSlotRow_t *row;
    gameSetupSlotConfig_t *config;
    char color_path[128];
    char team[32];

    if (row_index >= MAX_PLAYERS) {
        return;
    }
    row = &setup.slots[row_index];
    config = &setup.configs[row_index];
    if (!row->frames.PlayerSlot) {
        return;
    }
    if (!GameSetup_PlaceLine(row->frames.PlayerSlot, GameSetup_SlotLine(row_index)))
        return;

    /* An observer's row, as 1.29.2 draws it: Observer (Referee under Referees) for race and team, the eye for its
     * colour, N/A for its handicap. */
    bool const watcher = config->team == LOBBY_TEAM_OBSERVER, shared = GameSetup_SharedRow(row_index);

    if (watcher)
        snprintf(team, sizeof(team), "%s", GameSetup_WatcherName());
    else if (shared)
        snprintf(team, sizeof(team), "%s", UI_GetString("SHARE_UNITS"));
    else
        snprintf(team, sizeof(team), UI_GetString("TEAM_FORMAT"), (int)config->team + 1);
    GameSetup_SetTextIfPresent(row->name_text,
                               "%s",
                               GameSetup_SlotTypeName(config->type, config->difficulty, config->name));
    GameSetup_SetTextIfPresent(row->race_text, "%s", watcher ? GameSetup_WatcherName() :
                               GameSetup_RaceName(row, GameSetup_RandomRaces() ? kPlayerRaceNone : config->race));
    GameSetup_SetTextIfPresent(row->handicap_text, "%s",
                               watcher || shared ? UI_GetString("NA") : GameSetup_HandicapName(row, config->handicap));
    GameSetup_SetTextIfPresent(row->frames.TeamButtonTitle, "%s", team);
    if (row->frames.ColorButtonValue) {
        snprintf(color_path, sizeof(color_path),
                 "ReplaceableTextures\\TeamColor\\TeamColor%02u.blp",
                 (unsigned)(config->color % GAME_SETUP_COLORS));
        GameSetup_SetBackdropTexture(row->frames.ColorButtonValue, watcher ? GAME_SETUP_WATCH_ICON : color_path, false);
    }
    /* 1.29.2 shows an Open or a Closed row as its name popup alone, unless Fixed Player Settings give its slot a race,
     * team and colour, which it then shows (measured on Booty Bay and WarChasers, #930). */
    bool const bare = (config->type == GAME_SETUP_SLOT_OPEN || config->type == GAME_SETUP_SLOT_CLOSED) &&
                      !GameSetup_FixedPlayerSettings();
    frameDef_t *const picks[] = { row->frames.RaceMenu, row->frames.TeamButton, row->frames.ColorButton,
                                  row->frames.HandicapMenu };
    FOR_LOOP(i, sizeof(picks) / sizeof(picks[0])) UI_SetHidden(picks[i], bare);
    GameSetup_UpdateSlotControlState(row);
    UI_SetHidden(row->frames.PlayerSlot, false);
}

/* Lays the whole list out again: its lines, the scrollbar's range and place, every header and slot row. The
 * scrollbar's value falls from its maximum at the top, as a vertical slider's does, so it is the lines below. */
static void GameSetup_DrawSlotConfigs(void) {
    frameDef_t *bar = setup.team_setup.TeamSetupScrollBar;

    if (!setup.slots[0].frames.PlayerSlot)
        return; /* GameSetup_BuildSlotRows found no PlayerSlot to clone and said so */
    GameSetup_BuildLines();
    setup.scroll = MIN(setup.scroll, GameSetup_MaxScroll()); /* fewer lines than before keep the container filled */
    if (bar) {
        bar->Slider.MinValue = 0.0f;
        bar->Slider.MaxValue = (float)GameSetup_MaxScroll();
        bar->Slider.StepSize = 1.0f;
        bar->Slider.InitialValue = bar->Slider.MaxValue - (float)setup.scroll;
    }
    FOR_LOOP(i, MAX_PLAYERS) {
        UI_SetHidden(setup.headers[i], true);
        GameSetup_DrawSlotConfig(i);
    }
    FOR_LOOP(i, setup.num_lines)
        if (setup.lines[i].header) GameSetup_DrawHeader(i);
}

/* The scrollbar was dragged or stepped (the menu library moves its value): show the lines it stands at. */
static void GameSetup_FollowScrollBar(void) {
    frameDef_t const *bar = setup.team_setup.TeamSetupScrollBar;
    uint32_t const scroll = bar ? (uint32_t)(bar->Slider.MaxValue - bar->Slider.InitialValue + 0.5f) : setup.scroll;

    if (scroll == setup.scroll)
        return;
    setup.scroll = scroll;
    GameSetup_DrawSlotConfigs();
}

/* A save's lobby: its rows as the game wrote them (G_MultiplayerSaveRows), none of them changeable. The host plays
 * the saved player of its own name, else the first saved player; each other saved player's row is Open for whoever
 * joins, and a computer stays a computer, as 1.29.2's load lobby showed them. */
static void GameSetup_PopulateSavedSlots(void) {
    saveLobby_t const *lobby = &setload.lobby;
    cstring_t const own = mi.Cvar_String("name", "");
    uint32_t const count = MIN(lobby->count, (uint32_t)MAX_PLAYERS);

    FOR_LOOP(i, count) {
        bool const player = lobby->slots[i].type == LOBBY_SLOT_HUMAN && lobby->slots[i].team != LOBBY_TEAM_OBSERVER;
        if (player && setup.local_slot == MAX_PLAYERS) setup.local_slot = i;
        if (player && own && !strcmp(lobby->slots[i].name, own)) {
            setup.local_slot = i;
            break;
        }
    }
    FOR_LOOP(i, count) {
        lobbySlot_t const *row = &lobby->slots[i];
        gameSetupSlotType_t const type = i == setup.local_slot ? GAME_SETUP_SLOT_HUMAN :
                                         row->type == LOBBY_SLOT_COMPUTER ? GAME_SETUP_SLOT_COMPUTER : GAME_SETUP_SLOT_OPEN;
        setup.configs[i] = MAKE(gameSetupSlotConfig_t, .visible = true, .map_player = row->map_player, .type = type,
                                .race = row->race, .team = row->team, .color = row->color,
                                .difficulty = row->difficulty, .handicap = row->handicap);
        if (row->team == LOBBY_TEAM_OBSERVER && !setup.watch_at) setup.watch_at = i;
        if (type == GAME_SETUP_SLOT_HUMAN) GameSetup_SlotName(NULL, &setup.configs[i], setup.configs[i].name, sizeof(UINAME));
        else GameSetup_CopyString(setup.configs[i].name, sizeof(UINAME), GameSetup_SlotTypeName(type, row->difficulty, NULL));
    }
}

static void GameSetup_PopulateSlots(void) {
    uint32_t visible = 0, humans = 0;
    bool first_human = true;

    GameSetup_ClearSlots();
    memset(setup.configs, 0, sizeof(setup.configs));
    setup.local_slot = MAX_PLAYERS, setup.watch_at = 0;
    setup.scroll = 0;
    if (!setup.have_map_info || setload.name[0]) {
        if (setload.name[0]) GameSetup_PopulateSavedSlots();
        GameSetup_DrawSlotConfigs(); /* no slots: the last map's force names and scrollbar go too */
        return;
    }

    FOR_LOOP(i, MAX_PLAYERS) {
        mapPlayer_t const *player = &setup.map_info.players[i];
        UINAME name;
        gameSetupSlotType_t type;

        if (!player->used ||
            player->playerType == kPlayerTypeNone ||
            player->playerType == kPlayerTypeNeutral) {
            continue;
        }
        if (visible >= MAX_PLAYERS) {
            break;
        }

        /* The first User slot is this player's own. The others stay Open for LAN players to join; a single-player
         * game has nobody to join them, so retail fills them with Computer (Normal). */
        humans += player->playerType == kPlayerTypeHuman;
        if (player->playerType == kPlayerTypeHuman && first_human) {
            type = GAME_SETUP_SLOT_HUMAN;
            setup.local_slot = visible;
            first_human = false;
        } else {
            bool const computer = player->playerType == kPlayerTypeComputer || setup.skirmish;
            type = computer ? GAME_SETUP_SLOT_COMPUTER : GAME_SETUP_SLOT_OPEN;
        }
        setup.configs[visible].visible = true;
        setup.configs[visible].map_player = i;
        setup.configs[visible].type = type;
        setup.configs[visible].difficulty = WC3_AI_DIFFICULTY_NORMAL;
        setup.configs[visible].handicap = GAME_SETUP_HANDICAP_NONE;
        GameSetup_SlotName(player, &setup.configs[visible], name, sizeof(name));
        /* The W3I race binds only under Fixed Player Settings; otherwise each player picks, starting at Random. */
        setup.configs[visible].race = GameSetup_FixedPlayerSettings() ? player->playerRace : kPlayerRaceNone;
        setup.configs[visible].team = GameSetup_DefaultTeamForSlot(&setup.map_info, i, visible);
        setup.configs[visible].color = i;
        GameSetup_CopyString(setup.configs[visible].name, sizeof(setup.configs[visible].name), name);
        visible++;
    }
    /* A network lobby on a map with one User player (a campaign mission) offers a row that shares it: whoever takes it
     * plays that player with the host (co-op campaign, #558), its colour and race the player's. */
    if (!setup.skirmish && humans == 1 && setup.local_slot < visible && visible < MAX_PLAYERS)
        setup.configs[visible++] = MAKE(gameSetupSlotConfig_t, .visible = true, .type = GAME_SETUP_SLOT_OPEN,
                                        .map_player = setup.configs[setup.local_slot].map_player,
                                        .race = setup.configs[setup.local_slot].race, .team = LOBBY_TEAM_SHARED,
                                        .color = setup.configs[setup.local_slot].color,
                                        .difficulty = WC3_AI_DIFFICULTY_NORMAL, .handicap = GAME_SETUP_HANDICAP_NONE);
    /* Then the observer rows, open, each on a map player the map does not use, up to GAME_SETUP_WATCH_ROWS rows. */
    if (GameSetup_Watches() && visible < GAME_SETUP_WATCH_ROWS) setup.watch_at = visible;
    for (uint32_t p = 0; GameSetup_Watches() && visible < GAME_SETUP_WATCH_ROWS && p < MAP_WIDE_PLAYER_SLOTS; p++) {
        if (!setup.map_info.players[p].used)
            setup.configs[visible++] = MAKE(gameSetupSlotConfig_t, .visible = true, .map_player = p,
                                            .type = GAME_SETUP_SLOT_OPEN, .team = LOBBY_TEAM_OBSERVER, .color = p,
                                            .difficulty = WC3_AI_DIFFICULTY_NORMAL,
                                            .handicap = GAME_SETUP_HANDICAP_NONE);
    }
    GameSetup_DrawSlotConfigs();
}

static void GameSetup_BindMapInfoPane(frameDef_t *container) {
    frameDef_t *root;

    if (setup.map_info_pane.MapInfoPane || !container) {
        return;
    }

    if (!setup.map_info_template.MapInfoPane) {
        mi.Printf("GameSetup_BindMapInfoPane: MapInfoPane missing\n");
        return;
    }

    root = UI_CloneFrameTree(setup.map_info_template.MapInfoPane, container);
    if (!root || !MapInfoPane_Bind(&setup.map_info_pane, root)) {
        return;
    }
    UI_SetPoint(setup.map_info_pane.MapInfoPane, FRAMEPOINT_TOPLEFT, container, FRAMEPOINT_TOPLEFT, 0.0f, 0.0f);
    UI_SetPoint(setup.map_info_pane.MapInfoPane, FRAMEPOINT_BOTTOMRIGHT, container, FRAMEPOINT_BOTTOMRIGHT, 0.0f, 0.0f);
    UI_LayoutMapInfoPane(setup.map_info_pane.MapInfoPane);
}

static uint32_t GameSetup_CountPlayers(mapInfo_t const *info) {
    uint32_t count = 0;

    FOR_LOOP(i, MAX_PLAYERS) {
        if (info && info->players[i].used &&
            info->players[i].playerType != kPlayerTypeNone &&
            info->players[i].playerType != kPlayerTypeNeutral) {
            count++;
        }
    }
    return count;
}

static void GameSetup_UpdateMapInfo(void) {
    char value[512];
    cstring_t tileset;

    /* GameChatroom left the summary container empty. The lobby's options also cover a guest and a loaded game. */
    if (!setup.skirmish) AdvancedOptions_Summary(&setup.summary, GameSetup_Options());
    if (!setup.have_map_info) {
        if (setup.map_info_pane.MinimapImage) {
            UI_SetHidden(setup.map_info_pane.MinimapImage, true);
        }
        GameSetup_SetTextIfPresent(setup.map_info_pane.MaxPlayersValue, " ");
        GameSetup_SetTextIfPresent(setup.map_info_pane.MapNameValue, "%s", setup.map_name[0] ? setup.map_name : " ");
        UI_ShowMapInfoAuth(&setup.map_info_pane, false);
        if (setup.skirmish) {
            /* A folder row in the map list: the original leaves the values empty. */
            GameSetup_SetTextIfPresent(setup.map_info_pane.SuggestedPlayersValue, " ");
            GameSetup_SetTextIfPresent(setup.map_info_pane.MapSizeValue, " ");
            GameSetup_SetTextIfPresent(setup.map_info_pane.MapTilesetValue, " ");
            GameSetup_SetTextIfPresent(setup.map_info_pane.MapDescValue, " ");
            return;
        }
        GameSetup_SetTextIfPresent(setup.map_info_pane.SuggestedPlayersValue, "%s", UI_GetString("UNKNOWNMAP_SUGGESTEDPLAYERS"));
        GameSetup_SetTextIfPresent(setup.map_info_pane.MapSizeValue, "%s", UI_GetString("UNKNOWNMAP_MAPSIZE"));
        GameSetup_SetTextIfPresent(setup.map_info_pane.MapTilesetValue, "%s", UI_GetString("UNKNOWNMAP_TILESET"));
        GameSetup_SetTextIfPresent(setup.map_info_pane.MapDescValue, "%s", UI_GetString("UNKNOWNMAP_DESCRIPTION"));
        return;
    }

    /* The team count included map computers, giving WarChasers five places on a four-player badge. */
    GameSetup_SetTextIfPresent(setup.map_info_pane.MaxPlayersValue, "%u", (unsigned)LAN_CountMapPlayers(&setup.map_info));
    GameSetup_SetTextIfPresent(setup.map_info_pane.MapNameValue, "%s", setup.map_name[0] ? setup.map_name : setup.map_path);
    UI_ShowMapInfoAuth(&setup.map_info_pane, setup.map_info.strongSigned);

    UI_ResolveMapInfoString(&setup.map_info,
                                  setup.map_info.playersRecommended,
                                  value,
                                  sizeof(value));
    UI_SanitizeMapInfoText(value);
    GameSetup_SetTextIfPresent(setup.map_info_pane.SuggestedPlayersValue, "%s", value);

    GameSetup_SetTextIfPresent(setup.map_info_pane.MapSizeValue,
                               "%s",
                               UI_MapSizeName(setup.map_info.playableArea.width,
                                                    setup.map_info.playableArea.height));

    tileset = UI_MapTilesetName((uint8_t)setup.map_info.mainGroundType);
    GameSetup_SetTextIfPresent(setup.map_info_pane.MapTilesetValue, "%s", tileset ? tileset : UI_GetString("UNKNOWNMAP_TILESET"));

    UI_ResolveMapInfoString(&setup.map_info,
                                  setup.map_info.mapDescription,
                                  value,
                                  sizeof(value));
    UI_SanitizeMapInfoText(value);
    GameSetup_SetTextIfPresent(setup.map_info_pane.MapDescValue, "%s", value[0] ? value : UI_GetString("UNKNOWNMAP_DESCRIPTION"));

    if (setup.map_info_pane.MinimapImage) {
        PATHSTR preview = "";

        /* A hidden map still has a picture in the lobby (#1011). An empty preview hid the question mark too. */
        if (!setup.skirmish && (setup.map_info.flags & hide_minimap_in_preview_screens))
            strlcpy(preview, BZ_MAP_UNKNOWN, sizeof(preview));
        else
            UI_FindMapPreviewTexture(setup.map_path, preview, sizeof(preview));
        UI_ShowMapPreview(setup.map_info_pane.MinimapImage, preview);
    }
}

static void GameSetup_LoadSelectedMap(void) {
    cstring_t selected_path = LAN_SelectedMapPath();
    cstring_t selected_name = LAN_SelectedMapName();
    cstring_t debug_path = NULL;

    if (setup.have_map_info) {
        UI_FreeMapInfo(&setup.map_info);
        setup.have_map_info = false;
    }
    setup.map_path[0] = '\0';
    setup.map_name[0] = '\0';

    if (selected_path) {
        snprintf(setup.map_path, sizeof(setup.map_path), "%s", selected_path);
    }
    if (selected_name) {
        snprintf(setup.map_name, sizeof(setup.map_name), "%s", selected_name);
    }

    if (!setup.map_path[0] && mi.Cvar_String) {
        debug_path = mi.Cvar_String("ui_game_setup_map", "");
        if (debug_path && debug_path[0]) {
            snprintf(setup.map_path, sizeof(setup.map_path), "%s", debug_path);
            snprintf(setup.map_name, sizeof(setup.map_name), "%s", GameSetup_BaseName(debug_path));
        }
    }

    if (setup.map_path[0]) {
        setup.have_map_info = UI_ReadMapInfo(setup.map_path, &setup.map_info, true);
        GameSetup_UseResolvedMapTitle();
    }
}

/* The map at map_path as the lobby's: its info and title. */
static void GameSetup_ReadMap(cstring_t map_path) {
    if (setup.have_map_info) {
        UI_FreeMapInfo(&setup.map_info);
        setup.have_map_info = false;
    }
    snprintf(setup.map_path, sizeof(setup.map_path), "%s", map_path);
    snprintf(setup.map_name, sizeof(setup.map_name), "%s", GameSetup_BaseName(map_path));
    setup.have_map_info = UI_ReadMapInfo(setup.map_path, &setup.map_info, true);
    GameSetup_UseResolvedMapTitle();
}

/* The next host's lobby loads this multiplayer save (screens/lan_load.c), or, with no name, starts a new game. */
void GameSetup_SetLoad(cstring_t name, saveLobby_t const *lobby) {
    GameSetup_CopyString(setload.name, sizeof(setload.name), name && lobby ? name : "");
    setload.lobby = lobby && name ? *lobby : (saveLobby_t){ 0 };
    setload.campaign[0] = '\0'; /* a save's lobby or a map from the list is no campaign mission */
}

/* The next host's lobby plays this campaign mission as its campaign (the campaign screen's Local Area Network, #1320):
 * its options carry WC3_MAP_CAMPAIGN_SESSION, which the game reads (G_InitMapDifficulty). */
void GameSetup_SetCampaign(cstring_t map_path) {
    GameSetup_SetLoad(NULL, NULL);
    GameSetup_CopyString(setload.campaign, sizeof(setload.campaign), map_path ? map_path : "");
}

void GameSetup_LoadMap(cstring_t map_path) {
    if (!map_path || !map_path[0]) {
        return;
    }
    if (strcmp(map_path, setload.campaign)) setload.campaign[0] = '\0'; /* another map is no campaign mission */
    GameSetup_ReadMap(map_path);
    GameSetup_ShowGameName();
    GameSetup_UpdateMapInfo();
    GameSetup_PopulateSlots();
    GameSetup_PublishLobby();
}

/* Skirmish.fdf geometry of the original single-player custom-game screen. */
static void GameSetup_EnsureSkirmishFrames(void) {
    frameDef_t const *text_template;

    if (!setup.list_box.MapListBox && setup.list_template.MapListBox) {
        frameDef_t *root = UI_CloneFrameTree(setup.list_template.MapListBox, setup.root);

        if (root && MapListBox_Bind(&setup.list_box, root)) {
            UI_SetPoint(setup.list_box.MapListBox, FRAMEPOINT_TOPLEFT, setup.root, FRAMEPOINT_TOPLEFT,
                        0.163125f, -0.019375f);
            UI_SetSize(setup.list_box.MapListBox, 0.31675f, 0.13375f);
            UI_BindMapList(setup.list_box.MapListBox, LAN_MapListState(), NULL, 5, "menu_lan_select %u");
        }
    }
    if (!setup.browse_button && (setup.browse_button = MapBrowser_OpenButton(setup.root)))
        UI_SetPoint(setup.browse_button, FRAMEPOINT_TOPLEFT, setup.root, FRAMEPOINT_TOPLEFT, 0.015f, -0.078f);
    if (!setup.folder_button && (setup.folder_button = LAN_MapsFolderButton(setup.root)))
        UI_SetPoint(setup.folder_button, FRAMEPOINT_TOPLEFT, setup.root, FRAMEPOINT_TOPLEFT, 0.015f, -0.115f);
    /* the five rows leave no room above the list: the search sits in the column beside it, under Game Settings */
    if (!setup.search_box && (setup.search_box = MapFilter_SearchBox(setup.root, "SkirmishMapSearchBox"))) {
        UI_SetSize(setup.search_box, 0.14f, 0.028f);
        UI_SetPoint(setup.search_box, FRAMEPOINT_TOPLEFT, setup.root, FRAMEPOINT_TOPLEFT, 0.015f, -0.047f);
    }
    if (!setup.settings_label) {
        setup.settings_label = UI_Spawn(FT_TEXT, setup.root);
        if (setup.settings_label) {
            snprintf(setup.settings_label->Name, sizeof(setup.settings_label->Name), "GameSetupSettingsLabel");
            text_template = UI_FindFrame("StandardInfoTextTemplate");
            if (text_template) {
                setup.settings_label->DecorateFileNames = text_template->DecorateFileNames;
                setup.settings_label->Font = text_template->Font;
            }
            if (!setup.settings_label->Font.Name[0]) {
                snprintf(setup.settings_label->Font.Name, sizeof(setup.settings_label->Font.Name), "MasterFont");
            }
            if (setup.settings_label->Font.Size <= 0.0f) {
                setup.settings_label->Font.Size = 0.011f;
            }
            setup.settings_label->Font.Color = COLOR32_WHITE;
            setup.settings_label->Font.Justification.Horizontal = FONT_JUSTIFYLEFT;
            setup.settings_label->Font.Justification.Vertical = FONT_JUSTIFYTOP;
            UI_SetSize(setup.settings_label, 0.14f, 0.02f);
            UI_SetPoint(setup.settings_label, FRAMEPOINT_TOPLEFT, setup.root, FRAMEPOINT_TOPLEFT,
                        0.020625f, -0.03125f);
            UI_SetText(setup.settings_label, "%s", UI_GetString("GAME_SETTINGS"));
        }
    }
}

/* Skirmish.fdf's buttons swap its two panels; AdvancedOptionsPane.fdf moves into its container when the custom game
 * opens (GameSetup_Init), since the LAN create screen shows the same pane in its own. */
static void GameSetup_BindAdvancedOptions(void) {
    UI_SetOnClick(setup.skirmish_frames.MapInfoButton, "menu_game_setup_advanced 1");
    UI_SetOnClick(setup.skirmish_frames.AdvancedOptionsButton, "menu_game_setup_advanced 0");
}

/* Skirmish.fdf authors MapInfoPanel (its button reads KEY_ADVANCED_OPTIONS) and AdvancedOptionsPanel (KEY_MAP_INFO) on
 * one rectangle under the map description; the button swaps them in place. The glue pose stays SinglePlayerSkirmish:
 * both containers share that rectangle, and BattlenetAdvancedOptions Morph belongs to the BattlenetCustom create
 * family the LAN create screen uses. The LAN lobby has neither panel. */
static void GameSetup_SwapMapPanels(bool advanced) {
    bool const show = setup.skirmish && advanced;
    UI_SetHidden(setup.frames.MapInfoPaneContainer, show);
    UI_SetHidden(setup.skirmish_frames.MapInfoPanel, !setup.skirmish || show);
    UI_SetHidden(setup.skirmish_frames.AdvancedOptionsPanel, !show);
}

void GameSetup_ShowAdvancedOptions(uint32_t show) {
    if (setup.ready && UI_GetCurrentScreen() == &gameSetupScreen) GameSetup_SwapMapPanels(show != 0);
}

/* The same screen serves the LAN lobby (slots and chat) and the single-player custom game (map list and slots). */
static void GameSetup_ApplyLayout(void) {
    bool const skirmish = setup.skirmish;
    frameDef_t *team = setup.frames.TeamSetupContainer;

    if (skirmish) {
        GameSetup_EnsureSkirmishFrames();
    }
    if (team) {
        if (skirmish) {
            team->Points.y[FPP_MIN].used = false;
            UI_SetPoint(team, FRAMEPOINT_BOTTOMLEFT, setup.root, FRAMEPOINT_BOTTOMLEFT, 0.015f, 0.0225f);
        } else {
            team->Points.y[FPP_MAX].used = false;
            UI_SetPoint(team, FRAMEPOINT_TOPLEFT, setup.root, FRAMEPOINT_TOPLEFT, 0.015f, -0.031875f);
        }
        UI_SetSize(team, 0.46375f, 0.39f);
    }
    /* Skirmish.fdf gives the info pane 0.2875 of height (with the description); the lobby keeps it compact. */
    if (setup.frames.MapInfoPaneContainer) {
        UI_SetSize(setup.frames.MapInfoPaneContainer, 0.234375f, skirmish ? 0.2875f : 0.225f);
        if (setup.map_info_pane.MapInfoPane) {
            UI_LayoutMapInfoPane(setup.map_info_pane.MapInfoPane);
        }
    }
    UI_SetHidden(setup.list_box.MapListBox, !skirmish);
    UI_SetHidden(setup.settings_label, !skirmish);
    UI_SetHidden(setup.browse_button, !skirmish);
    UI_SetHidden(setup.folder_button, !skirmish);
    UI_SetHidden(setup.search_box, !skirmish);
    UI_SetHidden(setup.frames.ChatTextArea, skirmish);
    UI_SetHidden(setup.frames.ChatEditBox, skirmish);
    UI_SetHidden(setup.frames.ChatScrollBar, skirmish);
    UI_SetHidden(setup.frames.GameNameLabel, skirmish);
    UI_SetHidden(setup.frames.GameNameValue, skirmish);
    UI_SetHidden(setup.frames.AdvancedOptionsContainer, skirmish);
    GameSetup_SwapMapPanels(false); /* each visit opens on the map info, as in retail */
}

bool GameSetup_IsSkirmish(void) { return setup.ready && setup.skirmish; }

/* The map list selection moved: reload the map, its slots and its info. */
void GameSetup_MapSelectionChanged(void) {
    cstring_t selected;

    if (!setup.ready || !setup.skirmish || UI_GetCurrentScreen() != &gameSetupScreen) {
        return;
    }
    selected = LAN_SelectedMapPath();
    if (!strcmp(selected ? selected : "", setup.map_path)) {
        return; /* same map (or still no map): keep the edited slots */
    }
    GameSetup_LoadSelectedMap();
    GameSetup_ShowGameName();
    GameSetup_UpdateMapInfo();
    GameSetup_PopulateSlots();
    GameSetup_UpdateStartButton();
    GameSetup_PublishLobby();
}

static void GameSetup_BuildFrames(void) {
    setup.ready = false;
    setup.root = setup.frames.GameChatroom;
    if (!setup.root) {
        mi.Printf("GameSetup_BuildFrames: GameChatroom missing\n");
        return;
    }
    UI_SetAllPoints(setup.root);

    setup.game_name = setup.frames.GameNameValue;
    setup.start_button = setup.frames.StartGameButton;
    setup.cancel_button = setup.frames.CancelButton;
    setup.team_container = setup.frames.TeamSetupContainer;

    GameSetup_BuildSlotRows();
    /* TeamSetup.fdf fills the container, over the rows; its scrollbar hangs from its top right corner. */
    UI_SetParent(setup.team_setup.TeamSetup, setup.team_container);
    UI_SetPoint(setup.team_setup.TeamSetup, FRAMEPOINT_TOPLEFT, setup.team_container, FRAMEPOINT_TOPLEFT, 0.0f, 0.0f);
    UI_SetPoint(setup.team_setup.TeamSetup, FRAMEPOINT_BOTTOMRIGHT, setup.team_container, FRAMEPOINT_BOTTOMRIGHT, 0.0f, 0.0f);
    GameSetup_BindMapInfoPane(setup.frames.MapInfoPaneContainer);
    UI_SetParent(setup.summary.AdvancedOptionsDisplay, setup.frames.AdvancedOptionsContainer);
    UI_SetAllPoints(setup.summary.AdvancedOptionsDisplay);
    GameSetup_BindAdvancedOptions();

    GameSetup_UpdateStartButton();
    UI_SetOnClick(setup.cancel_button, "menu_startserver");
    setup.ready = true;
}

static void GameSetup_Init(void) {
    mi.Printf("GameSetup_Init\n");
    if (!setup.root) {
        GameSetup_BuildFrames();
    }
    if (!setup.ready) {
        return;
    }
    setup.skirmish = LAN_IsSinglePlayerCreate();
    if (setup.skirmish || !GameSetup_IsHost()) GameSetup_SetLoad(NULL, NULL); /* only a LAN host loads a save */
    if (setup.skirmish) AdvancedOptions_Bind(setup.skirmish_frames.AdvancedOptionsPaneContainer, false);
    setup.starting = false, setup.countdown = 0; /* a new lobby; its server says when it starts */
    GameSetup_ClearChat();
    GameSetup_ResetNetwork();
    setup.focus_chat = !setup.skirmish;
    UI_SetEnabled(setup.cancel_button, true);
    GameSetup_ApplyLayout();
    UI_SetOnClick(setup.cancel_button, GameSetup_IsLanGuest() ? "menu_lobby_leave" : setup.skirmish ? "menu_game" : "menu_startserver");
    if (setload.name[0] || setload.campaign[0]) GameSetup_ReadMap(setload.name[0] ? setload.lobby.map : setload.campaign);
    else GameSetup_LoadSelectedMap();
    GameSetup_ShowGameName();
    GameSetup_UpdateMapInfo();
    GameSetup_PopulateSlots();
    GameSetup_UpdateStartButton();
    GameSetup_PublishLobby();
}

static void GameSetup_Shutdown(void) {
    GameSetup_ClearChat();
    if (UI_EditHasFocus(setup.frames.ChatEditBox)) UI_ClearEditFocus();
    setup.focus_chat = false;
    GameSetup_SetLoad(NULL, NULL); /* the save is the server's once the lobby has it; the next lobby is a new game */
    /* A guest leaving the lobby must not stay a guest for late lobby packets. */
    if (setup.ready && !setup.skirmish && !GameSetup_IsHost() && mi.Cvar_Set) {
        mi.Cvar_Set("connect", "");
    }
}

static void GameSetup_Refresh(int msec) {
    if (setup.skirmish) LAN_AnimateMapList(msec), MapFilter_Follow(setup.search_box);
    GameSetup_FollowScrollBar();
    GameSetup_UpdateStartButton();
    if (GameSetup_IsLanLobby() && GameSetup_IsHost() && !setup.starting) GameSetup_FollowNetwork();
    GameSetup_ShowOnlineStatus();
}

static void GameSetup_Draw(void) {
    frameDef_t const *roots[] = { setup.root, setup.skirmish_frames.MapInfoPanel, setup.skirmish_frames.AdvancedOptionsPanel,
                                  GameSetup_StartBox() };

    if (!setup.ready) {
        return;
    }
    /* Hidden and absent roots are skipped, so the lobby draws GameChatroom alone, and Start's box over it. */
    UI_DrawFrames(roots, sizeof(roots) / sizeof(roots[0]));
    /* Focus ChatEditBox once GameChatroom is live and laid out (GameChatroom.fdf TabFocusDefault, #2822):
     * setting focus in GameSetup_Init ran before the screen transition installed GameChatroom, so the outgoing
     * screen's UI_SanitizeInteractionState immediately cleared it. */
    if (setup.focus_chat && !setup.skirmish && setup.frames.ChatEditBox && !setup.frames.ChatEditBox->hidden) {
        setup.focus_chat = false;
        UI_SetEditFocus(setup.frames.ChatEditBox);
    }
}

static void GameSetup_KeyEvent(int key, bool down) {
    if (!down) {
        return;
    }
    if (setup.skirmish && (MapFilter_KeyEvent(key) || LAN_MapListKeyEvent(key))) {
        return;
    }
    if (key == 27 && !GameSetup_CountdownLocks(BZ_LOBBY_COUNTDOWN_CANCEL_LOCK)) { /* Escape is Cancel, also its lock */
        bool const internet = !strcmp(mi.Cvar_String("online_mode", "0"), "1");

        mi.Cmd_ExecuteText(GameSetup_IsLanGuest() ? "menu_lobby_leave\n" : setup.skirmish ? "menu_game\n" : internet ? "menu_online\n" : "menu_multiplayer\n");
        return;
    }
    if (key == SDLK_RETURN || key == SDLK_KP_ENTER) {
        GameSetup_SubmitChat();
    }
}

/* Why a network lobby may not start yet (game_setup_start.c), or NULL. A Custom Game starts alone, and a saved game's
 * lobby seats the players its save holds. */
static cstring_t GameSetup_StartRefused(void) {
    lobbyStartRow_t rows[MAX_PLAYERS];

    if (setup.skirmish || setload.name[0]) return NULL;
    FOR_LOOP(i, MAX_PLAYERS) {
        gameSetupSlotConfig_t const *config = &setup.configs[i];
        bool const held = config->type == GAME_SETUP_SLOT_HUMAN || config->type == GAME_SETUP_SLOT_COMPUTER;
        rows[i] = (lobbyStartRow_t){ .taken = config->visible && held, .team = config->team };
    }
    return GameSetup_StartRefusal(rows, MAX_PLAYERS, !GameSetup_GroupsByForce());
}

bool GameSetup_StartGame(void) {
    char command[8192];
    uint32_t slot_count;
    size_t used = 0;
    cstring_t refusal;

    if (!GameSetup_CanStart() || !setup.map_path[0]) {
        return false;
    }
    if ((refusal = GameSetup_StartRefused())) {
        GameSetup_RefuseStart(setup.root, refusal);
        return false;
    }
    if (setup.skirmish && !setup.have_map_info) {
        /* Nothing can undo a lobby once `map` fails, so do not create one for a map that cannot be read. */
        mi.Printf("GameSetup_StartGame: cannot read %s\n", setup.map_path);
        return false;
    }
    command[0] = '\0';
    if (setup.skirmish) {
        /* The lobby does not exist yet: create it first, then configure it, then start the map. */
        GameSetup_AppendText(command, sizeof(command), &used, "lobby_start_local ");
        GameSetup_AppendQuotedValue(command, sizeof(command), &used, setup.map_path);
        GameSetup_AppendText(command, sizeof(command), &used, "\n");
    }
    slot_count = GameSetup_LobbySlotCount();
    GameSetup_AppendLobbyConfig(command, sizeof(command), &used);
    FOR_LOOP(i, slot_count) {
        GameSetup_AppendLobbySlot(command, sizeof(command), &used, i);
    }
    /* A LAN or Internet lobby counts down first, as retail's: the server runs the count and then the map command. */
    if (setup.skirmish) GameSetup_AppendMapCommand(command, sizeof(command), &used, setup.map_path);
    else GameSetup_AppendText(command, sizeof(command), &used, "lobby_countdown\n");
    mi.Cmd_ExecuteText(command);
    return true;
}

/* A name popup row (slot_rows): the slot's type and a computer's AI level. The slot is renamed after its new type,
 * so the game names a computer "Computer (Insane)" as the row reads. */
void GameSetup_SetSlotType(uint32_t slot, uint32_t row) {
    gameSetupSlotConfig_t *config = &setup.configs[slot < MAX_PLAYERS ? slot : 0];

    /* Match GameSetup_UpdateSlotControlState: never overwrite the host's own slot, a locked countdown, or a save lobby. */
    if (!GameSetup_IsHost() || setup.starting || setload.name[0] || slot >= MAX_PLAYERS || !config->visible ||
        slot == setup.local_slot || row >= sizeof(slot_rows) / sizeof(*slot_rows)) {
        return;
    }
    if (GameSetup_FixedComputer(slot)) return;
    if (slot_rows[row].type == GAME_SETUP_SLOT_COMPUTER && GameSetup_WatchRow(slot)) {
        mi.Printf("GameSetup_SetSlotType: observer row %u cannot seat a computer\n", (unsigned)slot);
        return; /* it has no start location: 1.29.2 lists observers for humans only */
    }
    /* A computer seated in an open or closed slot gets the first colour nobody plays, as 1.29.2 gives it the colour a
     * player left (issue #635); a map that fixes the colours keeps the slot's. */
    if (slot_rows[row].type == GAME_SETUP_SLOT_COMPUTER && config->type != GAME_SETUP_SLOT_COMPUTER &&
        (GameSetup_SlotPicks(slot) & LOBBY_PICK_COLOR))
        config->color = GameSetup_FreeColor(slot);
    config->type = slot_rows[row].type;
    config->difficulty = slot_rows[row].difficulty;
    /* A player row whose observer left goes back to its own team: no computer or open slot watches. */
    if (config->team == LOBBY_TEAM_OBSERVER && !GameSetup_WatchRow(slot))
        config->team = GameSetup_DefaultTeamForSlot(&setup.map_info, config->map_player, slot);
    if (config->map_player < MAX_PLAYERS)
        GameSetup_SlotName(&setup.map_info.players[config->map_player], config, config->name, sizeof(config->name));
    GameSetup_DrawSlotConfig(slot);
    GameSetup_PublishSlot(slot);
}

/* A slot's new race, team, colour or handicap. The host's screen sets and publishes it; a guest's asks the server
 * (lobby_pick), whose echo redraws the slot, or leaves it as it was when the server refuses the pick. A move between
 * forces is GameSetup_SetSlotTeam's lobby_seat. */
static void GameSetup_Pick(uint32_t slot, gameSetupSlotConfig_t const *want) {
    char command[64];

    if (GameSetup_IsHost()) {
        setup.configs[slot] = *want;
        GameSetup_DrawSlotConfig(slot);
        GameSetup_PublishSlot(slot);
        return;
    }
    snprintf(command, sizeof(command), "lobby_pick %u %u %u %u\n", (unsigned)want->race, (unsigned)want->team,
             (unsigned)want->color, (unsigned)want->handicap);
    mi.ServerCommand(command);
}

/* A handicap popup row: the percentage its text names (PERCENT_100 ... PERCENT_50). */
void GameSetup_SetSlotHandicap(uint32_t slot, uint32_t row) {
    uint32_t const percent = slot < MAX_PLAYERS ?
        GameSetup_HandicapRowPercent(setup.slots[slot].frames.HandicapPopupMenuMenu, row) : 0;
    gameSetupSlotConfig_t want;

    if (!GameSetup_MayPick(slot, LOBBY_PICK_HANDICAP)) {
        return;
    }
    if (percent < 1 || percent > 100) {
        fprintf(stderr, "GameSetup_SetSlotHandicap: handicap row %u of slot %u names no percentage\n",
                (unsigned)row, (unsigned)slot);
        return;
    }
    want = setup.configs[slot], want.handicap = percent;
    GameSetup_Pick(slot, &want);
}

void GameSetup_SetSlotRace(uint32_t slot, uint32_t value) {
    gameSetupSlotConfig_t want;

    if (!GameSetup_MayPick(slot, LOBBY_PICK_RACE) || value > kPlayerRaceNightElf) {
        return;
    }
    want = setup.configs[slot], want.race = (playerRace_t)value;
    GameSetup_Pick(slot, &want);
}

/* The team button: 1.29.2 opens a list of the lobby's teams under it, the observers' last where the slot's player may
 * watch (GameSetup_ListsWatch). Under forces it lists every force, a full one too, and picking that is refused. */
void GameSetup_OpenTeamMenu(uint32_t slot) {
    frameDef_t *button = slot < MAX_PLAYERS ? setup.slots[slot].frames.TeamButton : NULL;
    frameDef_t *menu = button ? UI_PopupMenuFrame(button) : NULL;
    char name[32];

    if (!menu || !GameSetup_MayPick(slot, LOBBY_PICK_TEAM)) {
        return;
    }
    UI_MenuClearItems(menu);
    FOR_LOOP(team, GameSetup_TeamCount()) {
        snprintf(name, sizeof(name), UI_GetString("TEAM_FORMAT"), (int)team + 1);
        UI_MenuAddItem(menu, name, (int32_t)team);
    }
    if (GameSetup_ListsWatch(slot)) UI_MenuAddItem(menu, GameSetup_WatcherName(), LOBBY_TEAM_OBSERVER);
    UI_SetSize(menu, button->Width, (float)menu->Menu.ItemCount * menu->Menu.Item.Height + menu->Menu.Border * 2.0f);
    UI_SetPoint(menu, FRAMEPOINT_TOPLEFT, button, FRAMEPOINT_BOTTOMLEFT, 0.0f, 0.0f);
    UI_TogglePopup(button);
}

/* Local seat move for single-player Custom Game (no server lobby runs until Start): mirrors SV_LobbyMoveSeat so
 * clicking a force header or team popup moves to the first open slot of another force or next open slot of the own
 * force, wrapping and skipping computers and closed slots. */
static void GameSetup_MoveLocalSeat(uint32_t from, uint32_t team) {
    gameSetupSlotConfig_t *own = &setup.configs[from];
    uint32_t const start = team == own->team ? from + 1 : 0;

    FOR_LOOP(step, MAX_PLAYERS) {
        uint32_t const i = (start + step) % MAX_PLAYERS;
        gameSetupSlotConfig_t *dst = &setup.configs[i];
        if (!dst->visible || dst->type != GAME_SETUP_SLOT_OPEN || dst->team != team) continue;
        own->type = GAME_SETUP_SLOT_OPEN;
        own->difficulty = WC3_AI_DIFFICULTY_NORMAL;
        GameSetup_SlotName(own->map_player < MAX_PLAYERS ? &setup.map_info.players[own->map_player] : NULL, own,
                           own->name, sizeof(own->name));
        if ((GameSetup_SlotPicks(i) & LOBBY_PICK_COLOR) && dst->team != LOBBY_TEAM_OBSERVER)
            dst->color = GameSetup_FreeColor(i);
        dst->type = GAME_SETUP_SLOT_HUMAN;
        GameSetup_SlotName(NULL, dst, dst->name, sizeof(dst->name));
        setup.local_slot = i;
        GameSetup_DrawSlotConfigs();
        return;
    }
}

/* A team popup row: a team, or LOBBY_TEAM_OBSERVER. Under forces (LOBBY_PICK_SEAT) the team belongs to its slots, so
 * the player asks the server for a seat in it, the host as the client it is: 1.29.2 (#1204, host's popup on WarChasers
 * and Extreme Candy War 2004) gives another force's first open slot, and the own force's next open slot after the
 * player's own, wrapping; the own force is a pick of its own even while another has room. Elsewhere the slot takes
 * the team. */
void GameSetup_SetSlotTeam(uint32_t slot, uint32_t team) {
    bool const listed = team == LOBBY_TEAM_OBSERVER ? slot < MAX_PLAYERS && GameSetup_ListsWatch(slot) :
                                                      team < GameSetup_TeamCount();
    gameSetupSlotConfig_t want;
    char command[32];

    if (!listed || !GameSetup_MayPick(slot, LOBBY_PICK_TEAM)) {
        return;
    }
    if (GameSetup_SlotPicks(slot) & LOBBY_PICK_SEAT) {
        if (setup.skirmish) {
            GameSetup_MoveLocalSeat(slot, team);
            return;
        }
        snprintf(command, sizeof(command), "lobby_seat %u\n", (unsigned)team);
        mi.ServerCommand(command);
        return;
    }
    if (team == setup.configs[slot].team) return;
    want = setup.configs[slot], want.team = team;
    /* An observer held no colour: back on a team it takes the next free one if another player took its own. */
    if (setup.configs[slot].team == LOBBY_TEAM_OBSERVER && GameSetup_ColorHeld(slot, want.color))
        want.color = GameSetup_NextFreeColor(slot);
    GameSetup_Pick(slot, &want);
}

/* Force or Observers: header click (menu_game_setup_force <team>): moves the local player to an open slot in `team`. */
void GameSetup_SelectForce(uint32_t team) {
    if (setup.ready && UI_GetCurrentScreen() == &gameSetupScreen && GameSetup_CanSelectForce(team))
        GameSetup_SetSlotTeam(setup.local_slot, team);
}

static void GameSetup_SlotTeamMenu_f(void) { UI_MenuIndex(GameSetup_OpenTeamMenu); }
static void GameSetup_SelectForce_f(void) { UI_MenuIndex(GameSetup_SelectForce); }
static void GameSetup_SlotColor_f(void) { UI_MenuIndex(GameSetup_CycleSlotColor); }
static void GameSetup_Advanced_f(void) { UI_MenuIndex(GameSetup_ShowAdvancedOptions); }

/* Screen-owned lobby commands, registered once per process by UI_RegisterMenuCommands. */
void GameSetup_RegisterCommands(void) {
    mi.Cmd_AddCommand("menu_game_setup_slot_team_menu", GameSetup_SlotTeamMenu_f);
    mi.Cmd_AddCommand("menu_game_setup_force", GameSetup_SelectForce_f);
    mi.Cmd_AddCommand("menu_game_setup_slot_color_next", GameSetup_SlotColor_f);
    mi.Cmd_AddCommand("menu_game_setup_advanced", GameSetup_Advanced_f);
}

void GameSetup_CycleSlotColor(uint32_t slot) {
    gameSetupSlotConfig_t want;

    if (!GameSetup_MayPick(slot, LOBBY_PICK_COLOR)) {
        return;
    }
    want = setup.configs[slot], want.color = GameSetup_NextFreeColor(slot);
    GameSetup_Pick(slot, &want);
}

void GameSetup_UpdateLobbySetup(lobbyState_t const *state) {
    bool changed_map;

    if (!state || !state->active || !state->map_path[0]) {
        return;
    }
    if (setup.skirmish) {
        return; /* the solo screen owns its choices; Start publishes them, so no echo can apply */
    }
    changed_map = strcmp(setup.map_path, state->map_path) != 0;
    setup.applying_lobby = true;
    /* A guest's download lands at the lobby's own path, so the setup after "mapready" names the same map: read it
     * while its info is missing, not only when the path changes (#1203 kept the unknown map until Start). */
    if (changed_map || !setup.ready || !setup.have_map_info) {
        GameSetup_LoadMap(state->map_path);
    }
    snprintf(setup.map_path, sizeof(setup.map_path), "%s", state->map_path);
    strlcpy(setup.map_name,
            state->map_name[0] ? state->map_name : GameSetup_BaseName(state->map_path),
            sizeof(setup.map_name));
    memset(setup.configs, 0, sizeof(setup.configs));
    setup.local_slot = state->local_slot, setup.teams = state->teams, setup.options = state->options;
    setup.host[0] = '\0';
    FOR_LOOP(i, state->slot_count) {
        lobbySlot_t const *slot = &state->slots[i];

        if (slot->occupied && !slot->client) GameSetup_CopyString(setup.host, sizeof(setup.host), slot->name);

        setup.configs[i].visible = slot->visible;
        setup.configs[i].map_player = slot->map_player;
        setup.configs[i].type = (gameSetupSlotType_t)slot->type;
        setup.configs[i].race = slot->race;
        setup.configs[i].team = slot->team;
        setup.configs[i].color = slot->color;
        setup.configs[i].difficulty = (wc3AiDifficulty_t)slot->difficulty;
        setup.configs[i].handicap = slot->handicap;
        setup.configs[i].picks = slot->picks;
        GameSetup_CopyString(setup.configs[i].name, sizeof(setup.configs[i].name), slot->name);
    }
    GameSetup_ShowGameName();
    GameSetup_AnnounceLobbyOccupancy(state);
    if (state->starting && state->countdown && state->countdown != setup.countdown)
        GameSetup_CountdownLine(state->countdown);
    setup.starting = state->starting, setup.countdown = state->countdown;
    UI_SetEnabled(setup.cancel_button, !GameSetup_CountdownLocks(BZ_LOBBY_COUNTDOWN_CANCEL_LOCK));
    GameSetup_UpdateMapInfo();
    GameSetup_DrawSlotConfigs();
    GameSetup_UpdateStartButton();
    setup.applying_lobby = false;
}

/* The wheel over the slot list scrolls it a line at a time while it has more lines than the container shows; an open
 * popup keeps the wheel for its own items. */
static bool GameSetup_Scroll(float fdf_x, float fdf_y, int delta) {
    if (!delta || UI_HasActivePopup() || !setup.team_container ||
        !UI_FrameContainsPoint(setup.team_container, fdf_x, fdf_y)) return false;
    setup.scroll = delta > 0 ? (setup.scroll ? setup.scroll - 1 : 0) : setup.scroll + 1;
    GameSetup_DrawSlotConfigs();
    return true;
}

uiScreen_t gameSetupScreen = {
    .name = "game-setup",
    .left = setup_lf,
    .glue = { .panel = UI_GLUE_MULTIPLAYER_PRE_GAME_CHAT },
    .load = GameSetup_LoadScreen,
    .init = GameSetup_Init,
    .shutdown = GameSetup_Shutdown,
    .refresh = GameSetup_Refresh,
    .draw = GameSetup_Draw,
    .key_event = GameSetup_KeyEvent,
    .scroll = GameSetup_Scroll,
};
