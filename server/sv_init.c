#include "server.h"
#include "common/online.h"
#ifdef BZ_TESTS
#include "shared/test.h"
#include "client/client.h"
#include "client/cl_control_groups.h"
#endif

static bool SV_EnsureServerPort(void) {
    NET_ConfigSource(NS_SERVER, true);
    if (!NET_IsConfigured(NS_SERVER)) {
        fprintf(stderr, "SV_EnsureServerPort: failed to bind UDP server port\n");
        return false;
    }
    return true;
}

static cstring_t sv_save_path; /* the save being loaded while SV_Map starts its map */

/* The game says which edition's data the map reads (one storage holds both), before anything reads it. */
static void SV_SelectEdition(cstring_t map, cstring_t save_path) {
    int const edition = ge && ge->MapEdition ? ge->MapEdition(map, save_path) : -1;
    if (edition >= 0) Cvar_Set("fs_expansion", edition ? "1" : "0");
}

/* Publish server invariants that clients need before interpreting the game snapshot. */
static void SV_SetMapConfigStrings(void) {
    char maxclients[16], checksum[16];

    snprintf(maxclients, sizeof(maxclients), "%d", ge->max_clients);
    SV_SetConfigString(CS_MAXCLIENTS, maxclients, (uint32_t)(strlen(maxclients) + 1));
    snprintf(checksum, sizeof(checksum), "%u", (unsigned)CM_GetMapChecksum());
    SV_SetConfigString(CS_MAPCHECKSUM, checksum, (uint32_t)(strlen(checksum) + 1));
}

#ifndef TOOL_COMMON_NO_MPQ
static bool SV_SavePath(cstring_t name, PATHSTR path) {
    if (!name || !name[0] || strchr(name, '/') || strchr(name, '\\')) {
        fprintf(stderr, "save: invalid save name\n");
        return false;
    }
    path[0] = '\0';
    FS_SavePath(name, path, sizeof(PATHSTR));
    return path[0] != '\0';
}

bool SV_GetSaveMap(cstring_t name, string_t map, uint32_t map_size) {
    PATHSTR path;
    if (!SV_SavePath(name, path)) return false;
    if (!ge) SV_InitGameProgs();
    if (!ge || !ge->GetSaveMap || !ge->GetSaveMap(path, map, map_size)) {
        fprintf(stderr, "load: save %s has no readable map identity\n", name ? name : "");
        return false;
    }
    return true;
}

static bool SV_NotifyCheckpoint(gameCheckpointPhase_t phase, cstring_t name) {
    return !ge->Checkpoint || ge->Checkpoint(phase, name);
}

/* A multiplayer game's save goes to the multiplayer saves' folder and is the game alone: the local control groups and
 * the campaign zone storage a single-player save keeps beside it belong to one player's machine. */
void SV_SaveNamed(cstring_t requested_name, bool multiplayer) {
    PATHSTR path, name;

    if (sv.state != ss_game || !requested_name || strlcpy(name, requested_name, sizeof(name)) >= sizeof(name) ||
        !SV_SavePath(name, path)) return;
    if (multiplayer) FS_MultiplayerSavePath(name, path, sizeof(path));
    if (!path[0] || !ge || !ge->SaveGame ||
        !SV_NotifyCheckpoint(GAME_CHECKPOINT_BEFORE_SAVE, name) ||
        !ge->SaveGame(path))
        fprintf(stderr, "save: failed to write %s\n", path);
    else {
        if (!multiplayer) Com_CommitLocalCheckpoint(name);
        if (!multiplayer && !FS_BindScriptSaveScope(name))
            fprintf(stderr, "save: saved game but could not bind campaign zone storage\n");
        SV_NotifyCheckpoint(GAME_CHECKPOINT_SAVE_COMMITTED, name);
    }
}

static void SV_SaveGame_f(void) {
    if (Cmd_Argc() != 2) { fprintf(stderr, "usage: save <name>\n"); return; }
    SV_SaveNamed(Cmd_Argv(1), false);
}

#ifdef BZ_TESTS
static char sv_named_save_steps[8];
static bool sv_named_save_fail;
static bool sv_named_save_veto;

static bool SV_TestNamedSaveCheckpoint(gameCheckpointPhase_t phase, cstring_t name) {
    (void)name;
    switch (phase) {
        case GAME_CHECKPOINT_BEFORE_SAVE:
            strlcat(sv_named_save_steps, "B", sizeof(sv_named_save_steps));
            return !sv_named_save_veto;
        case GAME_CHECKPOINT_SAVE_COMMITTED:
            strlcat(sv_named_save_steps, "A", sizeof(sv_named_save_steps));
            return true;
        default:
            strlcat(sv_named_save_steps, "?", sizeof(sv_named_save_steps));
            return false;
    }
}

static bool SV_TestNamedSaveWrite(cstring_t path) {
    strlcat(sv_named_save_steps, "W", sizeof(sv_named_save_steps));
    if (sv_named_save_fail) return false;
    FILE *file = fopen(path, "wb");
    if (!file) return false;
    return fclose(file) == 0;
}

