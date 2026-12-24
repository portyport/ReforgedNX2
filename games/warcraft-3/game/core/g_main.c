/*
 * g_main.c — Game library entry point and main simulation loop.
 *
 * This file implements the game_export interface consumed by the server
 * (sv_game.c).  GetGameAPI() is called once at startup and returns a
 * vtable of function pointers used by the server to drive the game.
 *
 * Key callbacks:
 *   Init        — allocates entity pool, loads config/unit data tables.
 *   LoadMap     — loads a map and spawns all its entities.
 *   RunFrame    — called once per server frame; runs events, client camera
 *                 interpolation, entity physics/AI, and collision resolution.
 *   ClientBegin — called when a client finishes connecting; sends the initial
 *                 UI layout (svc_layout) and tallies food counts.
 *   ClientCommand — routes player commands to the skills system.
 *
 * G_RunFrame() is the inner loop:
 *   1. Sync level.time and start map scripts.
 *   2. G_RunTimers()      — advance the day clock and run timers in expiry order.
 *   3. G_RunEvents()      — dispatch queued game events to triggers.
 *   4. G_RunClients()     — interpolate camera positions for smooth panning.
 *   5. G_RunEntities()    — call G_RunEntity() on every live entity.
 *   6. G_SolveCollisions() — resolve entity overlaps (g_phys.c).
 *   7. G_RunDeferredFrees() — retire JASS RemoveUnit handles after the frame.
 */
#include "common/common.h"
#include "g_local.h"
#include "core/script_fields.h"
#include "world/g_ground.h"
#include "core/camera_state.h"
#include "core/g_camera_origin.h"
#include "hud/script_console.h"
#include "script/wait_clock.h"
#include "hud/hover_label.h"
#include "player/ally_plans.h"
#include "player/player_state.h"
#include "player/widget_selection.h"
#include "g_tournament.h"
#include "common/w3_campaign.h"
#include "g_minimap_markers.h"
#include "world/minimap_icons.h"
#include "world/effect_sight.h"
#include "core/g_state_hash.h"
#include "session/g_player_quit.h"
#include "core/g_strings.h"
#include "audio/script_playback.h"
#include "script/texttag.h"
#include "script/region_walk.h"
#include "script/handle_ids.h"
#include "script/jass_item_text.h"
#include "units/hero_names.h"
#include "skills/s_skills.h"
#include "skills/s_cargo_query.h"
#ifdef WC3_SC2API
#include "sc2api/sc2api_server.h"
#endif

#define WC3_PATH_WORK_BUDGET 65536
#include "common/ui_constants.h"
#include "games/warcraft-3/common/minimap.h"
#include "common/map_load_debug.h"
#include "jass/jass.h"
#include "hud/chat_lines.h"
#include "hud/hud_portrait.h"
#include "hud/script_frames.h"
#include "hud/transmission_lifetime.h"
#include "hud/command_card_refresh.h"
#include "hud/hud_window_state.h"
#include "hud/replay_console.h"
#include "hud/score_screen_table.h"
#include "units/effect_draw.h"
#include "units/ghost_draw.h"
#include "script/jass_ability_presentation.h"
#include <stdarg.h>

struct game_export globals;
struct game_import gi;
#ifdef BZ_TESTS
gameTestMedia_t game_test_media;
#endif
struct game_locals game;
struct level_locals level;
struct edict_s *g_edicts;

extern jassModule_t jass_funcs[];

static void G_StartScripts(void);
static void G_CheckTimeOfDayEvents(float before, float after);
static void InitConstants(void);
static void G_ApplyMapGameDataSet(mapInfo_t const *mapinfo);

#define WC3_CHEAT_STARTING_RESOURCE_BONUS 5000 /* gold/lumber units added once when map gameplay becomes controllable */
/* The day/night models 1.29.2 lights a map with when its script never calls SetDayNightModels (#1041). */
#define DNC_DEFAULT_TERRAIN "Environment\\DNC\\DNCLordaeron\\DNCLordaeronTerrain\\DNCLordaeronTerrain.mdl"
#define DNC_DEFAULT_UNIT "Environment\\DNC\\DNCLordaeron\\DNCLordaeronUnit\\DNCLordaeronUnit.mdl"
/* Pending scripted save and dependent map change are transient and deliberately
 * excluded from the full-game snapshot. A restored zone must not execute its
 * old outgoing ChangeLevel a second time. */
typedef struct {
    bool pending;
    bool change_level;
    bool load_game;
    bool score_screen;
    char name[MAX_PATHLEN];
    char path[MAX_PATHLEN];
    char map[MAX_PATHLEN];
    char load_name[MAX_PATHLEN];
} wc3ScriptSaveRequest_t;
static wc3ScriptSaveRequest_t script_save_request;
/* Standalone scripted LoadGame also waits until the simulation/JASS frame ends.
 * Never serialize an outgoing request into the saved zone. */
static char script_standalone_load[MAX_PATHLEN];
static bool script_save_rejected;

/* One deferred destination owns the outgoing score flow. Its first request
 * wins; only the finalization boundary captures the finished match data.
 * This state is transient and is never part of a game save. */
typedef struct {
    bool pending, shown, snapshot_frozen;
    bool terminal; /* completed single-player match; outlives the OK ticket */
    bool destination_submitted; /* fail-open and Continue remain one-shot */
    sessionAction_t action;
    char argument[MAX_PATHLEN];
    bool awaiting[MAX_CLIENTS];
    uint8_t tab[MAX_CLIENTS];
    uint8_t scroll[MAX_CLIENTS]; /* starting row; capped by MAX_PLAYERS */
    wc3ScoreView_t view[MAX_CLIENTS]; /* transient, per-viewer controls */
    wc3ScoreSnapshot_t frozen;
} wc3ScoreTransition_t;
static wc3ScoreTransition_t score_transition;

/* The first accepted score exit owns both its destination and any staged
 * difficulty override. Neither a second JASS exit nor a late result-button
 * command may replace it, including after Continue has consumed the ticket
 * while the old world is waiting to be unloaded. */
bool G_ScoreTransitionOwnsExit(void) {
    return score_transition.pending || score_transition.destination_submitted || score_transition.terminal;
}

static void G_ResetScoreTransition(void) { memset(&score_transition, 0, sizeof(score_transition)); G_PlayerQuitReset(); }

void G_CaptureScoreSnapshot(wc3ScoreSnapshot_t *snapshot) {
    if (!snapshot) return;
    memset(snapshot, 0, sizeof(*snapshot));
    /* World simulation ticks, not time spent on the paused score modal.
     * Saturate before narrowing to the outgoing wire snapshot. */
    snapshot->elapsed_ms = (uint32_t)MIN((uint64_t)level.framenum * FRAMETIME,
                                         (uint64_t)UINT32_MAX);
    /* Only the first MAX_PLAYERS client slots are initialized with WC3
     * player handles. The remaining reserved client slots have zeroed IDs
     * and must never masquerade as a second copy of Player(0). */
    /* Each map player may explicitly disable its own row. Never infer that
     * false means disabled unless SetPlayerOnScoreScreen was actually called. */
    FOR_LOOP(i, MIN((uint32_t)game.max_clients, (uint32_t)MAX_PLAYERS)) {
        gameClient_t const *client = game.clients + i;
        wc3ScorePlayerSnapshot_t *entry;
        uint32_t number = client->ps.number;
        if (snapshot->count >= MAX_PLAYERS || number >= MAX_PLAYERS ||
            !G_ScorePlayerEligible(client)) continue;
        /* RemovePlayer may precede EndGame; elimination does not clear a
         * player's authored score-screen eligibility. */
        entry = &snapshot->players[snapshot->count++];
        entry->number = number;
        entry->race = client->ps.race;
        entry->team = client->ps.team;
        entry->color = client->ps.color;
        G_PlayerScoreSnapshotHeroes(entry);
        entry->experience_gained = (uint32_t)MIN((uint64_t)client->score.experience_gained +
            G_PlayerScoreScriptedXP(number), (uint64_t)INT32_MAX);
        strlcpy(entry->name,
                client->jass.name[0] ? client->jass.name :
                (client->ps.name && *client->ps.name ? client->ps.name : "Player"),
                sizeof(entry->name));
        FOR_LOOP(s, WC3_PLAYER_SCORE_COUNT) {
            int32_t value = 0;
            if (G_GetPlayerScoreValue(client, s, &value)) entry->values[s] = value;
        }
    }
}

static void G_QueueScoreTransition(sessionAction_t action, cstring_t argument) {
    if (G_ScoreTransitionOwnsExit()) return; /* first exit owns destination */
    G_ResetScoreTransition();
    score_transition.pending = true;
    /* Retail opens Overview on Total Score, Units on Largest Army, Heroes in player order and Resources on Gold. */
    FOR_LOOP(i, MAX_CLIENTS) score_transition.view[i] = (wc3ScoreView_t){ .column = { 3, 4, WC3_SCORE_NO_SORT, 0 } };
    score_transition.action = action;
    strlcpy(score_transition.argument, argument ? argument : "", sizeof(score_transition.argument));
    /* Not yet frozen: JASS, queued removals and scripted saves can still
     * update the final score before the safe frame/command boundary. */
}

static void G_FreezePendingScoreSnapshot(void) {
    if (!score_transition.pending || score_transition.snapshot_frozen) return;
    G_CaptureScoreSnapshot(&score_transition.frozen);
    score_transition.snapshot_frozen = true;
}

static void G_CompleteScoreTransition(void) {
    sessionAction_t action;
    char argument[sizeof(score_transition.argument)];
    bool terminal;
    if (!score_transition.pending) return;
    action = score_transition.action;
    strlcpy(argument, score_transition.argument, sizeof(argument));
    /* RequestSession queues the destination; keep the outgoing simulation stopped
     * until SV_Map starts a new world or game shutdown completes. */
    terminal = score_transition.terminal;
    G_ResetScoreTransition(); /* exactly once, before handing off the destination */
    score_transition.terminal = terminal;
    score_transition.destination_submitted = true;
    gi.RequestSession(action, argument);
}

bool G_ScoreTransitionTerminal(void) { return score_transition.terminal; }

/* The score screen is up and Continue from this player would be accepted (G_ScoreTransitionContinue). */
bool G_ScoreTransitionAwaiting(edict_t const *player) {
    uint32_t const slot = player && player->client ? (uint32_t)(player->client - game.clients) : MAX_CLIENTS;
    return (score_transition.pending && score_transition.shown && slot < MAX_CLIENTS && score_transition.awaiting[slot]) ||
           G_PlayerQuitAwaiting(player);
}

static bool G_ActiveScoreViewer(edict_t *player, wc3ScoreSnapshot_t const **snapshot, wc3ScoreView_t **view,
                                uint8_t **tab, uint8_t **scroll, uint32_t *slot_out) {
    if (!player || !player->client) return false;
    uint32_t const slot = (uint32_t)(player->client - game.clients);
    if (slot >= MAX_CLIENTS) return false;
    if (score_transition.pending && score_transition.shown && score_transition.awaiting[slot]) {
        if (snapshot) *snapshot = &score_transition.frozen;
        if (view) *view = &score_transition.view[slot];
        if (tab) *tab = &score_transition.tab[slot];
        if (scroll) *scroll = &score_transition.scroll[slot];
        if (slot_out) *slot_out = slot;
        return true;
    }
    if (!G_PlayerQuitViewer(player, snapshot, view, tab, scroll)) return false;
    if (slot_out) *slot_out = slot;
    return true;
}

void G_ScoreTransitionContinue(edict_t *player) {
    uint32_t const slot = player && player->client ? (uint32_t)(player->client - game.clients) : MAX_CLIENTS;
    if (!score_transition.pending || !score_transition.shown || slot >= MAX_CLIENTS || !score_transition.awaiting[slot])
        G_PlayerQuitContinue(player);
    else if (!G_PlayerQuitGuest(player)) G_CompleteScoreTransition();
}

void G_ScoreTransitionSelectTab(edict_t *player, uint32_t tab) {
    wc3ScoreSnapshot_t const *snap; wc3ScoreView_t *view; uint8_t *cur_tab, *scroll;
    if (tab >= 4 || !G_ActiveScoreViewer(player, &snap, &view, &cur_tab, &scroll, NULL)) return;
    *cur_tab = (uint8_t)tab;
    UI_ShowScoreScreen(player, snap, tab, *scroll, view);
}

/* All score controls validate recipient ownership; an untrusted client cannot change another player's view. */
wc3ScoreView_t *G_ScoreViewer(edict_t *player, uint32_t *slot) {
    wc3ScoreView_t *view = NULL;
    return G_ActiveScoreViewer(player, NULL, &view, NULL, NULL, slot) ? view : NULL;
}

void G_ScoreTransitionSort(edict_t *player, uint32_t column) {
    wc3ScoreSnapshot_t const *snap; wc3ScoreView_t *view; uint8_t *tab, *scroll;
    if (!G_ActiveScoreViewer(player, &snap, &view, &tab, &scroll, NULL) || column >= WC3_ScoreColumns(*tab)) return;
    WC3_ScoreSortColumn(view, *tab, column);
    *scroll = 0;
    UI_ShowScoreScreen(player, snap, *tab, 0, view);
}

void G_ScoreTransitionToggleTeams(edict_t *player) {
    wc3ScoreSnapshot_t const *snap; wc3ScoreView_t *view; uint8_t *tab, *scroll;
    if (!G_ActiveScoreViewer(player, &snap, &view, &tab, &scroll, NULL)) return;
    view->teams = true;
    *scroll = 0;
    UI_ShowScoreScreen(player, snap, *tab, 0, view);
}

void G_ScoreTransitionToggleAllyColors(edict_t *player) {
    wc3ScoreView_t *view = G_ScoreViewer(player, NULL);
    if (!view) return;
    view->ally_colors = !view->ally_colors;
    G_ScoreTransitionShow(player);
}

/* Write this viewer's score screen again as it stands: its page, scroll and view. */
void G_ScoreTransitionShow(edict_t *player) {
    wc3ScoreSnapshot_t const *snap; wc3ScoreView_t *view; uint8_t *tab, *scroll;
    if (G_ActiveScoreViewer(player, &snap, &view, &tab, &scroll, NULL))
        UI_ShowScoreScreen(player, snap, *tab, *scroll, view);
}

/* The replay ends with the score screen just sent (gi.FinishReplay), so what follows is not in it and a replay's own
 * score screen shows OK only, as 1.29.2's did; it goes to the players on other machines as their LastReplay (#948),
 * and each player on this machine is offered Save Replay (#843). Guests wait for the transfer receipt. */
static void G_OfferScoreReplay(void) {
    if (!gi.FinishReplay()) return;
    G_SendScoreReplay();
    FOR_LOOP(i, game.max_clients) {
        edict_t *ent = G_GetPlayerEntityByNumber(game.clients[i].ps.number);
        if (!score_transition.awaiting[i] || !game.clients[i].connected || !ent) continue;
        if (!gi.ClientIsLocal(ent)) {
            score_transition.view[i].replay = WC3_SCORE_REPLAY_WAITING;
            continue;
        }
        score_transition.view[i].replay = WC3_SCORE_REPLAY_OFFER;
        G_ScoreTransitionShow(ent);
    }
}

/* A guest must never save its previous LastReplay while the new recording is still in flight. */
static void G_ClientStorageReady(edict_t *ent, gameStorageKind_t kind) {
    wc3ScoreView_t *view = G_ScoreViewer(ent, NULL);
    if (kind != GAME_STORAGE_REPLAY || !view || view->replay != WC3_SCORE_REPLAY_WAITING) return;
    view->replay = WC3_SCORE_REPLAY_GUEST;
    G_ScoreTransitionShow(ent);
}

void G_ScoreTransitionScroll(edict_t *player, float position) {
    wc3ScoreSnapshot_t const *snap; wc3ScoreView_t *view; uint8_t *tab, *scroll;
    if (!isfinite(position) || position < 0.0f || position > 1.0f ||
        !G_ActiveScoreViewer(player, &snap, &view, &tab, &scroll, NULL)) return;
    uint32_t const max_start = snap->count > WC3_SCORE_VISIBLE_ROWS ? snap->count - WC3_SCORE_VISIBLE_ROWS : 0;
    *scroll = (uint8_t)(position >= 1.0f ? max_start : MIN((uint32_t)lroundf(position * (float)max_start), max_start));
    UI_ShowScoreScreen(player, snap, *tab, *scroll, view);
}

/* A single local viewer may finish the outgoing match without keeping its
 * simulation alive. Preserve the game module, map media and server transport
 * until Continue so the existing score FDF and commands still work. Two or
 * more connected clients keep the previous multiplayer behavior unchanged. */
static void G_EnterScorePresentation(void) {
    uint32_t connected = 0;
    if (!score_transition.shown || !G_IsSinglePlayer()) return;
    FOR_LOOP(i, game.max_clients) connected += game.clients[i].connected ? 1u : 0u;
    if (connected != 1) return;
    score_transition.terminal = true;
    G_RefreshPauseState();
}

#ifdef BZ_TESTS
bool G_ScoreTransitionPending(void) { return score_transition.pending; }
/* Test harness resets transient state between independent test cases: the score transition and the level change a
 * ChangeLevel or Reduce Difficulty staged, which otherwise made a later test's gameresult_reduce_difficulty a no-op. */
static void G_ResetDifficultyTransition(void);
void G_TestResetScoreTransition(void) { G_ResetScoreTransition(); G_ResetDifficultyTransition(); }
/* The fixture MPQ has no score FDF, so UI_ShowScoreScreen cannot present: mark the pending transition shown to client 0
 * and every connected one as G_FlushScoreTransition does after a successful presentation. */
void G_TestPresentScoreTransition(void) {
    G_FreezePendingScoreSnapshot();
    score_transition.shown = true;
    FOR_LOOP(i, game.max_clients) score_transition.awaiting[i] = !i || game.clients[i].connected;
    G_OfferScoreReplay();
    G_EnterScorePresentation();
}
#endif

void G_FlushScoreTransition(void) {
    bool presented = false;
    if (!score_transition.pending) { G_FlushPlayerQuits(); return; }
    if (score_transition.shown) {
        /* If every recipient disconnects, no Continue can arrive. The
         * disconnect path releases the client's modal pause ownership. */
        FOR_LOOP(i, game.max_clients)
            if (score_transition.awaiting[i] && game.clients[i].connected) return;
        G_CompleteScoreTransition();
        return;
    }
    /* Called only after the originating frame or paused client command has
     * finished its JASS callbacks, removals and scripted save. Never snapshot
     * at the original EndGame/ChangeLevel request site. */
    G_FreezePendingScoreSnapshot();
    FOR_LOOP(i, game.max_clients) {
        gameClient_t *client = game.clients + i;
        edict_t *ent;
        if (!client->connected) continue;
        ent = G_GetPlayerEntityByNumber(client->ps.number);
        if (!ent) continue;
        bool shown = UI_ShowScoreScreen(ent, &score_transition.frozen, 0, 0, &score_transition.view[i]);
        if (shown) {
            score_transition.awaiting[i] = true;
            presented = true;
        }
    }
    if (presented) {
        score_transition.shown = true;
        G_OfferScoreReplay();
        G_EnterScorePresentation();
    } else {
        /* No retail FDF, no recipient, or no root: never strand the level. */
        G_CompleteScoreTransition();
    }
}


/* SV_Map keeps game.dll alive across ordinary map replacements, while
 * G_SpawnEntities clears the old level. Capture the difficulty and campaign
 * session without retaining pointers into a destroyed level or JASS VM. */
typedef struct {
    bool pending;
    bool campaign_session;
    char target[MAX_PATHLEN];
    uint32_t current;
    uint32_t original_default;
} wc3DifficultyTransition_t;
static wc3DifficultyTransition_t difficulty_transition;

static void G_ResetDifficultyTransition(void) {
    memset(&difficulty_transition, 0, sizeof(difficulty_transition));
}

/* The shared resolver is the same one a SESSION_LEVEL request uses. An
 * unresolved or overlong destination cannot be staged for a later map. */
static bool G_StageDifficultyTransition(cstring_t map) {
    char resolved[MAX_PATHLEN];
    uint32_t current = level.setup.difficulty;
    uint32_t original_default = level.setup.default_difficulty;

    if (G_ScoreTransitionOwnsExit()) return false;
    G_ResetDifficultyTransition();
    if (!map || !*map || strlen(map) >= sizeof(resolved) ||
        current > 3 || original_default > 3) return false;
    if (gi.ResolveMap) {
        if (!gi.ResolveMap(map, resolved, sizeof(resolved))) return false;
    } else {
        /* Headless game-module tests can supply an already resolved path. */
        strlcpy(resolved, map, sizeof(resolved));
    }
    if (!resolved[0] || strlen(resolved) >= sizeof(difficulty_transition.target)) return false;
    strlcpy(difficulty_transition.target, resolved, sizeof(difficulty_transition.target));
    difficulty_transition.current = current;
    difficulty_transition.original_default = original_default;
    difficulty_transition.campaign_session = level.setup.campaign_session;
    difficulty_transition.pending = true;
    return true;
}

/* The game goes on to `map`. Without that map it ends: ChangeLevel did nothing then, with the dialog that had called it
 * already closed, and its player sat in a finished game, behind the black fade of the map's ending (#3240). */
static void G_LeaveForLevel(cstring_t map, bool scores) {
    if (!G_StageDifficultyTransition(map)) {
        fprintf(stderr, "WC3 ChangeLevel: there is no map %s; the game ends\n", map);
        G_RequestEndGame(scores);
    } else if (scores) G_QueueScoreTransition(SESSION_LEVEL, map);
    else gi.RequestSession(SESSION_LEVEL, map);
}

static bool G_SameMapPath(cstring_t a, cstring_t b) {
    if (!a || !b) return false;
    while (*a && *b) {
        unsigned char ac = (unsigned char)*a++, bc = (unsigned char)*b++;
        if (ac == '\\') ac = '/';
        if (bc == '\\') bc = '/';
        if (tolower(ac) != tolower(bc)) return false;
    }
    return !*a && !*b;
}

bool G_HasPendingDifficultyTransition(void) {
    return difficulty_transition.pending;
}

bool G_TakeDifficultyTransition(cstring_t map, uint32_t *current, uint32_t *original_default) {
    wc3DifficultyTransition_t const staged = difficulty_transition;
    /* Consume even a mismatched destination. A cancelled/replaced level
     * action must never leak its override into some later map. */
    G_ResetDifficultyTransition();
    if (!staged.pending || !current || !original_default ||
        !G_SameMapPath(staged.target, map) || staged.current > 3 || staged.original_default > 3)
        return false;
    *current = staged.current;
    *original_default = staged.original_default;
    level.setup.campaign_session = staged.campaign_session;
    return true;
}

void G_ResetScriptSave(void) {
    memset(&script_save_request, 0, sizeof(script_save_request));
    script_standalone_load[0] = '\0';
    script_save_rejected = false;
}

typedef struct {
    gameClient_t *client;
    uint32_t ui_state;
    uint32_t ui_flags;
    uint32_t rdflags;
    bool no_control;
    bool presentation_dirty;
} wc3TransitionUIState_t;

/* A map transition interrupts the current cutscene. Do not persist its
 * cinematic HUD/input/fog state in a zone snapshot that will later resume. */
static uint32_t G_EndCinematicForZoneTransition(wc3TransitionUIState_t *saved, uint32_t capacity) {
    uint32_t count = 0;
    FOR_LOOP(i, game.max_clients) {
        gameClient_t *client = game.clients + i;
        edict_t *ent;
        if (!client->connected || client->ps.client_ui_state != CLIENT_UI_CINEMATIC || count >= capacity) continue;
        saved[count++] = (wc3TransitionUIState_t){
            client, client->ps.client_ui_state, client->ps.uiflags, client->ps.rdflags,
            client->no_control, client->presentation_dirty
        };
        ent = G_GetPlayerEntityByNumber(client->ps.number);
        if (ent) UI_ShowInterface(ent, true, 0.0f);
        else {
            client->ps.client_ui_state = CLIENT_UI_GAME;
            client->ps.uiflags = 1u << LAYER_CINEMATIC;
            client->presentation_dirty = true;
        }
        client->no_control = false;
        SET_FLAG(client->ps.rdflags, RDF_NOFOG, false);
        SET_FLAG(client->ps.rdflags, RDF_NOFOGMASK, false);
    }
    return count;
}

static void G_RestoreTransitionUIState(wc3TransitionUIState_t const *saved, uint32_t count) {
    FOR_LOOP(i, count) {
        gameClient_t *client = saved[i].client;
        client->ps.client_ui_state = saved[i].ui_state;
        client->ps.uiflags = saved[i].ui_flags;
        client->ps.rdflags = saved[i].rdflags;
        client->no_control = saved[i].no_control;
        client->presentation_dirty = saved[i].presentation_dirty;
    }
}

