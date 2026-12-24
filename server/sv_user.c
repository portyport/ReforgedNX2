#include "server.h"
#include <stdlib.h>

/* The map player a client plays: its lobby player, or player 0 for a client without one (a game started by `map`). */
uint32_t SV_ClientPlayerNumber(client_t const *cl) { return cl->playernum < MAX_PLAYERS ? cl->playernum : 0; }

/* The game owns the mapping between lobby player numbers and client entities. */
static edict_t *SV_ClientEdict(client_t *cl) {
    return ge->ClientEntity(SV_ClientPlayerNumber(cl));
}

/* Continuation indexes come from the peer; reject malformed requests before indexing server tables. */
static int SV_SignonStart(int argc, cstring_t *argv, uint32_t count) {
    if (argc == 1) return 0;
    char *end;
    long start = argc == 2 ? strtol(argv[1], &end, 10) : -1;
    if (start < 0 || start > count || !argv[1][0] || *end) {
        fprintf(stderr, "SV_SignonStart: invalid %s continuation\n", argv[0]);
        return -1;
    }
    return (int)start;
}

/* A page of the signon ends with what the client asks for next, and goes out until it arrives: a page or a request sent
 * once and lost ended the exchange, and the guest stayed on the loading screen for good (#2997). */
static void SV_SendSignonPage(client_t *cl, cstring_t next) {
    MSG_WriteByte(&cl->netchan.message, svc_mirror);
    MSG_WriteString(&cl->netchan.message, next);
    Netchan_MessageToReliable(&cl->netchan);
    Netchan_Transmit(NS_SERVER, &cl->netchan);
}

/* Q2-style request pacing bounds UDP packets and avoids flooding the receiver during registration. */
void SV_Configstrings_f(client_t *cl, int argc, cstring_t *argv) {
    int start = SV_SignonStart(argc, argv, MAX_CONFIGSTRINGS);
    uint32_t limit = SV_SignonLimit(&cl->netchan);
    if (cl->state != cs_connected || start < 0) return;
    if (!cl->edict) cl->edict = SV_ClientEdict(cl);
    for (; start < MAX_CONFIGSTRINGS; start++) {
        if (!*sv.configstrings[start]) continue;
        /* The engine buffer is much larger than a UDP datagram; reserve room for the next request too. */
        if (cl->netchan.message.cursize + SV_ConfigStringWireSize(start) + 32 > limit) break;
        SV_WriteConfigString(&cl->netchan.message, start);
    }
    char next[32];
    if (start == MAX_CONFIGSTRINGS) strlcpy(next, "baselines", sizeof(next));
    else snprintf(next, sizeof(next), "configstrings %d", start);
    SV_SendSignonPage(cl, next);
}

#define BZ_BASELINE_MAX_BYTES 128 // bytes; worst-case svc_spawnbaseline (1) + header (6) + entityStateFields (<= 98); replaces 512 so signon pages pack densely

/* Baselines share the configstring continuation contract, so begin cannot overtake later entity pages. */
void SV_Baselines_f(client_t *cl, int argc, cstring_t *argv) {
    entityState_t empty = { 0 }, base;
    int start = SV_SignonStart(argc, argv, ge->num_edicts);
    uint32_t limit = SV_SignonLimit(&cl->netchan);
    if (cl->state != cs_connected || start < 0) return;
    if (!sv.baselines) {
        fprintf(stderr, "SV_Baselines_f: missing map baselines\n");
        SV_DropClient(cl);
        return;
    }
    for (; start < ge->num_edicts; start++) {
        edict_t *ent = EDICT_NUM(start);
        if (ent->svflags & SVF_NOCLIENT) continue;
        if (cl->netchan.message.cursize + BZ_BASELINE_MAX_BYTES + 32 > limit) break;
        /* An edict spawned after SV_CreateBaseline has a zeroed baseline whose number is 0. Sending it as-is
         * addressed every late entity's empty baseline to entity 0 and wiped that entity's real baseline on
         * the client, so address each baseline by its own slot. */
        base = sv.baselines[start];
        base.number = start;
        MSG_WriteByte(&cl->netchan.message, svc_spawnbaseline);
        MSG_WriteDeltaEntity(&cl->netchan.message, &empty, &base, true);
    }
    char next[32];
    if (start == ge->num_edicts) strlcpy(next, "precache", sizeof(next));
    else snprintf(next, sizeof(next), "baselines %d", start);
    SV_SendSignonPage(cl, next);
}

/* The lowest view number no other connection of this player holds. View 0 is the host's machine's, kept free while that
 * still loads: the game leaves to it what is the host's alone, the player's name and the end of a scene. The first
 * machine to begin took it, so a guest that had loaded sooner went by the host's name and could skip the host's scene.
 * On a player the host does not play, the first machine to begin is view 0. */
static uint32_t SV_FreeView(client_t const *cl) {
    uint32_t used = 0;
    FOR_LOOP(i, svs.num_clients) {
        client_t const *other = &svs.clients[i];
        if (other == cl || other->playernum != cl->playernum) continue;
        if (other->state == cs_connected && other->netchan.remote_address.type == NA_LOOPBACK) used |= 1;
        if (other->state == cs_spawned && other->view < 32) used |= 1u << other->view;
    }
    uint32_t view = 0;
    while (used & (1u << view)) view++;
    return view;
}