TEST(server_session, named_save_vetoes_or_commits_without_presentation) {
    struct game_export api = {
        .SaveGame = SV_TestNamedSaveWrite,
        .Checkpoint = SV_TestNamedSaveCheckpoint,
    };
    struct game_export *old_game = ge;
    serverState_t const old_state = sv.state;
    int const dedicated = Cvar_Integer("dedicated", 0);
    PATHSTR temp, name;
    strlcpy(temp, Test_TempPath(""), sizeof(temp));
    size_t len = strlen(temp);
    if (len && temp[len - 1] == '/') temp[len - 1] = '\0';
    cstring_t leaf = strrchr(temp, '/');
    sessionRequest_t request;
    snprintf(name, sizeof(name), "abi-named-save-%.100s", leaf ? leaf + 1 : temp);
    ge = &api;
    sv.state = ss_game;
    Cvar_Set("dedicated", "0");
    SV_ClearSessionRequests();

    sv_named_save_veto = true;
    sv_named_save_fail = false;
    sv_named_save_steps[0] = '\0';
    SV_RequestSession(SESSION_SAVE_NAMED, name);
    T_STREQ(sv_named_save_steps, "B");
    T_ASSERT(!SV_TakeSessionPresentation(&request));

    sv_named_save_veto = false;
    sv_named_save_fail = true;
    sv_named_save_steps[0] = '\0';
    SV_RequestSession(SESSION_SAVE_NAMED, name);
    T_STREQ(sv_named_save_steps, "BW");
    T_ASSERT(!SV_TakeSessionPresentation(&request));

    sv_named_save_fail = false;
    sv_named_save_steps[0] = '\0';
    SV_RequestSession(SESSION_SAVE_NAMED, name);
    T_STREQ(sv_named_save_steps, "BWA");
    T_ASSERT(!SV_TakeSessionPresentation(&request));
    T_ASSERT(FS_DeleteSave(name));

    Cvar_Set("dedicated", "1");
    sv_named_save_steps[0] = '\0';
    SV_RequestSession(SESSION_SAVE_NAMED, name);
    T_STREQ(sv_named_save_steps, "BWA");
    T_ASSERT(!SV_TakeSessionPresentation(&request));
    T_ASSERT(FS_DeleteSave(name));

    Cvar_Set("dedicated", dedicated ? "1" : "0");
    ge = old_game;
    sv.state = old_state;
}

/* A multiplayer game's save lands in the multiplayer saves' folder, which the single-player list never shows. */
static void SV_TestCountSave(cstring_t name, void *context) { *(uint32_t *)context += !strcmp(name, "mp-folder-save"); }
static bool SV_TestFileExists(cstring_t path) {
    FILE *file = fopen(path, "rb");
    return file && fclose(file) == 0;
}
TEST(server_session, multiplayer_save_writes_its_own_folder) {
    struct game_export api = { .SaveGame = SV_TestNamedSaveWrite, .Checkpoint = SV_TestNamedSaveCheckpoint };
    struct game_export *old_game = ge;
    serverState_t const old_state = sv.state;
    PATHSTR single, multi;
    uint32_t in_single = 0, in_multi = 0;
    ge = &api;
    sv.state = ss_game;
    sv_named_save_veto = sv_named_save_fail = false;
    sv_named_save_steps[0] = '\0';
    SV_RequestSession(SESSION_SAVE_MULTIPLAYER, "mp-folder-save");
    T_STREQ(sv_named_save_steps, "BWA");
    FS_SavePath("mp-folder-save", single, sizeof(single));
    FS_MultiplayerSavePath("mp-folder-save", multi, sizeof(multi));
    T_ASSERT(strstr(multi, "/multiplayer/mp-folder-save.sav") != NULL);
    T_ASSERT(SV_TestFileExists(multi) && !SV_TestFileExists(single));
    FS_VisitSaveNames(SV_TestCountSave, &in_single);
    FS_VisitMultiplayerSaveNames(SV_TestCountSave, &in_multi);
    T_EQ(in_single, 0u);
    T_EQ(in_multi, 1u);
    T_ASSERT(remove(multi) == 0);
    ge = old_game;
    sv.state = old_state;
}
/* A console load clears the live groups before reloading this sidecar.
 * Exercise that sequence without starting a second world inside this fixture. */
static void SV_TestReloadGroups_f(void) {
    CL_ControlGroupsReset();
    CL_ControlGroupsLoad(Cmd_Argv(1));
}

TEST(server_session, committed_control_groups_are_visible_to_the_next_command) {
    cstring_t const slot = "sidecar-checkpoint";
    struct game_export api = { .SaveGame = SV_TestNamedSaveWrite };
    struct game_export *old_game = ge;
    serverState_t const old_state = sv.state;
    int const dedicated = Cvar_Integer("dedicated", 0);
    PATHSTR old_home;
    uint8_t old_groups[sizeof(cl.groups)];
    uint32_t const last = cl.group_last, last_ms = cl.group_last_ms;
    strlcpy(old_home, FS_HomePath(), sizeof(old_home));
    memcpy(old_groups, cl.groups, sizeof(old_groups));
    FS_SetHomeDirectory(Test_TempPath("sidecar-home"));
    ge = &api;
    sv.state = ss_game;
    sv_named_save_fail = false;
    Cvar_Set("dedicated", "0");
    CL_ControlGroupsReset();
    cl.groups[2].num_selected = 1;
    cl.groups[2].entity_nums[0] = 7;
    SV_ClearSessionRequests();

    Cmd_AddCommand("test_reload_groups", SV_TestReloadGroups_f);
    Cbuf_AddText("save sidecar-checkpoint; test_reload_groups sidecar-checkpoint\n");
    Cbuf_Execute();
    Cmd_RemoveCommand("test_reload_groups");
    T_EQ(cl.groups[2].num_selected, 1);
    T_EQ(cl.groups[2].entity_nums[0], 7);

    /* A full cinematic queue cannot discard a committed group snapshot. */
    FOR_LOOP(i, 16) SV_RequestSession(SESSION_MOVIE, "test-movie");
    cl.groups[2].num_selected = 1;
    cl.groups[2].entity_nums[0] = 19;
    SV_RequestSession(SESSION_SAVE_NAMED, slot);
    CL_ControlGroupsLoad(slot);
    T_EQ(cl.groups[2].num_selected, 1);
    T_EQ(cl.groups[2].entity_nums[0], 19);

    sv_named_save_fail = true;
    cl.groups[2].entity_nums[0] = 23;
    SV_RequestSession(SESSION_SAVE_NAMED, slot);
    CL_ControlGroupsLoad(slot);
    T_EQ(cl.groups[2].num_selected, 1);
    T_EQ(cl.groups[2].entity_nums[0], 19);
    sv_named_save_fail = false;

    Cvar_Set("dedicated", "1");
    cl.groups[2].entity_nums[0] = 23;
    SV_RequestSession(SESSION_SAVE_NAMED, slot);
    CL_ControlGroupsLoad(slot);
    T_EQ(cl.groups[2].num_selected, 1);
    T_EQ(cl.groups[2].entity_nums[0], 19);

    SV_ClearSessionRequests();
    FS_DeleteSave(slot);
    if (old_home[0]) FS_SetHomeDirectory(old_home);
    Cvar_Set("dedicated", dedicated ? "1" : "0");
    ge = old_game;
    sv.state = old_state;
    memcpy(cl.groups, old_groups, sizeof(old_groups));
    cl.group_last = last;
    cl.group_last_ms = last_ms;
}
#endif

