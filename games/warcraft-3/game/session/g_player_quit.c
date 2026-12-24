/* Per-player multiplayer quit and score screen (issue #1049). Keeps non-quitting players in the match when one
 * player clicks a DialogAddQuitButton (MeleeDefeatDialogBJ, MeleeVictoryDialogBJ, GameOverDialogBJ, custom maps),
 * gameresult_quit, or a guest's menu_quit_game. Transient session state; never serialized in saves. */
#include "session/g_player_quit.h"
#include "hud/hud_local.h"
#include "hud/score_screen_table.h"

typedef struct {
    bool pending, shown, local_host;
    uint8_t tab, scroll;
    wc3ScoreView_t view;
    wc3ScoreSnapshot_t *snapshot; /* allocated when presented; freed on Continue, disconnect, or reset */
} wc3PlayerQuit_t;

static wc3PlayerQuit_t player_quit[MAX_CLIENTS];
static bool player_quit_replay_offered;

static uint32_t PlayerQuitSlot(edict_t const *ent) {
    if (!ent || !ent->client) return MAX_CLIENTS;
    ptrdiff_t const slot = ent->client - game.clients;
    return slot >= 0 && (uint32_t)slot < MAX_CLIENTS ? (uint32_t)slot : MAX_CLIENTS;
}

static void PlayerQuitClear(uint32_t slot) {
    if (slot >= MAX_CLIENTS) return;
    if (player_quit[slot].snapshot) gi.MemFree(player_quit[slot].snapshot);
    memset(&player_quit[slot], 0, sizeof(player_quit[slot]));
}

void G_PlayerQuitReset(void) {
    FOR_LOOP(i, MAX_CLIENTS) PlayerQuitClear(i);
    player_quit_replay_offered = false;
}

/* Once every remaining connected client has entered its own score screen, finish the host's replay and offer
 * Save Replay (sending LastReplay to guests), matching the session-wide score screen path (#948). */
static void PlayerQuitMaybeOfferReplay(void) {
    uint32_t connected = 0;
    if (player_quit_replay_offered) return;
    FOR_LOOP(i, game.max_clients) {
        if (!game.clients[i].connected) continue;
        if (!player_quit[i].shown) return;
        connected++;
    }
    if (!connected) return;
    player_quit_replay_offered = true;
    if (!gi.FinishReplay()) return;
    G_SendScoreReplay();
    FOR_LOOP(i, game.max_clients) {
        edict_t *ent = G_GetPlayerEntityByNumber(game.clients[i].ps.number);
        if (!player_quit[i].shown || !game.clients[i].connected || !ent) continue;
        if (!gi.ClientIsLocal(ent)) {
            player_quit[i].view.replay = WC3_SCORE_REPLAY_WAITING;
            continue;
        }
        player_quit[i].view.replay = WC3_SCORE_REPLAY_OFFER;
        UI_ShowScoreScreen(ent, player_quit[i].snapshot, player_quit[i].tab, player_quit[i].scroll,
                           &player_quit[i].view);
    }
}

static void PlayerQuitLeaveRemote(edict_t *ent) {
    char arg[16];
    if (!ent) return;
    snprintf(arg, sizeof(arg), "%u", (unsigned)ent->s.number);
    gi.RequestSession(SESSION_LEAVE_CLIENT, arg);
}

/* OK on the score screen every player has: a guest's takes that guest out of the game, at once. Any first OK used to
 * end the session for all, which threw the host out of its scores and left the next guest's OK unheard, its screen
 * black for as long as the host went on (#3240). False for the host's own player, whose OK ends the session. */
bool G_PlayerQuitGuest(edict_t *player) {
    if (G_IsSinglePlayer() || gi.ClientIsLocal(player)) return false;
    PlayerQuitLeaveRemote(player);
    return true;
}

static void PlayerQuitFinish(uint32_t slot, edict_t *ent) {
    bool const local = player_quit[slot].local_host;
    PlayerQuitClear(slot);
    if (local) G_RequestEndGame(false);
    else PlayerQuitLeaveRemote(ent);
}

