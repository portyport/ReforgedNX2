/*
 * sv_main.c — Main server loop and frame processing.
 *
 * The server advances the game in fixed-size time steps (FRAMETIME).
 * Every frame it reads pending client commands. When simulation is running it
 * advances one fixed game step and sends the resulting state; while paused it
 * keeps transport alive with frozen-state snapshots instead.
 *
 * Entry point called from the platform main loop: SV_Frame().
 */
#include "server.h"
#include "common/online.h"

//#define PRINT_ANIMATIONS

struct game_export *ge;
struct server sv;
struct server_static svs;

static PATHSTR sv_external_map;
static bool sv_external_map_pending;
static bool sv_external_quit_pending;
static _Thread_local bool sv_frame_worker;
static bool sv_deferred_pause_cvar;
static bool sv_deferred_pause_value;
static bool SV_ProcessExternalMap(void);

/* One latest transition, as before. Local presentations are separate so a
 * save or cinematic cannot replace a pending destination. Only the host
 * drains presentation, after the server tick (and any worker) has finished. */
#define SV_SESSION_PRESENTATION_MAX 16
/* com_profile 2's per-tick snapshot split (SV_FrameInternal's [SV_TICK] line): `on` for the tick being sent, and the
 * milliseconds SV_BuildClientFrame took for all clients, the visibility scan apart from encoding and sending. */
static struct { bool on; double build; } sv_tick;
static sessionRequest_t sv_session_transition;
static uint32_t sv_session_asked; /* svs.realtime when the first of the pending transitions was asked for */
static sessionRequest_t sv_session_presentation[SV_SESSION_PRESENTATION_MAX];
static uint32_t sv_session_presentation_count;

void SV_ClearSessionRequests(void) {
    sv_session_transition.type = SESSION_NONE;
    sv_session_presentation_count = 0;
}

void SV_RequestSession(sessionAction_t action, cstring_t arg) {
    sessionRequest_t pending = { .type = action };
    bool local_only = false;
    Com_ServerWorkerJoin(); /* main-thread callers wait for a running server frame (common/main.c) */

    switch (action) {
    case SESSION_MAP:
    case SESSION_LEVEL:
        if (!arg || !*arg ||
            !Com_ResolveMapArgument(arg, pending.arg, sizeof(pending.arg))) return;
        break;
    case SESSION_MENU:
        /* Only an already registered menu route, never command text. */
        if (Cvar_Integer("dedicated", 0) || !arg || strncmp(arg, "menu_", 5) ||
            arg[5] == '\0' || strspn(arg, "abcdefghijklmnopqrstuvwxyz0123456789_") != strlen(arg) ||
            strlen(arg) >= sizeof(pending.arg)) return;
        strlcpy(pending.arg, arg, sizeof(pending.arg));
        break;
    case SESSION_SAVE_NAMED:
    case SESSION_SAVE_MULTIPLAYER:
#ifndef TOOL_COMMON_NO_MPQ
        /* Checkpointing is synchronous, like the console save; it never
         * changes the active world while a game callback is on the stack. */
        SV_SaveNamed(arg, action == SESSION_SAVE_MULTIPLAYER);
#endif
        return;
    case SESSION_LEAVE_CLIENT: {
        if (!arg || !*arg || strspn(arg, "0123456789") != strlen(arg)) return;
        unsigned long const num = strtoul(arg, NULL, 10);
        if (sv.command_client && sv.command_client->edict && sv.command_client->edict->s.number == num) {
            SV_LeaveClient(sv.command_client->edict);
            return;
        }
        FOR_LOOP(i, svs.num_clients) {
            client_t *cl = &svs.clients[i];
            if (cl->state == cs_spawned && cl->edict && cl->edict->s.number == num) {
                SV_LeaveClient(cl->edict);
                return;
            }
        }
        return;
    }
    case SESSION_LOAD:
        if (Cvar_Integer("dedicated", 0)) return;
        if (!arg || !*arg || strchr(arg, '/') || strchr(arg, '\\') ||
            strlen(arg) >= sizeof(pending.arg)) return;
        strlcpy(pending.arg, arg, sizeof(pending.arg));
        break;
    case SESSION_SCRIPT_LOAD:
        if (!arg || !*arg || strlen(arg) >= sizeof(pending.arg)) return;
        strlcpy(pending.arg, arg, sizeof(pending.arg));
        break;
    case SESSION_MOVIE:
    case SESSION_MODEL_CINEMATIC:
        if (Cvar_Integer("dedicated", 0)) return;
        if (!arg || !*arg || strlen(arg) >= sizeof(pending.arg)) return;
        local_only = true;
        strlcpy(pending.arg, arg, sizeof(pending.arg));
        break;
    default:
        return;
    }

    if (local_only) {
        if (sv_session_presentation_count == SV_SESSION_PRESENTATION_MAX) {
            fprintf(stderr, "SV_RequestSession: local presentation queue full\n");
            return;
        }
        sv_session_presentation[sv_session_presentation_count++] = pending;
    } else {
        if (sv_session_transition.type != SESSION_NONE)
            fprintf(stderr, "SV_RequestSession: replacing pending transition %u with %u\n",
                    (unsigned)sv_session_transition.type, (unsigned)pending.type);
        else sv_session_asked = svs.realtime;
        sv_session_transition = pending;
    }
}