/* Script saves are authorized by the engine-owned sandbox, not the ordinary
 * basename-only user save namespace. Revalidate at execution, after the JASS
 * callback and possible queued cinematic have returned. */
static bool SV_ScriptSavePath(cstring_t name, PATHSTR path) {
    return FS_ScriptSaveExists(name) && FS_ScriptSavePath(name, path, sizeof(PATHSTR));
}

bool SV_GetScriptSaveMap(cstring_t name, string_t map, uint32_t map_size) {
    PATHSTR path;
    if (!SV_ScriptSavePath(name, path)) return false;
    if (!ge) SV_InitGameProgs();
    if (!ge || !ge->GetSaveMap || !ge->GetSaveMap(path, map, map_size)) {
        fprintf(stderr, "script load: saved zone has no valid map identity\n");
        return false;
    }
    return true;
}

static bool SV_RestoreSaveFile(cstring_t path, cstring_t name, cstring_t map, gameCheckpointPhase_t phase) {
    if (!path || !map || !*map) return false;
    /* Q2 SpawnEntities then SV_CheckForSavegame: ClearWorld + ReadLevel before
     * reconnect/begin. JASS main() must run during SV_Map before ReadGame. */
    sv_save_path = path;
    SV_Map(map);
    bool const read = sv.state == ss_game && ge && ge->LoadGame && ge->LoadGame(path);
    if (!read && sv.state == ss_game) {
        fprintf(stderr, "load: failed to read %s; restoring map baseline\n", path);
        SV_Map(map);
    }
    sv_save_path = NULL;
    if (!read) return false;
    /* Keep named restores distinct from scripted zone restores: the latter
     * must not replace live campaign zone storage with a slot's backup. */
    SV_NotifyCheckpoint(phase, name);
    return true;
}

bool SV_LoadGame(cstring_t name, cstring_t map) {
    PATHSTR path;
    Com_ServerWorkerJoin(); /* main-thread callers wait for a running server frame (common/main.c) */
    if (!name || !SV_SavePath(name, path)) return false;
    return SV_RestoreSaveFile(path, name, map, GAME_CHECKPOINT_USER_RESTORED);
}

/* A LAN lobby made from a multiplayer save starts it: the save's map with the lobby's players, then the save. A saved
 * player's row nobody took (still Open) leaves at the first frame, as 1.29.2's "has left the game.". */
bool SV_LoadMultiplayerGame(cstring_t name, cstring_t map) {
    PATHSTR path;
    uint32_t const gone = SV_LobbyLoadGone(); /* before SV_Map seats the lobby's players */
    Com_ServerWorkerJoin(); /* main-thread callers wait for a running server frame (common/main.c) */
    FS_MultiplayerSavePath(name, path, sizeof(path));
    if (!path[0] || !SV_RestoreSaveFile(path, name, map, GAME_CHECKPOINT_USER_RESTORED)) return false;
    sv.load_gone = gone;
    return true;
}

bool SV_LoadScriptGame(cstring_t name, cstring_t map) {
    PATHSTR path, actual_map;
    if (!SV_ScriptSavePath(name, path) ||
        !SV_GetScriptSaveMap(name, actual_map, sizeof(actual_map)) ||
        strcmp(actual_map, map)) return false;
    return SV_RestoreSaveFile(path, name, map, GAME_CHECKPOINT_SCRIPT_RESTORED);
}
#endif

void SV_CreateBaseline(void) {
    sv.baselines = MemAlloc(sizeof(entityState_t) * ge->max_edicts);
    memset(sv.baselines, 0, sizeof(entityState_t) * ge->max_edicts);
    FOR_LOOP(entnum, ge->num_edicts) {
        edict_t *svent = EDICT_NUM(entnum);
        /* Entities hidden from signon are not sent in baseline pages. Keep
         * their server baseline empty too, so a later snapshot add is encoded
         * against the empty baseline the client actually has.
         * Fix (#2211, docs/architecture/fog-leaks.md): every client got every entity's baseline at signon and on a
         * rejoin, so the origin, model and owner of each unit and item at map load, seen by its player or not. Only
         * static scenery, which each client draws from the map's own files anyway, keeps one; the rest come in their
         * first snapshot against a null state, which costs a few bytes per unit. */
        if (!(svent->svflags & SVF_NOCLIENT) && (svent->svflags & SVF_STATIC_SCENERY)) {
            sv.baselines[entnum] = svent->s;
        }
        svent->s.number = entnum;
    }
}

static void SV_InitMulticast(void) {
    if (sv.multicast.maxsize == 0) {
        SZ_Init(&sv.multicast, sv.multicast_buf, MAX_MSGLEN);
    }
}