bool G_ScriptSavePending(void) { return script_save_request.pending; }

bool G_RequestScriptSaveGame(cstring_t name) {
    PATHSTR path;
    /* The accepted score exit must not be superseded or poisoned by a later
     * scripted save request in the same callback. */
    if (G_ScoreTransitionOwnsExit()) return false;
    if (script_save_rejected || script_save_request.pending || script_standalone_load[0] ||
        !Game_StoragePath(&gi, GAME_STORAGE_SCRIPT_SAVE, GAME_STORAGE_WRITE, name, path, sizeof(path))) {
        /* A failed SaveGame must never allow the BJ wrapper's following
         * ChangeLevel to bypass its failed source-save prerequisite. */
        script_save_rejected = true;
        return false;
    }
    /* Keep logical name as well as the already-authorized concrete filename.
     * The name is not reinterpreted as a map path or menu save slot. */
    G_ResetScriptSave();
    script_save_request.pending = true;
    strlcpy(script_save_request.name, name, sizeof(script_save_request.name));
    strlcpy(script_save_request.path, path, sizeof(script_save_request.path));
    return true;
}

/* LoadGame is a session operation: it may load a different map and can never
 * call ReadGame from an active JASS stack. A SaveAndLoadGameBJ pair remains one
 * pending transaction, so a failed source save cannot load the destination. */
bool G_RequestScriptLoadGame(cstring_t name) {
    if (G_ScoreTransitionOwnsExit()) return false;
    if (script_save_rejected || script_standalone_load[0] || script_save_request.change_level ||
        script_save_request.load_game || !name || !*name ||
        !Game_StoragePath(&gi, GAME_STORAGE_SCRIPT_SAVE, GAME_STORAGE_PROBE, name, NULL, 0) || strlen(name) >= MAX_PATHLEN) {
        if (script_save_request.pending || script_standalone_load[0]) script_save_rejected = true;
        return false;
    }
    G_ResetDifficultyTransition();
    if (script_save_request.pending) {
        script_save_request.load_game = true;
        strlcpy(script_save_request.load_name, name, sizeof(script_save_request.load_name));
    } else {
        strlcpy(script_standalone_load, name, sizeof(script_standalone_load));
    }
    return true;
}

void G_FlushScriptSave(void) {
    wc3ScriptSaveRequest_t request;
    wc3TransitionUIState_t saved_ui[MAX_CLIENTS];
    uint32_t saved_ui_count = 0;
    if (script_save_rejected) {
        fprintf(stderr, "WC3 SaveGame: rejecting script transition after invalid save request\n");
        G_ResetScriptSave();
        G_ResetDifficultyTransition();
        return;
    }
    if (!script_save_request.pending) {
        if (script_standalone_load[0]) {
            char name[MAX_PATHLEN];
            strlcpy(name, script_standalone_load, sizeof(name));
            G_ResetScriptSave();
            /* The server will revalidate scope, existence and snapshot map
             * identity before it replaces the active game. */
            gi.RequestSession(SESSION_SCRIPT_LOAD, name);
        }
        return;
    }
    request = script_save_request;
    G_ResetScriptSave();
    /* All current synchronous JASS callbacks have finished at this boundary.
     * No map replacement is submitted until the source snapshot is committed. */
    if (request.change_level || request.load_game)
        saved_ui_count = G_EndCinematicForZoneTransition(saved_ui, MAX_CLIENTS);
    if (!WriteGame(request.path)) {
        G_RestoreTransitionUIState(saved_ui, saved_ui_count);
        G_ResetDifficultyTransition();
        fprintf(stderr, "WC3 SaveGame: failed to save %s; transition cancelled\n", request.name);
        return;
    }
    if (request.change_level) {
        BZ_WC3_SCORE_LOG("scripted save complete; request ChangeLevel map=%s score_screen=%u",
                          request.map, (unsigned)request.score_screen);
        /* SaveAndChangeLevel commits the source snapshot before the destination
         * transition is published. Stage difficulty before the deferred score flow. */
        G_LeaveForLevel(request.map, request.score_screen);
    } else if (request.load_game) {
        /* Retain the current script scope, unlike a manual user load. */
        gi.RequestSession(SESSION_SCRIPT_LOAD, request.load_name);
    }
}

/* An authored result button may run a synchronous JASS continuation while
 * SV_Frame is paused. The ordinary G_RunFrame tail will then never execute.
 * This is called only after G_ClientCommand has returned from its handler:
 * no handler/JASS C stack may be active when deferred handles or saves drain.
 * Do not run this for ordinary unpaused commands: those keep frame-end order. */
void G_FlushPausedScoreTransition(void) {
    if (!G_PlayerQuitPending() && (score_transition.shown || (!score_transition.pending &&
         !(script_save_request.pending && script_save_request.change_level && script_save_request.score_screen)))) return;

    G_DrainPausedResultEvents();
    G_RunDeferredFrees();
    G_RunConsumedItemFrees();
    G_FlushScriptSave();
    G_FlushScoreTransition();
}

/* Sheet/object data follows the map's W3I gameDataSet overlay while ordinary
 * engine file lookup remains unchanged.  Missing versioned files fall back to
 * the already-selected ROC/TFT archive view. */
static handle_t G_ReadGameDataFile(cstring_t filename, uint32_t *size) {
    char path[MAX_PATHLEN * 2];
    uint32_t ignored_size = 0;
    handle_t data;

    if (!filename || !*filename) return NULL;
    if (!size) size = &ignored_size;
    /* Anything the map itself ships wins: War3Patch carries Custom_V1\\Units\\*.slk, and those used
     * to replace the map's own tables, so its custom units lost every balance/UI row (0 HP). */
    if (game.data_prefix[0]) {
        snprintf(path, sizeof(path), "%s\\%s", game.data_prefix, filename);
        if ((data = Game_ReadMapFile(path, size))) return data;
    }
    if ((data = Game_ReadMapFile(filename, size))) return data;
    if (game.data_prefix[0]) {
        snprintf(path, sizeof(path), "%s\\%s", game.data_prefix, filename);
        data = Game_ReadFile(path, size);
        if (data) return data;
        fprintf(stderr, "WC3: map data overlay missing %s; using base %s\n", path, filename);
    }
    data = Game_ReadFile(filename, size);
    return data;
}

static bool starting_resource_cheat_armed;
static uint32_t starting_resource_cheat_applied_mask;
static uint32_t starting_resource_cheat_deferred_mask;

void G_ResetStartingResourceCheat(void) {
    cstring_t value = gi.CvarString("wc3_cheat_starting_resources", "0");

    starting_resource_cheat_armed = value && atoi(value) != 0;
    /* Pre-map configuration must obey the same server permission as client cheat commands. */
    if (starting_resource_cheat_armed && !G_CheatsEnabled()) {
        fprintf(stderr, "WC3: starting resource cheat requires sv_cheats 1 before map load\n");
        starting_resource_cheat_armed = false;
    }
    starting_resource_cheat_applied_mask = 0;
    starting_resource_cheat_deferred_mask = 0;
}

void G_DisableStartingResourceCheatForLoadedGame(void) {
    starting_resource_cheat_armed = false;
    starting_resource_cheat_applied_mask = ~0u;
    starting_resource_cheat_deferred_mask = 0;
}

void G_ApplyStartingResourceCheat(void) {
    if (!starting_resource_cheat_armed) return;
    if (!G_CheatsEnabled()) {
        fprintf(stderr, "WC3: starting resource cheat canceled because sv_cheats is disabled\n");
        starting_resource_cheat_armed = false;
        return;
    }

    FOR_LOOP(i, game.max_clients) {
        gameClient_t *client = game.clients + i;
        uint32_t const bit = 1u << i;
        int32_t gold, lumber;
        uint32_t old_gold, old_lumber;

        if (starting_resource_cheat_applied_mask & bit) continue;
        if (!client->mapplayer || !client->mapplayer->used || client->mapplayer->playerType != kPlayerTypeHuman) {
            starting_resource_cheat_applied_mask |= bit;
            continue;
        }
        if (!client->connected || client->no_control || client->ps.client_ui_state == CLIENT_UI_CINEMATIC) continue;

        old_gold = client->ps.stats[PLAYERSTATE_RESOURCE_GOLD];
        old_lumber = client->ps.stats[PLAYERSTATE_RESOURCE_LUMBER];
        gold = (int32_t)old_gold + WC3_CHEAT_STARTING_RESOURCE_BONUS;
        lumber = (int32_t)old_lumber + WC3_CHEAT_STARTING_RESOURCE_BONUS;
        client->ps.stats[PLAYERSTATE_RESOURCE_GOLD] = G_ClampResource(gold);
        client->ps.stats[PLAYERSTATE_RESOURCE_LUMBER] = G_ClampResource(lumber);
        starting_resource_cheat_applied_mask |= bit;
    }
}

static float G_GetCanonicalTimeOfDay(void) {
    float const day_hours = game.constants.gameDayHours;
    float const day_length = game.constants.gameDayLength;

    if (day_hours <= 0.0f || day_length <= 0.0f)
        return 0.0f;
    return (level.timeofday.elapsed / day_length) * day_hours;
}

/* The clock as the last G_UpdateTimeOfDay left it, before a value set since then. */
static float G_AppliedTimeOfDay(void) {
    falseTimeofday_t const *false_time = &level.timeofday.false_time;

    if (false_time->active && false_time->initialized)
        return (float)false_time->hour + (float)false_time->minute / 60.0f;
    return G_GetCanonicalTimeOfDay();
}

/* Fix (#1406): a value set this tick reads back at once, as 1.29.2's GetFloatGameState read 8 right after the melee
 * setup's SetFloatGameState. It read the old value until the next G_UpdateTimeOfDay. A false clock still takes the
 * value on its next tick. */
float G_GetTimeOfDay(void) {
    if (level.timeofday.pending_valid && !level.timeofday.false_time.active)
        return level.timeofday.pending;
    return G_AppliedTimeOfDay();
}

void G_SuspendTimeOfDay(bool suspended) {
    level.timeofday.suspended = suspended;
}

/* The day/night models that light the terrain and the units (SetDayNightModels). Both go through the ordinary model
 * configstring pool; only their compact indices are published, and the client turns them back into model handles
 * whose first animated lights the WC3 renderer samples. An empty path publishes no light. */
void G_SetDayNightModels(cstring_t terrain, cstring_t unit) {
    int terrain_model = 0, unit_model = 0;
    char value[16];

    if (gi.RegisterMedia) {
        if (terrain && *terrain) terrain_model = GI_ModelIndex(&gi, terrain);
        if (unit && *unit) unit_model = GI_ModelIndex(&gi, unit);
    }
    if (gi.configstring) {
        snprintf(value, sizeof(value), "%d", terrain_model);
        gi.configstring(CS_TERRAIN_LIGHT_MODEL, value);
        snprintf(value, sizeof(value), "%d", unit_model);
        gi.configstring(CS_ENTITY_LIGHT_MODEL, value);
    }
}

static void G_SetFalseTimeOfDayValue(float value) {
    falseTimeofday_t *false_time = &level.timeofday.false_time;
    int32_t const hour = (int32_t)value;

    false_time->hour = hour;
    false_time->minute = (int32_t)((value - (float)hour) * 60.0f);
}

void G_SetFalseTimeOfDay(int32_t hour, int32_t minute, float duration) {
    float const before = G_GetTimeOfDay();
    falseTimeofday_t *false_time = &level.timeofday.false_time;
    float const step = (float)FRAMETIME / 1000.0f;

    *false_time = (falseTimeofday_t){
        .hour = hour,
        .minute = minute,
        .ticks_remaining = step > 0.0f ? (int32_t)(duration / step) : 0,
        .active = true,
        .initialized = false,
    };

    /* Warsmash exposes an existing false clock as the "before" value, then
     * replaces it with an uninitialized false clock.  The new clock becomes
     * effective on the next simulation tick, just like its Java state object. */
    G_CheckTimeOfDayEvents(before, G_GetTimeOfDay());
}

bool G_IsFalseTimeOfDay(void) {
    falseTimeofday_t const *false_time = &level.timeofday.false_time;
    return false_time->active && false_time->initialized;
}

/* Publish one normalized cycle value through an already-replicated player stat.
 * Static svc_layout sprite frames can bind to this value without resending the
 * ConsoleUI layer every simulation tick. */
static uint16_t G_PackDayPhase(float hours) {
    float const day_hours = game.constants.gameDayHours;
    float phase = day_hours > 0.0f ? hours / day_hours : 0.0f;

    if (!isfinite(phase)) phase = 0.0f;
    return (uint16_t)lroundf(MAX(0.0f, MIN(phase, 1.0f)) * (float)USHRT_MAX);
}

static void G_PublishTimeOfDayPhase(void) {
    uint16_t const packed = G_PackDayPhase(G_GetTimeOfDay());
    FOR_LOOP(i, game.max_clients) {
        game.clients[i].ps.stats[UI_PLAYERSTAT_ENV_PHASE] = packed;
        game.clients[i].ps.stats[UI_PLAYERSTAT_ENV_VARIANT] = G_IsFalseTimeOfDay() ? 1 : 0;
    }
}

static void G_CheckTimeOfDayEvents(float before, float after) {
    uint32_t const registry_high_water = G_EventRegistryHighWater();
    for (uint32_t word = 0; word < (registry_high_water + 63) / 64; ++word) {
        uint64_t events = level.events.game_state_event_mask[word];
        while (events) {
            uint32_t const event_index = word * 64 + (uint32_t)__builtin_ctzll(events);
            event_t *evt = &level.events.handlers[event_index];
            events &= events - 1;
            if (evt->state != WC3_GAME_STATE_TIME_OF_DAY) continue;
            if (!G_LimitMatches(evt->limitop, before, evt->limitval) &&
                G_LimitMatches(evt->limitop, after, evt->limitval))
            {
                G_PublishEventResponse(NULL, EVENT_GAME_STATE_LIMIT, evt);
            }
        }
    }
}

/* #2359: an explicit set costs no simulation time. Advance from it to each timer expiry instead
 * of letting both 50 ms callbacks read the same hour and losing the first frame after a set. */
void G_AdvanceDayClock(double seconds) {
    double const length = game.constants.gameDayLength;
    if (level.timeofday.false_time.active || length <= 0 || game.constants.gameDayHours <= 0) return;
    if (level.timeofday.pending_valid) {
        float const old = G_AppliedTimeOfDay();
        level.timeofday.elapsed = level.timeofday.pending * length / game.constants.gameDayHours;
        level.timeofday.pending_valid = false;
        G_CheckTimeOfDayEvents(old, G_GetTimeOfDay());
    }
    if (seconds <= 0 || level.timeofday.suspended) return;
    float const before = G_GetTimeOfDay(), scale = G_GetTimeOfDayScale();
    double const elapsed = level.timeofday.elapsed + scale * seconds;
    level.timeofday.elapsed = scale < 0.0f ? MAX(0.0, elapsed) : fmod(elapsed, length);
    G_AdvanceDayNight(before);
    G_CheckTimeOfDayEvents(before, G_GetTimeOfDay());
}

/* Warcraft owns one simulation clock for gameplay time of day. Misc.Dawn,
 * Dusk, DayHours and DayLength define its scale; presentation systems should
 * consume G_GetTimeOfDay() rather than maintain an independent timer. */
void G_UpdateTimeOfDay(void) {
    float const day_hours = game.constants.gameDayHours;
    float const day_length = game.constants.gameDayLength;

    if (day_hours <= 0.0f || day_length <= 0.0f) {
        G_PublishTimeOfDayPhase();
        return;
    }

    if (level.timeofday.false_time.active) {
        float const before = G_AppliedTimeOfDay();
        falseTimeofday_t *false_time = &level.timeofday.false_time;

        if (level.timeofday.pending_valid) {
            G_SetFalseTimeOfDayValue(level.timeofday.pending);
            level.timeofday.pending_valid = false;
        }
        false_time->initialized = true;
        false_time->ticks_remaining--;
        if (false_time->ticks_remaining <= 0)
            memset(false_time, 0, sizeof(*false_time));
        G_CheckTimeOfDayEvents(before, G_GetTimeOfDay());
    } else {
        G_AdvanceDayClock(level.timeofday.pending_valid ? 0 : FRAMETIME / 1000.0);
    }
    G_PublishTimeOfDayPhase();
}

/* TerrainArt\Water.slk "<tileset>Sha" height places the simulated water surface; the renderer reads the
 * same row, so floating and flying units rest on the drawn surface (Outland's Abyss sits 1.5 tiles down). */
void G_ApplyTilesetWaterHeight(mapInfo_t const *info) {
    char const tileset = info ? info->mainGroundType : 0;
    WaterData_t const *row = G_WaterData(MAKEFOURCC(tileset, 'S', 'h', 'a'));

    if (!row->id)
        fprintf(stderr, "G_LoadMap: no TerrainArt\\Water.slk row %cSha; water surface uses the raw W3E level\n",
                tileset ? tileset : '?');
    CM_W3SetWaterHeight(row->height);
}

static bool G_LoadMap(cstring_t mapFilename, mapLoadYield_t yield) {
    double const map_start = GAME_MAP_LOAD_NOW();
    double stage_start = map_start;
    /* A map it cannot load drops the session through gi.error and does not return; the drop's SV_Shutdown runs the
     * game's Shutdown, whose ShutdownUnitData clears the previous map's overrides as this branch once did. */
    CM_LoadMap(mapFilename, yield);
    GAME_MAP_LOAD_REPORT(mapFilename, "CM_LoadMap", stage_start);
    stage_start = GAME_MAP_LOAD_NOW();
    yield();
    /* CS_MODELS is rebuilt from index 1 for every SV_Map.  The server-side
     * animation metadata cache uses those indices too, so retaining it across
     * levels can make a new index resolve to the previous map's filename. */
    G_FreeModels();
    M_SharePathTextures(true);
    G_ResetScoreTransition();
    G_ResetDeferredFrees();
    G_ResolveMapPlayers((mapInfo_t *)CM_GetMapInfo());
    gi.ClearWorld();
    /* Old edicts can retain pointers into typed rows, so clear the world and
     * HUD before swapping the map-selected object-data overlay. */
    UI_ResetHud();
    G_ApplyMapGameDataSet(CM_GetMapInfo());
    G_ApplyTilesetWaterHeight(CM_GetMapInfo());
    GAME_MAP_LOAD_REPORT(mapFilename, "map-data-set", stage_start);
    stage_start = GAME_MAP_LOAD_NOW();
    /* Resolve presentation from the active map data set before publishing the
     * gameplay media contract. */
    cstring_t marker = Stb_IniCacheFind(&game.config.theme, "Default", "TargetPointConfirm");
    if (!marker || !*marker) fprintf(stderr, "G_LoadMap: missing skin field TargetPointConfirm\n");
    gi.configstring(CS_ORDER_MARKER, marker ? marker : "");
    G_PublishMinimapIndicator();
    yield();
    G_MusicResetState();
    G_ResetAttackAlerts();
    G_MinimapMarkersReset();
    G_MinimapIconsReset();
    G_SetCreepCampMarkersShown(-1, true); /* each map starts with the creep camps shown, as retail's does */
    G_SetMinimapTerrainShown(-1, true);
    G_SetFormationOn(-1, true); /* and with formation movement on, as each 1.29.2 game did (g_formation.c) */
    G_SetMapUnitOverrides(CM_GetMapInfo());
    G_SetMapAbilityOverrides(CM_GetMapInfo());
    G_SetMapUpgradeOverrides(CM_GetMapInfo());
    G_ResetCustomKeys(); /* each client sends its file before begin, after the map's objects its sections may name */
    /* SV_Map already wiped CS_IMAGES/CS_FONTS. Bind every panel once so write
     * paths do not parse FDF on first use. */
    UI_LoadHud();
    GAME_MAP_LOAD_REPORT(mapFilename, "hud-bind", stage_start);
    stage_start = GAME_MAP_LOAD_NOW();
    yield();
    G_SpawnEntities(mapFilename, yield);
    GAME_MAP_LOAD_REPORT(mapFilename, "spawn-entities", stage_start);
    stage_start = GAME_MAP_LOAD_NOW();
    yield();
    strlcpy(level.map_path, mapFilename, sizeof(level.map_path));
    G_StartScripts();
    GAME_MAP_LOAD_REPORT(mapFilename, "start-scripts", stage_start);
    yield();
    level.started = true;
    MAP_LOAD_LOG("map=%s phase=G_LoadMap total-ms=%.3f\n", mapFilename,
                     GAME_MAP_LOAD_NOW() - map_start);
    return true;
}

/* war3mapMisc.txt is first so FS_FindSheetCell (first-match) prefers map/base
 * war3mapMisc keys over stock MiscGame — matching the documented override rule. */
cstring_t miscdata_files[] = {
    "war3mapMisc.txt",
    "UI\\MiscData.txt",
    "Units\\MiscData.txt",
    "Units\\MiscGame.txt",
    "UI\\MiscUI.txt",
    "UI\\SoundInfo\\MiscData.txt",
    NULL
};

static void InitMiscValue(cstring_t name, float *dest) {
    cstring_t strvalue = Stb_IniCacheFind(&game.config.misc, "Misc", name);
    *dest = strvalue ? atof(strvalue) : 0;
}

static void InitMiscValueDefault(cstring_t name, float *dest, float fallback) {
    cstring_t strvalue = Stb_IniCacheFind(&game.config.misc, "Misc", name);
    /* BZ_HARDCODED_DATA_FALLBACK: stock WC3 1.29 defaults are used only when
     * the authoritative MiscGame field is absent from the active data set. */
    *dest = strvalue && *strvalue ? (float)atof(strvalue) : fallback;
}

static uint32_t InitMiscList(cstring_t name, float *dest, uint32_t capacity) {
    cstring_t value = Stb_IniCacheFind(&game.config.misc, "Misc", name);
    uint32_t count = 0;

    if (!value || !*value) return 0;
    while (*value && count < capacity) {
        char *end = NULL;
        while (*value == ' ' || *value == '\t') value++;
        dest[count] = strtof(value, &end);
        if (!end || end == value) {
            fprintf(stderr, "Invalid Misc.%s list near '%s'\n", name, value);
            break;
        }
        count++;
        value = end;
        while (*value == ' ' || *value == '\t') value++;
        if (*value == ',') {
            value++;
        } else if (*value) {
            fprintf(stderr, "Invalid Misc.%s separator near '%s'\n", name, value);
            break;
        }
    }
    return count;
}