bool SV_TakeSessionPresentation(sessionRequest_t *request) {
    if (!sv_session_presentation_count) return false;
    *request = sv_session_presentation[0];
    sv_session_presentation_count--;
    memmove(sv_session_presentation, sv_session_presentation + 1,
            sv_session_presentation_count * sizeof(sv_session_presentation[0]));
    return true;
}

bool SV_TakeSessionTransition(sessionRequest_t *request) {
    if (sv_session_transition.type == SESSION_NONE || SV_ReplayTransferPending(sv_session_asked)) return false;
    *request = sv_session_transition;
    sv_session_transition.type = SESSION_NONE;
    return true;
}

static bool SV_ProcessDedicatedSession(void) {
    sessionRequest_t pending;
    if (!Cvar_Integer("dedicated", 0) || !SV_TakeSessionTransition(&pending)) return false;
    SV_ExecuteSessionTransition(&pending, NULL);
    return true;
}

#define BZ_KEEPALIVE_MSEC 200 // milliseconds; keeps clients alive while waiting to spawn. Quake 2's is 1000, but a lost
                              // packet is only known to be lost from the answer to a later one, and in a lobby or on
                              // the loading screen nothing else is sent: one loss then cost 2 s, now 0.4 s (#2997)

bool SV_IsActive(void) {
    return svs.initialized && (sv.state == ss_lobby || sv.state == ss_game);
}

bool SV_HasExternalControl(void) {
    return ge && ge->ExternalActive && ge->ExternalActive();
}

bool SV_NeedsFrame(void) {
    return SV_IsActive() || SV_HasExternalControl();
}

/* A fresh map can replace the server session while the local client still
 * holds an active snapshot from the previous world. Wait for the new session
 * to accept that client's begin handshake before enabling worker ticks. */
bool SV_LocalClientReadyForWorker(void) {
    if (sv.state != ss_game) return false;
    FOR_LOOP(i, svs.num_clients) {
        client_t const *client = &svs.clients[i];
        if (client->state == cs_spawned && client->netchan.remote_address.type == NA_LOOPBACK)
            return true;
    }
    return false;
}

bool SV_RequestMap(cstring_t map) {
    PATHSTR resolved;

    if (!map || !*map) return false;
    if (!Com_ResolveMapArgument(map, resolved, sizeof(resolved))) return false;
    strlcpy(sv_external_map, resolved, sizeof(sv_external_map));
    sv_external_map_pending = true;
    return true;
}

void SV_RequestQuit(void) {
    sv_external_quit_pending = true;
}

bool SV_ProcessPendingRequests(void) {
    if (SV_ProcessExternalMap() || SV_ProcessDedicatedSession()) return true;
    if (!sv_external_quit_pending) return false;
    sv_external_quit_pending = false;
    Com_Quit();
    return true;
}

void SV_ApplyDeferredPauseCvar(void) {
    if (!sv_deferred_pause_cvar) return;
    Cvar_Set("paused", sv_deferred_pause_value ? "1" : "0");
    sv_deferred_pause_cvar = false;
}

static bool SV_ProcessExternalMap(void) {
    PATHSTR map;
    bool success;

    if (!sv_external_map_pending) return false;
    strlcpy(map, sv_external_map, sizeof(map));
    sv_external_map[0] = '\0';
    sv_external_map_pending = false;
    SV_Map(map);
    success = sv.state == ss_game;
    if (ge && ge->ExternalMapComplete) ge->ExternalMapComplete(map, success);
    return true;
}