/* Remove released tail slots so num_clients remains the high-water bound for active and zombie slots. */
static void SV_TrimClientSlots(void) {
    while (svs.num_clients && svs.clients[svs.num_clients - 1].state == cs_free)
        svs.num_clients--;
}

/* Reclaim disconnected slots after Quake 2's short stale-packet grace period. */
void SV_ReapZombieClients(void) {
    FOR_LOOP(i, svs.num_clients) {
        client_t *cl = &svs.clients[i];
        if (cl->state >= cs_connected && Online_ConnectionLost(NS_SERVER, &cl->netchan.remote_address)) {
            fprintf(stderr, "SV_ReapZombieClients: Internet peer %u departed\n", i);
            SV_DropClient(cl);
        }
        if (cl->state != cs_zombie || svs.realtime - cl->drop_time < BZ_CLIENT_ZOMBIE_MSEC)
            continue;
        memset(cl, 0, sizeof(*cl));
    }
    SV_TrimClientSlots();
}

/* Reuse free holes before extending the client array's high-water bound. */
client_t *SV_AllocClientSlot(uint32_t *clientnum) {
    uint32_t limit = MIN(ge->max_clients, MAX_CLIENTS);
    SV_ReapZombieClients();
    FOR_LOOP(i, svs.num_clients) {
        if (svs.clients[i].state == cs_free) {
            *clientnum = i;
            return &svs.clients[i];
        }
    }
    if (svs.num_clients >= limit)
        return NULL;
    *clientnum = svs.num_clients++;
    return &svs.clients[*clientnum];
}

/* The server is done with this client and tells it so. Nothing can ask for it again, so over UDP it goes out several
 * times, as Quake 2's SV_FinalMessage and the client's own goodbye (CL_SendDisconnect) do: a guest that lost the only
 * one kept its last picture, black after the OK of its score screen, until it gave the host up 10 s later (#3240). A
 * client that has left ignores the copies. */
#define SV_UDP_DISCONNECT_COPIES 3 // packets; as many as the client's CL_UDP_DISCONNECT_COPIES
static void SV_SendDisconnect(client_t *cl) {
    uint32_t const copies = Netchan_IsSequenced(&cl->netchan) ? SV_UDP_DISCONNECT_COPIES : 1;
    FOR_LOOP(i, copies) {
        MSG_WriteByte(&cl->netchan.message, svc_disconnect);
        Netchan_Transmit(NS_SERVER, &cl->netchan);
    }
}

/* Quake 2 SV_DropClient: tell the game a spawned player left, tell the peer (unless notify is false), then keep a
 * remote address as a zombie briefly so stale datagrams are rejected. Loopback has no stale datagrams, and a lingering
 * zombie would push the next local connect off slot 0, so that slot is released at once. */
static void SV_DropClientNotify(client_t *cl, bool notify, bool leave) {
    uint32_t clientnum;
    if (!cl || cl < svs.clients || cl >= svs.clients + MAX_CLIENTS ||
        cl->state == cs_free || cl->state == cs_zombie)
        return;
    clientnum = (uint32_t)(cl - svs.clients); /* after the range check: the subtraction is undefined for a foreign pointer */
    /* A shared seat's player stays in the game while another of its connections plays it: the game, which knows one
     * client, would have its player leave (a campaign's defeat) when the second machine quit. */
    if (cl->state == cs_spawned && cl->edict && !SV_SeatShared(cl)) ge->ClientDisconnect(cl->edict);
    else if (cl->state == cs_spawned) SV_ClientView(cl, CLIENT_VIEW_GONE); /* its camera and selection go with it */
    if (leave) SV_RejoinLeave(cl);
    else SV_RejoinDrop(cl); /* before SV_LobbyRemoveClient forgets which player this was */
    SV_ReplayDropClient(cl); /* the replay keeps what the player saw, not the server's goodbye */
    SV_DelayStop(cl);
    SV_StorageTransferDrop(cl); /* a save it was fetching must not go to the next client at its index */
    if (notify) SV_SendDisconnect(cl);
    cl->state = cs_zombie;
    cl->drop_time = svs.realtime;
    cl->edict = NULL;
    SV_LobbyRemoveClient(clientnum);
    if (cl->netchan.remote_address.type == NA_LOOPBACK) {
        memset(cl, 0, sizeof(*cl));
        SV_TrimClientSlots();
    }
}

void SV_DropClient(client_t *cl) {
    SV_DropClientNotify(cl, true, false);
}

/* Voluntary per-player exit for a remote client; never drops the local loopback host client. */
void SV_LeaveClient(edict_t *ent) {
    if (!ent) return;
    if (sv.command_client && sv.command_client->state == cs_spawned && sv.command_client->edict == ent &&
        sv.command_client->netchan.remote_address.type != NA_LOOPBACK) {
        SV_DropClientNotify(sv.command_client, true, true);
        return;
    }
    FOR_LOOP(i, svs.num_clients) {
        client_t *cl = &svs.clients[i];
        if (cl->state == cs_spawned && cl->edict == ent && cl->netchan.remote_address.type != NA_LOOPBACK) {
            SV_DropClientNotify(cl, true, true);
            return;
        }
    }
}

static void SV_ClearLobbyClients(void) {
    FOR_LOOP(i, MAX_CLIENTS) {
        memset(&svs.clients[i], 0, sizeof(svs.clients[i]));
    }
    svs.num_clients = 0;
}