static void InitConstants(void) {
    static float const default_damage_bonus[8][8] = {
        /* BZ_HARDCODED_DATA_FALLBACK: WC3 1.29 MiscGame defaults. */
        { 1.00f, 1.00f, 1.00f, 1.00f, 1.00f, 1.00f, 1.00f, 1.00f }, /* unknown */
        { 1.00f, 1.50f, 1.00f, 0.70f, 1.00f, 1.00f, 0.05f, 1.00f }, /* normal  */
        { 2.00f, 0.75f, 1.00f, 0.35f, 1.00f, 0.50f, 0.05f, 1.50f }, /* pierce  */
        { 1.00f, 0.50f, 1.00f, 1.50f, 1.00f, 0.50f, 0.05f, 1.50f }, /* siege   */
        { 1.00f, 1.00f, 1.00f, 1.00f, 1.00f, 0.70f, 0.05f, 1.00f }, /* spells  */
        { 1.00f, 1.00f, 1.00f, 1.00f, 1.00f, 1.00f, 1.00f, 1.00f }, /* chaos   */
        { 1.25f, 0.75f, 2.00f, 0.35f, 1.00f, 0.50f, 0.05f, 1.00f }, /* magic   */
        { 1.00f, 1.00f, 1.00f, 0.50f, 1.00f, 1.00f, 0.05f, 1.00f }, /* hero    */
    };
    static struct { uint32_t type; cstring_t key; } const damage_rows[] = {
        { ATK_NORMAL, "DamageBonusNormal" },
        { ATK_PIERCE, "DamageBonusPierce" },
        { ATK_SIEGE,  "DamageBonusSiege"  },
        { ATK_SPELLS, "DamageBonusSpells" },
        { ATK_CHAOS,  "DamageBonusChaos"  },
        { ATK_MAGIC,  "DamageBonusMagic"  },
        { ATK_HERO,   "DamageBonusHero"   },
    };
    /* MiscGame's EtherealDamageBonus column order; the damage tables' rows use the same names. */
    static uint32_t const eth_cols[] = {
        ATK_NORMAL, ATK_PIERCE, ATK_SIEGE, ATK_MAGIC, ATK_CHAOS, ATK_SPELLS, ATK_HERO
    };
    uint32_t const eth_count = sizeof(eth_cols) / sizeof(*eth_cols);
    float defend_deflection, guard_return_seconds, ethereal_ally, immune_resist, ethereal[8];
    Stb_IniCacheLoadFiles(&game.config.misc, miscdata_files);
    InitMiscValue("ReactionDelay", &game.constants.reactionDelay);
    InitMiscValue("MaxCollisionRadius", &game.constants.maxCollisionRadius);
    G_InitSpeedConstants();
    InitMiscValue("DecayTime", &game.constants.decayTime);
    InitMiscValue("BoneDecayTime", &game.constants.boneDecayTime);
    InitMiscValue("DissipateTime", &game.constants.dissipateTime);
    InitMiscValue("StructureDecayTime", &game.constants.structureDecayTime);
    InitMiscValue("BulletDeathTime", &game.constants.bulletDeathTime);
    InitMiscValue("CloseEnoughRange", &game.constants.closeEnoughRange);
    InitMiscValue("Dawn", &game.constants.dawnTimeGameHours);
    InitMiscValue("Dusk", &game.constants.duskTimeGameHours);
    InitMiscValue("DayHours", &game.constants.gameDayHours);
    InitMiscValue("DayLength", &game.constants.gameDayLength);
    InitMiscValue("BuildingAngle", &game.constants.buildingAngle);
    InitMiscValue("RootAngle", &game.constants.rootAngle);
    /* BZ_HARDCODED_DATA_FALLBACK: stock WC3 follow distances. These are
     * distinct from AcquireRange; map Misc overrides remain authoritative. */
    InitMiscValueDefault("FollowRange", &game.constants.followRange, 300.0f);
    /* Stock WC3 Units\MiscData.txt values. war3mapMisc.txt remains authoritative. */
    InitMiscValueDefault("AttackNotifyDelay", &game.constants.attackNotifyDelay, 30.0f);
    InitMiscValueDefault("AttackNotifyRange", &game.constants.attackNotifyRange, 1250.0f);
    InitMiscValueDefault("TradingIncSmall", &game.constants.tradingIncSmall, 100.0f);
    InitMiscValueDefault("TradingIncLarge", &game.constants.tradingIncLarge, 200.0f);
    /* BZ_HARDCODED_DATA_FALLBACK: stock WC3 creep leash. Seconds become the
     * uint32 simulation clock, so clamp malformed or extreme map values first. */
    InitMiscValueDefault("GuardDistance", &game.constants.guardDistance, 600.0f);
    InitMiscValueDefault("MaxGuardDistance", &game.constants.maxGuardDistance, 1000.0f);
    InitMiscValueDefault("GuardReturnTime", &guard_return_seconds, 5.0f);
    game.constants.guardDistance = MAX(0.0f, game.constants.guardDistance);
    game.constants.maxGuardDistance = MAX(game.constants.guardDistance, game.constants.maxGuardDistance);
    game.constants.guardReturnMs = (uint32_t)(MIN(MAX(guard_return_seconds, 0.0f), (float)(UINT32_MAX / 1000u)) * 1000.0f);

    memcpy(game.constants.damageBonus, default_damage_bonus, sizeof(default_damage_bonus));
    FOR_LOOP(i, sizeof(damage_rows) / sizeof(damage_rows[0])) {
        uint32_t const row = damage_rows[i].type;
        InitMiscList(damage_rows[i].key, game.constants.damageBonus[row], 8);
    }
    memcpy(game.constants.etherealDamageBonus, g_stock_ethereal_bonus, sizeof(g_stock_ethereal_bonus));
    FOR_LOOP(i, eth_count) ethereal[i] = g_stock_ethereal_bonus[eth_cols[i]];
    InitMiscList("EtherealDamageBonus", ethereal, eth_count);
    FOR_LOOP(i, eth_count) game.constants.etherealDamageBonus[eth_cols[i]] = ethereal[i];
    InitMiscValueDefault("EtherealDamageBonusAlly", &ethereal_ally, 0.0f);
    InitMiscValueDefault("MagicImmunesResistDamage", &immune_resist, 1.0f);
    game.constants.etherealBonusAlly = ethereal_ally != 0.0f;
    game.constants.magicImmuneResist = immune_resist != 0.0f;
    InitMiscValueDefault("DefenseArmor", &game.constants.defenseArmor, 0.06f);
    InitMiscValueDefault("StrAttackBonus", &game.constants.strAttackBonus, 1.0f);
    InitMiscValueDefault("AgiDefenseBonus", &game.constants.agiDefenseBonus, 0.3f);
    /* Units\MiscData.txt hero attribute constants; war3mapMisc.txt may override them. */
    InitMiscValueDefault("AgiDefenseBase", &game.constants.agiDefenseBase, -2.0f);
    InitMiscValueDefault("StrHitPointBonus", &game.constants.strHitPointBonus, 25.0f);
    InitMiscValueDefault("IntManaBonus", &game.constants.intManaBonus, 15.0f);
    InitMiscValueDefault("StrRegenBonus", &game.constants.strRegenBonus, 0.05f);
    InitMiscValueDefault("IntRegenBonus", &game.constants.intRegenBonus, 0.05f);
    InitMiscValueDefault("AgiAttackSpeedBonus", &game.constants.agiAttackSpeedBonus, 0.02f);
    InitMiscValueDefault("AgiMoveBonus", &game.constants.agiMoveBonus, 0.0f);
    InitMiscValueDefault("DefendDeflection", &defend_deflection, 1.0f);
    game.constants.defendDeflection = defend_deflection != 0.0f;
    game.constants.combatConstantsLoaded = true;

    G_InitFoodConstants();
    G_InitMissConstants();
}

/* The high-ground miss (S_ResolveAttackHitWithArrow), from the Misc data InitConstants loaded: Units\MiscData.txt
 * 1.29.2 has ChanceToMiss=0.25 and MissDamageReduction=0.5, and a map's war3mapMisc.txt may set either. A function of
 * its own so a test can run it against a Misc cache it made. Neither key was read before. No stock value stands in
 * for a data set without them: no chance is no miss. */
void G_InitMissConstants(void) {
    InitMiscValue("ChanceToMiss", &game.constants.missChance);
    InitMiscValue("MissDamageReduction", &game.constants.missFactor);
    game.constants.missChance = MIN(MAX(game.constants.missChance, 0.0f), 1.0f);
    game.constants.missFactor = MIN(MAX(game.constants.missFactor, 0.0f), 1.0f);
}

/* The limits a unit's movement speed is held to (unit_effective_speed), from the Misc data InitConstants loaded. A
 * function of its own so a test can run it against a Misc cache it made. */
void G_InitSpeedConstants(void) {
    /* BZ_HARDCODED_DATA_FALLBACK: Units\MiscGame.txt 1.29.2's values, for a data set that leaves the keys out. */
    InitMiscValueDefault("MinUnitSpeed", &game.constants.minUnitSpeed, 150.0f);
    InitMiscValueDefault("MaxUnitSpeed", &game.constants.maxUnitSpeed, 400.0f);
    InitMiscValueDefault("MinBldgSpeed", &game.constants.minBldgSpeed, 25.0f);
    InitMiscValueDefault("MaxBldgSpeed", &game.constants.maxBldgSpeed, 400.0f);
}

/* The food limit and the upkeep levels, from the Misc data InitConstants loaded. A function of its own so a test can
 * run it against a Misc cache it made.
 * No retail 1.29.2 text table sets these four keys (Units\MiscMetaData.slk only names them): the game falls back to
 * values in its executable, by game version, and only a map's war3mapMisc.txt sets them. They read 0 and empty here
 * before, so retail data played with no food limit and no upkeep. */
void G_InitFoodConstants(void) {
    /* BZ_HARDCODED_DATA_FALLBACK: Warcraft III.exe 1.29.2's own tables, Reign of Chaos then The Frozen Throne (food
     * limit at file offset 0xa688e8, upkeep levels at 0xa68898; the gold taxes are filled in by the static
     * initialiser at 0xf60). It pads the levels with 10000 and the taxes with 0.60 to ten entries; G_UpkeepRate's
     * clamp to the last tax is the same thing. Its lumber taxes are all 0, which an empty list already means. */
    static struct { float ceiling, usage[2]; } const stock[2] = { { 90.0f, { 40.0f, 70.0f } }, { 100.0f, { 50.0f, 80.0f } } };
    static float const gold_tax[3] = { 0.00f, 0.30f, 0.60f };
    uint32_t const version = atoi(gi.CvarString("fs_expansion", "0")) != 0;
    float food_ceiling;

    InitMiscValueDefault("FoodCeiling", &food_ceiling, stock[version].ceiling);
    game.constants.foodCeiling = MAX(0, (int32_t)food_ceiling);
    game.constants.upkeepUsageCount = InitMiscList("UpkeepUsage", game.constants.upkeepUsage, MAX_UPKEEP_TIERS);
    game.constants.upkeepGoldTaxCount = InitMiscList("UpkeepGoldTax", game.constants.upkeepGoldTax, MAX_UPKEEP_TIERS);
    game.constants.upkeepLumberTaxCount = InitMiscList("UpkeepLumberTax", game.constants.upkeepLumberTax, MAX_UPKEEP_TIERS);
    if (!game.constants.upkeepUsageCount) {
        memcpy(game.constants.upkeepUsage, stock[version].usage, sizeof(stock[version].usage));
        game.constants.upkeepUsageCount = sizeof(stock[version].usage) / sizeof(float);
    }
    if (!game.constants.upkeepGoldTaxCount) {
        memcpy(game.constants.upkeepGoldTax, gold_tax, sizeof(gold_tax));
        game.constants.upkeepGoldTaxCount = sizeof(gold_tax) / sizeof(*gold_tax);
    }
}

/* -------------------------------------------------------------------------
 * In-game JASS test runner.
 *
 * Activated by passing +set jass_test <script.j> on the command line.
 * Optionally specify the entrypoint with +set jass_test_entry <function>.
 * The game binary exits 0 on success, 1 on any assertion failure.
 *
 * Example:
 *   openwarcraft3 -data <dir> +set jass_test games/warcraft-3/tests/fixtures/test_jass_assertions.j
 * ------------------------------------------------------------------------- */
static void G_ApplyMapGameDataSet(mapInfo_t const *mapinfo) {
    char prefix[sizeof(game.data_prefix)];
    uint32_t game_version = atoi(gi.CvarString("fs_expansion", "0")) != 0 ? 1u : 0u;
    wc3MapGameDataPrefixParams_t params = {
        .info = mapinfo, .version = game_version, .out = prefix, .size = sizeof(prefix)
    };

    G_MapGameDataPrefix(&params);
    /* Always reload at the map boundary: even when the W3I data-set prefix is
     * unchanged, the mounted map archive may supply Units\*.txt / war3mapMisc.txt
     * that the previous InitUnitData never saw. */
    ShutdownUnitData();
    Stb_IniCacheFree(&game.config.theme);
    Stb_IniCacheFree(&game.config.map_skin);
    Stb_IniCacheFree(&game.config.misc);
    strlcpy(game.data_prefix, prefix, sizeof(game.data_prefix));
    Stb_IniCacheLoad(&game.config.theme, "UI\\war3skins.txt");
    /* The mounted map may override Game Interface skin fields.  Keep this
     * separate from war3skins.txt because the map file stores overrides in
     * [CustomSkin] rather than the race/Default sections used by the stock
     * skin table. */
    Stb_IniCacheLoad(&game.config.map_skin, "war3mapSkin.txt");
    InitConstants();
    double init_unit_data_start = GAME_MAP_LOAD_NOW();
    InitUnitData();
    MAP_LOAD_LOG("phase=map-unit-data ms=%.3f\n",
                     GAME_MAP_LOAD_NOW() - init_unit_data_start);
    init_unit_data_start = GAME_MAP_LOAD_NOW();
    InitAbilities();
    MAP_LOAD_LOG("phase=map-abilities ms=%.3f\n",
                     GAME_MAP_LOAD_NOW() - init_unit_data_start);
#ifndef DEBUG_MAP_LOAD
    (void)init_unit_data_start;
#endif
}

extern jassRawcode_t jass_rawcodes[];

static void G_RunJassTests(cstring_t script, cstring_t entry) {
    if (!entry || !*entry) {
        entry = "run_tests";
    }
    fprintf(stderr, "JASS test mode: script=%s entry=%s\n", script, entry);

    jass_sethost(&MAKE(jassHost_t,
        .MemAlloc           = gi.MemAlloc,
        .MemFree            = gi.MemFree,
        .GetTime            = gi.GetTime,
        .ReadFile = Game_ReadFile,
        .natives            = jass_funcs,
        .rawcodes           = jass_rawcodes,
        .GetPlayerByNumber  = G_GetLanePlayer,
        .TimerCoroutineValid = G_TimerCoroutineValid,
        .HandleId           = G_JassHandleId,
        .Numbers            = &jass_numbers,
        .IsZeroHandle       = G_JassIsZeroHandle,
        .HandleSerial       = G_JassHandleSerial,
    ));

    /* No map or entity yet, but the unit tables: UnitId and UnitId2String read UnitUI.slk names. */
    InitUnitData();
    jass_t *j = jass_newstate();
    if (!jass_dofile(j, script)) {
        fprintf(stderr, "JASS test error: could not load '%s'\n", script);
        jass_close(j);
        exit(1);
    }

    jass_callbyname(j, entry, true);
    /* Pump coroutines until all finish (no timer advancement needed for immediate tests). */
    jass_runevents(j);

    bool failed = jass_rterror_pending(j);
    if (failed) {
        fprintf(stderr, "JASS test FAILED: %s\n", jass_rterror_message(j));
    } else {
        fprintf(stderr, "JASS test PASSED\n");
    }
    jass_close(j);
    exit(failed ? 1 : 0);
}

static void G_InitGame(void) {
    cstring_t jass_test = gi.CvarString("jass_test", "");
    if (jass_test && *jass_test) {
        cstring_t jass_entry = gi.CvarString("jass_test_entry", "");
        G_RunJassTests(jass_test, jass_entry);
        /* G_RunJassTests always calls exit() */
    }

    G_ResetScriptSave();
    G_ResetScoreTransition();
    G_ResetDifficultyTransition();
    G_CampaignProgressResetRuntime();
#ifndef BZ_TESTS
    /* A new random sequence per run. libc rand() had one only by accident (the renderer's particles drew from it);
     * the in-engine tests keep seed 1, the start they were written against. SetRandomSeed and the SC2API seed
     * still set it later. */
    G_SeedRandom(G_RunSeed());
#endif
    fprintf(stderr, "Game initialization.\n");
    fprintf(stderr, "Game is starting up.\n");
    fprintf(stderr, "Game is openwarcraft3 built on %s.\n", __DATE__);

    g_edicts = gi.MemAlloc(sizeof(edict_t) * MAX_ENTITIES);
    memset(g_edicts, 0, sizeof(edict_t) * MAX_ENTITIES);
    
    globals.edicts = g_edicts;
    globals.max_edicts = MAX_ENTITIES;
    G_PoolsReset();
    globals.max_clients = MAX_CLIENTS;
    globals.num_edicts = globals.max_clients;
    FOR_LOOP(i, globals.max_clients) {
        g_edicts[i].s.number = i;
    }

    game.max_clients = globals.max_clients;
    game.clients = gi.MemAlloc(game.max_clients * sizeof(gameClient_t));
    memset(game.clients, 0, game.max_clients * sizeof(gameClient_t));
    game.data_prefix[0] = '\0';
    Stb_IniCacheLoad(&game.config.theme, "UI\\war3skins.txt");
    InitConstants();
    double init_unit_data_start = GAME_MAP_LOAD_NOW();
    InitUnitData();
    MAP_LOAD_LOG("phase=process-unit-data ms=%.3f\n",
                     GAME_MAP_LOAD_NOW() - init_unit_data_start);
    init_unit_data_start = GAME_MAP_LOAD_NOW();
    InitAbilities();
    MAP_LOAD_LOG("phase=process-abilities ms=%.3f\n",
                     GAME_MAP_LOAD_NOW() - init_unit_data_start);
    G_InitMapSkinTexts();
    G_ResetSelectionSoundState();
    G_ResetSoundPresentationState();
    G_SeedScriptPitch((uint32_t)G_RandomState());
    G_CommandErrorReset();
    G_RegisterGlobalSounds();
    UI_ResetHud();
    fprintf(stderr, "Game initialized.\n\n");
#ifndef DEBUG_MAP_LOAD
    (void)init_unit_data_start;
#endif
}

static void G_ShutdownGame(void) {
    G_ResetScriptSave();
    G_ResetScoreTransition();
    G_ResetDifficultyTransition();
    if (g_edicts == NULL) {
        return;
    }
    G_PoolsReportPeaks();
    M_SharePathTextures(false);
    G_ResetSelectionSoundState();
    G_CommandErrorReset();
    G_PreloadReset();
    UI_ResetHud();
    gi.SetPaused(false);
    G_ClearJassNumbers();
    G_BotShutdown();
    if (level.vm) { jass_close(level.vm); level.vm = NULL; }
    G_ClearJassGroupRegistry();
    G_ClearAbilityPresentationOverrides();
    G_ClearJassFrames();
    G_ClearScriptFields();
    G_ClearGround();
    G_ClearItemTextOverrides();
    G_ClearHeroNames();
    G_FreeEventQueue();
    G_ClearRegionRegistry();
    G_ClearLeaderboardRegistry();
    G_ClearMultiboardRegistry();
    G_FowShutdown();
    G_BlightShutdown();
    G_ClearTerrainPathEdits();
    G_FreeModels();
    G_FreeAnimationNames();
    G_ResetStringCaches();
    if (game.clients) FOR_LOOP(i, game.max_clients) {
        G_ClearPlayerAbilityAvailability(game.clients + i);
        G_ClearUnitShortcutVitals(game.clients + i);
    }
    gi.MemFree(g_edicts);
    g_edicts = NULL;
    globals.edicts = NULL;
    globals.num_edicts = 0;

    ShutdownUnitData();
    Stb_IniCacheFree(&game.config.theme);
    Stb_IniCacheFree(&game.config.map_skin);
    Stb_IniCacheFree(&game.config.misc);
    game.data_prefix[0] = '\0';
    SAFE_DELETE(game.clients, gi.MemFree);
}

/* Every JASS fade and filter is a textured cinefilter. Plain fade masks keep
 * the authored alpha so CinematicFadeBJ reaches opaque; masks with their own
 * alpha (DreamFilter's vignette) draw at half the authored alpha, which
 * matches retail footage. Alpha 0 hides the filter. */
static float G_CineFilterProgress(void) {
    uint32_t const duration = level.cinefilter.end.time - level.cinefilter.start.time;
    uint32_t const now = G_Time();
    if (!duration || now >= level.cinefilter.end.time) return 1.0f;
    if (now <= level.cinefilter.start.time) return 0.0f;
    return (now - level.cinefilter.start.time) / (float)duration;
}

static color32_t G_CineFilterColor(void) {
    float const k = G_CineFilterProgress();
    if (!level.cinefilter.displayed || G_SkipCutscene()) return MAKE(color32_t, 0, 0, 0, 0);
    return MAKE(color32_t,
                (uint8_t)LerpNumber(level.cinefilter.start.color.r, level.cinefilter.end.color.r, k),
                (uint8_t)LerpNumber(level.cinefilter.start.color.g, level.cinefilter.end.color.g, k),
                (uint8_t)LerpNumber(level.cinefilter.start.color.b, level.cinefilter.end.color.b, k),
                /* At the authored alpha, texture alpha channel or not, as 1.29.2 draws it (probes bl1, bl2). Ours
                 * halved it for a texture whose header declared alpha, so BSCFX.blp showed see-through (#891). */
                (uint8_t)LerpNumber(level.cinefilter.start.color.a, level.cinefilter.end.color.a, k));
}

/* Natives that never set UVs leave an empty box; draw those with full UVs. */
static box2_t G_CineFilterUVBox(box2_t uv) {
    if (uv.min.x == uv.max.x && uv.min.y == uv.max.y)
        return MAKE(box2_t, .min = { 0, 0 }, .max = { 1, 1 });
    return uv;
}

static box2_t G_CineFilterUV(void) {
    box2_t const a = G_CineFilterUVBox(level.cinefilter.start.uv);
    box2_t const b = G_CineFilterUVBox(level.cinefilter.end.uv);
    float const k = G_CineFilterProgress();
    return MAKE(box2_t,
                .min = { LerpNumber(a.min.x, b.min.x, k), LerpNumber(a.min.y, b.min.y, k) },
                .max = { LerpNumber(a.max.x, b.max.x, k), LerpNumber(a.max.y, b.max.y, k) });
}

/* The map's filter, or with none the dim 1.29.2 drew over the world behind a script dialog, the Game Menu, Quests
 * and the Log (#835, #922: 0.38 of the world stayed). Not under the chat box nor PauseGame, and the Game Menu over a
 * PauseGame dimmed nothing. Ours drew the world at full brightness under all of them. Written each frame and when a
 * modal opens or closes, as a modal pauses a single-player game on the same call. Under the dim 1.29.2 also lit the
 * world as at noon while its clock kept the night; ours dimmed the night light (t_dialog_light.c). */
static void G_WriteClientCineFilter(gameClient_t *client) {
    color32_t const color = G_CineFilterColor();
    bool const dim = !color.a && client->modal_flags && !level.script_paused;
    client->ps.stats[UI_PLAYERSTAT_LIGHT_PHASE] =
        dim ? G_PackDayPhase(WC3_DIALOG_LIGHT_HOURS) : client->ps.stats[UI_PLAYERSTAT_ENV_PHASE];
    client->ps.cinefilter_image = color.a ? level.cinefilter.texture : 0;
    client->ps.cinefilter_color = dim ? MAKE(color32_t, 0, 0, 0, WC3_DIALOG_DIM_ALPHA) : color;
    client->ps.cinefilter_blendmode = dim ? BLEND_MODE_BLEND : level.cinefilter.blendmode;
    client->ps.cinefilter_uv = G_CineFilterUV();
    client->ps.cinefilter_texmapflags = dim ? TEXMAP_FLAG_NONE : level.cinefilter.texmapflags;
}

bool G_SkipCutscene(void) {
    cstring_t value;

    value = gi.CvarString("skip_cutscene", "0");
    return value && *value && strcmp(value, "0");
}

vec3_t G_MakeServerOrigin(float x, float y, float z_offset) {
    return (vec3_t){ x, y, CM_GetCameraHeightAtPoint(x, y) + CM_GetCameraHeightOffset() + z_offset };
}

vec2_t G_ClampCameraPosition(gameClient_t *client, vec2_t const *position) {
    vec2_t clamped = position ? *position : (vec2_t){ 0, 0 };
    box2_t bounds = level.camera_bounds;

    (void)client;
    if (!position) return clamped;
    if (bounds.max.x > bounds.min.x)
        clamped.x = MAX(bounds.min.x, MIN(bounds.max.x, clamped.x));
    if (bounds.max.y > bounds.min.y)
        clamped.y = MAX(bounds.min.y, MIN(bounds.max.y, clamped.y));
    return clamped;
}

static void G_ReclampClientCamera(gameClient_t *client) {
    vec2_t position;

    if (!client) return;
    position = (vec2_t){ client->ps.vieworigin.x, client->ps.vieworigin.y };
    position = G_ClampCameraPosition(client, &position);
    camerasetup_t const now = G_CameraFieldsAt(&client->camera, G_Time());
    client->ps.vieworigin = G_MakeCameraOrigin(client, position.x, position.y, client->camera.state.z_offset);
    G_HoldAbsoluteCamera(client, &now);
    position = G_ClampCameraPosition(client, &client->camera.old_state.position);
    client->camera.old_state.position = position;
    position = G_ClampCameraPosition(client, &client->camera.state.position);
    client->camera.state.position = position;
    if (client->camera.pan.active) {
        position = G_CameraPanPositionAtTime(client, G_Time(), NULL);
        client->camera.pan.start = G_ClampCameraPosition(client, &position);
        client->camera.pan.time = G_Time();
        position = G_ClampCameraPosition(client, &client->camera.pan.destination);
        client->camera.pan.destination = position;
    }
}

void G_SetCameraBounds(float const bounds[8]) {
    if (!bounds) return;
    level.camera_bounds = G_CameraBoundsRect(bounds);
    G_PublishMinimapBounds();
    FOR_LOOP(i, game.max_clients)
        G_ReclampClientCamera(game.clients + i);
}


void G_ClearCameraPan(gameClient_t *client) {
    if (!client) return;
    client->camera.pan.active = false;
    client->camera.pan.time = 0;
    client->camera.pan.start = (vec2_t){ 0, 0 };
    client->camera.pan.destination = (vec2_t){ 0, 0 };
    client->camera.pan.rate = (vec2_t){ 0, 0 };
}