/* Store one server-owned configstring and force reliable client resynchronization. */
void SV_SetConfigString(uint32_t index, cstring_t value, uint32_t len) {
    if (index >= MAX_CONFIGSTRINGS) {
        fprintf(stderr, "configstring: bad index %u\n", index);
        return;
    }
    if (!value) {
        value = "";
        len = 1;
    }
    uint32_t max = sizeof(sv.configstrings[index]) - 1;
    if (len > max) len = max;
    memset(sv.configstrings[index], 0, sizeof(sv.configstrings[index]));
    memcpy(sv.configstrings[index], value, len);
    /* Q2 publishes loading-time values through signon, not a second bulk live update that overflows UDP. */
    sv.syncstrings[index] = sv.state == ss_loading;
    sv.strings_synced = false;
}

/* What a client is sent for configstring i: the binary CS_STATUSBAR slot as it is, every other string themed. */
cstring_t SV_ConfigStringValue(uint32_t index) {
    return index == CS_STATUSBAR ? sv.configstrings[index] : ge->GetThemeValue(sv.configstrings[index]);
}

/* Batch bounds must account for fixed binary slots as well as theme-decorated strings. */
uint32_t SV_ConfigStringWireSize(uint32_t index) { return MSG_ConfigStringWireSize(index, SV_ConfigStringValue(index)); }

/* Write configstring i without marking it synced. */
void SV_AppendConfigString(sizeBuf_t *msg, uint32_t i) { MSG_WriteConfigString(msg, i, SV_ConfigStringValue(i)); }

static bool SV_QueueConfigString(client_t *client, uint32_t i) {
    uint32_t size = SV_ConfigStringWireSize(i);
    sizeBuf_t *reliable = Netchan_Reliable(&client->netchan), *delayed = SV_DelayConfigStrings(client);
    /* Fix (#2210): a delayed observer got configstrings live, a delay ahead of the snapshots that use them. */
    if (delayed) return SV_AppendConfigString(delayed, i), true;
    /* One reliable batch shares a datagram with at most a startup reply, which SV_SignonLimit shrinks to make room. */
    uint32_t limit = MIN(SV_DatagramLimit(&client->netchan), reliable->maxsize);

    if (size + 32 > limit) {
        fprintf(stderr, "SV_QueueConfigString: configstring %u exceeds message limit\n", (unsigned)i);
        return false;
    }
    /* Live configstrings are the reliable stream: resent until acknowledged, so a lost packet cannot drop a name. */
    if (reliable->cursize && reliable->cursize + size + 32 > limit) {
        Netchan_Transmit(NS_SERVER, &client->netchan);
        if (reliable->cursize) return false; // previous batch still in flight; retry next frame
    }
    SV_AppendConfigString(reliable, i);
    return true;
}

void SV_WriteConfigString(sizeBuf_t *msg, uint32_t i) {
    SV_AppendConfigString(msg, i);
    sv.syncstrings[i] = true;
}

/* Queue live configstrings before any later payload that may reference them.
 * syncstrings[] is global because the same update is appended to every current
 * client; clients that connect later receive the complete signon table. */
void SV_QueuePendingConfigStrings(void) {
    /* The zeroed server still needs its first scan (CS_WORLD is set directly). A blocked reliable
     * batch or a later write must reopen the scan before the next dependent message. */
    if (sv.state != ss_game || sv.strings_synced) return;
    sv.strings_synced = true;
    for (uint32_t i = 0; sv.state == ss_game && i < MAX_CONFIGSTRINGS; i++) {
        if (!*sv.configstrings[i] || sv.syncstrings[i]) continue;
        bool queued = true;
        FOR_LOOP(client_index, svs.num_clients) {
            client_t *client = &svs.clients[client_index];
            if (client->state == cs_free || client->state == cs_zombie) continue;
            if (!SV_QueueConfigString(client, i)) queued = false;
        }
        if (queued) sv.syncstrings[i] = true, SV_ReplayConfigString(i);
        else sv.strings_synced = false;
    }
}