void SV_ClientConnect(void) {
    uint32_t clientnum;
    client_t *cl;

    SV_ReapZombieClients();
    // Reuse slot 0 if it already holds a loopback client (e.g. repeated SV_Map
    // calls without a full SV_Shutdown in between).
    if (svs.num_clients > 0 &&
        (svs.clients[0].state == cs_connected || svs.clients[0].state == cs_spawned) &&
        svs.clients[0].netchan.remote_address.type == NA_LOOPBACK) {
        netadr_t adr = { NA_LOOPBACK };
        svs.clients[0].lastframe = (uint32_t)-1;
        /* Refresh the local host's name in case the player edited their profile/LAN name before hosting a new lobby. */
        SV_UserinfoName(NULL, svs.clients[0].name, sizeof(svs.clients[0].name));
        SV_InitMulticast();
        SV_LobbyAssignClient(0, true);
        Netchan_OutOfBandPrint(NS_SERVER, adr, "client_connect %d", BZ_PROTOCOL_VERSION);
        SV_LobbyBroadcastSetup();
        return;
    }
    cl = SV_AllocClientSlot(&clientnum);
    if (!cl) {
        fprintf(stderr, "SV_ClientConnect: server full\n");
        return;
    }
    memset(cl, 0, sizeof(*cl));
    cl->state = cs_connected;
    cl->lastframe = (uint32_t)-1;
    SV_LobbyClientInit(cl, NULL);
    SV_InitMulticast();
    // Local client uses the in-process loopback path
    memset(&cl->netchan.remote_address, 0, sizeof(cl->netchan.remote_address));
    cl->netchan.remote_address.type = NA_LOOPBACK;
    SZ_Init(&cl->netchan.message, cl->netchan.message_buf, MAX_MSGLEN);
    netadr_t adr = { NA_LOOPBACK };
    fprintf(stderr, "SV_ClientConnect: connected local client over loopback\n");
    SV_LobbyAssignClient(clientnum, true);
    Netchan_OutOfBandPrint(NS_SERVER, adr, "client_connect %d", BZ_PROTOCOL_VERSION);
    SV_LobbyBroadcastSetup();
}

/* Find the client slot whose netchan address matches from.  For loopback
 * addresses, slot 0 (the local client) is always returned. */
client_t *SV_FindClientByAddr(netadr_t const *from) {
    SV_ReapZombieClients();
    FOR_LOOP(i, svs.num_clients) {
        client_t *cl = &svs.clients[i];
        if (cl->state == cs_free) continue;
        if (NET_CompareAdr(from, &cl->netchan.remote_address)) return cl;
    }
    return NULL;
}

/* A new remote client_t for a connect from `from`, before its lobby seat or map player is known (MAX_PLAYERS); NULL
 * when every connection is taken. */
client_t *SV_RemoteClient(netadr_t const *from, cstring_t userinfo, uint32_t attempt) {
    uint32_t clientnum;
    client_t *cl = SV_AllocClientSlot(&clientnum);
    if (!cl) return NULL;
    memset(cl, 0, sizeof(*cl));
    cl->state = cs_connected;
    cl->lastframe = (uint32_t)-1;
    cl->lastmessage = svs.realtime;
    cl->connect_attempt = attempt;
    SV_LobbyClientInit(cl, userinfo);
    cl->netchan.remote_address = *from;
    SZ_Init(&cl->netchan.message, cl->netchan.message_buf, MAX_MSGLEN);
    SV_InitMulticast();
    return cl;
}

void SV_ReplyConnect(client_t const *cl) {
    if (cl->connect_attempt)
        Netchan_OutOfBandPrint(NS_SERVER, cl->netchan.remote_address, "client_connect %d %u",
                              BZ_PROTOCOL_VERSION, cl->connect_attempt);
    else
        Netchan_OutOfBandPrint(NS_SERVER, cl->netchan.remote_address, "client_connect %d", BZ_PROTOCOL_VERSION);
}

/* A LAN or Internet player taking its slot back mid-game (sv_lan.c checks the claim). Its old connection, which the server may
 * not have noticed is dead yet, gives way, and the new client_t starts the ordinary signon (loading screen,
 * configstrings, baselines, begin) as that map player, with a fresh netchan and a full first snapshot. */
static void SV_RejoinConnect(netadr_t const *from, cstring_t userinfo, uint32_t attempt) {
    cstring_t reason = NULL;
    uint32_t const player = SV_RejoinFind(userinfo, &reason);
    uint32_t clientnum, old;
    client_t *cl;

    if (player >= MAX_PLAYERS) {
        SV_RejoinRefuse(from, attempt, reason);
        return;
    }
    cl = SV_FindClientByAddr(from);
    if (cl && cl->state >= cs_connected && cl->playernum == player && attempt && cl->connect_attempt == attempt) {
        if (!cl->netchan.incoming_sequence) SV_ReplyConnect(cl); /* a retry: the reply was lost */
        return;
    }
    /* The new game may listen on the old connection's very address and port: it must not get that connection's
     * svc_disconnect, which it would take for its own. */
    if ((old = svs.rejoin.players[player].client) < MAX_CLIENTS)
        SV_DropClientNotify(&svs.clients[old], !NET_CompareAdr(&svs.clients[old].netchan.remote_address, from), false);
    /* The old connection's zombie at this address would shadow the new slot in SV_FindClientByAddr. */
    while ((cl = SV_FindClientByAddr(from))) {
        SV_DropClientNotify(cl, false, false);
        memset(cl, 0, sizeof(*cl));
    }
    SV_TrimClientSlots();
    if (!(cl = SV_RemoteClient(from, userinfo, attempt))) {
        SV_RejoinRefuse(from, attempt, "The game has no free connection.");
        return;
    }
    clientnum = (uint32_t)(cl - svs.clients);
    cl->playernum = player;
    cl->lobby_slot = svs.rejoin.players[player].lobby_slot;
    SV_RejoinClaim(player, clientnum);
    fprintf(stderr, "SV_DirectConnect: %s rejoins as player %u from %s\n", cl->name, (unsigned)player, NET_AdrToString(from));
    SV_ReplyConnect(cl);
}