void SV_Begin_f(client_t *cl, int argc, cstring_t *argv) {
    uint32_t playernum;

    (void)argc;
    (void)argv;

    if (!cl->edict) {
        playernum = SV_ClientPlayerNumber(cl);
        cl->edict = SV_ClientEdict(cl);
        fprintf(stderr,
                "SV_Begin_f: assigned missing edict for client=%ld player=%u\n",
                (long)(cl - svs.clients),
                (unsigned)playernum);
    }
    cl->state = cs_spawned;
    cl->lastframe = (uint32_t)-1;
    cl->loading_percent = 100;
    cl->view = SV_FreeView(cl);
    SV_DelayBegin(cl); /* before ClientBegin, whose HUD a delayed observer gets late too */
    sv.defer_unicast = true;
    SV_ClientView(cl, CLIENT_VIEW_ENTER); /* a shared seat's second machine begins in a view of its own */
    ge->ClientBegin(cl->edict);
    SV_ClientView(cl, CLIENT_VIEW_EXIT);
    sv.defer_unicast = false;
    SV_RejoinBegin(cl);
    SV_PublishLoadingProgress();
    SV_StartBurst(cl);
    if (cl->netchan.message.cursize || cl->start_burst) Netchan_Transmit(NS_SERVER, &cl->netchan);
}

/* "loading <percent>": the client's map loading progress, shown on every player's loading screen. */
static void SV_Loading_f(client_t *cl, int argc, cstring_t *argv) {
    int const percent = argc > 1 ? atoi(argv[1]) : 0;
    if (cl->state != cs_connected || percent < 0 || percent > 100 || (uint32_t)percent == cl->loading_percent) return;
    cl->loading_percent = (uint32_t)percent;
    SV_PublishLoadingProgress();
}

/* Every loading player's progress in one configstring, "player:percent" pairs; a loaded player is at 100. */
void SV_PublishLoadingProgress(void) {
    char text[MAX_PLAYERS * 8] = "";
    size_t used = 0;
    if (sv.state != ss_game || sv.loading_released) return;
    FOR_LOOP(i, svs.num_clients) {
        client_t *client = &svs.clients[i];
        if ((client->state != cs_connected && client->state != cs_spawned) || used >= sizeof(text)) continue;
        used += (size_t)snprintf(text + used, sizeof(text) - used, "%s%u:%u", used ? " " : "",
                                 (unsigned)SV_ClientPlayerNumber(client),
                                 (unsigned)(client->state == cs_spawned ? 100 : client->loading_percent));
    }
    if (strcmp(sv.configstrings[CS_LOADING_PROGRESS], text))
        SV_SetConfigString(CS_LOADING_PROGRESS, text, (uint32_t)strlen(text) + 1);
}

/* The client could not decode a snapshot because it does not hold its delta base (Q2 sends -1 as its last frame).
 * Send the next snapshot in full; the frames sent before this request may have been discarded too. */
static void SV_NoDelta_f(client_t *cl, int argc, cstring_t *argv) {
    (void)argc;
    (void)argv;
    SV_ResetDeltaBase(cl);
}

void SV_PlayerInfo_f(client_t *cl, int argc, cstring_t *argv) {
    (void)argc;
    (void)argv;

    /* Assign the client's game edict (Quake 2/3 pattern) */
    cl->edict = SV_ClientEdict(cl);
}

/* "new [position]": the loading screen, then the configstrings. Over UDP it goes a page per request, as the rest of the
 * signon does, and the client asks for the next one with the position it was given; a link that loses nothing gets it
 * whole, without a round trip per page. */
void SV_New_f(client_t *cl, int argc, cstring_t *argv) {
    char next[32] = "configstrings";
    uint32_t const end = SV_LoadingEnd();
    int const start = SV_SignonStart(argc, argv, end);

    if (sv.state == ss_lobby) {
        SV_LobbyWriteSetup(cl);
        Netchan_Transmit(NS_SERVER, &cl->netchan);
        return;
    }
    if (start < 0) return;
    if (Netchan_IsSequenced(&cl->netchan)) {
        uint32_t const at = SV_WriteLoadingPage(cl, (uint32_t)start);
        if (at < end) snprintf(next, sizeof(next), "new %u", (unsigned)at);
    } else
        SV_SendLoadingScreen(cl);
    SV_SendSignonPage(cl, next);
}

static uint32_t SV_ClientIndex(client_t *client) {
    if (!client || client < svs.clients || client >= svs.clients + MAX_CLIENTS) {
        return 0;
    }
    return (uint32_t)(client - svs.clients);
}