void SV_SendClientDatagram(client_t *client) {
    uint32_t bytes;
    /* A modem still draining the last snapshot skips this one; the next delta is against what it acknowledged. */
    if (SV_Delayed(client)) {
        bytes = SV_DelaySend(client); /* a late observer's snapshot of a while ago (sv_delay.c) */
    } else if (SV_ClientLinkBusy(client)) {
        bytes = Netchan_Transmit(NS_SERVER, &client->netchan);
    } else {
        double const start = sv_tick.on ? Com_MonotonicMilliseconds() : 0.0;
        SV_BuildClientFrame(client);
        if (sv_tick.on) sv_tick.build += Com_MonotonicMilliseconds() - start;
        bytes = SV_WriteFrameToClient(client);
    }
    /* Q2 "rate": the link stays busy until everything sent has drained at the client's modem speed, reliable stream
     * and netchan headers included (only the snapshot message used to be charged). */
    uint32_t const rate = (uint32_t)Cvar_Integer("sv_rate", 0);
    if (rate && bytes && Netchan_IsSequenced(&client->netchan))
        client->rate_clear_msec = MAX(svs.realtime, client->rate_clear_msec) + (uint32_t)((uint64_t)bytes * 1000 / rate);
}

/* Flush any un-synced config strings to all clients, then send a per-frame
 * datagram to every spawned client containing the current entity snapshot. */
static void SV_SendClientMessages(void) {
    svs.send_pass++;
    SV_QueuePendingConfigStrings();
    FOR_LOOP(i, svs.num_clients) {
        client_t *client = &svs.clients[i];
        /* A player who loaded first stays on the loading screen until the others are in: no snapshot yet. */
        if (client->state == cs_spawned && sv.state == ss_game && !sv.loading_hold) {
            SV_SendClientDatagram(client);
        } else if (client->state == cs_connected || client->state == cs_spawned) {
            /* Q2 sends pending messages or a keepalive while a client has no gameplay frames. */
            /* Reliable data behind a batch still unacknowledged waits: it used to send a svc_nop every server frame. */
            bool const ready = Netchan_Reliable(&client->netchan)->cursize && !client->netchan.inflight_length;
            if (client->netchan.message.cursize || ready || svs.realtime >= sv.keepalive) {
                if (!client->netchan.message.cursize) MSG_WriteByte(&client->netchan.message, svc_nop);
                Netchan_Transmit(NS_SERVER, &client->netchan);
            }
        }
    }
    if (svs.realtime >= sv.keepalive) sv.keepalive = svs.realtime + BZ_KEEPALIVE_MSEC;
    SV_ReplayFrame();
}

static void SV_ProcessPacket(netadr_t *from, sizeBuf_t *net_message, int r) {
    if (r >= 4) {
        int hdr;
        memcpy(&hdr, net_message->data, sizeof(hdr));
        if (hdr == -1) {
            SV_ConnectionlessPacket(from, net_message);
            return;
        }
    }
    client_t *client = SV_FindClientByAddr(from);
    if (client && client->state != cs_zombie && client->state != cs_free) {
        if (Netchan_IsSequenced(&client->netchan)) {
            if (!Netchan_Process(&client->netchan, net_message)) {
                if (client->netchan.peer_behind) SV_AnnounceRestart(client);
                return;
            }
            SV_AcknowledgeFrames(client);
        }
        client->lastmessage = svs.realtime;
        SV_ParseClientMessage(net_message, client);
    }
}

/* A LAN guest that left without a disconnect (killed, cable pulled) only goes silent; without this its lobby slot
 * stayed taken for good. Only sequenced (UDP) channels are checked: there a live client acknowledges every keepalive,
 * so silence means it is gone. Loopback and EOS send no bare acknowledgement. In a game only playing clients are
 * timed out, after BZ_GAME_TIMEOUT_MSEC: their slot then waits for a rejoin (SV_RejoinDrop). A client still loading
 * may be busy for longer than that and is waited for. */
static void SV_CheckTimeouts(void) {
    uint32_t const limit = sv.state == ss_lobby ? BZ_LOBBY_TIMEOUT_MSEC : BZ_GAME_TIMEOUT_MSEC;
    if (sv.state != ss_lobby && sv.state != ss_game) return;
    FOR_LOOP(i, svs.num_clients) {
        client_t *cl = &svs.clients[i];
        bool const watched = cl->state == cs_spawned || (sv.state == ss_lobby && cl->state == cs_connected);
        if (!watched || !Netchan_IsSequenced(&cl->netchan) || svs.realtime - cl->lastmessage <= limit)
            continue;
        fprintf(stderr, "SV_CheckTimeouts: %s client %u (%s) timed out\n", sv.state == ss_lobby ? "lobby" : "game", i,
                NET_AdrToString(&cl->netchan.remote_address));
        SV_DropClient(cl);
    }
    SV_RejoinFrame();
}