/* Register a new remote client that sent the first connection packet. */
void SV_DirectConnect(netadr_t const *from, cstring_t userinfo, uint32_t attempt) {
    client_t *existing;
    client_t *cl;
    uint32_t clientnum;

    if (!from) return;
    SV_ReapZombieClients();
    /* before the Internet admission rule below: a rejoin is the one connect a running Internet game takes */
    if (SV_RejoinRemote(from) && SV_RejoinRequested(userinfo)) {
        SV_RejoinConnect(from, userinfo, attempt);
        return;
    }
    /* A repeated request means the first reply was lost or a local map restart
     * pre-created this address. Re-send the idempotent handshake response so
     * the client cannot remain on the loading plaque waiting for `new`. */
    if ((existing = SV_FindClientByAddr(from))) {
        if (existing->state == cs_zombie) return;
        /* A retry belongs to the same session, even if it arrives after
         * signon or the lobby-to-game transition. */
        if (attempt && existing->connect_attempt == attempt) {
            if (!existing->netchan.incoming_sequence) SV_ReplyConnect(existing);
            return;
        }
        /* client_connect starts a new session on both ends: the client restarts its netchan when it reads the reply,
         * so the slot's must restart too, or each side drops the other's packets as stale. */
        Netchan_Reset(&existing->netchan);
        SV_ResetDeltaBase(existing);
        existing->lastmessage = svs.realtime;
        existing->connect_attempt = attempt;
        SV_ReplyConnect(existing);
        return;
    }
    /* A running Internet game takes one connect besides a rejoin: a watcher's from its listed room (issue #1260), which
     * SV_ObserveConnect seats or refuses with a reason. Every EOS connect after Start used to be dropped unanswered. */
    if ((Cvar_Integer("online_mode", 0) && from->type != NA_EOS && from->type != NA_LOOPBACK) ||
        (from->type == NA_EOS && sv.state != ss_lobby && !SV_ObserveRequested(userinfo))) {
        fprintf(stderr, "SV_DirectConnect: Internet games admit lobby members before match start\n");
        return;
    }
    if ((sv.state == ss_lobby && svs.lobby.starting) || sv.state == ss_loading) { /* retail takes nobody once Start is pressed */
        SV_RejoinRefuse(from, attempt, "The game is starting.");
        return;
    }
    if (SV_ObserveRequested(userinfo)) {
        SV_ObserveConnect(from, userinfo, attempt);
        return;
    }
    /* A lobby that already entered gameplay accepts only rejoins and allowed observers above, never a plain connect
     * from a stale LAN browser entry (which used to allocate an unseated client on player 0, #2780). */
    if (sv.state == ss_game && svs.lobby.active && from->type != NA_LOOPBACK) {
        SV_RejoinRefuse(from, attempt, "The game has already started.");
        return;
    }
    if (!(cl = SV_RemoteClient(from, userinfo, attempt))) {
        fprintf(stderr, "SV_DirectConnect: server full\n");
        return;
    }
    clientnum = (uint32_t)(cl - svs.clients);
    if (sv.state == ss_lobby && !SV_LobbyAssignClient(clientnum, false)) {
        fprintf(stderr, "SV_DirectConnect: no open lobby slot for %s\n", NET_AdrToString(from));
        memset(cl, 0, sizeof(*cl));
        SV_TrimClientSlots();
        if (from->type != NA_LOOPBACK) SV_RejoinRefuse(from, attempt, "The game is full.");
        return;
    }
    SV_ReplyConnect(cl);
    SV_LobbyBroadcastSetup();
}

bool SV_ExecuteSessionTransition(sessionRequest_t const *request, void (*before_map)(cstring_t)) {
    Com_ServerWorkerJoin(); /* main-thread callers wait for a running server frame (common/main.c) */
    switch (request->type) {
    case SESSION_MAP:
#ifndef TOOL_COMMON_NO_MPQ
        FS_ResetScriptSaveScope();
#endif
        /* fallthrough */
    case SESSION_LEVEL:
        if (before_map) before_map(request->arg);
        SV_Map(request->arg);
        return sv.state == ss_game;
#ifndef TOOL_COMMON_NO_MPQ
    case SESSION_LOAD:
    case SESSION_SCRIPT_LOAD: {
        PATHSTR map;
        bool const manual = request->type == SESSION_LOAD;
        /* Validate before touching the outgoing campaign workspace. Only
         * named user loads can reauthorize its old private storage. */
        if (!(manual ? SV_GetSaveMap(request->arg, map, sizeof(map)) :
                       SV_GetScriptSaveMap(request->arg, map, sizeof(map)))) return false;
        if (manual) FS_RestoreScriptSaveScope(request->arg);
        if (before_map) before_map(map);
        return manual ? SV_LoadGame(request->arg, map) : SV_LoadScriptGame(request->arg, map);
    }
#endif
    case SESSION_MENU:
        SV_Shutdown();
#ifndef TOOL_COMMON_NO_MPQ
        /* The game may still need its storage during shutdown. */
        FS_ResetScriptSaveScope();
        FS_SetMapContainer(NULL); /* the menu sees the data alone, never a campaign's imports */
#endif
        return true;
    default:
        return false;
    }
}

