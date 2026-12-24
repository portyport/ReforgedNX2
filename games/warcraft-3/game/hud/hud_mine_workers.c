/*
 * hud_mine_workers.c — the Gold Mine Workers option (issue #565), as Reforged 2.0 added it: over each mine the number
 * of workers its harvesting player has on it (docs/games/warcraft-3/economy-and-unit-presentation.md#gold-mine-workers).
 *
 * Each player's own choice, on until they turn it off: the Options row's cl_mine_workers, which the client tells the
 * game as "userinfo cl_mine_workers <0|1>" before begin and at each change (CVAR_USERINFO, G_UserinfoCommand). The game
 * counts (S_GoldMineOfWorker) and sends a player who has it on a text tag of its own above every mine that player's
 * workers harvest; nobody else is told. The tags take game-owned ids above the script's MAX_TEXTTAGS.
 */
#include "hud_local.h"

#define MINE_LABEL_SLOTS 64 // labels; one per (mine, player) with workers on it: 24 players on 2 mines each, with room
#define MINE_LABEL_OFFSET 210.0f // world units over the mine's origin; just above a Gold Mine's roof (260 floated off)
#define MINE_LABEL_HEIGHT 0.03f // share of the viewport's height; larger than gain texts (0.024) so it reads at a glance

/* One label: a mine, the player whose workers it counts, and what that player's client last heard. */
typedef struct {
    edict_t *mine; /* NULL: the slot is free */
    uint32_t spawn; /* the mine's spawn_time, so a recycled edict is a new mine */
    uint32_t player;
    uint32_t sent;  /* the count the client shows; 0 is none */
    uint32_t count; /* this frame's count */
} mineLabel_t;

static mineLabel_t mine_labels[MINE_LABEL_SLOTS];
static uint32_t mine_workers_clients; /* bit per game.clients index: the player has the option on. A preference, never
                                       * saved: the client sends it again before each begin */

_Static_assert(MAX_CLIENTS <= 32, "mine_workers_clients holds one bit per client");

/* "userinfo cl_mine_workers <0|1>" (G_UserinfoCommand): the next frame sends the player's labels or takes them away. */
void G_SetMineWorkers(edict_t *ent, bool on) {
    uint32_t const bit = 1u << (uint32_t)(ent->client - game.clients);
    mine_workers_clients = on ? mine_workers_clients | bit : mine_workers_clients & ~bit;
}

/* The slot of a mine and player, made when it is new; NULL, logged once, when every slot is taken. */
static mineLabel_t *MineLabel_Find(edict_t *mine, uint32_t player) {
    static bool warned;
    mineLabel_t *free = NULL;
    FOR_LOOP(i, MINE_LABEL_SLOTS) {
        mineLabel_t *l = &mine_labels[i];
        if (l->mine == mine && l->spawn == mine->spawn_time && l->player == player) return l;
        if (!l->mine && !free) free = l;
    }
    if (free) *free = (mineLabel_t){ .mine = mine, .spawn = mine->spawn_time, .player = player };
    else if (!warned) fprintf(stderr, "Gold Mine Workers: more than %d mines with workers; the rest show none\n",
                              MINE_LABEL_SLOTS), warned = true;
    return free;
}

/* A label to its player's client: the count above the mine, or its removal. */
static void MineLabel_Send(mineLabel_t const *l) {
    texttag_t tag = { .has_text = true, .has_position = true, .permanent = true, .unit = l->mine,
                      .height = MINE_LABEL_HEIGHT, .height_offset = MINE_LABEL_OFFSET, .color = COLOR32_WHITE };
    snprintf(tag.text, sizeof(tag.text), "%u", (unsigned)l->count);
    G_SendTextTag(&tag, MAX_TEXTTAGS + (int32_t)(l - mine_labels), 1u << l->player, l->count == 0);
}

/* Every frame: count the workers of each player who has the option on, per mine, and tell that player what changed. A
 * player who turns it off counts none, so the labels it has are taken away, and so are one's in a cutscene, which hides
 * the rest of the interface: on from the start, they stood over every mine its camera passed. */
void G_UpdateMineWorkerLabels(void) {
    uint32_t players = 0;
    FOR_LOOP(i, MIN((uint32_t)game.max_clients, (uint32_t)MAX_CLIENTS)) {
        player_t const *ps = &game.clients[i].ps;
        if ((mine_workers_clients & (1u << i)) && ps->client_ui_state == CLIENT_UI_GAME && ps->number < 32)
            players |= 1u << ps->number;
    }
    FOR_LOOP(i, MINE_LABEL_SLOTS) mine_labels[i].count = 0;
    FOR_LOOP(i, globals.num_edicts) {
        edict_t *worker = g_edicts + i, *mine;
        mineLabel_t *l;
        if (!worker->inuse || worker->s.player >= 32 || !(players & (1u << worker->s.player)) ||
            !(mine = S_GoldMineOfWorker(worker)))
            continue;
        if ((l = MineLabel_Find(mine, worker->s.player))) l->count++;
    }
    FOR_LOOP(i, MINE_LABEL_SLOTS) {
        mineLabel_t *l = &mine_labels[i];
        if (l->mine && l->count != l->sent) MineLabel_Send(l), l->sent = l->count;
        if (!l->count) l->mine = NULL; /* nothing on it and the client shows nothing: the slot is free */
    }
}

/* At a client's begin (a new map, a load, a LAN rejoin): its labels are gone, so every label is sent again. */
void G_ResendMineWorkerLabels(void) {
    FOR_LOOP(i, MINE_LABEL_SLOTS) mine_labels[i].sent = 0;
}
