#include "g_local.h"
#include "script/handle_ids.h"

/* Registry index of a live board; -1 for NULL, a destroyed board or a pointer the registry does not own. */
int32_t G_LeaderboardIndex(leaderboard_t const *board) {
    return board && board->inuse && board->id < ARRAY_COUNT(level.leaderboards) &&
        level.leaderboards[board->id] == board ? (int32_t)board->id : -1;
}

leaderboard_t *G_LeaderboardByIndex(uint32_t index) {
    leaderboard_t *board = index < ARRAY_COUNT(level.leaderboards) ? level.leaderboards[index] : NULL;
    return board && board->inuse ? board : NULL;
}

/* Grows the registry to count boards. Sheep Tag makes a board per rescue and destroys none; retail keeps them all.
 * Boards are allocated one by one so a board never moves under a JASS light handle; the pointer list starts at
 * LEADERBOARD_CHUNK and doubles when a power-of-two count fills it, as region areas do. */
bool G_EnsureLeaderboards(uint32_t count) {
    while (ARRAY_COUNT(level.leaderboards) < count) {
        uint32_t n = ARRAY_COUNT(level.leaderboards);
        if (!n || (n >= LEADERBOARD_CHUNK && !(n & (n - 1)))) {
            leaderboard_t **grown = gi.MemAlloc((long)(sizeof(*grown) * (n ? n * 2 : LEADERBOARD_CHUNK)));
            if (!grown) return false;
            if (n) memcpy(grown, level.leaderboards, sizeof(*grown) * n);
            if (level.leaderboards) gi.MemFree(level.leaderboards);
            level.leaderboards = grown;
        }
        if (!(level.leaderboards[n] = gi.MemAlloc(sizeof(leaderboard_t)))) return false;
        memset(level.leaderboards[n], 0, sizeof(leaderboard_t));
        level.leaderboards[n]->id = n;
        ARRAY_COUNT(level.leaderboards)++;
    }
    return true;
}

/* Frees every board on map replacement, shutdown and load; player assignments are the caller's to reset. */
void G_ClearLeaderboardRegistry(void) {
    FOR_LOOP(i, ARRAY_COUNT(level.leaderboards)) gi.MemFree(level.leaderboards[i]);
    if (level.leaderboards) gi.MemFree(level.leaderboards);
    level.leaderboards = NULL;
    ARRAY_COUNT(level.leaderboards) = 0;
}

/* Dirty bits address client slots, while leaderboard ownership uses WC3 player numbers. */
static uint32_t leaderboard_client_mask(uint32_t player) {
    FOR_LOOP(i, MIN((uint32_t)game.max_clients, (uint32_t)MAX_CLIENTS))
        if (game.clients[i].ps.number == player) return 1u << i;
    return 0;
}

/* The first destroyed board is reused before the registry grows, so a map that destroys its boards stays small. */
leaderboard_t *G_AllocLeaderboard(void) {
    leaderboard_t *board = NULL;
    uint32_t id;
    FOR_LOOP(i, ARRAY_COUNT(level.leaderboards))
        if (!level.leaderboards[i]->inuse) { board = level.leaderboards[i]; break; }
    if (!board) {
        if (!G_EnsureLeaderboards(ARRAY_COUNT(level.leaderboards) + 1)) return NULL;
        board = level.leaderboards[ARRAY_COUNT(level.leaderboards) - 1];
    }
    id = board->id;
    memset(board, 0, sizeof(*board));
    board->id = id;
    board->script_id = G_AllocJassObjectId(NULL);
    board->inuse = true;
    board->show_label = board->show_names = board->show_values = board->show_icons = true;
    board->size_by_item_count = -1;
    return board;
}

void G_FreeLeaderboard(leaderboard_t *board) {
    int32_t index = G_LeaderboardIndex(board);
    if (index < 0) return;
    FOR_LOOP(i, MAX_PLAYERS) if (level.player_leaderboards[i] == index) {
        level.player_leaderboards[i] = -1;
        level.leaderboard_dirty_clients |= leaderboard_client_mask(i);
    }
    G_EndJassNumber(board->script_id);
    memset(board, 0, sizeof(*board));
    board->id = (uint32_t)index;
}

leaderboard_t *G_PlayerLeaderboard(uint32_t player) {
    return player < MAX_PLAYERS && level.player_leaderboards[player] >= 0 ?
        G_LeaderboardByIndex((uint32_t)level.player_leaderboards[player]) : NULL;
}

void G_SetPlayerLeaderboard(uint32_t player, leaderboard_t *board) {
    int32_t index;
    if (player >= MAX_PLAYERS) return;
    index = board ? G_LeaderboardIndex(board) : -1;
    if (board && index < 0) return;
    level.player_leaderboards[player] = index;
    level.leaderboard_dirty_clients |= leaderboard_client_mask(player);
}

void G_SetLeaderboardDisplayed(leaderboard_t *board, player_t *player, bool displayed) {
    uint32_t mask;
    if (G_LeaderboardIndex(board) < 0) return;
    if (player) mask = leaderboard_client_mask(PLAYER_NUM(player));
    else { uint32_t count = MIN((uint32_t)game.max_clients, (uint32_t)MAX_CLIENTS); mask = count ? (uint32_t)((1ull << count) - 1ull) : 0; }
    if (displayed) board->displayed_clients |= mask; else board->displayed_clients &= ~mask;
    level.leaderboard_dirty_clients |= mask;
    /* ShowInterface(false) hides the board that stands; 1.29.2 shows one displayed after it over the letterbox. */
    if (displayed) FOR_LOOP(i, MIN((uint32_t)game.max_clients, (uint32_t)MAX_CLIENTS))
        if ((mask >> i & 1u) && game.clients[i].ps.client_ui_state == CLIENT_UI_CINEMATIC)
            game.clients[i].ps.uiflags &= ~(1u << WC3_LAYER_LEADERBOARD);
}

bool G_IsLeaderboardDisplayed(leaderboard_t const *board, player_t const *player) {
    if (!board || !board->inuse) return false;
    if (player) return board->displayed_clients & leaderboard_client_mask(PLAYER_NUM(player));
    uint32_t count = MIN((uint32_t)game.max_clients, (uint32_t)MAX_CLIENTS);
    uint32_t mask = count ? (uint32_t)((1ull << count) - 1ull) : 0;
    return mask && (board->displayed_clients & mask) == mask;
}

void G_MarkLeaderboardDirty(leaderboard_t const *board) {
    int32_t index = G_LeaderboardIndex(board);
    if (index < 0) return;
    FOR_LOOP(i, MIN((uint32_t)MAX_PLAYERS, (uint32_t)MAX_CLIENTS))
        if (level.player_leaderboards[i] == index) {
            uint32_t mask = leaderboard_client_mask(i);
            level.leaderboard_dirty_clients |= mask;
        }
}

void G_UpdateLeaderboards(void) {
    uint32_t dirty = level.leaderboard_dirty_clients;
    if (!dirty) return;
    FOR_LOOP(i, MIN((uint32_t)game.max_clients, (uint32_t)MAX_CLIENTS)) {
        edict_t *ent;
        if (!(dirty & (1u << i))) continue;
        if (!game.clients[i].connected) { level.leaderboard_dirty_clients &= ~(1u << i); continue; }
        ent = G_GetPlayerEntityByNumber(game.clients[i].ps.number);
        if (ent && ent->client) UI_WriteLeaderboard(ent);
        level.leaderboard_dirty_clients &= ~(1u << i);
    }
}