void G_RequestPlayerQuit(edict_t *ent, bool do_score_screen) {
    uint32_t const slot = PlayerQuitSlot(ent);
    if (slot >= MAX_CLIENTS || G_ScoreTransitionOwnsExit()) return;
    if (G_IsSinglePlayer()) {
        G_RequestEndGame(do_score_screen);
        return;
    }
    bool const local = gi.ClientIsLocal(ent);
    bool other_connected = false;
    FOR_LOOP(i, game.max_clients) if (i != slot && game.clients[i].connected) { other_connected = true; break; }
    if (!other_connected && local) {
        G_RequestEndGame(do_score_screen);
        return;
    }
    if (!do_score_screen) {
        PlayerQuitClear(slot);
        if (local) G_RequestEndGame(false);
        else PlayerQuitLeaveRemote(ent);
        return;
    }
    if (player_quit[slot].pending || player_quit[slot].shown) return;
    PlayerQuitClear(slot);
    player_quit[slot].pending = true;
    player_quit[slot].local_host = local;
    /* Retail opens Overview on Total Score, Units on Largest Army, Heroes in player order and Resources on Gold. */
    player_quit[slot].view = (wc3ScoreView_t){ .column = { 3, 4, WC3_SCORE_NO_SORT, 0 } };
}

bool G_PlayerQuitPending(void) {
    FOR_LOOP(i, game.max_clients) if (player_quit[i].pending && !player_quit[i].shown) return true;
    return false;
}

void G_FlushPlayerQuits(void) {
    bool presented = false;
    FOR_LOOP(i, game.max_clients) {
        if (!player_quit[i].pending || player_quit[i].shown) continue;
        if (!game.clients[i].connected) {
            PlayerQuitClear(i);
            continue;
        }
        edict_t *ent = G_GetPlayerEntityByNumber(game.clients[i].ps.number);
        wc3ScoreSnapshot_t *snap = ent ? gi.MemAlloc(sizeof(*snap)) : NULL;
        if (snap) G_CaptureScoreSnapshot(snap);
        player_quit[i].snapshot = snap;
        bool const shown = snap && UI_ShowScoreScreen(ent, snap, 0, 0, &player_quit[i].view);
        if (shown) {
            player_quit[i].shown = true;
            presented = true;
        } else {
            /* Missing score FDF or recipient: fail open and exit only this player instead of stranding them. */
            PlayerQuitFinish(i, ent);
        }
    }
    if (presented) PlayerQuitMaybeOfferReplay();
}

bool G_PlayerQuitAwaiting(edict_t const *player) {
    uint32_t const slot = PlayerQuitSlot(player);
    return slot < MAX_CLIENTS && player_quit[slot].shown;
}

bool G_PlayerQuitContinue(edict_t *player) {
    uint32_t const slot = PlayerQuitSlot(player);
    if (slot >= MAX_CLIENTS || !player_quit[slot].shown) return false;
    PlayerQuitFinish(slot, player);
    return true;
}

bool G_PlayerQuitViewer(edict_t *player, wc3ScoreSnapshot_t const **snapshot, wc3ScoreView_t **view,
                        uint8_t **tab, uint8_t **scroll) {
    uint32_t const slot = PlayerQuitSlot(player);
    if (slot >= MAX_CLIENTS || !player_quit[slot].shown || !player_quit[slot].snapshot) return false;
    if (snapshot) *snapshot = player_quit[slot].snapshot;
    if (view) *view = &player_quit[slot].view;
    if (tab) *tab = &player_quit[slot].tab;
    if (scroll) *scroll = &player_quit[slot].scroll;
    return true;
}

void G_PlayerQuitDisconnect(edict_t *edict) {
    uint32_t const slot = PlayerQuitSlot(edict);
    if (slot < MAX_CLIENTS) PlayerQuitClear(slot);
    PlayerQuitMaybeOfferReplay();
}