/* Read and dispatch all pending client messages from the network buffers. */
static void SV_ReadPackets(void) {
    static uint8_t net_message_buffer[MAX_MSGLEN];
    static sizeBuf_t net_message = {
        .data = net_message_buffer,
        .maxsize = MAX_MSGLEN,
        .cursize = 0,
        .readcount = 0,
    };
    netadr_t from;
    int r;
    while ((r = NET_GetLoopPacket(NS_SERVER, &from, &net_message)) != 0) {
        SV_ProcessPacket(&from, &net_message, r);
    }
    while ((r = NET_GetPacket(NS_SERVER, &from, &net_message)) != 0) {
        SV_ProcessPacket(&from, &net_message, r);
    }
}

static int SV_FindIndex(cstring_t name, int start, int max, bool create) {
    if (!name || !name[0])
        return 0;
    int i = 1; /* 0 stands for none */
    while (i < max && sv.configstrings[start + i][0] && strcmp(sv.configstrings[start + i], name)) i++;
    if (i < max && sv.configstrings[start + i][0]) return i;
    if (!create)
        return 0;
    if (i >= max) {
        fprintf(stderr,
                "SV_FindIndex: pool full start=%d max=%d name=%s\n",
                start,
                max,
                name);
        return 0;
    }
    SV_SetConfigString(start + i, name, (uint32_t)(strlen(name) + 1));
    return i;
}

int SV_ModelIndex(cstring_t name) {
//    if (!strcmp(name, "units\\human\\Peasant\\Peasant.mdx")) {
//        name = "Assets\\Units\\Terran\\MarineTychus\\MarineTychus.m3";
//    }
    PATHSTR model_filename = { 0 };
    cstring_t base;
    cstring_t slash;
    string_t ext;

    strlcpy(model_filename, name, sizeof(model_filename));
    base = model_filename;
    slash = strrchr(base, '\\');
    if (slash) {
        base = slash + 1;
    }
    slash = strrchr(base, '/');
    if (slash) {
        base = slash + 1;
    }
    ext = strrchr((string_t)base, '.');
    if (!ext) {
        size_t len = strlen(model_filename);
        if (len + 5 <= sizeof(model_filename)) {
            memcpy(model_filename + len, ".mdx", 5);
        }
    } else if (!strcasecmp(ext, ".mdl") || !strcasecmp(ext, ".mdx")) {
        memcpy(ext, ".mdx", 5);
    }
    int modelindex = SV_FindIndex(model_filename, CS_MODELS, MAX_MODELS, true);
    return modelindex;
}

int SV_SoundIndexAlias(cstring_t name, cstring_t alias) {
    if (!name || !*name) return 0;
    if (!alias) alias = "";
    if (strlen(alias) >= sizeof(sv.sound_aliases[0])) {
        fprintf(stderr, "SV_SoundIndexAlias: alias too long: %s\n", alias);
        return 0;
    }
    int i;
    for (i = 1; i < MAX_SOUNDS && sv.configstrings[CS_SOUNDS + i][0]; i++)
        if (!strcmp(sv.configstrings[CS_SOUNDS + i], name) && !strcmp(sv.sound_aliases[i], alias)) return i;
    if (i == MAX_SOUNDS) {
        fprintf(stderr, "SV_SoundIndexAlias: pool full for %s (%s)\n", name, alias);
        return 0;
    }
    strlcpy(sv.sound_aliases[i], alias, sizeof(sv.sound_aliases[i]));
    SV_SetConfigString(CS_SOUNDS + i, name, strlen(name) + 1);
    return i;
}

int SV_SoundIndex(cstring_t name) { return SV_SoundIndexAlias(name, NULL); }

int SV_ImageIndex(cstring_t name) {
    return SV_FindIndex(name, CS_IMAGES, MAX_IMAGES, true);
}

int SV_FontIndex(cstring_t name, uint32_t fontSize) {
    PATHSTR fontspec;
    snprintf(fontspec, sizeof(fontspec), "%s,%d", name, fontSize);
    return SV_FindIndex(fontspec, CS_FONTS, MAX_FONTSTYLES, true);
}