static void SV_LobbySayClient_f(client_t *cl, int argc, cstring_t *argv) {
    char text[256];
    size_t used = 0;

    if (argc < 2 || !argv) {
        return;
    }
    text[0] = '\0';
    for (int i = 1; i < argc; i++) {
        cstring_t value = argv[i] ? argv[i] : "";
        size_t len = strlen(value);

        if (used && used + 1 < sizeof(text)) {
            text[used++] = ' ';
            text[used] = '\0';
        }
        if (len >= sizeof(text) - used) {
            len = sizeof(text) - used - 1;
        }
        memcpy(text + used, value, len);
        used += len;
        text[used] = '\0';
    }
    SV_LobbyBroadcastChatFrom(SV_ClientIndex(cl), cl->name, text);
}

/* Quake 2 SV_Disconnect_f: the client announces it is leaving. This used to fall through to the game as an
 * unknown ClientCommand, so the slot stayed spawned and the game never learned the player was gone. */
void SV_Disconnect_f(client_t *cl, int argc, cstring_t *argv) {
    (void)argc; (void)argv;
    SV_DropClient(cl);
}

typedef struct {
    cstring_t name;
    void (*func)(client_t *client, int argc, cstring_t *argv);
    bool in_game; /* only while a map runs: the command gives the client its player's entity or uses it */
} ucmd_t;

ucmd_t ucmds[] = {
    { "new", SV_New_f },
    { "configstrings", SV_Configstrings_f, true },
    { "baselines", SV_Baselines_f, true },
    { "playerinfo", SV_PlayerInfo_f, true },
    { "begin", SV_Begin_f, true },
    { "nodelta", SV_NoDelta_f },
    { "disconnect", SV_Disconnect_f },
    { "lobby_say", SV_LobbySayClient_f },
    { "lobby_pick", SV_LobbyPickClient_f },
    { "lobby_seat", SV_LobbySeatClient_f },
    { "mapready", SV_MapReady_f },
    { "mapprogress", SV_MapProgress_f },
    { "saveready", SV_SaveReady_f },
    { "loading", SV_Loading_f },
    { NULL }
};

void SV_ExecuteUserCommand(sizeBuf_t *msg, client_t *client) {
    typedef char cmdarg_t[TOKEN_LEN];
    static cmdarg_t args[MAX_CMDARGS];
    static cstring_t argv[MAX_CMDARGS];
    uint32_t argc = 0;
    char command[2048];
    uint32_t remaining;
    uint8_t const *start, *end;
    parser_t p = { 0 };
    if (msg->readcount > msg->cursize) return;
    remaining = msg->cursize - msg->readcount;
    start = msg->data + msg->readcount;
    end = memchr(start, 0, remaining);
    if (!end) {
        msg->readcount = msg->cursize;
        return;
    }
    size_t const length = (size_t)(end - start);
    msg->readcount += (uint32_t)length + 1;
    if (length >= sizeof(command)) return;
    memcpy(command, start, length);
    command[length] = '\0';
    /* Preserve raw say/say_all chat payloads verbatim: ParserGetToken stripped quotes, collapsed spaces, and ate
     * "//" comments, mangling map chat commands and exact-match triggers (#2760). */
    size_t raw_cmd = !strncmp(command, "say ", 4) ? 3 : !strncmp(command, "say_all ", 8) ? 7 : 0;
    if (raw_cmd) {
        size_t const tail_len = length - raw_cmd - 1;
        if (tail_len >= sizeof(args[1])) return;
        memcpy(args[0], command, raw_cmd);
        args[0][raw_cmd] = '\0';
        argv[0] = args[0];
        argc = 1;
        if (tail_len) {
            memcpy(args[1], command + raw_cmd + 1, tail_len + 1);
            argv[1] = args[1];
            argc = 2;
        }
    } else {
        p.tok = p.token;
        p.str = command;
        for (cstring_t tok = ParserGetToken(&p); tok && argc < MAX_CMDARGS; tok = ParserGetToken(&p)) {
            strlcpy(args[argc], tok, sizeof(args[argc]));
            argv[argc] = args[argc];
            argc++;
        }
        if (p.error || argc == 0) {
            return;
        }
    }
    for (ucmd_t *u = ucmds; u->name; u++) {
        if (!strcmp(argv[0], u->name)) {
            /* A lobby has no map yet: a guest's "begin" there made the game run a script it had not loaded. Without an
             * entity, which only these commands give, nothing else a client sends reaches the game either. */
            if (!u->in_game || sv.state == ss_game) u->func(client, (int)argc, argv);
            else fprintf(stderr, "SV_ExecuteUserCommand: %s from %s ignored, no map is running\n", u->name, client->name);
            return;
        }
    }
    /* Map restart can leave a stringcmd queued before playerinfo assigns the edict. */
    if (!client->edict) return;
    /* The player's preferences come before "begin", in one message with it, and are the view's that begin will give this
     * connection. It had none yet, so a co-op guest's went to view 0, the host's. */
    if (client->state != cs_spawned) client->view = SV_FreeView(client);
    SV_ClientView(client, CLIENT_VIEW_ENTER); /* a select or an order acts in this machine's selection */
    sv.command_client = client;
    ge->ClientCommand(client->edict, argc, argv);
    sv.command_client = NULL;
    SV_ClientView(client, CLIENT_VIEW_EXIT);
}