/* The part of SetCameraRotateMode's sweep done at `now`: linear, as the 1.29.2 capture samples it (#414). */
static float G_CameraRotateFraction(gameClient_t const *client, uint32_t now) {
    uint32_t const elapsed = now > client->camera.rotate.time ? now - client->camera.rotate.time : 0;
    return client->camera.rotate.duration ? MIN(1.0f, elapsed / (float)client->camera.rotate.duration) : 1.0f;
}

/* SetCameraRotateMode's view at `now`: returns the view's yaw and writes the target, turned together round the point
 * by the sweep done so far, which may pass the half turn a field transition's shortest arc allows. Authored rotation
 * and the view's yaw turn opposite ways (G_CameraAuthoredToYaw). */
float G_CameraRotateAtTime(gameClient_t const *client, uint32_t now, vec2_t *position) {
    float const sweep = client->camera.rotate.sweep * G_CameraRotateFraction(client, now);
    float const c = cosf((float)DEG2RAD(sweep)), s = sinf((float)DEG2RAD(sweep));
    vec2_t const p = client->camera.rotate.center, d = Vector2_sub(&client->camera.rotate.start, &p);
    if (position) *position = (vec2_t){ p.x + d.x * c - d.y * s, p.y + d.x * s + d.y * c };
    return fmodf(client->camera.rotate.yaw - sweep, 360.0f);
}

/* StopCamera and SetCameraPosition stop 1.29.2's turn where it is and its view holds there (#414). */
void G_FreezeCameraRotate(gameClient_t *client, uint32_t now) {
    client->camera.rotate.sweep *= G_CameraRotateFraction(client, now);
    client->camera.rotate.duration = 0;
}

static float G_CameraPanAxisAtTime(float start, float destination, float rate, float elapsed) {
    float distance = destination - start;
    float step;

    if (distance == 0.0f || rate <= 0.0f || elapsed <= 0.0f) return start;
    step = rate * elapsed;
    if (step >= fabsf(distance)) return destination;
    return start + copysignf(step, distance);
}

vec2_t G_CameraPanPositionAtTime(gameClient_t *client, uint32_t now, bool *complete) {
    vec2_t position;
    float elapsed;

    if (complete) *complete = true;
    if (!client || !client->camera.pan.active)
        return client ? client->camera.state.position : (vec2_t){ 0, 0 };
    elapsed = now > client->camera.pan.time ?
        (now - client->camera.pan.time) / 1000.0f : 0.0f;
    position.x = G_CameraPanAxisAtTime(client->camera.pan.start.x, client->camera.pan.destination.x,
                                       client->camera.pan.rate.x, elapsed);
    position.y = G_CameraPanAxisAtTime(client->camera.pan.start.y, client->camera.pan.destination.y,
                                       client->camera.pan.rate.y, elapsed);
    if (complete)
        *complete = position.x == client->camera.pan.destination.x &&
                    position.y == client->camera.pan.destination.y;
    return position;
}

void G_ClearCameraTarget(gameClient_t *client, cstring_t func) {
    (void)func;
    if (!client || !client->camera.target_controller) {
        return;
    }
    client->camera.target_controller = NULL;
    client->camera.target_offset = (vec2_t){ 0, 0 };
    client->camera.target_mode = CAMERA_TARGET_FOLLOW;
    client->camera.orient_eye = (vec3_t){ 0, 0, 0 };
}

static float G_CameraOrientPitch(float attack) {
    return attack < 90.0f ? 90.0f + attack : -90.0f - attack;
}

static float G_CameraOrientYaw(float rotation, float pitch) {
    return pitch < 0.0f ? 450.0f - rotation : 270.0f - rotation;
}

static void G_UpdateCameraOrientTarget(gameClient_t *client, edict_t *target) {
    vec3_t focus = {
        target->s.origin2.x + client->camera.target_offset.x,
        target->s.origin2.y + client->camera.target_offset.y,
        target->s.origin.z,
    };
    vec3_t direction = Vector3_sub(&focus, &client->camera.orient_eye);
    float horizontal = sqrtf(direction.x * direction.x + direction.y * direction.y);
    float length = sqrtf(horizontal * horizontal + direction.z * direction.z);
    float distance = client->camera.state.target_distance;
    float attack, rotation, pitch;
    vec3_t camera_target;
    float base;

    if (length <= 0.0001f) {
        return;
    }

    attack = (float)RAD2DEG(atan2f(direction.z, horizontal));
    rotation = (float)RAD2DEG(atan2f(direction.y, direction.x));
    pitch = G_CameraOrientPitch(attack);

    /* Preserve the authored target distance.  The orbit target is a virtual
     * point on the look ray; moving that point instead of the source keeps the
     * source fixed while the unit can travel arbitrarily far away. */
    camera_target = Vector3_add(&client->camera.orient_eye,
        &(vec3_t){ direction.x * distance / length, direction.y * distance / length,
                   direction.z * distance / length });
    base = CM_GetCameraHeightAtPoint(camera_target.x, camera_target.y) + CM_GetCameraHeightOffset();

    client->camera.state.position = (vec2_t){ camera_target.x, camera_target.y };
    client->camera.state.z_offset = camera_target.z - base;
    client->camera.state.viewangles.x = pitch;
    client->camera.state.viewangles.z = G_CameraOrientYaw(rotation, pitch);
    client->camera.old_state = client->camera.state;
    G_StartCameraClock(&client->camera, G_Time(), 0);
}

/* The player's own follow ends with a scroll, a script's does not: maps drive with the arrow keys under it. */
bool G_CameraLocked(gameClient_t const *client) {
    return client->camera.target_controller && client->camera.target_mode != CAMERA_TARGET_SELECTION;
}

static void G_UpdateCameraTarget(gameClient_t *client) {
    edict_t *target = client->camera.target_controller;
    vec2_t position;

    if (G_CameraLocked(client)) client->ps.rdflags |= RDF_CAMERA_LOCKED;
    else client->ps.rdflags &= ~RDF_CAMERA_LOCKED;
    if (!target) {
        return;
    }
    if (!target->inuse) {
        G_ClearCameraTarget(client, "G_UpdateCameraTarget");
        return;
    }
    if (client->camera.target_mode == CAMERA_TARGET_ORIENT) {
        G_UpdateCameraOrientTarget(client, target);
        return;
    }
    position.x = target->s.origin2.x + client->camera.target_offset.x;
    position.y = target->s.origin2.y + client->camera.target_offset.y;
    position = G_ClampCameraPosition(client, &position);
    client->camera.old_state.position = position;
    client->camera.state.position = position;
    if (client->camera.target_mode == CAMERA_TARGET_FOLLOW_FACING) {
        /* Warsmash uses the target unit's facing as the camera horizontal
         * angle. WC3 unit state stores facing in radians while camera rotation
         * is in degrees and encoded as 90 - rotation. */
        client->camera.old_state.viewangles.z = 90.0f - (float)RAD2DEG(target->s.angle);
        client->camera.state.viewangles.z = 90.0f - (float)RAD2DEG(target->s.angle);
    }
}

#ifdef WC3_DEBUG_CAMERA_TRACE
/* Sample the realized local camera at 20 Hz only when fine tracing is enabled. */
static void G_CameraTraceFrame(void) {
    static uint32_t next;
    cstring_t mode = gi.CvarString("camera_trace", "0");
    uint32_t now = G_Time();

    if (!mode || strcmp(mode, "2")) {
        next = 0;
        return;
    }
    if (next && now < next) return;
    next = now + 50;
    if (game.max_clients && game.clients[0].connected)
        G_CameraTraceSnapshotForClient(game.clients, "periodic");
}
#else
static void G_CameraTraceFrame(void) { }
#endif

static clientCameraPreference_t *G_CameraPreference(gameClient_t const *client) {
    if (!client || client->ps.number >= MAX_PLAYERS) return NULL;
    return &level.camera_preferences[client->ps.number];
}

/* The player controller has no model; its focus and orbit still belong to the game. */
static void G_ClientInput(edict_t *ent, inputCmd_t const *cmd) {
    gameClient_t *client;
    if (!ent || !ent->client || !cmd) return;
    client = ent->client;
    if (cmd->action == BZ_INPUT_CAMERA_PREFERENCE) {
        if (!isfinite(cmd->camera_preference.default_distance) || cmd->camera_preference.default_distance < 0.0f ||
            !isfinite(cmd->camera_preference.maximum_distance) || cmd->camera_preference.maximum_distance < 0.0f) return;
        clientCameraPreference_t *preference = G_CameraPreference(client);
        if (!preference) return;
        preference->default_distance = cmd->camera_preference.default_distance;
        preference->maximum_distance = cmd->camera_preference.maximum_distance;
        preference->valid = true;
        return;
    }
    if (cmd->action == BZ_INPUT_POINTER) {
        G_PlanPointer(ent, cmd);
        return;
    }
    if (score_transition.terminal) return;
    if (client->no_control) return;
    if (cmd->action == BZ_INPUT_MOVE && (!cmd->move.buttons || !cmd->move.msec)) return;
    if (cmd->action == BZ_INPUT_VIEW) {
        client->camera.state.viewangles = cmd->view.angles;
        client->camera.state.target_distance = cmd->view.distance;
        client->camera.old_state = client->camera.state;
        G_StartCameraClock(&client->camera, G_Time(), 0);
    } else {
        vec2_t pos = cmd->action == BZ_INPUT_FOCUS ? cmd->focus
            : input_move_focus(cmd, &client->ps, atof(gi.CvarString("cl_camera_scroll_speed", "1400")));
        G_ClientSetCameraPosition(ent, &pos);
    }
}

/* TODO: retail's camera-noise waveform is undocumented. This deterministic oscillator keeps the native's
 * magnitude/velocity/vertOnly inputs and source/target independence until a retail trace replaces it. */
#define CAMERA_NOISE_RATE_Y 1.371 // ratio; detunes the Y oscillator from X so the shake does not trace a line
#define CAMERA_NOISE_RATE_Z 0.733 // ratio; detunes Z from both X and Y for the same reason
#define CAMERA_NOISE_PHASE_Y 1.7 // radians; starts Y away from the X zero crossing
#define CAMERA_NOISE_PHASE_Z 3.1 // radians; starts Z away from the X and Y zero crossings
#define CAMERA_NOISE_SOURCE_PHASE 2.2 // radians; keeps source noise out of lockstep with target noise

/* Camera shake is game logic, as view kicks are in Quake 2's p_view.c: sample the oscillator once per
 * server frame and hand the client a plain offset to interpolate. Either zero input clears the noise.
 *
 * Sampling limit: this runs at the 10 Hz server tick (FRAMETIME) and the client lerps linearly between
 * samples, so the visible shake cannot contain motion faster than 5 Hz. Any velocity above ~31 rad/s
 * aliases, and Blizzard.j's earthquake velocities (magnitude * 10^richter) are orders of magnitude above
 * that, so they show up as a fresh pseudo-random offset each tick rather than a smooth wave. How that
 * compares with retail's shake is unchecked. Do not move the evaluation into client/ to gain frequency;
 * see docs/architecture/game-client-boundary.md. */
static vec3_t G_CameraNoiseOffset(gameClient_t const *client, cameraNoiseSlot_t slot, double phase) {
    float const magnitude = client->camera.noise[slot].magnitude;
    float const velocity = client->camera.noise[slot].velocity;

    if (magnitude == 0.0f || velocity == 0.0f) return (vec3_t){ 0 };
    /* Blizzard.j earthquake velocities reach 1e5+; float phase loses whole cycles after a few minutes. */
    phase += G_Time() * 0.001 * (double)velocity;
    if (client->camera.noise[slot].vert_only) return (vec3_t){ 0, 0, (float)sin(phase) * magnitude };
    return (vec3_t){
        (float)sin(phase) * magnitude,
        (float)sin(phase * CAMERA_NOISE_RATE_Y + CAMERA_NOISE_PHASE_Y) * magnitude,
        (float)sin(phase * CAMERA_NOISE_RATE_Z + CAMERA_NOISE_PHASE_Z) * magnitude,
    };
}

void G_RunClients(void) {
    G_UpdateUnitResponsePresentation();
    G_RunAllyPlans(false);
    /* Each machine's own camera moves on, and its cursor and portrait reach it (g_views.c). */
    FOR_LOOP(i, game.max_clients) FOR_CLIENT_VIEWS(game.clients + i) {
        gameClient_t *client = game.clients+i;
        edict_t *client_ent = G_GetPlayerEntityByNumber(client->ps.number);
        bool pan_complete = false;
        vec2_t pan_position = { 0, 0 };
        G_UpdateCameraTarget(client);
        if (client->camera.pan.active)
            pan_position = G_CameraPanPositionAtTime(client, G_Time(), &pan_complete);
        camerasetup_t const now = G_CameraFieldsAt(&client->camera, G_Time());
        vec2_t const focus = client->camera.pan.active ? pan_position : now.position;
        client->ps.vieworigin = G_MakeCameraOrigin(client, focus.x, focus.y, now.z_offset);
        client->ps.viewangles = now.viewangles;
        client->ps.viewlocal = now.local;
        client->ps.distance = now.target_distance;
        player_set_lens(&client->ps, &(gameCamera_t){ .fov = now.fov, .znear = now.near_z, .zfar = now.far_z });
        /* The turn owns the target and the yaw and holds after it ends; it used to move the target onto the point and
         * write the final yaw into the rotation field, which 1.29.2 keeps reading as last set (#414). */
        if (client->camera.rotate.active) {
            float const zoff = client->ps.vieworigin.z - client->camera.target_height;
            vec2_t p;
            client->ps.viewangles.z = G_CameraRotateAtTime(client, G_Time(), &p);
            client->ps.vieworigin = G_MakeCameraOrigin(client, p.x, p.y, zoff);
        }
        G_HoldAbsoluteCamera(client, &now);
        client->ps.viewoffset = G_CameraNoiseOffset(client, CAMERA_NOISE_TARGET, 0.0);
        client->ps.eyeoffset = G_CameraNoiseOffset(client, CAMERA_NOISE_SOURCE, CAMERA_NOISE_SOURCE_PHASE);
        if (client->camera.pan.active && pan_complete) {
            client->camera.old_state.position = client->camera.pan.destination;
            client->camera.state.position = client->camera.pan.destination;
            G_ClearCameraPan(client);
        }
        /* Compose after the ordinary camera. A director never takes ownership
         * of scripted pans, the player's zoom or a manual camera target. */
        vec2_t shot;
        if (G_TournamentShot(client, &shot)) {
            client->ps.vieworigin = G_MakeCameraOrigin(client, shot.x, shot.y, 0);
            client->ps.distance = MAX(client->ps.distance, 2200.0f);
        }
        if (client_ent) client_ent->s.origin = client->ps.vieworigin;
        if (UI_UpdateTransmissionLifetime(client, 0)) client->presentation_dirty = true;
        if (UI_FadeTextMessages(client) || HUD_PortraitTintChanged(client_ent)) client->presentation_dirty = true;
        if (client_ent) G_UpdateCommandError(client_ent);
        if (client->connected && client->presentation_dirty && client_ent) {
            UI_WriteDialoguePresentation(client_ent);
            client->presentation_dirty = false;
        }
        if (client->connected) UI_UpdateCursorPresentation(client);
        G_WriteClientCineFilter(client);
    }
    G_CameraTraceFrame();
}

void G_InvalidateCommands(gameClient_t *client) {
    if (!client) return;
    client->commands_dirty = true;
    /* Shared-control viewers render the owner's production state. Keep their
     * cards live when the owner changes tech, queue, food, or resources. */
    FOR_LOOP(i, game.max_clients) {
        gameClient_t *viewer = game.clients + i;
        /* SetPlayerState can run for every player in a trigger. Only a clean controller's card can change here. */
        if (!viewer->connected || viewer->commands_dirty || !G_PlayerCanControl(viewer->ps.number, client->ps.number))
            continue;
        FOR_CONTROLLABLE_SELECTED_UNITS(viewer, ent) {
            if (ent->s.player == client->ps.number) {
                viewer->commands_dirty = true;
                break;
            }
        }
    }
}

/* Live per-unit button state (Stop's idle glow) changed; rebuild the cards of every viewer selecting it. */
void G_InvalidateUnitCommands(edict_t *unit) {
    if (!unit) return;
    FOR_LOOP(i, game.max_clients) {
        gameClient_t *client = game.clients + i;
        /* Any machine of the client may have it selected (g_views.c); the view pass rebuilds each one's card. */
        if (client->connected && (unit->selected & G_ClientSelectionMask(client))) client->commands_dirty = true;
    }
}

/* True only while G_StartScripts runs the map's main(). 1.29.2 never shows a timer dialog, leaderboard or multiboard
 * displayed then (probe maps: CreateTimerDialogBJ, CreateLeaderboardBJ, CreateMultiboardBJ in main() show nothing),
 * so the display natives ignore those calls. Not saved: no save happens inside main(). */
static bool g_running_main;

bool G_RunningMapMain(void) { return g_running_main; }
#ifdef BZ_TESTS
void G_SetTestRunningMain(bool running) { g_running_main = running; }
#endif

static void G_StartScripts(void) {
    if (level.scriptsStarted) {
        return;
    }

    /*
     * war3map.doo objects already exist in Open Work Work before generated
     * war3map.j main() runs. During this initial execution only,
     * CreateDestructable() may rebind generated gg_dest_* handles to those
     * preplaced instances.
     */
    G_SetDestructableScriptBinding(true);

    /* 1.29.2 lights a map whose script never calls SetDayNightModels with Lordaeron's models, whatever its tileset
     * (#1041, tools/parity/probes/default-dnc-tint.j on Felwood terrain); we published none, so DotA stayed unlit.
     * World Editor's main() calls it first, so a script's own call replaces these. */
    G_SetDayNightModels(DNC_DEFAULT_TERRAIN, DNC_DEFAULT_UNIT);
    uint32_t const placed = globals.num_edicts;
    g_running_main = true; /* main() is a coroutine: it runs in jass_runevents, not in jass_callbyname */
    jass_callbyname(level.vm, "main", true);
    level.scriptsStarted = true;
    jass_runevents(level.vm);
    g_running_main = false;
    G_TrimFreeSlots(placed);
    G_ApplyInitialCameraPositions();
    G_StampInitialCreepCamps();
    G_LeaveCreepGroupIds();
    G_TestMapStart(); /* after main(): a script's own FogEnable there would turn the test's reveal back */

    /* Optional offline capture for map-runtime research. The game module opens
     * the configured path after map initialization. */
    {
        cstring_t path = gi.CvarString ? gi.CvarString("wc3_runtime_export", "") : "";
        if (path && *path) {
            FILE *out = fopen(path, "w");
            if (!out) {
                fprintf(stderr, "WC3 runtime export: cannot open %s\n", path);
            } else {
                uint32_t rows = 0;
                fprintf(out, "rawcode\tentity\tplayer\thp_current\thp_max\tarmor\tattack1_base\tattack1_dice\tattack1_sides\tattack1_cooldown\tgold_bounty_base\tgold_bounty_dice\tgold_bounty_sides\tlumber_bounty_base\tlumber_bounty_dice\tlumber_bounty_sides\n");
                FOR_LOOP(i, globals.num_edicts) {
                    edict_t const *ent = g_edicts + i;
                    UnitBalance_t const *balance;
                    unitAttack_t const *attack;
                    unsigned char rawcode[4];
                    if (!ent->inuse || !(ent->s.flags & EF_UNIT)) continue;
                    balance = ent->data.UnitBalance;
                    attack = ent->unit_state ? &ent->unit_state->attack1 : NULL;
                    rawcode[0] = (unsigned char)(ent->class_id & 0xff);
                    rawcode[1] = (unsigned char)((ent->class_id >> 8) & 0xff);
                    rawcode[2] = (unsigned char)((ent->class_id >> 16) & 0xff);
                    rawcode[3] = (unsigned char)((ent->class_id >> 24) & 0xff);
                    fprintf(out, "%.4s\t%u\t%u\t%.3f\t%.3f\t%.3f\t%u\t%u\t%u\t%.4f\t%d\t%d\t%d\t%d\t%d\t%d\n",
                        rawcode, i, ent->s.player, ent->health.value, ent->health.max_value,
                        ent->unit_state ? ent->unit_state->armor_value : (balance ? balance->armor : 0.0f),
                        attack ? attack->damageBase : 0, attack ? attack->numberOfDice : 0,
                        attack ? attack->sidesPerDie : 0, attack ? attack->cooldown : 0.0f,
                        balance ? balance->goldBountyBase : 0, balance ? balance->goldBountyDice : 0,
                        balance ? balance->goldBountySides : 0, balance ? balance->lumberBountyBase : 0,
                        balance ? balance->lumberBountyDice : 0, balance ? balance->lumberBountySides : 0);
                    rows++;
                }
                fclose(out);
                fprintf(stderr, "WC3 runtime export: wrote %u live unit rows to %s\n", rows, path);
            }
        }
    }

    G_SetDestructableScriptBinding(false);
}

bool G_IsSinglePlayer(void) {
    uint32_t humans = 0;

    if (!level.mapinfo) return true;
    /* A lobby's observer is a human too, though its slot plays nothing: 1.29.2's host beside one chatted "To Allies:"
     * and had the chat dialog, a multiplayer game's (issue #571). */
    FOR_LOOP(i, MAX_PLAYERS) {
        mapPlayer_t const *player = level.mapinfo->players + i;
        if ((player->used && player->playerType == kPlayerTypeHuman) || player->lobbyObserver) humans++;
    }
    return humans <= 1;
}

/* All WC3_RESULT score/lifecycle diagnostics share this build-time gate.
 * The cvar remains a separate run-time switch in instrumented builds. */
bool G_GameResultDebugEnabled(void) {
#ifdef BZ_WC3_DEBUG_SCORE
    return gi.CvarString && atoi(gi.CvarString("wc3_game_result_debug", "0")) != 0;
#else
    return false;
#endif
}

void G_GameResultDebug(cstring_t format, ...) {
#ifdef BZ_WC3_DEBUG_SCORE
    va_list args;

    if (!G_GameResultDebugEnabled()) return;
    fprintf(stderr, "WC3_RESULT ");
    va_start(args, format);
    vfprintf(stderr, format, args);
    va_end(args);
    fputc('\n', stderr);
#else
    (void)format;
#endif
}

#define CUSTOM_CAMPAIGN_MISSIONS "menu_single_player_custom_campaign_missions" /* menu_main.c reopens the campaign */
/* Any other game goes back to the screen it was made on, which only the menu knows (menu_main.c; measured, #844). */
#define GAME_ENDED_MENU "menu_game_ended"
static bool G_IsCustomCampaignMap(cstring_t path) {
    PATHSTR campaign;
    return W3N_CampaignOfMap(path, campaign, sizeof(campaign));
}

void G_InitMapDifficulty(cstring_t map) {
    if (G_TakeDifficultyTransition(map, &level.setup.difficulty, &level.setup.default_difficulty)) return;
    level.setup.difficulty = level.setup.default_difficulty = G_StartDifficulty(map);
    /* Direct stock maps keep their script difficulty but have no campaign row (#1014). Keep W3N behaviour. A mission
     * the host opened a LAN lobby for from the campaign screen says so in the lobby's options (#1320): before, a LAN
     * game on a campaign map was never a campaign session, so its win advanced nobody's campaign. */
    level.setup.campaign_session = G_IsCustomCampaignMap(map) ||
        (WC3_IsCampaignMap(map) && (atoi(gi.CvarString(WC3_CAMPAIGN_LAUNCH_CVAR, "0")) != 0 ||
                                    (level.mapinfo && level.mapinfo->lobbyOptions & WC3_MAP_CAMPAIGN_SESSION)));
}

/* SetCampaignMenuRace is the legacy map-selected destination after a campaign
 * session. Resolve it in the game module and dispatch only generic menu names. */
static cstring_t G_CampaignMenuTarget(void) {
    static cstring_t const targets[] = {
        "menu_single_player_campaign",
        "menu_single_player_campaign_human",
        "menu_single_player_campaign_orc",
        "menu_single_player_campaign_undead",
        "menu_single_player_campaign_night_elf"
    };
    int32_t race = level.campaign_menu_race;
    if (G_IsCustomCampaignMap(level.map_path)) return CUSTOM_CAMPAIGN_MISSIONS;
    if (race < 1 || race > 4) race = 0;
    return targets[race];
}