/* Real-time milliseconds between simulation ticks, published by the game module via CS_TICK_MSEC. */
static uint32_t SV_TickMsec(void) { return Com_ParseTickMsec(sv.configstrings[CS_TICK_MSEC]); }

/* Advance the simulation by one frame: increment the frame counter and game
 * clock, then invoke the game library's RunFrame callback. */
void SV_RunGameFrame(void) {
    sv.framenum++;
    sv.time += FRAMETIME;
    if (sv.load_gone) SV_LoadedPlayersGone();
    ge->RunFrame();
}

/* Pause is a scheduler property, not a stopped server. Client commands must
 * still be readable so a modal can close/unpause, and spawned clients still
 * need traffic so their normal connection timeout does not fire. */
void SV_SetPaused(bool paused) {
    paused = !!paused;
    Com_ServerWorkerJoin(); /* main-thread callers wait for a running server frame (common/main.c) */
    if (sv_frame_worker) {
        sv_deferred_pause_cvar = true;
        sv_deferred_pause_value = paused;
    } else {
        Cvar_Set("paused", paused ? "1" : "0");
    }
    if (sv.paused == paused) {
        return;
    }
    sv.paused = paused;
    sv.pause_msec = 0;

    /* Wall-clock time accumulated while paused must never become simulation
     * catch-up work. Keep realtime monotonic and rebase only the simulation
     * scheduler deadline. */
    if (!paused) {
        sv.next_frame_msec = svs.realtime;
    }
}

/* Main server tick called from the platform event loop with the elapsed
 * milliseconds since the last call.  Network input remains live while the
 * authoritative simulation is paused. */
static void SV_FrameInternal(uint32_t msec, bool process_requests) {
    uint32_t external_steps = 0, completed_steps = 0;
    bool external_clock;
    if (Cvar_Integer("online_mode", 0) && SV_IsActive() && !Online_Ready()) {
        fprintf(stderr, "Internet host lost its online session: %s\n", Online_Status());
        SV_Shutdown();
        return;
    }
    if (sv.state == ss_lobby && Cvar_Integer("online_mode", 0) && svs.lobby.active) {
        uint32_t humans = 0, capacity = 0;
        for (uint32_t i = 0; i < svs.lobby.slot_count; i++) {
            lobbySlot_t const *slot = &svs.lobby.slots[i];
            if (!slot->visible) continue;
            if (slot->type == LOBBY_SLOT_HUMAN || slot->type == LOBBY_SLOT_OPEN) capacity++;
            if (slot->type == LOBBY_SLOT_HUMAN && slot->occupied) humans++;
        }
        Online_Host(svs.lobby.map_path, svs.lobby.map_name, humans, capacity, svs.lobby.game_speed);
    }
    SV_ObserveAdvertise();
    svs.realtime += msec;
    SV_ReapZombieClients();
    SV_ReadPackets();
    SV_CheckTimeouts(); /* after the reads, so packets queued during a long frame still count */

    /*External control is a game-export capability, but simulation advancement
     *remains server-owned. This poll runs before pause/clock scheduling so a
     *stepped controller can request work while normal realtime advancement is
     *suppressed. */
    if (ge && ge->ExternalFrame) external_steps = ge->ExternalFrame();

    if (process_requests && SV_ProcessPendingRequests()) return;

    external_clock = ge && ge->ExternalOwnsClock && ge->ExternalOwnsClock();
    if (external_steps) {
        if (sv.state == ss_game && !sv.paused) {
            sv.defer_unicast = true;
            FOR_LOOP(i, external_steps) {
                SV_RunGameFrame();
                completed_steps++;
                if (sv.paused || !ge || sv_external_map_pending || sv_external_quit_pending ||
                    (ge->ExternalCanAdvance && !ge->ExternalCanAdvance())) break;
            }
            sv.defer_unicast = false;
        }
        if (ge && ge->ExternalStepComplete) ge->ExternalStepComplete(completed_steps);
        if (svs.initialized) SV_SendClientMessages();
        return;
    }

    if (sv.state == ss_lobby) {
        SV_LobbyCountdownFrame();
        /* An unchanged lobby previously sent nothing and timed out even its own loopback host. */
        SV_SendClientMessages();
        return;
    }

    if (sv.paused || external_clock) {
        sv.pause_msec += msec;
        if (sv.pause_msec >= FRAMETIME) {
            uint32_t const still = sv.pause_msec - sv.pause_msec % FRAMETIME;
            sv.pause_msec %= FRAMETIME;
            /* The game used to get nothing while paused, so its text stayed up for the whole pause. */
            if (sv.paused && !external_clock && sv.state == ss_game) ge->PausedFrame(still);
            SV_SendClientMessages();
        }
        return;
    }

    if (sv.state == ss_game && SV_HoldForLoadingPlayers()) {
        sv.next_frame_msec = svs.realtime;
        SV_SendClientMessages();
        return;
    }

    if (sv.state != ss_game || svs.realtime < sv.next_frame_msec) {
        return;
    }

    bool const profile = Cvar_Integer("com_profile", 0) > 1;
    double const start = profile ? Com_MonotonicMilliseconds() : 0.0;
    sv.next_frame_msec = SV_ClampSimulationDeadlineStep(svs.realtime, sv.next_frame_msec, SV_TickMsec());
    sv.defer_unicast = true;
    SV_RunGameFrame();
    sv.defer_unicast = false;
    /* Re-read CS_TICK_MSEC after RunFrame so mid-game speed changes take effect on the very next tick. */
    sv.next_frame_msec += SV_TickMsec();
    double const ran = profile ? Com_MonotonicMilliseconds() : 0.0;
    sv_tick.on = profile, sv_tick.build = 0.0;
    SV_SendClientMessages();
    sv_tick.on = false;
    /* com_profile 2: one line per tick, the game's frame and the snapshots built (build_ms, inside send_ms) and sent
     * after it (tools/oww_tick.py, docs/games/warcraft-3/server-tick.md). */
    if (profile)
        fprintf(stderr, "[SV_TICK] frame=%u game_ms=%.3f send_ms=%.3f build_ms=%.3f\n", sv.framenum, ran - start, Com_MonotonicMilliseconds() - ran, sv_tick.build);
}