void SV_Map(cstring_t mapFilename) {
    savedLobbyClient_t lobby_clients[MAX_CLIENTS], seat_guests[MAX_CLIENTS];
    uint32_t num_lobby_clients, num_guests = 0;
    bool had_lobby;
    Com_ServerWorkerJoin(); /* main-thread callers wait for a running server frame (common/main.c) */

    /* A LAN lobby starts only when every joined player has the map; SV_LobbyMapsReady says who is missing it. */
    if (!SV_LobbyMapsReady()) {
        fprintf(stderr, "SV_Map: waiting for players to get %s\n", mapFilename);
        return;
    }
    fprintf(stderr, "Server initialization (loopback/local map).\n");
#ifndef TOOL_COMMON_NO_MPQ
    FS_UseGraphics(-1);
    FS_SetMapContainer(mapFilename); /* a campaign's map sees the campaign's files under its own */
#endif
    if (!ge) SV_InitGameProgs();
#ifndef TOOL_COMMON_NO_MPQ
    int const graphics = ge && ge->MapGraphics ? ge->MapGraphics(mapFilename) : -1;
    if (graphics >= 0) FS_UseGraphics(graphics);
#endif
    SV_SelectEdition(mapFilename, sv_save_path);
    SV_ReplayStop(); /* the game being left is LastReplay.owr now */
    had_lobby = sv.state == ss_lobby && svs.lobby.active;
    num_lobby_clients = SV_SaveLobbyClients(lobby_clients, MAX_CLIENTS);
    /* A game's next level (a campaign's ChangeLevel) carries this machine's client and the guests that share its
     * player, as Q2 reconnects its clients at a map change: the co-op campaign's guest got svc_disconnect after the
     * first mission (#1319). A player of a seat of its own has no place in a campaign's next level; it was forgotten
     * without a word and waited for a timeout, and is told the game is over. */
    FOR_LOOP(i, had_lobby ? 0 : svs.num_clients) {
        client_t *cl = &svs.clients[i];
        if (cl->state < cs_connected || cl->netchan.remote_address.type == NA_LOOPBACK) continue;
        if (SV_SeatGuest(cl)) {
            SV_SaveClient(&seat_guests[num_guests++], i);
            continue;
        }
        SV_SendDisconnect(cl);
    }
    SV_ClearLobbyClients();
    SV_InitGame();
    if (!had_lobby || !svs.lan_session) svs.lan_session = SV_RandomId();
    SV_RejoinReset(true); /* a new game id: tokens of an earlier game cannot claim a slot in this one */
    SAFE_DELETE(sv.loading.data, MemFree);
    SAFE_DELETE(sv.baselines, MemFree);
    memset(&sv, 0, sizeof(struct server));
    Online_CloseAdmission();
    sv.state = ss_loading;
    strlcpy(sv.configstrings[CS_WORLD], mapFilename, sizeof(sv.configstrings[CS_WORLD]));
    SZ_Init(&sv.multicast, sv.multicast_buf, MAX_MSGLEN);
    SV_SetConfigString(CS_MAXCLIENTS, "", 1);
    SV_RestoreLobbyClients(lobby_clients, num_lobby_clients);
    SV_RestoreSeatGuests(seat_guests, num_guests);
    /* Loading resources must be indexed and presented before synchronous world loading, not after it. */
    if (!ge->PrepareMap(mapFilename)) {
        fprintf(stderr, "SV_Map: loading presentation failed for %s\n", mapFilename);
        SV_Shutdown();
        Sys_UpdateLoadingPresentation(false, 1.0f, true);
        Com_PumpMapPresentation();
        return;
    }
    if (!SV_BuildLoadingScreen()) {
        SV_Shutdown();
        Sys_UpdateLoadingPresentation(false, 1.0f, true);
        Com_PumpMapPresentation();
        return;
    }
    FOR_LOOP(i, svs.num_clients) {
        client_t *cl = &svs.clients[i];
        /* num_clients spans reusable holes after disconnects; send only to live peers. */
        if (cl->state == cs_connected || cl->state == cs_spawned) SV_SendLoadingScreen(cl);
    }
    Com_PumpMapPresentation();
    if (!ge->LoadMap(mapFilename, Com_PumpMapPresentation)) {
        fprintf(stderr, "SV_Map: map load failed\n");
        SV_Shutdown();
        Sys_UpdateLoadingPresentation(false, 1.0f, true);
        Com_PumpMapPresentation();
        return;
    }
    SV_SetMapConfigStrings();
    if (!had_lobby) {
        memset(&svs.lobby, 0, sizeof(svs.lobby));
    }
    SV_CreateBaseline();
//    SV_LoadModels(); // model animation data is loaded lazily by game modules now
    sv.next_frame_msec = svs.realtime;
    sv.state = ss_game;
    SV_ReplayArm();
    /* Q2 defers at the map transition: loading-screen callbacks can repeat and must not replace this tail. */
    if (!Cvar_Integer("dedicated", 0)) Cbuf_CopyToDefer();
    // Clients retain the loading-media indices established before LoadMap.
    fprintf(stderr, "Server initialized.\n\n");
}

static bool SV_BeginLobby(cstring_t mapFilename, bool local_only) {
    bool const internet = !local_only && Cvar_Integer("online_mode", 0) != 0;
    if (!mapFilename || !mapFilename[0]) return false;
    if (!local_only && sv.state == ss_lobby && !strcmp(sv.configstrings[CS_WORLD], mapFilename)) return true;
    /* Disconnect remote lobby guests from any previous map before replacing the lobby, and close any leftover LAN
     * UDP socket when switching to local-only or Internet mode (#2780). */
    FOR_LOOP(i, svs.num_clients)
        if (svs.clients[i].netchan.remote_address.type != NA_LOOPBACK) SV_DropClient(&svs.clients[i]);
    if (local_only || internet) NET_ConfigSource(NS_SERVER, false);
    else if (!SV_EnsureServerPort()) return false;
    if (!svs.initialized) {
        SV_InitGame();
        if (!svs.initialized) {
            if (!local_only && !internet) NET_ConfigSource(NS_SERVER, false);
            return false;
        }
    }
    if (local_only) {
        NET_ClearLoopPackets(NS_CLIENT);
        NET_ClearLoopPackets(NS_SERVER);
    }
    fprintf(stderr, "SV_StartLobby: preparing lobby for %s\n", mapFilename);
    SAFE_DELETE(sv.loading.data, MemFree);
    SAFE_DELETE(sv.baselines, MemFree);
    SV_ClearLobbyClients();
    SV_RejoinReset(false);
    svs.lan_session = SV_RandomId();
    memset(&sv, 0, sizeof(struct server));
    sv.state = ss_lobby;
    snprintf(sv.configstrings[CS_WORLD], sizeof(sv.configstrings[CS_WORLD]), "%s", mapFilename);
    SV_LobbyInit(mapFilename);
    SV_InitMulticast();
    SV_ClientConnect();
    fprintf(stderr, "Lobby initialized for %s\n", mapFilename);
    return true;
}