void G_RequestEndGame(bool do_score_screen) {
    if (G_ScoreTransitionOwnsExit()) return;
    G_ResetDifficultyTransition();
    cstring_t map = level.map_path[0] ? level.map_path : gi.CvarString("map", "");
    bool campaign_select = level.campaign_select_on_end ||
        (G_IsSinglePlayer() && G_IsCampaignMapPath(map));
    BZ_WC3_SCORE_LOG("request EndGame score_screen=%u campaign_select=%u map=%s",
        (unsigned)do_score_screen, (unsigned)campaign_select, map ? map : "(null)");
    if (campaign_select) {
        level.campaign_select_on_end = false;
        if (do_score_screen) G_QueueScoreTransition(SESSION_MENU, G_CampaignMenuTarget());
        else gi.RequestSession(SESSION_MENU, G_CampaignMenuTarget());
        return;
    }
    if (do_score_screen) G_QueueScoreTransition(SESSION_MENU, GAME_ENDED_MENU);
    else gi.RequestSession(SESSION_MENU, GAME_ENDED_MENU);
}

bool G_IsCampaignMapPath(cstring_t path) {
    if (!path) return false;
    if (G_IsCustomCampaignMap(path)) return true; /* a custom campaign's map returns to that campaign's missions */
    /* Campaign folders identify single-player maps that should return to the campaign selector. */
    return WC3_IsCampaignMap(path);
}

void G_RequestQuitGame(void) {
    if (G_ScoreTransitionOwnsExit()) return;
    G_ResetDifficultyTransition();
    /* Quit returns campaign missions to the selector while other sessions use the main menu. */
    cstring_t map = level.map_path[0] ? level.map_path : gi.CvarString("map", "");
    bool single = G_IsSinglePlayer();
    /* Quit Mission returns to the selector. A race-specific command opens
     * the mission list and is reserved for EndGame's legacy campaign route. */
    cstring_t target = single && G_IsCampaignMapPath(map)
        ? (G_IsCustomCampaignMap(map) ? CUSTOM_CAMPAIGN_MISSIONS : "menu_single_player_campaign")
        : GAME_ENDED_MENU;

    /* Retail Quit Mission presents the outgoing scores before returning to campaign selection, or from a custom game
     * (a local map against computers, retail-score-experiments.md; #844) to its Custom Game screen: only campaigns
     * had it before. Do not bypass the deferred controller; a missing/invalid FDF still falls through to the
     * destination safely. A multiplayer game's Quit Mission keeps its path. */
    if (single)
        G_QueueScoreTransition(SESSION_MENU, target);
    else
        gi.RequestSession(SESSION_MENU, target);
}

void G_RequestChangeLevel(cstring_t map, bool do_score_screen) {
    PATHSTR inside;
    if (G_ScoreTransitionOwnsExit()) return;
    if (G_CustomCampaignLevel(map, inside, sizeof(inside))) map = inside; /* the next map of a custom campaign */
    BZ_WC3_SCORE_LOG("request ChangeLevel map=%s score_screen=%u", map ? map : "(null)", (unsigned)do_score_screen);
    if (!map || !*map || strlen(map) >= MAX_PATHLEN) return;
    if (script_save_rejected || script_standalone_load[0] || script_save_request.load_game) {
        fprintf(stderr, "WC3 ChangeLevel: conflicting scripted save/load request\n");
        return;
    }
    if (script_save_request.pending) {
        /* SaveAndChangeLevelBJ issues these calls in the same JASS callback.
         * Do not queue a map change until the required save has committed. */
        if (script_save_request.change_level) {
            fprintf(stderr, "WC3 ChangeLevel: duplicate transition during pending scripted save\n");
            return;
        }
        script_save_request.change_level = true;
        script_save_request.score_screen = do_score_screen;
        strlcpy(script_save_request.map, map, sizeof(script_save_request.map));
        return;
    }
    G_LeaveForLevel(map, do_score_screen);
}

void G_RequestRestartGame(bool do_score_screen) {
    cstring_t map;
    if (G_ScoreTransitionOwnsExit()) return;
    map = level.map_path[0] ? level.map_path :
        (gi.CvarString ? gi.CvarString("map", "") : "");
    BZ_WC3_SCORE_LOG("request RestartGame map=%s score_screen=%u", map ? map : "(null)", (unsigned)do_score_screen);
    if (script_save_rejected || script_standalone_load[0] || script_save_request.pending) return;
    if (!map || !*map) return;
    G_KeepEditionForRestart();
    G_LeaveForLevel(map, do_score_screen);
}

void G_RequestLoadGameMenu(void) {
    bool shown = false;
    if (G_ScoreTransitionOwnsExit()) return;
    BZ_WC3_SCORE_LOG("request LoadGameMenu");
    FOR_LOOP(i, game.max_clients) {
        gameClient_t *client = game.clients + i;
        edict_t *ent;
        if (!client->connected) continue;
        ent = G_GetPlayerEntityByNumber(client->ps.number);
        if (ent) shown |= UI_ShowGameMenuLoad(ent);
    }
    /* Without the authored in-game panel, the front-end load screen beats a paused map with no UI. */
    if (!shown) gi.RequestSession(SESSION_MENU, "menu_loadgame");
}

void G_RequestLoadGameNamed(cstring_t name) {
    if (G_ScoreTransitionOwnsExit() || !name || !*name) return;
    G_ResetDifficultyTransition();
    BZ_WC3_SCORE_LOG("request LoadGame name=%s", name);
    gi.RequestSession(SESSION_LOAD, name);
}

void G_RequestCampaignSelect(void) {
    if (G_ScoreTransitionOwnsExit()) return;
    G_ResetDifficultyTransition();
    /* Warcraft's ForceCampaignSelectScreen is called by SetCampaignAvailableBJ
     * while campaign ending cinematics are still running. It selects the
     * frontend destination for the eventual EndGame; it must not tear down the
     * active map immediately. */
    BZ_WC3_SCORE_LOG("request CampaignSelect");
    level.campaign_select_on_end = true;
}

/* One complete server-frame simulation step.
 * Skipped until the first map has been started; on the very first frame after
 * a map loads, the JASS "main" function is invoked to run map initialization
 * triggers. */
/* The client needs only this recipient-safe activity bit for the gamepad
 * bulk-select filter; do not replicate a unit's target or order details. */
static void G_UpdateGatheringFlags(void) {
    FOR_LOOP(i, globals.num_edicts) {
        edict_t *unit = g_edicts + i;
        edict_t *goal;
        bool gathering = false;
        if (!unit->inuse || !(unit->s.flags & EF_UNIT)) continue;
        unit->s.flags &= ~EF_GATHERING;
        goal = unit->orders ? unit->orders->resource_goal : NULL;
        if (goal && goal->inuse &&
            (!(goal->s.flags & EF_UNIT) || (goal->s.flags & EF_RESOURCE_SOURCE)))
            gathering = true;
        /* Wisps remain attached to a tree and intentionally have no
         * resource_goal; their move procedure is the authoritative work state. */
        if (unit->currentmove && unit->currentmove->proc == CAbilityWispHarvest)
            gathering = true;
        if (gathering) unit->s.flags |= EF_GATHERING;
    }
}

void G_RunFrame(void) {
    int path_work_budget = WC3_PATH_WORK_BUDGET;
    cstring_t path_work_value;

    /* A completed match can never resume gameplay, even if an external
     * pause owner releases the server scheduler before the deferred menu
     * action is consumed. Networking and score commands run separately. */
    if (score_transition.terminal) {
        /* If an unrelated engine owner clears pause, reassert our terminal
         * reason before the scheduler can advance another gameplay frame. */
        G_RefreshPauseState();
        return;
    }
    if (!level.started) return;

    level.framenum++;
    level.time = gi.GetTime();
    G_RunSaveSplash();

    G_PerfBeginFrame();
    G_StartScripts();
    UI_UpdateGameTimers();
    G_CheckPlayerStateEvents();
    G_RunTimers();
    G_PublishTimeOfDayPhase();
    G_RunEvents();
    jass_runevents(level.vm);
    G_LayOutDisplayedBoards(); /* after the frame's scripts: a dialog shown with the board still hides it (#485) */
    G_UpdateTimerDialogs();
    G_UpdateLeaderboards();
    G_RunTextTags();

    /* A result action may call RemovePlayer() and then PauseGame(true) from
     * the JASS work above.  The pause takes effect immediately at the server
     * boundary, so consume the newly published terminal result event before
     * this becomes the last simulation frame. */
    G_DrainPausedResultEvents();
    G_PerfMark(G_PERF_AI); /* computer players' scripts and the C that serves them, apart from the map's own */
    G_BotRunFrame();

    G_PerfMark(G_PERF_CLIENTS);
    G_RunClients();

    G_PerfMark(G_PERF_ENTITIES);
    G_RunEntityFrame();
    G_DrainPausedResultEvents(); /* a death trigger here may end the game and pause, as the scripts above may */
    M_RunFacings(); /* #1493: the drawn facing follows this tick's gameplay facing */
    G_UpdateLoopVolumes();

    G_UpdateGatheringFlags();

    /* Flow-field cache misses are resumable so arbitrary reachable move orders
     * never depend on a lifetime quota of synchronous whole-map floods.  Keep
     * the per-frame relaxation budget runtime-tunable for slower handhelds. */
    path_work_value = gi.CvarString
        ? gi.CvarString("wc3_path_work_budget", BZ_STRINGIFY(WC3_PATH_WORK_BUDGET)) : NULL;
    if (path_work_value)
        path_work_budget = atoi(path_work_value);
    path_work_budget = MAX(256, MIN(path_work_budget, 65536));
    G_PerfMark(G_PERF_PATH);
    CM_ProcessPathJobs((uint32_t)path_work_budget);

    G_PerfMark(G_PERF_UI);
    G_UpdateClientCommandCards();

    G_UpdateClientInfoPanels();
    UI_FollowScriptConsole();
    G_UpdateClientResourceBars();
    /* After the resource compare pass so Team Resources follows an owner's
     * gold/lumber/food change in the same frame as that owner's console. */
    G_UpdateMultiboards();
    /* Again: the leaderboard hangs below the multiboard, so a board that changed height this frame re-anchors it. */
    G_UpdateLeaderboards();
    G_UpdateClientUnitShortcuts();
    G_UpdateMineWorkerLabels();
    G_SendScriptFrames();
    G_SendGround();

    /* RemovePlayer queues its fallback result UI instead of writing it inline.
     * This gives victory/defeat event handlers a chance to enter cinematic mode
     * first; the overlay is emitted once that cinematic has returned to gameplay. */
    UI_FlushPendingGameResults();

    G_PerfMark(G_PERF_COLLIDE);
    G_SolveCollisions();
    G_PerfMark(G_PERF_FREES);
    G_RunDeferredFrees();
    G_RunConsumedItemFrees();
    G_RunMinimapMarkers();
    G_RunMinimapIcons();
    G_PerfMark(G_PERF_FOW);
    G_FowAuthorMask();
    G_FowUpdate();
    G_PerfMark(G_PERF_SELECT);
    G_UpdateClientSelections();
    G_FowSendDeltas();
    /* Optional live-map diagnostic: walk the player Hero, save, load, compare. */
    G_HeroSaveLoadAuditFrame();
    /* The VM callback stack is quiescent here. A restored snapshot must not
     * contain any transient outgoing session request. */
    G_FlushScriptSave();
    G_FlushScoreTransition();
    G_PerfEndFrame();
    G_StateHashFrame();
}

static cstring_t G_GetThemeValue(cstring_t filename) {
    cstring_t skinned = NULL;
    if (!strstr(filename, "\\")) {
        skinned = Stb_IniCacheFind(&game.config.theme, "Default", filename);
    }
    return skinned ? skinned : filename;
}

edict_t *G_GetPlayerEntityByNumber(uint32_t number) {
    FOR_LOOP(i, globals.num_edicts) {
        edict_t *ent = g_edicts+i;
        if (ent->client && ent->client->ps.number == number) {
            return ent;
        }
    }
    return NULL;
}

gameClient_t *G_GetPlayerClientByNumber(uint32_t number) {
    FOR_LOOP(i, game.max_clients) {
        gameClient_t *cl = game.clients+i;
        if (cl->ps.number == number) {
            return cl;
        }
    }
    return &game.clients[MAX_PLAYERS-1];
//    return NULL;
}

/* Map data and JASS name players by the map's own slot numbers (MapInfo_NeutralSlot); the engine numbers them as 1.29
 * does, 24 players and the neutrals at 24-27. Placement owners 24-27 are the neutrals in either layout. Slots 16-23
 * of a classic map have no player of its own: false (JASS's Player still gives the engine's 16-23). */
bool G_MapSlotPlayer(uint32_t slot, uint32_t *number) {
    return W3_SlotPlayer(slot, MapInfo_NeutralSlot(level.mapinfo), number);
}

uint32_t G_PlayerMapSlot(uint32_t number) {
    return number < PLAYER_NEUTRAL_AGGRESSIVE ? number
                                              : number - PLAYER_NEUTRAL_AGGRESSIVE + MapInfo_NeutralSlot(level.mapinfo);
}

/* Whether a player is one of the map's own. A classic map has no players 12-23 (its 12-15 are the neutrals, here at
 * 24-27), so enumerations skip them and a script never meets a number its own slots would read as a neutral. */
bool G_PlayerInMap(uint32_t number) {
    return number < MapInfo_NeutralSlot(level.mapinfo) || (number >= PLAYER_NEUTRAL_AGGRESSIVE && number < MAX_PLAYERS);
}

/* The player of the script's lane `number`, NULL when the map has none: a classic map's players 12-23 have no machine,
 * so per-player code never runs for them and GetLocalPlayer() never answers them. */
player_t *G_GetLanePlayer(uint32_t number) { return G_PlayerInMap(number) ? G_GetPlayerByNumber(number) : NULL; }

player_t *G_GetPlayerByNumber(uint32_t number) {
    FOR_LOOP(i, game.max_clients) {
        if (game.clients[i].ps.number == number) {
            return &game.clients[i].ps;
        }
    }
    return &game.clients[MAX_PLAYERS-1].ps;
//    return NULL;
}

gameEvent_t *G_PublishEventWithValue(edict_t *edict, EVENTTYPE type, edict_t *source, int32_t value) {
    uint32_t index;
    /* The queue grows: 4096 entries were too few for Legend of the Dragon's init, Dark Deeds' 4400 units made in
     * one frame and JDay's stacked circles, and the surplus events were dropped. */
    if (!G_ReserveEventQueue(level.events.write - level.events.read + 1)) {
        fprintf(stderr, "WC3 event queue: out of memory, dropping type=%u pending=%u\n",
                (unsigned)type, (unsigned)(level.events.write - level.events.read));
        return NULL;
    }
    index = level.events.write++;
    gameEvent_t *evt = G_QueuedEvent(index);

    memset(evt, 0, sizeof(*evt));
    evt->type = type;
    evt->edict = edict;
    evt->edict_spawn_time = edict ? edict->spawn_time : 0;
    evt->edict_spawn_tracked = edict && edict->inuse;
    evt->source = source;
    evt->source_spawn_time = source ? source->spawn_time : 0;
    evt->source_spawn_tracked = source && source->inuse;
    evt->value = value;
    if (type == EVENT_PLAYER_VICTORY || type == EVENT_PLAYER_DEFEAT) {
        BZ_WC3_SCORE_LOG("publish event type=%s ordinal=%u subject_ent=%ld owner=%u read=%u write=%u",
            type == EVENT_PLAYER_VICTORY ? "VICTORY" : "DEFEAT",
            (unsigned)(index + 1),
            edict ? (long)edict->s.number : -1L,
            edict ? (unsigned)edict->s.player : 0u,
            (unsigned)level.events.read, (unsigned)level.events.write);
    }
    return evt;
}

gameEvent_t *G_PublishEventWithPoint(gameEventPointParams_t const *params) {
    gameEvent_t *evt;
    if (!params) return NULL;
    evt = G_PublishEventWithValue(params->edict, params->type, params->source, params->value);
    if (evt && params->point) {
        evt->point = *params->point;
        evt->has_point = true;
    }
    return evt;
}

gameEvent_t *G_PublishEventWithSource(edict_t *edict, EVENTTYPE type, edict_t *source) {
    return G_PublishEventWithValue(edict, type, source, 0);
}

gameEvent_t *G_PublishEvent(edict_t *edict, EVENTTYPE type) {
    return G_PublishEventWithValue(edict, type, NULL, 0);
}

void G_PublishEventResponse(edict_t *edict, EVENTTYPE type, event_t *response_to) {
    gameEvent_t *event = G_PublishEvent(edict, type);
    if (event) event->responseTo = response_to;
}

/* Ownership changes publish both the player-unit and unit-scoped change-owner
 * events. The value carries the previous owner + 1 so GetChangingUnitPrevOwner
 * can resolve it from trigger context while zero keeps meaning "no change
 * context" for callbacks (death, research, spell) that share the trigger. */
void G_PublishChangeOwnerEvents(edict_t *unit, uint32_t old_player) {
    int32_t value;
    if (!unit || old_player > MAX_PLAYERS) return;
    value = (int32_t)old_player + 1;
    G_PublishEventWithValue(unit, EVENT_PLAYER_UNIT_CHANGE_OWNER, NULL, value);
    G_PublishEventWithValue(unit, EVENT_UNIT_CHANGE_OWNER, NULL, value);
}

/* Gameplay messages expose state-machine transitions without turning internal
 * engine flow into Warcraft/JASS events or retaining entity pointers. */
bool G_SubscribeMessage(gameMsgFn fn, void *ctx) {
    FOR_LOOP(i, MAX_MESSAGE_SUBSCRIBERS) {
        gameMsgSub_t *sub = &level.messages.subs[i];
        if (sub->fn == fn && sub->ctx == ctx)
            return true;
        if (!sub->fn) {
            sub->fn = fn; sub->ctx = ctx;
            return true;
        }
    }
    fprintf(stderr, "G_SubscribeMessage: subscriber limit %d reached\n", MAX_MESSAGE_SUBSCRIBERS);
    return false;
}

/* Tests and tools unsubscribe explicitly so later state transitions cannot
 * call a callback whose capture storage has left scope. */
void G_UnsubscribeMessage(gameMsgFn fn, void *ctx) {
    FOR_LOOP(i, MAX_MESSAGE_SUBSCRIBERS) {
        gameMsgSub_t *sub = &level.messages.subs[i];
        if (sub->fn == fn && sub->ctx == ctx) {
            memset(sub, 0, sizeof(*sub));
            return;
        }
    }
}

/* Synchronous delivery preserves the exact transition order and copies stable
 * entity numbers, so subscribers never depend on edict lifetime. */
void G_PublishMessage(edict_t *actor, GAMEMSGTYPE type, edict_t *target) {
    gameMsg_t msg = { type, actor->s.number, target->s.number };
    FOR_LOOP(i, MAX_MESSAGE_SUBSCRIBERS) {
        gameMsgSub_t const *sub = &level.messages.subs[i];
        if (sub->fn)
            sub->fn(&msg, sub->ctx);
    }
}

/* UnitProfile names may be map overrides, so resolve their TRIGSTR token from the active WTS table before presentation. */
cstring_t G_UnitName(uint32_t id) {
    UnitProfile_t const *profile = G_UnitProfile(id);
    cstring_t name = profile->name ? profile->name : GetClassName(id); /* an emptied unam stays empty (1.29.2, #2939) */
    return G_LevelString(name);
}

/* BlzSetUnitName names one unit; every other unit of the type keeps the type's Name. */
cstring_t G_UnitDisplayName(edict_t const *ent) {
    cstring_t name = ent->unit_state ? ent->unit_state->name : NULL;
    return name && *name ? name : G_UnitName(ent->class_id);
}

/* A Hero's title: its own proper name (Propernames pick or BlzSetHeroProperName), else the type's list, else the
 * unit's name. Info panel, world hover and Hero bar read it here so they cannot disagree. */
cstring_t G_HeroDisplayName(edict_t const *ent) {
    cstring_t name = ent->unit_state ? ent->unit_state->proper_name : NULL;
    if (!name || !*name) name = G_LevelString(G_UnitProfile(ent->class_id)->properNames);
    return name && *name ? name : G_UnitDisplayName(ent);
}

/* Script renames store interned text (saves write it back as text). The world hover reads the name every
 * snapshot; the selected info panels and the Hero bar are cached and rebuild on invalidation. */
void G_RenameUnit(edict_t *ent, cstring_t *field, cstring_t name) {
    *field = G_InternAnimationName(name);
    G_InvalidateUnitInfoPanel(ent);
    G_InvalidateUnitShortcutsForUnit(ent);
}

/* Every reason the simulation stops, combined: a map's PauseGame, a single player's open modal, a finished game, and a
 * multiplayer Pause Game (level.pause, g_pause.c). */
void G_RefreshPauseState(void) {
    bool const modal = level.modal_paused && !level.pause.dialog;
    gi.SetPaused(level.script_paused || modal || score_transition.terminal || level.pause.by);
}

/* Quest presentation is local, so only a single connected client may promote
 * that modal state into an authoritative simulation pause. */
static void G_RefreshQuestPause(void) {
    uint32_t connected = 0;
    uint32_t modal = 0;

    FOR_LOOP(i, game.max_clients) {
        gameClient_t *client = game.clients + i;
        if (!client->connected) continue;
        connected++;
        modal |= client->modal_flags;
    }

    /* A local/single-player modal may freeze the simulation. One player's
     * quest screen must never globally pause a multi-client match. */
    G_DialogPauseOpening(connected == 1 && modal == WC3_MODAL_DIALOG);
    level.modal_paused = connected == 1 && modal;
    level.quest_paused = level.modal_paused;
    G_RefreshPauseState();
}

/* Script pause owns an independent reason so UI close cannot clear it. */
void G_SetScriptPaused(bool paused) {
    level.script_paused = !!paused;
    G_RefreshPauseState();
}

void G_SetClientModal(edict_t *player, uint32_t modal, bool open) {
    if (!player || !player->client || !modal) return;
    uint32_t const old = player->client->modal_flags;
    if (open) player->client->modal_flags |= modal;
    else player->client->modal_flags &= ~modal;
    /* A window greys the HUD at once, so waiting for a resource change left the enabled hotkey labels behind a dialog
     * (#537), and the cards behind every window (#2957). Refresh just this viewer on either edge. */
    if (!old != !player->client->modal_flags && player->client->connected) UI_HudBlockedChanged(player);
    G_WriteClientCineFilter(player->client);
    G_RefreshQuestPause();
}

/* Track Quest ownership per connected client before recomputing global policy. */
void G_SetQuestDialogOpen(edict_t *player, bool open) {
    if (!player || !player->client || !player->client->connected) return;
    player->client->quest_dialog_open = !!open;
    G_SetClientModal(player, WC3_MODAL_QUEST, open);
}

/* Disconnect clears modal ownership so an abandoned dialog cannot hold pause. */
void G_SetClientConnected(edict_t *player, bool connected) {
    if (!player || !player->client) return;
    player->client->connected = connected;
    if (!connected) {
        UI_ClearChatLines(player->client);
        player->client->quest_dialog_open = false;
        player->client->modal_flags = 0;
        G_ClearUnitShortcutVitals(player->client);
        G_InvalidateUnitShortcuts(player->client);
    }
    G_RefreshQuestPause();
}

/* Client slots and free edicts have zero-initialized player ownership but no
 * unit row.  Only live, metadata-bound units contribute authored food values. */
void G_AccumulatePlayerFood(gameClient_t *client) {
    FILTER_EDICTS(ent, ent->inuse && ent->data.UnitBalance && client->ps.number == ent->s.player) {
        if (ent->svflags & SVF_DEADMONSTER || G_UnitHasFlag(ent, UNIT_FLAG_TRAINING)) continue;
        G_SetUnitFoodUsed(ent, ent->data.UnitBalance->foodUsed);
        if (!G_GetConstruction(ent)) G_SetUnitFoodMade(ent, ent->data.UnitBalance->foodMade);
    }
    G_RecomputePlayerUpkeep(client);
}

/* Preserve valid map/save-authored modes while keeping corrupt connection state out of the network contract. */
void G_InitClientUIState(gameClient_t *client) {
    if (client && client->ps.client_ui_state > CLIENT_UI_CINEMATIC)
        client->ps.client_ui_state = CLIENT_UI_GAME;
}

/* The server dropped a spawned client. Its player slot, units and alliances stay authoritative; only the
 * connection-scoped state goes, so an abandoned dialog cannot hold pause and no HUD is serialized to nobody. */