/* Like the original, a multiplayer game starts for everyone at once: while any player is still loading (connected,
 * no `begin` yet) and a remote player is in the game, the simulation does not advance and nobody gets a snapshot, so
 * whoever loaded first waits on the loading screen ("WAITING FOR OTHER PLAYERS"). It used to start as soon as the
 * first player was in. The wait ends for good once nobody is loading; a player who joins or rejoins later never
 * pauses the game. sv_load_wait_ms (default 5 minutes) starts without a player stuck loading. sv_wait_for_begin keeps
 * Android's single-player rule: no simulation until the local player has acknowledged the loading screen. */
bool SV_HoldForLoadingPlayers(void) {
    bool loading = false, spawned = false, remote = false;
    uint32_t limit;

    sv.loading_hold = false;
    FOR_LOOP(i, svs.num_clients) {
        client_t const *client = &svs.clients[i];
        if (client->state != cs_connected && client->state != cs_spawned) continue;
        loading |= client->state == cs_connected;
        spawned |= client->state == cs_spawned;
        remote |= client->netchan.remote_address.type != NA_LOOPBACK;
    }
    if (loading && !spawned && Cvar_Integer("sv_wait_for_begin", 0)) return sv.loading_hold = true;
    if (sv.loading_released) return false;
    if (!loading) {
        sv.loading_released = spawned;
        if (spawned && sv.loading_wait_start)
            fprintf(stderr, "SV_HoldForLoadingPlayers: every player has loaded after %u ms; the game starts\n",
                    (unsigned)(svs.realtime - sv.loading_wait_start));
        return false;
    }
    if (!remote) return false;
    if (!sv.loading_wait_start) sv.loading_wait_start = svs.realtime ? svs.realtime : 1;
    limit = (uint32_t)Cvar_Integer("sv_load_wait_ms", 300000);
    if (limit && svs.realtime - sv.loading_wait_start >= limit) {
        fprintf(stderr, "SV_HoldForLoadingPlayers: starting after %u ms without every player loaded\n", (unsigned)limit);
        sv.loading_released = true;
        return false;
    }
    return sv.loading_hold = true;
}

void SV_Frame(uint32_t msec) {
    SV_FrameInternal(msec, true);
}

void SV_FrameWorker(uint32_t msec) {
    sv_frame_worker = true;
    SV_FrameInternal(msec, false);
    sv_frame_worker = false;
}