void SV_StartLobby(cstring_t mapFilename) {
    Com_ServerWorkerJoin(); /* main-thread callers wait for a running server frame (common/main.c) */
    SV_BeginLobby(mapFilename, false);
}

bool SV_StartLocalLobby(cstring_t mapFilename) {
    return SV_BeginLobby(mapFilename, true);
}

#ifndef TOOL_COMMON_NO_MPQ
static void SV_StartLobby_f(void) {
    if (Cmd_Argc() < 2) {
        fprintf(stderr, "usage: %s <map>\n", Cmd_Argv(0));
        return;
    }
    bool const local_only = !strcmp(Cmd_Argv(0), "lobby_start_local");
    /* Hosting a LAN lobby used to skip CL_UseLoopback(); after any prior remote session, cls.netchan.remote_address
     * stayed NA_IP/NA_EOS, so the host dropped its own loopback lobby packets and CL_Disconnect_f skipped SV_Shutdown,
     * leaving a zombie server running on the LAN port (#2780). */
    if (!Cvar_Integer("dedicated", 0)) CL_UseLoopback();
    if (local_only) {
        SV_StartLocalLobby(Cmd_ArgsFrom(1));
    } else if (SV_BeginLobby(Cmd_ArgsFrom(1), false) &&
               !strcmp(Cmd_Argv(0), "lobby_start") && Cmd_Exists("menu_host_lobby")) {
        Cmd_ExecuteString("menu_host_lobby");
    }
}
#endif

void SV_InitGame(void) {
    if (!ge) {
        SV_InitGameProgs();
    }

    if (svs.initialized) {
        return;
    }

    if (!ge->edicts) {
        if (!ge->Init) {
            fprintf(stderr, "SV_InitGame: missing ge->Init callback\n");
            return;
        }
        ge->Init();
    }

    /* Q2 never reads a dead server's queue, so a local client's farewell can outlive SV_Shutdown.
     * Q2 consumes it before the next handshake allocates a slot; our local client is admitted
     * directly into slot 0, so drop the dead session's loopback datagrams at the boundary. */
    NET_ClearLoopPackets(NS_SERVER);
    svs.initialized = true;
    /* Sized by an average frame, not the largest: a few clients with 2,048-entity frames share the slots of idle
     * ones, and a delta base the ring has since overwritten is answered with a full frame (SV_QueueFrameForClient). */
    svs.num_client_entities = MAX(ge->max_clients * SNAPSHOT_RING_ENTITIES_PER_CLIENT, 2 * MAX_PACKET_ENTITIES) *
                              UPDATE_BACKUP;
    svs.client_entities = MemAlloc(sizeof(entityState_t) * svs.num_client_entities);
    
    FOR_LOOP(i, ge->max_clients) {
        edict_t *ent = EDICT_NUM(i);
        ent->s.number = i;
//        svs.clients[i].edict = ent;
    }
}

void SV_Shutdown(void) {
    Com_ServerWorkerJoin(); /* main-thread callers wait for a running server frame (common/main.c) */
    SV_MapTransferReset();
    SV_StorageTransferReset();
    Cbuf_ClearDefer();
    SV_ReplayStop(); /* before the clients are told the server is going: that is not part of the game */
    if (!svs.initialized) {
        SV_ClearSessionRequests();
        return;
    }
    FOR_LOOP(i, svs.num_clients) {
        client_t *client = &svs.clients[i];
        if (client->state == cs_free || client->state == cs_zombie) {
            continue;
        }
        SV_SendDisconnect(client);
    }
    if (Online_IsHost()) Online_Leave();
    /* Release the UDP server port after telling guests goodbye so stale packets cannot queue while idle or leak into
     * a later single-player/Internet session (#2780). */
    NET_ConfigSource(NS_SERVER, false);
    SAFE_DELETE(sv.loading.data, MemFree);
    SAFE_DELETE(sv.baselines, MemFree);
    sv.state = ss_dead;
    SAFE_DELETE(svs.client_entities, MemFree);
    svs.num_clients = 0;
    memset(&svs.lobby, 0, sizeof(svs.lobby));
    svs.lan_session = 0;
    SV_RejoinReset(false);
    svs.initialized = false;
    if (ge && ge->Shutdown) {
        ge->Shutdown();
    }
    SV_SelectEdition(NULL, NULL); /* the menu's edition again */
    SV_ClearSessionRequests();
}

void SV_Init(void) {
    Com_ServerWorkerJoin(); /* main-thread callers wait for a running server frame (common/main.c) */
    memset(&svs, 0, sizeof(struct server_static));
    memset(&sv, 0, sizeof(struct server));

#ifndef TOOL_COMMON_NO_MPQ
    Cmd_AddCommand("lobby_start", SV_StartLobby_f);
    Cmd_AddCommand("lobby_prepare", SV_StartLobby_f);
    Cmd_AddCommand("lobby_start_local", SV_StartLobby_f);
    Cmd_AddCommand("save", SV_SaveGame_f);
    SV_LobbyAddCommands();
#endif
}