static void G_ClientDisconnect(edict_t *edict) {
    /* SV_Frame still dispatches network disconnects while a score-owned pause
     * stops G_RunFrame. Detect the final viewer here, not by polling the
     * simulation tail (which will never run again). */
    bool const was_paused = level.script_paused || level.modal_paused;
    clientCameraPreference_t *preference = G_CameraPreference(edict ? edict->client : NULL);
    if (preference) preference->valid = false;
    UI_SetClientModernHud(edict ? edict->client : NULL, false);
    G_SetClientConnected(edict, false);
    G_PlayerQuitDisconnect(edict);
    if (score_transition.shown) {
        G_FlushScoreTransition();
    } else if (was_paused) {
        /* A paused result command may have queued its destination, but no
         * gameplay frame remains to finalize it. This helper checks that a
         * score transition was actually requested before draining anything. */
        G_FlushPausedScoreTransition();
    }
}

/* A returning LAN player looks at its start location, where its base is, not wherever its camera was left. */
static void G_CameraToStartLocation(gameClient_t *client) {
    vec2_t position;

    if (!client->mapplayer) return;
    position = G_ClampCameraPosition(client, &client->mapplayer->startingPosition);
    G_ClearCameraTarget(client, "rejoin");
    G_ClearCameraPan(client);
    client->camera.old_state = client->camera.state;
    client->camera.state.position = position;
    G_StartCameraClock(&client->camera, G_Time(), 0);
}

/* A LAN player's connection mid-game (server/sv_lan.c). Whether running or paused, its slot stays a playing
 * slot: units keep their orders, nothing is handed to allies and no leave trigger fires, so a returning player finds
 * what it left. GONE is retail's "player left": GetPlayerSlotState says LEFT and EVENT_PLAYER_LEAVE runs the map's own
 * leave rules (Blizzard.j melee shares units with allies or defeats the player; custom maps do their own thing). */
static void G_PlayerConnection(uint32_t playernum, playerConnection_t state, uint32_t hold_minutes) {
    gameClient_t *client = G_GetPlayerClientByNumber(playernum);
    edict_t *pent = G_GetPlayerEntityByNumber(playernum);
    cstring_t name;
    char line[256];

    if (!client || !pent) return;
    name = client->ps.name && *client->ps.name ? client->ps.name : "A player";
    bool const waiting = G_RejoinPause(client, state);
    switch (state) {
        case PLAYER_CONNECTION_LOST:
            /* A player whose game was already decided only leaves; there is nothing to come back to. */
            if (client->jass.removed) snprintf(line, sizeof(line), "%s has left the game.", name);
            /* "the game list": LAN and Internet games hold slots alike (the LAN list or the Internet list) */
            else if (waiting) snprintf(line, sizeof(line), "Paused for %s to rejoin from the game list. "
                                       "Waiting up to %u min. Choose Resume Game to play on.", name, (unsigned)hold_minutes);
            else snprintf(line, sizeof(line), "%s has lost the connection. Their slot is held for %u minutes; they can "
                          "rejoin from the game list.", name, (unsigned)hold_minutes);
            break;
        case PLAYER_CONNECTION_RETURNED:
            G_CameraToStartLocation(client);
            snprintf(line, sizeof(line), "%s has rejoined the game.", name);
            break;
        case PLAYER_CONNECTION_GONE:
            if (client->jass.left) return;
            client->jass.left = true;
            G_SetClientConnected(pent, false); /* a loaded save's player nobody took was saved connected */
            G_PublishEvent(pent, EVENT_PLAYER_LEAVE);
            snprintf(line, sizeof(line), "%s has left the game.", name);
            break;
        default:
            return;
    }
    FOR_LOOP(i, game.max_clients) {
        gameClient_t const *other = game.clients + i;
        if (other->connected) UI_ShowText(G_GetPlayerEntityByNumber(other->ps.number), &MAKE(vec2_t, 0, 0), line, UI_MessageDuration(line));
    }
}

/* Resolve the gameplay/reset distance from this player's preference and the
 * active map's W3I force-zoom policy. */
float G_ClientCameraDefaultDistance(gameClient_t const *client) {
    clientCameraPreference_t const *preference = G_CameraPreference(client);
    gameCameraZoomPolicy_t policy;
    float default_distance = preference && preference->valid
        ? preference->default_distance : WC3_CAMERA_DEFAULT_DISTANCE;
    float maximum_distance = preference && preference->valid
        ? preference->maximum_distance : WC3_CAMERA_MAX_DISTANCE;
    if (!CL_GameCameraZoomPolicy(&policy, default_distance, maximum_distance))
        return WC3_CAMERA_DEFAULT_DISTANCE;
    return policy.default_distance;
}

/* main() ran while the map loaded, before this: a distance it gave the camera stays, as in 1.29.2, where the player's
 * default used to replace it, and a timed change it began keeps running, where this used to end it (#3006). */
static void G_ApplyClientCameraPreference(gameClient_t *client) {
    clientCameraPreference_t *preference = G_CameraPreference(client);
    if (!preference || preference->initialized) return;
    preference->initialized = true;
    if (!preference->valid || preference->scripted) return;
    float const default_distance = G_ClientCameraDefaultDistance(client);
    client->camera.state.target_distance = default_distance;
    client->camera.old_state.target_distance = default_distance;
    client->ps.distance = default_distance;
}

/* Called when a client finishes the connection handshake and is ready to play.
 * The in-game HUD is server-authored through svc_layout; this binds the game
 * client and initializes gameplay state when a map is loaded. */
static void G_ClientBegin(edict_t *edict) {
    gameClient_t *client = edict->client ? edict->client : game.clients;
    if (!edict->client) {
        edict->client = client;
    }

    G_SetClientConnected(edict, true);
    G_InitClientUIState(client);
    G_MusicSyncClient(client);
    G_ResendScriptFrames(edict);
    G_ResendGround(edict);
    UI_UpdateCursorPresentation(client);
    if (!client->mapplayer) {
        client->ps.vieworigin = (vec3_t){ 0, 0, 0 };
    }
    G_ApplyClientCameraPreference(client);
    fprintf(stderr,
            "G_ClientBegin: edict=%u player=%u team=%u race=%u color=%u start_location=%ld origin=(%.1f %.1f) "
            "observer=%u name=\"%s\"\n",
            (unsigned)(edict - globals.edicts),
            (unsigned)client->ps.number,
            (unsigned)client->ps.team,
            (unsigned)client->ps.race,
            (unsigned)client->ps.color,
            (long)client->ps.start_location,
            client->ps.vieworigin.x,
            client->ps.vieworigin.y,
            (unsigned)client->ps.stats[PLAYERSTATE_OBSERVER],
            client->ps.name ? client->ps.name : "");
    level.started = true;
    G_StartScripts();

    UI_ShowGameInterface(edict);
    UI_WriteHoverLayout(edict);
    UI_WriteMessageInputLayout(edict);
    UI_WriteTimerDialogs(edict);
    UI_WriteLeaderboard(edict);
    UI_WriteMultiboard(edict);
    UI_JassDialogRestore(edict);
    G_ResendMineWorkerLabels();

    G_AccumulatePlayerFood(client);
    /* Invalidate cache so the initial resource bar write always fires. */
    client->resourcebar.gold = -1;
    G_RefreshResourceBar(edict);
    Get_Portrait_f(edict);
    Get_Commands_f(edict);
    client->shortcuts.last_idle_worker = 0;
    client->shortcuts.dirty = false;
    client->last_spell_caster = 0;
    client->last_spell_caster_spawn_time = 0;
    client->last_spell_code = 0;
    if (client->ps.stats[PLAYERSTATE_OBSERVER] && client->ps.name && !strcmp(client->ps.name, "Projector"))
        G_TournamentCommand(edict, 2, (cstring_t[]){ "tournament", "cinema" });
    UI_WriteUnitShortcutLayer(edict);
    G_SendUnitShortcutVitals(edict, true);

    G_FowConnectPlayer(client->ps.number);
    G_FowAuthorMask(); G_FowUpdate();
    G_FowSendFull(edict);
    G_BlightMarkClientFull(edict);

#ifdef BZ_TESTS
    if (atoi(gi.CvarString("wc3_quest_layout_test", "0"))) {
        quest_t *q = G_MakeQuest();
        questItem_t *it;
        q->title = strdup("Establish Base");
        q->description = strdup(
            "To ensure that the Orc threat is dealt with effectively, you must establish a base "
            "camp and bolster your forces. Only when the camp is prepared can the area be "
            "considered properly garrisoned. Scout the surrounding roads, secure the nearby "
            "farms, and keep the footmen ready for the next attack. The enemy will not wait "
            "for the camp to be complete, so reinforce the walls and patrol the forest edge. "
            "When the base is secure, report back to the command tent for further orders.");
        it = &q->items[q->num_items++]; memset(it, 0, sizeof(*it)); it->inuse = true; it->description = strdup("Construct a Barracks");
        it = &q->items[q->num_items++]; memset(it, 0, sizeof(*it)); it->inuse = true; it->description = strdup("Construct 2 Farms");
        it = &q->items[q->num_items++]; memset(it, 0, sizeof(*it)); it->inuse = true; it->description = strdup("Train 6 Footmen");
        q->discovered = true;
        q->required = true;
        UI_ShowQuests(edict);
    }
#endif
}

/* game_export.WritePlayerState: what a client was sent that lasts and the replay recorder does not keep itself (its HUD
 * layers and windows), written to ent again for a STATE record. Both only read: the fog plane and the music state. */
static void G_WritePlayerState(edict_t *ent) { G_FowWritePlane(ent), G_MusicSyncClient(ent->client), G_WriteScriptFrames(ent), G_WriteGround(ent); }

/* Send this before begin; it presents server-authored map data while the client registers media. */
/* Publish only loading media before synchronous world/entity loading can block presentation. */
static bool G_PrepareMap(cstring_t filename) {
    mapInfo_t info;
    if (!CM_ReadMapInfo(filename, &info)) return false;
    UI_ResetHud();
    UI_LoadHudLoading();
    /* Loading precedes LoadMap: resolve the same roster before publishing its presentation. */
    G_ResolveMapPlayers(&info);
    gi.configstring(CS_ASSET_SCOPE, filename);
    UI_WriteLoadingLayout(NULL, &info);
    CM_FreeMapInfo(&info);
    return true;
}

/* Choose exactly one automatic minimap contact for this recipient. The
 * renderer owns marker artwork; game state owns unit classification and the
 * object-editor suppression flags. The distinct uhhm/uhom fields are kept
 * independent: hiding only the Hero icon falls through to the ordinary path,
 * while uhom can suppress that fallback. */
static wc3MinimapContact_t G_MinimapContact(edict_t const *ent, entityState_t const *state, bool rank) {
    UnitUI_t const *ui;
    wc3MinimapContact_t const marker = G_MinimapMarkerContact(ent);

    /* A mine, neutral building or camp marker is a contact and nothing else; it is hidden from the world. */
    if (marker != WC3_MINIMAP_CONTACT_NONE) return marker;
    if (G_IsMinimapIcon(ent)) return G_MinimapIconShows(ent) ? WC3_MINIMAP_CONTACT_CREEP_CAMP : WC3_MINIMAP_CONTACT_NONE;
    if (ent && G_UnitHasAltMinimapIcon(ent)) return WC3_MINIMAP_CONTACT_NONE;
    /* Locust (Aloc, EF_NOT_SELECTABLE on a unit, G_ApplyUnitAbilityTraits) takes a unit off the minimap altogether,
     * hero, neutral building or not: Pudge Wars' Locust "Lightpost image" fountains drew neutral-building icons
     * over never-explored ground here and none in 1.29.2. */
    if (!ent || !state || !(ent->svflags & SVF_MONSTER) ||
        (ent->svflags & SVF_DEADMONSTER) || ent->health.value <= 0.0f ||
        (state->renderfx & RF_HIDDEN) || (state->flags & EF_NOT_SELECTABLE)) {
        return WC3_MINIMAP_CONTACT_NONE;
    }

    ui = ent->data.UnitUI;
    /* Only a player's Hero has the Hero symbol; a neutral one is an ordinary contact. Probe mm2.w3m: 1.29.2 drew it
     * for Player 1's Paladins and for none of Neutral Passive's or Neutral Hostile's, so Hero Arena X's 57 stall
     * Heroes are dots there; ours drew every Hero's diamond. */
    if (G_UnitIsHero(ent) && ent->s.player < PLAYER_NEUTRAL_AGGRESSIVE && (!ui || !ui->hideHeroMinimap))
        return WC3_MINIMAP_CONTACT_HERO;

    if (ui && ui->hideOnMinimap)
        return WC3_MINIMAP_CONTACT_NONE;

    /* All remaining cases have a contact. Defer the mine ability queries until the entity survives ranking. */
    if (rank) return WC3_MINIMAP_CONTACT_UNIT;

    if (S_GoldMineIsOverlay(ent)) {
        if (G_ActorHasSkill(ent, "Aegm")) return WC3_MINIMAP_CONTACT_GOLD_ENTANGLED;
        if (G_ActorHasSkill(ent, "Abgm")) return WC3_MINIMAP_CONTACT_GOLD_HAUNTED;
        return WC3_MINIMAP_CONTACT_GOLD_MINE;
    }
    /* Natural mines advertise the resource-source bit; avoid re-parsing every
     * ordinary unit's ability list on every recipient snapshot. */
    if ((state->flags & EF_RESOURCE_SOURCE) && S_GoldMineIsMine(ent))
        return WC3_MINIMAP_CONTACT_GOLD_MINE;

    /* Only Neutral Passive's: probes nbm and nbm2 drew a player's, Neutral Hostile's and the other neutrals' merchants
     * and taverns as plain squares in 1.29.2; ours gave every nbmmIcon unit the house (BattleShips PRO's Red shops). */
    if (ui && ui->neutralBuildingMinimapIcon && ent->s.player == PLAYER_NEUTRAL_PASSIVE)
        return WC3_MINIMAP_CONTACT_NEUTRAL_BUILDING;

    /* A structure is an ordinary contact too: its snapshot's EF_BUILDING gives the renderer the building size. */
    return WC3_MINIMAP_CONTACT_UNIT;
}

wc3MinimapContact_t G_WC3_MinimapMarkerForEntity(edict_t const *ent, entityState_t const *state) {
    return G_MinimapContact(ent, state, false);
}

bool G_IsSnapshotPriorityEntity(uint32_t player, edict_t const *ent) {
    entityState_t state;
    if (!ent) return false;
    /* The map's ambience is one entity off screen: it must outrank scenery when a snapshot is full. */
    if (ent->s.flags & EF_SOUND_EVERYWHERE) return true;
    state = ent->s;
    if ((state.renderfx & RF_HIDDEN) && S_UnitUsesInvisibilityRenderFlag(ent) &&
        !S_UnitIsInvisibleToPlayer(ent, player))
        state.renderfx &= ~RF_HIDDEN;
    return G_MinimapContact(ent, &state, true) != WC3_MINIMAP_CONTACT_NONE;
}

/* A destructable type's Name, for the hover and GetDestructableName: a WESTRING_ key resolves through
 * WorldEditStrings, whose cached values keep their authored quotes; a map's own name is kept. NULL without one. */
cstring_t G_DestructableName(edict_t const *ent, char *buf, size_t size) {
    cstring_t name = ent->data.DestructableData ? G_LevelString(ent->data.DestructableData->displayName) : NULL;
    if (name && !strncmp(name, "WESTRING_", 9)) {
        cstring_t resolved = FindConfigValue("WorldEditStrings", name);
        if (resolved) name = resolved;
        else fprintf(stderr, "WC3: unresolved destructable name %s\n", name);
    }
    size_t len = name ? strlen(name) : 0;
    if (len >= 2 && name[0] == '"' && name[len - 1] == '"') {
        snprintf(buf, size, "%.*s", (int)(len - 2), name + 1);
        name = buf;
    }
    return name;
}

/* Selection voices are local feedback; suppress them in snapshots for clients
 * that did not select this entity while leaving world sounds unchanged. */
static void G_CustomizeEntity(uint32_t player, edict_t const *ent, entityState_t *state) {
    gameClient_t const *viewer = G_GetPlayerClientByNumber(player);
    if (state->sound && ent->sound && state->sound == ent->sound->movement && !G_PlayerMovementSounds(viewer))
        state->sound = 0; /* Options, Movement Sounds */
    if (state->sound) G_VolumeGroupLoop(viewer, state);
    state->flags &= ~EF_SELECTION_CIRCLE_ON_WATER;
    G_CustomizeGhostDraw(player, ent, state);
    G_CustomizeEffectBoundary(ent, state);
    G_PoseAttachedEffect(ent, state);
    G_CustomizeProjectileSnapshot(ent, state);
    if (G_UnitIsStructure(ent) || ent->think == left_footprint_think) S_BuildFootprint(ent, state);
    if (ent->svflags & SVF_MONSTER) S_CustomizeAttackAim(player, ent, state);
    /* The selection circle is the viewing machine's: the server builds each machine's snapshot in its own view
     * (g_views.c). The server marked the player's selection itself, the same on every machine of a shared seat. */
    if (player < MAX_PLAYERS && viewer->ps.number == player && (ent->selected & G_ClientViewBit(viewer)))
        state->renderfx |= RF_SELECTED;
    /* Ally Color Mode in the world (mode 2) draws units and buildings in the filter's colours for the viewer that chose
     * it, as 1.29.2 did (measured, #785), its own even after SetUnitColor; every unit kept its colour before. */
    if ((ent->svflags & SVF_MONSTER) && (state->effect_flags & EFX_TEAM_COLOR_MASK))
        G_SetEntityTeamColor(state, G_ViewedTeamColor(viewer, ent->s.player, G_GetUnitTeamColor(ent)));
    /* Faerie Fire shares the target's sight with the caster. Keep the marked
     * model visible even when terrain blockers leave its cell shrouded. */
    if (G_FowFaerieFireRevealsUnit(player, ent))
        state->renderfx |= RF_NO_FOGOFWAR;
    /* Doodads.slk animInFog=0 (429 of 469 stock doodads): 1.29.2 drew LObr braziers on fogged and dark-masked cells
     * unlit, without their flame, and burning only where the viewer saw (#1400). They burned in every cell. TODO: which
     * frame retail's still doodad shows is not measured; only its particles and global sequences stop here. */
    if (G_IsDoodad(ent) && !ent->data.Doodads->animInFog && player < MAX_PLAYERS &&
        G_FowPointState(player, &ent->s.origin2) != WC3_FOG_STATE_VISIBLE)
        state->flags |= EF_MDX_EMISSION_PAUSED | EF_MDX_ANIMATION_PAUSED;
    G_CustomizeRing(ent, state);

    /* RF_HIDDEN also represents cargo/mines/revival placeholders. Only known
     * gameplay invisibility may be cleared in a client snapshot. Owners/shared
     * viewers see their invisible units; hostile viewers need true sight. */
    if ((state->renderfx & RF_HIDDEN) && S_UnitUsesInvisibilityRenderFlag(ent) &&
        !S_UnitIsInvisibleToPlayer(ent, player)) {
        state->renderfx &= ~RF_HIDDEN;
    }
    wc3MinimapContact_t minimap_marker = G_WC3_MinimapMarkerForEntity(ent, state);
    /* A building sent only to be drawn dimmed on never-explored ground (G_FowPlayerSeesMasked) is not known to this
     * player: its map marker is the contact, and a second icon from the building would double it. */
    if (minimap_marker != WC3_MINIMAP_CONTACT_NONE && G_MinimapMarkerContact(ent) == WC3_MINIMAP_CONTACT_NONE &&
        !G_FowPlayerCanSeeEntity(player, ent))
        minimap_marker = WC3_MINIMAP_CONTACT_NONE;
    state->effect_flags = wc3_minimap_contact_set(state->effect_flags, minimap_marker);
    if (G_UnitHasFlag(ent, UNIT_FLAG_NO_TEAM_GLOW)) state->effect_flags |= EFX_NO_TEAM_GLOW;

    bool const hoverable = (ent->svflags & SVF_MONSTER) &&
        !(ent->svflags & SVF_DEADMONSTER) &&
        ent->health.value > 0.0f &&
        !(state->renderfx & RF_HIDDEN) &&
        !(state->flags & EF_NOT_SELECTABLE) &&
        G_FowPlayerCanHoverEntity(player, ent);

    state->flags &= ~(EF_HOVER_HEALTH | EF_HOVER_MANA | EF_HOSTILE | EF_NEUTRAL | EF_ALLIED |
                      EF_OVERLAY_A | EF_OVERLAY_B | EF_OVERLAY_C | EF_OVERLAY_MANA);
    state->name = state->flags & EF_NAMED_ATTACHMENT ? ent->s.name : 0;
    state->hover_value = (state->flags & EF_NAMED_ATTACHMENT) || G_HoldsTurns(ent) ? ent->s.hover_value : 0;
    state->stats[ENT_CARGO] = 0;
    /* World items have no health/mana hover bars, but their authored display
     * name should still appear when the pointer rests on a visible pickup. */
    item_t const *rec = G_ItemState(ent);
    if (rec) {
        if (G_ItemIsDead(ent)) {
            state->flags |= EF_NOT_SELECTABLE; /* the ground and units behind it take the click */
            if (ent->wait <= 0.0f) state->renderfx |= RF_HIDDEN; /* its Death is over, or its model has none */
        }
        if (G_WidgetTakesPointer(player, ent, state)) {
            /* The profile's Name, in the install's language, as the inventory reads it. G_ObjectName took ItemData.slk's
             * English comment first: "potion of healing" for 1.29.2's "Potion of Healing" (#3011). */
            state->name = G_NameConfigstring(G_ItemScriptText(ent->class_id, ITEM_TEXT_NAME));
            /* The client's shared world-hover gate requires a positive health
             * snapshot even for name-only entities. Items have no health bar,
             * so publish a minimal presence value and keep the neutral pickup
             * cursor behavior used for crates. */
            state->stats[ENT_HEALTH] = 1;
            state->flags |= EF_NEUTRAL;
        }
        return;
    }
    if (G_IsDestructable(ent)) {
        if (G_WidgetTakesPointer(player, ent, state)) {
            char localized[MAX_PATHLEN];
            state->name = G_NameConfigstring(G_LevelString(G_DestructableName(ent, localized, sizeof(localized))));
            state->stats[ENT_HEALTH] = compress_stat(&ent->health);
            state->flags |= EF_NEUTRAL | EF_HOVER_HEALTH; /* also when a script made it invulnerable, as 1.29.2 */
        }
        return;
    }
    if (minimap_marker != WC3_MINIMAP_CONTACT_NONE || hoverable) {
        selectionRelation_t const relation = G_SelectionRelation(player, ent);
        if (relation == SELECT_RELATION_ENEMY) {
            state->flags |= EF_HOSTILE;
        } else {
            if (G_PlayerTreatsPlayerAsAlly(player, ent->s.player))
                state->flags |= EF_ALLIED;
            if (relation == SELECT_RELATION_NEUTRAL && hoverable)
                state->flags |= EF_NEUTRAL;
        }
    }
    if (hoverable && (state->flags & EF_UNIT)) {
        selectionRelation_t const relation = G_SelectionRelation(player, ent);
        if (ent->s.player == PLAYER_NEUTRAL_PASSIVE || ent->s.player == PLAYER_NEUTRAL_VICTIM ||
            ent->s.player == PLAYER_NEUTRAL_EXTRA)
            state->flags |= EF_OVERLAY_C;
        else if (relation == SELECT_RELATION_ENEMY) state->flags |= EF_OVERLAY_B;
        else state->flags |= EF_OVERLAY_A;
        if (ent->mana.max_value > 0.0f) state->flags |= EF_OVERLAY_MANA;
    }
    if (hoverable) {
        /* Who is inside is the owner's alone (#2212), and an empty holder shows no places, even under the pointer. */
        uint32_t const seats = player == ent->s.player ? S_CargoSeatsTaken(ent) : 0;
        if (seats) state->stats[ENT_CARGO] = EntityCargoPack(seats, S_CargoCapacity((edict_t *)ent));
        UI_PublishHoverLabel(player, ent, state);
        /* Retail's world hover shows only the health bar, never mana. An invulnerable building has none; an invulnerable
         * unit keeps it, with Avul or by SetUnitInvulnerable (#3011): ours hid both. */
        if (!S_UnitInvulnerable(ent) || !G_UnitIsStructure(ent)) state->flags |= EF_HOVER_HEALTH;
    }

}

#ifdef BZ_TESTS
#include "shared/test.h"
void reset_entities(void);
void setup_test_world(void);
bool run_test_jass(cstring_t src);
edict_t *alloc_test_unit(uint32_t class_id, float x, float y);
/* The filesystem import is an engine capability: these tests isolate request
 * ordering without creating a real campaign scope. */
static bool G_TestScriptSavePath(cstring_t name, string_t out, uint32_t size) {
    (void)name;
    strlcpy(out, Test_TempPath("missing-script-save-parent/zone.sav"), size);
    return true;
}
static bool G_TestScriptSavePathOk(cstring_t name, string_t out, uint32_t size) {
    (void)name;
    strlcpy(out, Test_TempPath("script-save-transition-success.sav"), size);
    return true;
}
static bool G_TestScriptSaveExists(cstring_t name) {
    return name && !strcmp(name, "Blizzard/Zones/OrcX01_02.w3z");
}
static bool G_TestScriptSaveMissing(cstring_t name) { (void)name; return false; }
/* The client resolves a JASS basename into its exact map identity before
 * dispatching SV_Map. Exercise that same engine-provided resolver contract. */
static bool G_TestDifficultyResolveMap(cstring_t input, string_t out, uint32_t size) {
    cstring_t resolved = input;
    if (!input || !*input || !strcmp(input, "missing.w3x")) return false;
    if (!strcmp(input, "OrcX01_02.w3x"))
        resolved = "Maps\\FrozenThrone\\Campaign\\OrcX01_02.w3x";
    if (strlen(resolved) >= size) return false;
    strlcpy(out, resolved, size);
    return true;
}
static int script_save_test_menu_actions;
static char script_save_test_last_action[16];
static char script_save_test_last_argument[MAX_PATHLEN];
static void G_TestScriptSessionRequest(sessionAction_t request, cstring_t argument) {
    cstring_t action = request == SESSION_LEVEL ? "level" : request == SESSION_MENU ? "menu" :
        request == SESSION_LOAD ? "load" : request == SESSION_SCRIPT_LOAD ? "scriptload" :
        request == SESSION_MAP ? "map" : "";

    strlcpy(script_save_test_last_argument, argument ? argument : "", sizeof(script_save_test_last_argument));
    strlcpy(script_save_test_last_action, action, sizeof(script_save_test_last_action));
    script_save_test_menu_actions++;
}
/* Capture the state at the real deferred navigation boundary, rather than
 * assuming that a request has already finalized its entity removals. */
static edict_t *postgame_test_removal;
static bool postgame_test_removed_at_menu;
static void G_TestPostgameFrameSessionRequest(sessionAction_t request, cstring_t argument) {
    postgame_test_removed_at_menu = postgame_test_removal && !postgame_test_removal->inuse;
    G_TestScriptSessionRequest(request, argument);
}
static bool postgame_test_paused;
static void G_TestPostgamePause(bool paused) { postgame_test_paused = paused; }
/* Entering the completed single-player score screen claims a permanent
 * pause reason. Ending script/modal pause must not resume its simulation. */
TEST(wc3_score_postgame, terminal_score_presentation_blocks_resume_and_simulation) {
    void (*old_set_paused)(bool) = gi.SetPaused;
    edict_t *player;
    inputCmd_t input = { .action = BZ_INPUT_VIEW, .view = { .angles = { 10, 20, 30 }, .distance = 900 } };
    uint32_t before_frame;
    uint32_t before_time;

    reset_entities();
    setup_test_world();
    G_ResetScoreTransition();
    player = &g_edicts[0];
    game.clients[0].connected = true;
    level.started = true;
    level.framenum = 17;
    level.time = 1700;
    level.script_paused = true;
    level.modal_paused = true;
    score_transition.pending = true;
    score_transition.shown = true;
    gi.SetPaused = G_TestPostgamePause;
    postgame_test_paused = false;
    G_EnterScorePresentation();
    T_ASSERT(score_transition.terminal);
    T_ASSERT(postgame_test_paused);

    G_SetScriptPaused(false);
    G_SetClientModal(player, WC3_MODAL_CLIENT, false);
    T_ASSERT(postgame_test_paused);
    before_frame = level.framenum;
    before_time = level.time;
    postgame_test_paused = false; /* Simulate an external pause release. */
    G_RunFrame();
    T_ASSERT(postgame_test_paused); /* Terminal owner reasserted pause. */
    T_EQ(level.framenum, before_frame);
    T_EQ(level.time, before_time);

    player->client->camera.state.viewangles = (vec3_t){ 0, 0, 0 };
    G_ClientInput(player, &input);
    T_FEQ(player->client->camera.state.viewangles.x, 0.0f, 0.001f);
    gi.SetPaused = old_set_paused;
    G_ResetScoreTransition();
    level.started = false;
    level.script_paused = false;
    level.modal_paused = false;
}

/* Existing multi-recipient matches must keep their current score behavior. */
TEST(wc3_score_postgame, multiplayer_score_does_not_claim_terminal_pause) {
    void (*old_set_paused)(bool) = gi.SetPaused;
    mapInfo_t *mapinfo;
    reset_entities();
    setup_test_world();
    G_ResetScoreTransition();
    game.clients[0].connected = true;
    game.clients[1].connected = true;
    score_transition.pending = true;
    score_transition.shown = true;
    gi.SetPaused = G_TestPostgamePause;
    postgame_test_paused = false;
    G_EnterScorePresentation();
    T_ASSERT(!score_transition.terminal);
    T_ASSERT(!postgame_test_paused);

    /* Even one remaining network recipient is not a local SP match if the
     * authored map still has multiple human participants. */
    game.clients[1].connected = false;
    mapinfo = (mapInfo_t *)level.mapinfo;
    mapinfo->players[0].used = mapinfo->players[1].used = true;
    mapinfo->players[0].playerType = kPlayerTypeHuman;
    mapinfo->players[1].playerType = kPlayerTypeHuman;
    G_EnterScorePresentation();
    T_ASSERT(!score_transition.terminal);
    T_ASSERT(!postgame_test_paused);

    gi.SetPaused = old_set_paused;
    G_ResetScoreTransition();
}

/* The real command dispatcher must reject gameplay mutations and minimap
 * overlays after completion, while still routing every score-view control. */
TEST(wc3_score_postgame, commands_remain_score_only_after_terminal_presentation) {
    edict_t *player;
    reset_entities();
    setup_test_world();
    G_ResetScoreTransition();
    player = &g_edicts[0];
    game.clients[0].connected = true;
    score_transition.pending = true;
    score_transition.shown = true;
    score_transition.awaiting[0] = true;
    level.setup.difficulty = 2;
    player->client->ps.stats[PLAYERSTATE_GAME_RESULT] = 1;

    /* Gameplay result controls remain usable until presentation is terminal. */
    G_ClientCommand(player, 1, (cstring_t[]){ "gameresult_reduce_difficulty" });
    T_EQ(level.setup.difficulty, 1u);
    level.setup.difficulty = 2; /* Keep the later terminal guard check independent. */

    G_EnterScorePresentation();
    T_ASSERT(score_transition.terminal);
    G_ClientCommand(player, 1, (cstring_t[]){ "signal" });
    T_ASSERT(!player->client->cursor_signal);
    G_ClientCommand(player, 1, (cstring_t[]){ "gameresult_reduce_difficulty" });
    T_EQ(level.setup.difficulty, 2u);
    G_ClientCommand(player, 2, (cstring_t[]){ "pause", "0" });
    T_ASSERT(!player->client->modal_flags);

    G_ClientCommand(player, 1, (cstring_t[]){ "scorescreen_teams" });
    T_ASSERT(score_transition.view[0].teams);
    G_ClientCommand(player, 1, (cstring_t[]){ "scorescreen_allycolors" });
    T_ASSERT(score_transition.view[0].ally_colors);
    G_ResetScoreTransition();
    T_ASSERT(!G_ScoreTransitionTerminal());
}

/* Even after Continue consumes the destination ticket, the outgoing world
 * remains stopped until the map/session loader resets transient state. */
TEST(wc3_score_postgame, continue_preserves_terminal_guard_until_next_map) {
    void (*old_menu_action)(sessionAction_t, cstring_t) = gi.RequestSession;
    reset_entities();
    setup_test_world();
    G_ResetScoreTransition();
    game.clients[0].connected = true;
    score_transition.pending = true;
    score_transition.shown = true;
    score_transition.awaiting[0] = true;
    score_transition.action = SESSION_MENU;
    strlcpy(score_transition.argument, "menu_main", sizeof(score_transition.argument));
    G_EnterScorePresentation();
    gi.RequestSession = G_TestScriptSessionRequest;
    script_save_test_menu_actions = 0;
    G_ScoreTransitionContinue(&g_edicts[0]);
    T_EQ(script_save_test_menu_actions, 1);
    T_ASSERT(score_transition.terminal);
    T_ASSERT(!score_transition.pending);
    G_ScoreTransitionContinue(&g_edicts[0]);
    T_EQ(script_save_test_menu_actions, 1);
    gi.RequestSession = old_menu_action;
    G_ResetScoreTransition();
}

/* Paused servers continue to receive disconnect callbacks but cannot reach
 * G_RunFrame's old all-viewers-gone poll. Complete directly on the final
 * network disconnect and preserve the terminal pause until map replacement. */
TEST(wc3_score_postgame, last_viewer_disconnect_completes_destination_once) {
    void (*old_menu_action)(sessionAction_t, cstring_t) = gi.RequestSession;
    void (*old_set_paused)(bool) = gi.SetPaused;
    reset_entities();
    setup_test_world();
    G_ResetScoreTransition();
    game.clients[0].connected = true;
    G_QueueScoreTransition(SESSION_MENU, "menu_single_player_campaign");
    score_transition.shown = true;
    score_transition.awaiting[0] = true;
    gi.RequestSession = G_TestScriptSessionRequest;
    gi.SetPaused = G_TestPostgamePause;
    script_save_test_menu_actions = 0;
    G_EnterScorePresentation();
    T_ASSERT(score_transition.terminal);

    G_ClientDisconnect(&g_edicts[0]);
    T_EQ(script_save_test_menu_actions, 1);
    T_STREQ(script_save_test_last_action, "menu");
    T_STREQ(script_save_test_last_argument, "menu_single_player_campaign");
    T_ASSERT(!score_transition.pending);
    T_ASSERT(score_transition.terminal);
    T_ASSERT(!game.clients[0].connected);
    G_ClientDisconnect(&g_edicts[0]); /* duplicate network callback is harmless */
    T_EQ(script_save_test_menu_actions, 1);

    gi.RequestSession = old_menu_action;
    gi.SetPaused = old_set_paused;
    G_ResetScoreTransition();
}

TEST(wc3_score_postgame, paused_disconnect_finalizes_unshown_score_without_frame) {
    void (*old_menu_action)(sessionAction_t, cstring_t) = gi.RequestSession;
    uint32_t frame;
    reset_entities();
    setup_test_world();
    G_ResetScoreTransition();
    game.clients[0].connected = true;
    level.script_paused = true;
    level.framenum = 19;
    frame = level.framenum;
    gi.RequestSession = G_TestScriptSessionRequest;
    script_save_test_menu_actions = 0;
    G_QueueScoreTransition(SESSION_MENU, "menu_single_player_campaign");
    T_ASSERT(!score_transition.snapshot_frozen);
    G_ClientDisconnect(&g_edicts[0]);
    T_EQ(script_save_test_menu_actions, 1);
    T_ASSERT(!score_transition.pending);
    T_EQ(level.framenum, frame); /* no simulation frame was available */

    gi.RequestSession = old_menu_action;
    G_ResetScoreTransition();
    level.script_paused = false;
}

TEST(wc3_score_postgame, multiplayer_disconnect_waits_for_last_viewer) {
    void (*old_menu_action)(sessionAction_t, cstring_t) = gi.RequestSession;
    reset_entities();
    setup_test_world();
    G_ResetScoreTransition();
    game.clients[0].connected = game.clients[1].connected = true;
    G_QueueScoreTransition(SESSION_MENU, "menu_main");
    score_transition.shown = true;
    score_transition.awaiting[0] = score_transition.awaiting[1] = true;
    gi.RequestSession = G_TestScriptSessionRequest;
    script_save_test_menu_actions = 0;

    G_ClientDisconnect(&g_edicts[0]);
    T_ASSERT(score_transition.pending);
    T_EQ(script_save_test_menu_actions, 0);
    G_ClientDisconnect(&g_edicts[1]);
    T_ASSERT(!score_transition.pending);
    T_EQ(script_save_test_menu_actions, 1);
    T_ASSERT(!score_transition.terminal); /* no new multiplayer pause policy */

    gi.RequestSession = old_menu_action;
    G_ResetScoreTransition();
}

TEST(wc3_score_postgame, no_recipient_falls_through_without_terminal_pause) {
    void (*old_menu_action)(sessionAction_t, cstring_t) = gi.RequestSession;
    reset_entities();
    setup_test_world();
    G_ResetScoreTransition();
    FOR_LOOP(i, game.max_clients) game.clients[i].connected = false;
    G_QueueScoreTransition(SESSION_MENU, "menu_single_player_campaign");
    gi.RequestSession = G_TestScriptSessionRequest;
    script_save_test_menu_actions = 0;

    G_FlushScoreTransition();
    T_EQ(script_save_test_menu_actions, 1);
    T_STREQ(script_save_test_last_argument, "menu_single_player_campaign");
    T_ASSERT(!score_transition.pending);
    T_ASSERT(!score_transition.terminal);
    T_ASSERT(score_transition.destination_submitted);
    G_FlushScoreTransition();
    G_RequestEndGame(true);
    G_RequestChangeLevel("Maps/Campaign/Human03.w3m", false);
    T_EQ(script_save_test_menu_actions, 1);

    gi.RequestSession = old_menu_action;
    G_ResetScoreTransition();
}

/* The accepted ChangeLevel ticket owns the staged campaign difficulty pair;
 * later EndGame/Quit/Restart/ChangeLevel requests (even no-score variants)
 * cannot reset it or start a loading screen before Continue. */
TEST(wc3_score_postgame, first_exit_retains_destination_and_difficulty) {
    void (*old_menu_action)(sessionAction_t, cstring_t) = gi.RequestSession;
    bool (*old_resolve_map)(cstring_t, string_t, uint32_t) = gi.ResolveMap;
    uint32_t current = 99, original_default = 99;
    reset_entities();
    setup_test_world();
    G_ResetScoreTransition();
    G_ResetDifficultyTransition();
    G_ResetScriptSave();
    gi.RequestSession = G_TestScriptSessionRequest;
    gi.ResolveMap = G_TestDifficultyResolveMap;
    script_save_test_menu_actions = 0;
    level.setup.difficulty = 1;
    level.setup.default_difficulty = 2;
    game.clients[0].connected = true;

    G_RequestChangeLevel("OrcX01_02.w3x", true);
    T_ASSERT(score_transition.pending);
    T_ASSERT(G_HasPendingDifficultyTransition());
    T_STREQ(score_transition.argument, "OrcX01_02.w3x");
    G_RequestEndGame(true);
    G_RequestQuitGame();
    G_RequestRestartGame(false);
    G_RequestChangeLevel("Maps/Campaign/Human03.w3m", false);
    G_RequestLoadGameNamed("some-save");
    T_ASSERT(!G_RequestScriptSaveGame("late-zone-save"));
    T_ASSERT(!G_RequestScriptLoadGame("late-zone-load"));
    T_ASSERT(!script_save_rejected);
    G_RequestCampaignSelect();
    G_RequestLoadGameMenu();
    T_EQ(script_save_test_menu_actions, 0);
    T_EQ(score_transition.action, SESSION_LEVEL);
    T_STREQ(score_transition.argument, "OrcX01_02.w3x");
    T_ASSERT(G_HasPendingDifficultyTransition());
    score_transition.shown = true;
    score_transition.awaiting[0] = true;
    G_ScoreTransitionContinue(&g_edicts[0]);
    T_EQ(script_save_test_menu_actions, 1);
    T_STREQ(script_save_test_last_action, "level");
    T_STREQ(script_save_test_last_argument, "OrcX01_02.w3x");
    T_ASSERT(G_TakeDifficultyTransition("Maps/FrozenThrone/Campaign/OrcX01_02.w3x",
                                        &current, &original_default));
    T_EQ(current, 1u);
    T_EQ(original_default, 2u);
    G_ScoreTransitionContinue(&g_edicts[0]);
    T_EQ(script_save_test_menu_actions, 1);

    gi.RequestSession = old_menu_action;
    gi.ResolveMap = old_resolve_map;
    G_ResetScoreTransition();
    G_ResetDifficultyTransition();
}

TEST(wc3_score_postgame, completed_ticket_rejects_new_exit_until_map_reset) {
    void (*old_menu_action)(sessionAction_t, cstring_t) = gi.RequestSession;
    reset_entities();
    setup_test_world();
    G_ResetScoreTransition();
    G_ResetDifficultyTransition();
    game.clients[0].connected = true;
    gi.RequestSession = G_TestScriptSessionRequest;
    script_save_test_menu_actions = 0;
    G_QueueScoreTransition(SESSION_MENU, "menu_single_player_campaign");
    score_transition.shown = true;
    score_transition.awaiting[0] = true;
    G_EnterScorePresentation();
    G_ScoreTransitionContinue(&g_edicts[0]);
    T_EQ(script_save_test_menu_actions, 1);
    T_ASSERT(score_transition.terminal);
    G_RequestEndGame(true);
    G_RequestChangeLevel("Maps/Campaign/Human03.w3m", false);
    G_RequestQuitGame();
    T_EQ(script_save_test_menu_actions, 1);
    T_ASSERT(!score_transition.pending);
    T_ASSERT(score_transition.terminal);

    gi.RequestSession = old_menu_action;
    G_ResetScoreTransition();
    G_ResetDifficultyTransition();
}

/* An unpaused ChangeLevel request must not start the next map before the
 * outgoing G_RunFrame tail has drained the deferred-removal queue. The test
 * takes the real scheduler entry and the existing no-viewer fallback, without
 * requiring any installed Warcraft assets. */
TEST(wc3_score_postgame, frame_tail_removes_entities_before_navigation) {
    void (*old_menu)(sessionAction_t, cstring_t) = gi.RequestSession;
    edict_t *hero;
    uint32_t before;

    reset_entities();
    setup_test_world();
    G_ResetScoreTransition();
    G_ResetDeferredFrees();
    hero = alloc_test_unit(MAKEFOURCC('H','p','a','l'), 0.0f, 0.0f);
    T_NOT_NULL(hero);
    if (!hero) return;
    hero->s.player = 0;
    hero->unit_state->hero.level = 3;
    postgame_test_removal = hero;
    postgame_test_removed_at_menu = false;
    T_ASSERT(run_test_jass("function main takes nothing returns nothing\nendfunction\n"));
    gi.RequestSession = G_TestPostgameFrameSessionRequest;
    script_save_test_menu_actions = 0;
    /* No connected viewer: test the fail-open route after the actual frame. */
    FOR_LOOP(i, game.max_clients) game.clients[i].connected = false;
    level.started = level.scriptsStarted = true;
    G_QueueScoreTransition(SESSION_MENU, "menu_single_player_campaign");
    G_DeferFreeEdict(hero);
    before = level.framenum;
    T_ASSERT(score_transition.pending);
    T_EQ(script_save_test_menu_actions, 0);
    T_ASSERT(hero->inuse);
    globals.RunFrame();
    T_EQ(level.framenum, before + 1u);
    T_ASSERT(postgame_test_removed_at_menu);
    T_EQ(script_save_test_menu_actions, 1);
    T_STREQ(script_save_test_last_argument, "menu_single_player_campaign");
    T_ASSERT(!score_transition.pending);
    T_ASSERT(!score_transition.terminal); /* Missing UI never claims pause. */
    globals.RunFrame();
    T_EQ(script_save_test_menu_actions, 1); /* No repeated fallback. */

    gi.RequestSession = old_menu;
    postgame_test_removal = NULL;
    G_ResetScoreTransition();
    level.started = false;
}

/* Score page input must still reach the game-owned dispatcher when terminal
 * pause is active. It must not refresh frozen results or permit a second map
 * action while the completed outgoing world remains loaded. */
TEST(wc3_score_postgame, terminal_page_controls_use_frozen_data_and_one_shot_ok) {
    void (*old_menu)(sessionAction_t, cstring_t) = gi.RequestSession;
    void (*old_pause)(bool) = gi.SetPaused;
    gameClient_t *client;
    uint32_t before;

    reset_entities();
    setup_test_world();
    G_ResetScoreTransition();
    client = &game.clients[0];
    client->connected = true;
    gi.RequestSession = G_TestScriptSessionRequest;
    gi.SetPaused = G_TestPostgamePause;
    script_save_test_menu_actions = 0;
    G_QueueScoreTransition(SESSION_MENU, "menu_single_player_campaign");
    score_transition.shown = true;
    score_transition.awaiting[0] = true;
    score_transition.frozen.count = WC3_SCORE_VISIBLE_ROWS + 3u;
    score_transition.frozen.players[0].values[WC3_PLAYER_SCORE_UNIT_TOTAL] = 77;
    score_transition.snapshot_frozen = true;
    G_EnterScorePresentation();
    T_ASSERT(score_transition.terminal);
    level.started = level.scriptsStarted = true;
    before = level.framenum;

    G_ClientCommand(&g_edicts[0], 2, (cstring_t[]){ "scorescreen_tab", "1" });
    T_EQ(score_transition.tab[0], 1u);
    G_ClientCommand(&g_edicts[0], 2, (cstring_t[]){ "scorescreen_sort", "0" });
    T_EQ(score_transition.view[0].column[1], 0u);
    G_ClientCommand(&g_edicts[0], 2, (cstring_t[]){ "scorescreen_scroll", "1" });
    T_EQ(score_transition.scroll[0], 3u);
    G_ClientCommand(&g_edicts[1], 2, (cstring_t[]){ "scorescreen_tab", "3" });
    T_EQ(score_transition.tab[0], 1u); /* Unauthorised viewer has no effect. */
    G_ClientCommand(&g_edicts[0], 1, (cstring_t[]){ "signal" });
    T_ASSERT(!client->cursor_signal);
    globals.RunFrame(); /* Even an unexpected unpaused callback is inert. */
    T_EQ(level.framenum, before);
    T_EQ(score_transition.frozen.players[0].values[WC3_PLAYER_SCORE_UNIT_TOTAL], 77);
    T_EQ(script_save_test_menu_actions, 0);
    G_ClientCommand(&g_edicts[0], 1, (cstring_t[]){ "scorescreen_continue" });
    G_ClientCommand(&g_edicts[0], 1, (cstring_t[]){ "scorescreen_continue" });
    T_EQ(script_save_test_menu_actions, 1);
    T_STREQ(script_save_test_last_argument, "menu_single_player_campaign");
    T_ASSERT(score_transition.terminal);
    T_ASSERT(!score_transition.pending);

    gi.RequestSession = old_menu;
    gi.SetPaused = old_pause;
    G_ResetScoreTransition();
    level.started = false;
}

/* A skip-scores transition intentionally bypasses the score presentation.
 * Its navigation is immediate and it must not claim terminal pause or leave
 * an old score ticket that would double-dispatch a later load. */
TEST(wc3_score_postgame, skip_scores_preserves_direct_change_level_route) {
    void (*old_menu)(sessionAction_t, cstring_t) = gi.RequestSession;
    bool (*old_resolve)(cstring_t, string_t, uint32_t) = gi.ResolveMap;

    reset_entities();
    setup_test_world();
    G_ResetScoreTransition();
    G_ResetDifficultyTransition();
    gi.RequestSession = G_TestScriptSessionRequest;
    gi.ResolveMap = G_TestDifficultyResolveMap;
    script_save_test_menu_actions = 0;
    level.setup.difficulty = 1;
    level.setup.default_difficulty = 2;
    G_RequestChangeLevel("OrcX01_02.w3x", false);
    T_EQ(script_save_test_menu_actions, 1);
    T_STREQ(script_save_test_last_action, "level");
    T_STREQ(script_save_test_last_argument, "OrcX01_02.w3x");
    T_ASSERT(!score_transition.pending);
    T_ASSERT(!score_transition.terminal);
    T_ASSERT(G_HasPendingDifficultyTransition());

    gi.RequestSession = old_menu;
    gi.ResolveMap = old_resolve;
    G_ResetDifficultyTransition();
    G_ResetScoreTransition();
}

/* A request is only a destination ticket. Scores/hero roster freeze at the
 * finalization boundary, and must never refresh after that first capture. */
TEST(wc3_score_finalization, captures_at_boundary_not_at_request) {
    gameClient_t *client;
    reset_entities();
    setup_test_world();
    G_ResetScoreTransition();
    client = &game.clients[0];
    client->ps.number = 0;
    client->jass.on_score_screen_set = true;
    client->jass.on_score_screen = true;
    client->score.values[WC3_PLAYER_SCORE_UNITS_TRAINED] = 3;

    G_QueueScoreTransition(SESSION_MENU, "menu_main");
    T_ASSERT(score_transition.pending);
    T_ASSERT(!score_transition.snapshot_frozen);
    T_EQ(score_transition.frozen.count, 0u);
    client->score.values[WC3_PLAYER_SCORE_UNITS_TRAINED] = 7;
    G_QueueScoreTransition(SESSION_MENU, "another_menu"); /* first request wins */
    G_FreezePendingScoreSnapshot();
    T_ASSERT(score_transition.snapshot_frozen);
    T_EQ(score_transition.frozen.count, 1u);
    T_EQ(score_transition.frozen.players[0].values[WC3_PLAYER_SCORE_UNITS_TRAINED], 7);
    T_STREQ(score_transition.argument, "menu_main");

    client->score.values[WC3_PLAYER_SCORE_UNITS_TRAINED] = 12;
    G_FreezePendingScoreSnapshot();
    T_EQ(score_transition.frozen.players[0].values[WC3_PLAYER_SCORE_UNITS_TRAINED], 7);
    G_ResetScoreTransition();
}

/* A late RemoveUnit may retire the hero after ChangeLevel was requested but
 * before the frame-end snapshot. This tests the actual deferred-free queue. */
TEST(wc3_score_finalization, deferred_hero_removal_precedes_snapshot) {
    edict_t *hero;
    reset_entities();
    setup_test_world();
    G_ResetScoreTransition();
    game.clients[0].ps.number = 0;
    game.clients[0].jass.on_score_screen_set = true;
    game.clients[0].jass.on_score_screen = true;
    hero = alloc_test_unit(MAKEFOURCC('H','p','a','l'), 0.0f, 0.0f);
    T_NOT_NULL(hero);
    if (!hero) return;
    hero->s.player = 0;
    hero->unit_state->hero.level = 3;
    G_QueueScoreTransition(SESSION_MENU, "menu_main");
    G_DeferFreeEdict(hero);
    G_RunDeferredFrees();
    G_FreezePendingScoreSnapshot();
    T_EQ(score_transition.frozen.count, 1u);
    T_EQ(score_transition.frozen.players[0].hero_count, 0u);
    G_ResetScoreTransition();
}

TEST(wc3_difficulty_transition, restart_preserves_current_and_default_independently) {
    bool (*old_resolve_map)(cstring_t, string_t, uint32_t) = gi.ResolveMap;
    void (*old_menu_action)(sessionAction_t, cstring_t) = gi.RequestSession;
    uint32_t current = 99, original_default = 99;
    reset_entities();
    setup_test_world();
    G_ResetDifficultyTransition();
    G_ResetScriptSave();
    gi.ResolveMap = G_TestDifficultyResolveMap;
    gi.RequestSession = G_TestScriptSessionRequest;
    script_save_test_menu_actions = 0;
    strlcpy(level.map_path, "Maps\\Campaign\\Human02.w3m", sizeof(level.map_path));
    level.setup.difficulty = 1;
    level.setup.default_difficulty = 2;
    G_RequestRestartGame(false);
    T_EQ(script_save_test_menu_actions, 1);
    T_STREQ(script_save_test_last_action, "level");
    T_STREQ(script_save_test_last_argument, "Maps\\Campaign\\Human02.w3m");
    T_ASSERT(G_TakeDifficultyTransition("maps/campaign/HUMAN02.w3m", &current, &original_default));
    T_EQ(current, 1u);
    T_EQ(original_default, 2u);
    T_ASSERT(!G_TakeDifficultyTransition("Maps/Campaign/Human02.w3m", &current, &original_default));
    T_EQ(current, 1u);
    T_EQ(original_default, 2u);
    G_ResetDifficultyTransition();
    gi.ResolveMap = old_resolve_map;
    gi.RequestSession = old_menu_action;
}

TEST(wc3_difficulty_transition, scripted_change_level_uses_resolved_target) {
    bool (*old_resolve_map)(cstring_t, string_t, uint32_t) = gi.ResolveMap;
    void (*old_menu_action)(sessionAction_t, cstring_t) = gi.RequestSession;
    uint32_t current = 99, original_default = 99;
    reset_entities();
    setup_test_world();
    G_ResetDifficultyTransition();
    G_ResetScriptSave();
    gi.ResolveMap = G_TestDifficultyResolveMap;
    gi.RequestSession = G_TestScriptSessionRequest;
    script_save_test_menu_actions = 0;
    level.setup.difficulty = 0;
    level.setup.default_difficulty = 3;
    G_RequestChangeLevel("OrcX01_02.w3x", false);
    T_EQ(script_save_test_menu_actions, 1);
    T_STREQ(script_save_test_last_action, "level");
    T_ASSERT(G_TakeDifficultyTransition("Maps/FrozenThrone/Campaign/OrcX01_02.w3x",
                                        &current, &original_default));
    T_EQ(current, 0u);
    T_EQ(original_default, 3u);
    G_ResetDifficultyTransition();
    gi.ResolveMap = old_resolve_map;
    gi.RequestSession = old_menu_action;
}

TEST(wc3_difficulty_transition, mismatched_destination_consumes_override) {
    bool (*old_resolve_map)(cstring_t, string_t, uint32_t) = gi.ResolveMap;
    void (*old_menu_action)(sessionAction_t, cstring_t) = gi.RequestSession;
    uint32_t current = 99, original_default = 99;
    reset_entities();
    setup_test_world();
    G_ResetDifficultyTransition();
    G_ResetScriptSave();
    gi.ResolveMap = G_TestDifficultyResolveMap;
    gi.RequestSession = G_TestScriptSessionRequest;
    script_save_test_menu_actions = 0;
    level.setup.difficulty = 2;
    level.setup.default_difficulty = 1;
    G_RequestChangeLevel("OrcX01_02.w3x", false);
    T_ASSERT(!G_TakeDifficultyTransition("Maps/Campaign/Human03.w3m", &current, &original_default));
    T_ASSERT(!G_TakeDifficultyTransition("Maps/FrozenThrone/Campaign/OrcX01_02.w3x",
                                         &current, &original_default));
    T_EQ(current, 99u);
    T_EQ(original_default, 99u);
    G_ResetDifficultyTransition();
    gi.ResolveMap = old_resolve_map;
    gi.RequestSession = old_menu_action;
}

static bool (*script_test_storage_path)(cstring_t, string_t, uint32_t);
static bool (*script_test_storage_probe)(cstring_t);
static bool G_TestScriptStorage(gameStorageKind_t kind, gameStorageAccess_t access,
                                cstring_t name, string_t out, uint32_t size) {
    if (kind != GAME_STORAGE_SCRIPT_SAVE) return false;
    if (access == GAME_STORAGE_PROBE)
        return script_test_storage_probe && script_test_storage_probe(name);
    return access == GAME_STORAGE_WRITE && script_test_storage_path &&
        script_test_storage_path(name, out, size);
}

TEST(wc3_difficulty_transition, script_load_cancels_outgoing_override) {
    __typeof__(gi.StoragePath) old_storage = gi.StoragePath;
    bool (*old_resolve_map)(cstring_t, string_t, uint32_t) = gi.ResolveMap;
    void (*old_menu_action)(sessionAction_t, cstring_t) = gi.RequestSession;
    uint32_t current = 99, original_default = 99;
    reset_entities();
    setup_test_world();
    G_ResetDifficultyTransition();
    G_ResetScriptSave();
    gi.ResolveMap = G_TestDifficultyResolveMap;
    script_test_storage_probe = G_TestScriptSaveExists;
    gi.StoragePath = G_TestScriptStorage;
    gi.RequestSession = G_TestScriptSessionRequest;
    script_save_test_menu_actions = 0;
    level.setup.difficulty = 0;
    level.setup.default_difficulty = 2;
    G_RequestChangeLevel("OrcX01_02.w3x", false);
    T_ASSERT(G_RequestScriptLoadGame("Blizzard/Zones/OrcX01_02.w3z"));
    T_ASSERT(!G_TakeDifficultyTransition("Maps/FrozenThrone/Campaign/OrcX01_02.w3x",
                                         &current, &original_default));
    G_ResetScriptSave();
    G_ResetDifficultyTransition();
    gi.ResolveMap = old_resolve_map;
    gi.RequestSession = old_menu_action;
    gi.StoragePath = old_storage;
    script_test_storage_path = NULL;
    script_test_storage_probe = NULL;
}

TEST(wc3_difficulty_transition, invalid_map_cannot_queue_or_leave_override) {
    bool (*old_resolve_map)(cstring_t, string_t, uint32_t) = gi.ResolveMap;
    void (*old_menu_action)(sessionAction_t, cstring_t) = gi.RequestSession;
    uint32_t current = 99, original_default = 99;
    reset_entities();
    setup_test_world();
    G_ResetDifficultyTransition();
    G_ResetScriptSave();
    gi.ResolveMap = G_TestDifficultyResolveMap;
    gi.RequestSession = G_TestScriptSessionRequest;
    script_save_test_menu_actions = 0;
    level.setup.difficulty = 2;
    level.setup.default_difficulty = 1;
    G_RequestChangeLevel("OrcX01_02.w3x", false);
    T_EQ(script_save_test_menu_actions, 1);
    G_RequestChangeLevel("missing.w3x", false);
    T_STREQ(script_save_test_last_action, "menu"); /* it asked for nothing, and the game that was over stayed up */
    T_ASSERT(!G_TakeDifficultyTransition("Maps/FrozenThrone/Campaign/OrcX01_02.w3x",
                                         &current, &original_default));
    G_ResetDifficultyTransition();
    gi.ResolveMap = old_resolve_map;
    gi.RequestSession = old_menu_action;
}

TEST(wc3_script_save, invalid_save_blocks_following_change_level) {
    __typeof__(gi.StoragePath) old_storage = gi.StoragePath;
    void (*old_menu_action)(sessionAction_t, cstring_t) = gi.RequestSession;
    G_ResetScriptSave();
    script_test_storage_path = NULL;
    gi.StoragePath = G_TestScriptStorage;
    gi.RequestSession = G_TestScriptSessionRequest;
    script_save_test_menu_actions = 0;
    T_ASSERT(!G_RequestScriptSaveGame("Blizzard/Zones/OrcX01.w3z"));
    G_RequestChangeLevel("OrcX01_02.w3x", false);
    T_EQ(script_save_test_menu_actions, 0);
    G_FlushScriptSave();
    T_EQ(script_save_test_menu_actions, 0);
    T_ASSERT(!G_ScriptSavePending());
    gi.RequestSession = old_menu_action;
    gi.StoragePath = old_storage;
    script_test_storage_path = NULL;
    script_test_storage_probe = NULL;
}
TEST(wc3_script_save, duplicate_save_aborts_pending_transition) {
    __typeof__(gi.StoragePath) old_storage = gi.StoragePath;
    void (*old_menu_action)(sessionAction_t, cstring_t) = gi.RequestSession;
    G_ResetScriptSave();
    script_test_storage_path = G_TestScriptSavePath;
    gi.StoragePath = G_TestScriptStorage;
    gi.RequestSession = G_TestScriptSessionRequest;
    script_save_test_menu_actions = 0;
    T_ASSERT(G_RequestScriptSaveGame("Blizzard/Zones/OrcX01.w3z"));
    T_ASSERT(G_ScriptSavePending());
    T_ASSERT(!G_RequestScriptSaveGame("Blizzard/Zones/OrcX01_02.w3z"));
    G_RequestChangeLevel("OrcX01_02.w3x", false);
    G_FlushScriptSave();
    T_EQ(script_save_test_menu_actions, 0);
    T_ASSERT(!G_ScriptSavePending());
    gi.RequestSession = old_menu_action;
    gi.StoragePath = old_storage;
    script_test_storage_path = NULL;
    script_test_storage_probe = NULL;
}
TEST(wc3_script_save, successful_save_commits_before_next_level) {
    __typeof__(gi.StoragePath) old_storage = gi.StoragePath;
    bool (*old_resolve_map)(cstring_t, string_t, uint32_t) = gi.ResolveMap;
    void (*old_menu_action)(sessionAction_t, cstring_t) = gi.RequestSession;
    uint32_t current = 99, original_default = 99;
    cstring_t const filename = Test_TempPath("script-save-transition-success.sav");
    reset_entities();
    setup_test_world();
    G_ResetScriptSave();
    script_test_storage_path = G_TestScriptSavePathOk;
    gi.StoragePath = G_TestScriptStorage;
    gi.ResolveMap = G_TestDifficultyResolveMap;
    gi.RequestSession = G_TestScriptSessionRequest;
    level.setup.difficulty = 1;
    level.setup.default_difficulty = 2;
    script_save_test_menu_actions = 0;
    script_save_test_last_action[0] = '\0';
    T_ASSERT(G_RequestScriptSaveGame("Blizzard/Zones/OrcX01.w3z"));
    G_RequestChangeLevel("OrcX01_02.w3x", false);
    T_EQ(script_save_test_menu_actions, 0);
    G_FlushScriptSave();
    T_EQ(script_save_test_menu_actions, 1);
    T_STREQ(script_save_test_last_action, "level");
    T_ASSERT(!G_ScriptSavePending());
    T_ASSERT(G_TakeDifficultyTransition("maps/frozenthrone/campaign/orcx01_02.w3x",
                                        &current, &original_default));
    T_EQ(current, 1u);
    T_EQ(original_default, 2u);
    FILE *saved = fopen(filename, "rb");
    T_NOT_NULL(saved);
    if (saved) fclose(saved);
    remove(filename);
    gi.ResolveMap = old_resolve_map;
    gi.RequestSession = old_menu_action;
    gi.StoragePath = old_storage;
    script_test_storage_path = NULL;
    script_test_storage_probe = NULL;
}
TEST(wc3_script_save, failed_write_never_starts_next_level) {
    __typeof__(gi.StoragePath) old_storage = gi.StoragePath;
    bool (*old_resolve_map)(cstring_t, string_t, uint32_t) = gi.ResolveMap;
    void (*old_menu_action)(sessionAction_t, cstring_t) = gi.RequestSession;
    uint32_t current = 99, original_default = 99;
    G_ResetScriptSave();
    G_ResetDifficultyTransition();
    script_test_storage_path = G_TestScriptSavePath;
    gi.StoragePath = G_TestScriptStorage;
    gi.ResolveMap = G_TestDifficultyResolveMap;
    gi.RequestSession = G_TestScriptSessionRequest;
    script_save_test_menu_actions = 0;
    T_ASSERT(G_RequestScriptSaveGame("Blizzard/Zones/OrcX01.w3z"));
    G_RequestChangeLevel("OrcX01_02.w3x", false);
    T_EQ(script_save_test_menu_actions, 0);
    G_FlushScriptSave();
    T_EQ(script_save_test_menu_actions, 0);
    T_ASSERT(!G_ScriptSavePending());
    T_ASSERT(!G_TakeDifficultyTransition("Maps/FrozenThrone/Campaign/OrcX01_02.w3x",
                                         &current, &original_default));
    gi.ResolveMap = old_resolve_map;
    gi.RequestSession = old_menu_action;
    gi.StoragePath = old_storage;
    script_test_storage_path = NULL;
    script_test_storage_probe = NULL;
}

TEST(wc3_script_load, standalone_load_is_deferred_to_safe_point) {
    __typeof__(gi.StoragePath) old_storage = gi.StoragePath;
    void (*old_menu_action)(sessionAction_t, cstring_t) = gi.RequestSession;
    G_ResetScriptSave();
    script_test_storage_probe = G_TestScriptSaveExists;
    gi.StoragePath = G_TestScriptStorage;
    gi.RequestSession = G_TestScriptSessionRequest;
    script_save_test_menu_actions = 0;
    T_ASSERT(G_RequestScriptLoadGame("Blizzard/Zones/OrcX01_02.w3z"));
    T_EQ(script_save_test_menu_actions, 0);
    G_FlushScriptSave();
    T_EQ(script_save_test_menu_actions, 1);
    T_STREQ(script_save_test_last_action, "scriptload");
    T_STREQ(script_save_test_last_argument, "Blizzard/Zones/OrcX01_02.w3z");
    G_FlushScriptSave();
    T_EQ(script_save_test_menu_actions, 1);
    G_ResetScriptSave();
    gi.RequestSession = old_menu_action;
    gi.StoragePath = old_storage;
    script_test_storage_path = NULL;
    script_test_storage_probe = NULL;
}
TEST(wc3_script_load, missing_or_conflicting_target_never_dispatches) {
    __typeof__(gi.StoragePath) old_storage = gi.StoragePath;
    void (*old_menu_action)(sessionAction_t, cstring_t) = gi.RequestSession;
    G_ResetScriptSave();
    script_test_storage_probe = G_TestScriptSaveMissing;
    gi.StoragePath = G_TestScriptStorage;
    gi.RequestSession = G_TestScriptSessionRequest;
    script_save_test_menu_actions = 0;
    T_ASSERT(!G_RequestScriptLoadGame("Blizzard/Zones/no-such-save.w3z"));
    G_FlushScriptSave();
    T_EQ(script_save_test_menu_actions, 0);
    script_test_storage_probe = G_TestScriptSaveExists;
    gi.StoragePath = G_TestScriptStorage;
    T_ASSERT(G_RequestScriptLoadGame("Blizzard/Zones/OrcX01_02.w3z"));
    T_ASSERT(!G_RequestScriptLoadGame("Blizzard/Zones/OrcX01_02.w3z"));
    G_FlushScriptSave();
    T_EQ(script_save_test_menu_actions, 0); /* rejected duplicates cancel */
    G_ResetScriptSave();
    gi.RequestSession = old_menu_action;
    gi.StoragePath = old_storage;
    script_test_storage_path = NULL;
    script_test_storage_probe = NULL;
}
TEST(wc3_script_load, save_then_load_waits_for_committed_snapshot) {
    __typeof__(gi.StoragePath) old_storage = gi.StoragePath;
    void (*old_menu_action)(sessionAction_t, cstring_t) = gi.RequestSession;
    cstring_t filename = Test_TempPath("script-save-transition-success.sav");
    reset_entities();
    setup_test_world();
    G_ResetScriptSave();
    script_test_storage_path = G_TestScriptSavePathOk;
    gi.StoragePath = G_TestScriptStorage;
    script_test_storage_probe = G_TestScriptSaveExists;
    gi.StoragePath = G_TestScriptStorage;
    gi.RequestSession = G_TestScriptSessionRequest;
    script_save_test_menu_actions = 0;
    T_ASSERT(G_RequestScriptSaveGame("Blizzard/Zones/OrcX01.w3z"));
    T_ASSERT(G_RequestScriptLoadGame("Blizzard/Zones/OrcX01_02.w3z"));
    T_EQ(script_save_test_menu_actions, 0);
    G_FlushScriptSave();
    FILE *saved = fopen(filename, "rb");
    T_NOT_NULL(saved);
    if (saved) fclose(saved);
    T_EQ(script_save_test_menu_actions, 1);
    T_STREQ(script_save_test_last_action, "scriptload");
    T_STREQ(script_save_test_last_argument, "Blizzard/Zones/OrcX01_02.w3z");
    remove(filename);
    G_ResetScriptSave();
    gi.RequestSession = old_menu_action;
    gi.StoragePath = old_storage;
    script_test_storage_path = NULL;
    script_test_storage_probe = NULL;
}
TEST(wc3_script_load, failed_source_save_does_not_load_destination) {
    __typeof__(gi.StoragePath) old_storage = gi.StoragePath;
    void (*old_menu_action)(sessionAction_t, cstring_t) = gi.RequestSession;
    G_ResetScriptSave();
    script_test_storage_path = G_TestScriptSavePath;
    gi.StoragePath = G_TestScriptStorage;
    script_test_storage_probe = G_TestScriptSaveExists;
    gi.StoragePath = G_TestScriptStorage;
    gi.RequestSession = G_TestScriptSessionRequest;
    script_save_test_menu_actions = 0;
    T_ASSERT(G_RequestScriptSaveGame("Blizzard/Zones/OrcX01.w3z"));
    T_ASSERT(G_RequestScriptLoadGame("Blizzard/Zones/OrcX01_02.w3z"));
    G_FlushScriptSave();
    T_EQ(script_save_test_menu_actions, 0);
    G_ResetScriptSave();
    gi.RequestSession = old_menu_action;
    gi.StoragePath = old_storage;
    script_test_storage_path = NULL;
    script_test_storage_probe = NULL;
}
TEST(wc3_script_load, failed_target_after_save_aborts_source_transaction) {
    __typeof__(gi.StoragePath) old_storage = gi.StoragePath;
    void (*old_menu_action)(sessionAction_t, cstring_t) = gi.RequestSession;
    G_ResetScriptSave();
    script_test_storage_path = G_TestScriptSavePathOk;
    gi.StoragePath = G_TestScriptStorage;
    script_test_storage_probe = G_TestScriptSaveMissing;
    gi.StoragePath = G_TestScriptStorage;
    gi.RequestSession = G_TestScriptSessionRequest;
    script_save_test_menu_actions = 0;
    T_ASSERT(G_RequestScriptSaveGame("Blizzard/Zones/OrcX01.w3z"));
    T_ASSERT(!G_RequestScriptLoadGame("Blizzard/Zones/absent.w3z"));
    G_FlushScriptSave();
    T_EQ(script_save_test_menu_actions, 0);
    G_ResetScriptSave();
    gi.RequestSession = old_menu_action;
    gi.StoragePath = old_storage;
    script_test_storage_path = NULL;
    script_test_storage_probe = NULL;
}

#endif

/* Return the game API vtable to the server.
 * Called once at startup; after this point the server drives the game
 * exclusively through the returned function pointers. */
/* Lobby map-player numbers may differ from the permuted client-edict slots.
 * Slot zero remains the local client until the game assigns its map player. */
static edict_t *G_ClientEntity(uint32_t playernum) {
    if (playernum) {
        FOR_LOOP(i, MAX_PLAYERS) {
            edict_t *ent = g_edicts + i;
            if (ent->client && ent->client->ps.number == playernum) return ent;
        }
    }
    return g_edicts + playernum;
}

struct game_export *GetGameAPI(struct game_import *import) {
    gi = *import;
    FS_SetSheetHost(&MAKE(sheetHost_t,
        .ReadFile = G_ReadGameDataFile,
        .FreeFile = (void (*)(handle_t))gi.MemFree,
        .MemAlloc = gi.MemAlloc,
        .MemFree = gi.MemFree,
    ));
    globals.Init = G_InitGame;
    globals.Shutdown = G_ShutdownGame;
    globals.RunFrame = G_RunFrame;
    globals.PausedFrame = G_PausedFrame;
#ifdef WC3_SC2API
    globals.ExternalActive = WC3_SC2API_ExternalActive;
    globals.ExternalOwnsClock = WC3_SC2API_ExternalOwnsClock;
    globals.ExternalFrame = WC3_SC2API_ExternalFrame;
    globals.ExternalCanAdvance = WC3_SC2API_ExternalCanAdvance;
    globals.ExternalStepComplete = WC3_SC2API_ExternalStepComplete;
    globals.ExternalMapComplete = WC3_SC2API_ExternalMapComplete;
#endif
    globals.ClientEntity = G_ClientEntity;
    globals.ClientCommand = G_ClientCommand;
    globals.ClientInput = G_ClientInput;
    globals.ClientUserText = G_ClientUserText;
    globals.ClientStorageReady = G_ClientStorageReady;
    globals.PrepareMap = G_PrepareMap;
    globals.ClientBegin = G_ClientBegin;
    globals.ClientView = G_ClientView;
    globals.ClientDisconnect = G_ClientDisconnect;
    globals.PlayerConnection = G_PlayerConnection;
    globals.ObserverSeat = G_ObserverSeat;
    globals.CanSeeEntity = G_SnapshotCanSeeEntity;
    globals.CanSeePoint = G_SnapshotCanSeePoint;
    globals.IsSnapshotPriorityEntity = G_IsSnapshotPriorityEntity;
    globals.CustomizeEntity = G_CustomizeEntity;
    globals.WriteClientDatagram = G_WriteClientDatagram;
    globals.RecordPlayer = G_RecordPlayer;
    globals.WritePlayerState = G_WritePlayerState;
    globals.GetThemeValue = G_GetThemeValue;
    globals.LoadMap = G_LoadMap;
    globals.SaveGame = WriteGame;
    globals.LoadGame = ReadGame;
    globals.GetSaveMap = G_GetSaveMap;
    globals.GetSaveLobby = G_GetSaveLobby;
    globals.MapEdition = G_MapEdition;
    globals.MapGraphics = G_MapGraphics;
    globals.Checkpoint = G_Checkpoint;
    globals.GetWorldBounds = CM_GetWorldBounds;
    globals.PathingEntityIsIgnored = entity_is_pathing_ignored;
    globals.edict_size = sizeof(struct edict_s);
    return &globals;
}
