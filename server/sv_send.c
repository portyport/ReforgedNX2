#include "server.h"

static bool SV_PlayerConnected(edict_t const *ent, uint32_t player);

/* Dedicated servers can inspect the exact svc_layout payload before it enters the netchan. */
static void SV_DebugLayoutMessage(sizeBuf_t const *source) {
    sizeBuf_t msg = *source;
    uint32_t frames = 0, textured = 0, stats = 0;

    msg.readcount = 0;
    if (MSG_ReadByte(&msg) != svc_layout) return;
    uint32_t layer = MSG_ReadByte(&msg);
    while (msg.readcount + sizeof(uint32_t) + sizeof(uint16_t) <= msg.cursize) {
        uiFrame_t frame = { 0 };
        uint32_t bits, number = MSG_ReadEntityBits(&msg, &bits);
        if (!number && !bits) break;
        MSG_ReadDeltaUIFrame(&msg, &frame, number, bits);
        if (msg.readcount >= msg.cursize) break;
        uint32_t payload = (uint8_t)MSG_ReadByte(&msg);
        if (payload > msg.cursize - msg.readcount) break;
        msg.readcount += payload;
        frames++;
        textured += frame.tex.index != 0;
        stats += frame.stat != 0;
    }
    fprintf(stderr, "SV layout: layer=%u bytes=%u frames=%u textured=%u stats=%u\n",
            (unsigned)layer, (unsigned)source->cursize, (unsigned)frames,
            (unsigned)textured, (unsigned)stats);
}

/* The HUD a client's begin authored, or a delayed observer's first record of it, goes out until it arrives (#2997): the
 * game sends each part once, and a lost packet left a guest without its command card, minimap or resource bar. */
void SV_StartBurst(client_t *cl) {
    Netchan_MessageToReliable(&cl->netchan);
    cl->start_burst = Netchan_IsSequenced(&cl->netchan);
}

/* Where the game's next message of `size` bytes to this client goes: behind its start burst while that is still on its
 * way, for a resend of the burst would put the older HUD back over it, and from then on the unreliable message. */
sizeBuf_t *SV_GameMessage(client_t *cl, uint32_t size) {
    sizeBuf_t *reliable = Netchan_Reliable(&cl->netchan);
    if (cl->start_burst && !cl->netchan.inflight_length && !reliable->cursize) cl->start_burst = false;
    return cl->start_burst && size <= reliable->maxsize - reliable->cursize ? reliable : &cl->netchan.message;
}

/* Where a message of the game to one player goes. A window opens and closes once, and its player waits for it: a lost
 * dialog or score screen left a guest looking at a game that was over, black where the map had faded it out (#3240). So
 * windows take the reliable stream, behind the images and fonts they name and in front of the replay's offer, at which
 * a guest's own recording ends. Every other message is replaced by the next of its kind and stays unreliable. */
static sizeBuf_t *SV_UnicastMessage(client_t *cl, sizeBuf_t const *msg) {
    sizeBuf_t *out = SV_ClientMessage(cl, msg->cursize), *reliable = Netchan_Reliable(&cl->netchan);
    bool const lasting = msg->data[0] == svc_window || msg->data[0] == svc_frames; /* frames go out once, as they change */
    if (out != &cl->netchan.message || !lasting || !Netchan_IsSequenced(&cl->netchan)) return out;
    if (msg->cursize <= reliable->maxsize - reliable->cursize) return reliable;
    fprintf(stderr, "PF_Unicast: no room for a window or frames of %u bytes to %s; it goes out once\n", (unsigned)msg->cursize, cl->name);
    return out;
}

void PF_Unicast(edict_t *ent) {
    if (Cvar_Integer("sv_debug_layout", 0)) SV_DebugLayoutMessage(&sv.multicast);
    if (!ent || SV_ReplayCapture(ent, sv.multicast.data, sv.multicast.cursize)) {
        SZ_Clear(&sv.multicast); /* or the replay recorder's STATE took it (game_export.WritePlayerState) */
        return;
    }
    /* Only the exact spawned client edict may receive this message. The old
     * sole-client fallback routed AI/player-slot UI clears to the human client. */
    client_t *client = SV_ClientForEdictRecipient(ent);
    /* Image/font/model indices may have been allocated while authoring this
     * payload. Publish those configstrings first so a client never parses a
     * layout that references a resource slot it has not registered yet; a recorded computer's perspective gets them
     * the same way (SV_ReplayConfigString). */
    SV_QueuePendingConfigStrings();
    if (!client && SV_ReplayComputerEvents(ent, sv.multicast.data, sv.multicast.cursize)) {
        SZ_Clear(&sv.multicast); /* a computer's entity, recorded: what its own client would have received */
        return;
    }
    if (!client) {
        /* Only a player a connection plays is a fault: a computer has no client by design, and every unicast to one
         * was logged (#1346). */
        if (SV_PlayerConnected(ent, ent->client ? ent->client->ps.number : ent->s.player))
            fprintf(stderr, "PF_Unicast: recipient unavailable payload=%u\n", (unsigned)sv.multicast.cursize);
        SZ_Clear(&sv.multicast);
        return;
    }
    /* Every connection on the seat gets it: only the first did, so a shared seat's second player missed its HUD. */
    FOR_SEAT_CLIENTS(ent, cl) {
        /* What follows one machine's selection or camera (its command card, its info panel) is that machine's. */
        if (ent == sv.unicast_view.ent && cl->view != (uint32_t)sv.unicast_view.view) continue;
        /* Coalesce per-tick / ClientBegin unicasts into one packet (flushing before half-buffer so reliable
         * configstrings and the trailing svc_frame still share the same compressed transmission). */
        if (sv.defer_unicast && cl->netchan.message.cursize &&
            cl->netchan.message.cursize + sv.multicast.cursize > MAX_MSGLEN / 2)
            Netchan_Transmit(NS_SERVER, &cl->netchan);
        SV_ReplayKeep(cl, sv.multicast.data, sv.multicast.cursize);
        SZ_Write(SV_UnicastMessage(cl, &sv.multicast), sv.multicast.data, sv.multicast.cursize);
        if (!sv.defer_unicast) Netchan_Transmit(NS_SERVER, &cl->netchan);
    }
    SZ_Clear(&sv.multicast);
}

/* game_import.UnicastView: the game addresses what follows one machine's selection or camera to that machine. */
void PF_UnicastView(edict_t *ent, int32_t view) {
    sv.unicast_view.ent = view < 0 ? NULL : ent, sv.unicast_view.view = view;
}

/* game_import.ViewName: the name the machine playing that view of ent's client connected with. */
cstring_t PF_ViewName(edict_t *ent, int32_t view) {
    FOR_SEAT_CLIENTS(ent, cl) if (cl->view == (uint32_t)view) return cl->name;
    return NULL;
}

/* Name this connection's view of its client to the game (game_export.ClientView). Only a shared seat has more than
 * one view; a client one machine plays never hears of views, so the game runs it as it always did. The replay
 * recorder's perspectives (sv_replay.c) are no connection and see the player as it rests, outside every view. */
void SV_ClientView(client_t const *cl, clientViewEvent_t event) {
    bool const connection = cl >= svs.clients && cl < svs.clients + MAX_CLIENTS;
    if (connection && cl->edict && SV_SeatShared(cl)) ge->ClientView(cl->edict, cl->view, event);
}

/* Whether another live connection plays this client's player: a shared seat (LOBBY_TEAM_SHARED), whose game client
 * stays while one of its connections remains. */
bool SV_SeatShared(client_t const *cl) {
    FOR_LOOP(i, svs.num_clients) {
        client_t const *other = &svs.clients[i];
        if (other != cl && other->state >= cs_connected && SV_ClientPlayerNumber(other) == SV_ClientPlayerNumber(cl))
            return true;
    }
    return false;
}

void SV_WritePayload(sizeBuf_t *msg, uint8_t opcode, sizeBuf_t const *payload) {
    if (!msg || !payload) return;
    MSG_WriteByte(msg, opcode);
    SZ_Write(msg, payload->data, payload->cursize);
}

void SV_Multicast(vec3_t const *origin, multicast_t to) {
    SV_ReplayComputerEvents(NULL, sv.multicast.data, sv.multicast.cursize);
    FOR_LOOP(i, svs.num_clients) {
        client_t *client = &svs.clients[i];
        /* num_clients spans reusable holes; disconnected slots must not retain later multicast payloads. */
        if (client->state != cs_connected && client->state != cs_spawned) continue;
        SZ_Write(SV_ClientMessage(client, sv.multicast.cursize), sv.multicast.data, sv.multicast.cursize);
    }
    SZ_Clear(&sv.multicast);
}


/* Resolve an entity-backed unicast target without assuming that a game's
 * player number is identical to the engine connection slot.  UI/game APIs
 * often pass the connected client's own edict as the recipient; gameplay
 * sounds instead pass a world entity and use its player ownership. */
client_t *SV_ClientForEdictRecipient(edict_t *ent) {
    if (!ent) return NULL;

    FOR_LOOP(i, svs.num_clients) {
        client_t *client = &svs.clients[i];
        if (client->state == cs_spawned && client->edict == ent)
            return client;
    }
    return NULL;
}

/* Whether ent is the player of the server's own (loopback) client, from that client's connect on. The game asks
 * before the client has spawned (a map script's first frames run then), when SV_ClientForEdictRecipient finds no
 * client and signon has not assigned the edict yet; the edict is the game's for the client's lobby player, as signon
 * assigns it. Asking only spawned clients made a script 0.01 s in find no host (Troll And Elves' map chooser). A
 * client without a lobby player (a game started by `map`) is player 0, as signon has it (SV_ClientPlayerNumber); it
 * was nobody's, so such a game's score screen offered no Save Replay (#1007). */
bool SV_ClientIsLocal(edict_t const *ent) {
    FOR_LOOP(i, svs.num_clients) {
        client_t const *cl = &svs.clients[i];
        if (ent && cl->state >= cs_connected && cl->netchan.remote_address.type == NA_LOOPBACK &&
            ge->ClientEntity(SV_ClientPlayerNumber(cl)) == ent)
            return true;
    }
    return false;
}

/* Whether a connection plays ent or player: its edict is ent or publishes player as its game identity (what
 * SV_ClientForEntityRecipient matches), or, before signon binds an edict, its lobby seat is player. The lobby seat
 * stops counting once bound: a campaign may give the human another game player than its seat, and the computer on
 * that seat's number has no client either. A message for a player no connection plays (a computer, an empty slot)
 * has no recipient by design and is dropped quietly (#1346); one for a player a connection plays that found no
 * spawned client (still signing on, an identity that did not resolve; games/warcraft-3/sounds.md) is a fault. */
static bool SV_PlayerConnected(edict_t const *ent, uint32_t player) {
    FOR_LOOP(i, svs.num_clients) {
        client_t const *cl = &svs.clients[i];
        if (cl->state < cs_connected)
            continue;
        if (cl->edict ? cl->edict == ent || (cl->edict->client && cl->edict->client->ps.number == player)
                      : cl->playernum == player)
            return true;
    }
    return false;
}

client_t *SV_ClientForEntityRecipient(edict_t *ent) {
    client_t *client = SV_ClientForEdictRecipient(ent);

    if (client) return client;
    if (!ent) return NULL;
    FOR_LOOP(i, svs.num_clients) {
        client_t *client = &svs.clients[i];
        /* The game may remap campaign players after lobby assignment. Use the
         * same published player identity as snapshots, not the lobby slot. */
        if (client->state == cs_spawned && client->edict && client->edict->client &&
            client->edict->client->ps.number == ent->s.player)
            return client;
    }
    return NULL;
}

/* A sound emitted immediately can outrun its freshly registered filename. Keep the two opcodes in the same
 * payload when the configstring is still pending or UDP's reliable stream hasn't caught up. The normal reliable
 * publication still feeds other recipients and future packets. */
static void SV_SendSoundToClient(client_t *client, uint32_t sound_index, bool immediate) {
    struct netchan *chan = &client->netchan;
    sizeBuf_t *msg = SV_ClientMessage(client, sv.multicast.cursize + 3 + MAX_PATHLEN); /* with its name at its longest */
    uint32_t const index = CS_SOUNDS + sound_index;
    if (sv.state == ss_game && sv.configstrings[index][0] &&
        (!sv.syncstrings[index] || (msg == &chan->message && Netchan_IsSequenced(chan) &&
                                   (chan->inflight_length || Netchan_Reliable(chan)->cursize))))
        SV_AppendConfigString(msg, index);
    SZ_Write(msg, sv.multicast.data, sv.multicast.cursize);
    if (immediate) Netchan_Transmit(NS_SERVER, chan);
}

static uint32_t SV_AllocSoundPlaybackGroup(void) {
    static uint32_t next;
    if (next == UINT32_MAX) {
        fprintf(stderr, "SV_AllocSoundPlaybackGroup: exhausted playback identities\n");
        return 0;
    }
    return ++next;
}

/* Encode one Quake 2-compatible sound event and deliver it to the selected
 * recipients.  CHAN_OWNER is a delivery policy and never crosses the wire. */
void SV_StartSoundPlayback(vec3_t const *origin, edict_t *ent, int channel, int sound_index, float volume,
                           float attenuation, float timeofs, soundPolicy_t const *policy, soundPlayback_t *playback) {
    uint32_t flags = 0, ent_num = 0;
    vec3_t ent_origin;
    vec3_t const *pos = origin;
    bool owner_only = channel & CHAN_OWNER;
    bool reliable = channel & CHAN_RELIABLE;

    if (sound_index <= 0 || sound_index >= MAX_SOUNDS || volume < 0.0f || volume > 1.0f || attenuation < 0.0f ||
        attenuation > 4.0f || timeofs < 0.0f || timeofs > 0.255f) {
        fprintf(stderr, "SV_StartSound: invalid sound=%d volume=%.3f attenuation=%.3f offset=%.3f\n",
                sound_index, volume, attenuation, timeofs);
        return;
    }
    if (ent) {
        ent_num = NUM_FOR_EDICT(ent);
        /* An owner's sound names the player it goes to, which is not where it comes from. Player 0 is edict 0, no
         * source a client takes: a positioned sound started for the local player alone was dropped there. */
        if (!owner_only) flags |= SND_ENT;
        ent_origin = ent->s.origin;
        if (!pos) pos = &ent_origin;
    }
    if (policy) flags |= SND_POLICY;
    else if (SOUND_PRIORITY(channel)) flags |= SND_PRIORITY;
    if (origin) flags |= SND_POS;
    if (volume != DEFAULT_SOUND_PACKET_VOLUME) flags |= SND_VOLUME;
    if (attenuation != DEFAULT_SOUND_PACKET_ATTENUATION) flags |= SND_ATTENUATION;
    if (timeofs > 0.0f) flags |= SND_OFFSET;
    if (playback) {
        if (!playback->group) playback->group = SV_AllocSoundPlaybackGroup();
        if (!playback->group) return;
        flags |= SND_PLAYBACK;
    }

    MSG_WriteByte(&sv.multicast, svc_sound);
    MSG_WriteByte(&sv.multicast, flags);
    MSG_WriteShort(&sv.multicast, sound_index);
    if (flags & SND_VOLUME) MSG_WriteByte(&sv.multicast, (int)(volume * 255.0f));
    if (flags & SND_ATTENUATION) MSG_WriteByte(&sv.multicast, (int)(attenuation * 64.0f));
    if (flags & SND_OFFSET) MSG_WriteByte(&sv.multicast, (int)(timeofs * 1000.0f));
    if (flags & SND_PRIORITY) MSG_WriteShort(&sv.multicast, SOUND_PRIORITY(channel));
    if (flags & SND_POLICY) {
        MSG_WriteLong(&sv.multicast, policy->priority);
        MSG_WriteLong(&sv.multicast, policy->user);
        MSG_WriteLong(&sv.multicast, policy->request);
        MSG_WriteShort(&sv.multicast, policy->flags);
        MSG_WriteShort(&sv.multicast, policy->cooldown_ms);
        MSG_WriteByte(&sv.multicast, policy->group);
        MSG_WriteByte(&sv.multicast, policy->max_channel);
        MSG_WriteByte(&sv.multicast, policy->max_total);
        MSG_WriteByte(&sv.multicast, policy->max_duplicates);
    }
    /* The whole entity number, then the channel: packed into one short as (number << 3) | channel, every number
     * above 8191 lost its top bits and the sound played at another entity. */
    if (flags & SND_ENT) MSG_WriteShort(&sv.multicast, (int)ent_num), MSG_WriteByte(&sv.multicast, channel & 7);
    if (flags & SND_POS) MSG_WritePos(&sv.multicast, pos);
    if (flags & SND_PLAYBACK) {
        MSG_WriteLong(&sv.multicast, playback->group);
        MSG_WriteLong(&sv.multicast, playback->sequence);
        MSG_WriteFloat(&sv.multicast, playback->rate);
        MSG_WriteByte(&sv.multicast, playback->flags);
    }

    if (owner_only) {
        client_t *target = SV_ClientForEntityRecipient(ent);
        if (target) {
            FOR_SEAT_CLIENTS(target->edict, cl) { /* each connection of a shared seat hears its player's sounds */
                /* ...but a reply to one machine's click is that machine's, as its unicasts are (#1391): both heard it */
                if (target->edict == sv.unicast_view.ent && cl->view != (uint32_t)sv.unicast_view.view) continue;
                SV_SendSoundToClient(cl, sound_index, reliable);
            }
        } else if (!ent || SV_PlayerConnected(ent, ent->s.player)) { /* a computer's unit has no listener (#1346) */
            fprintf(stderr, "SV_StartSound: recipient unavailable for player=%u sound=%d\n",
                    ent ? (unsigned)ent->s.player : 0u, sound_index);
        }
    } else {
        FOR_LOOP(i, svs.num_clients)
            if (svs.clients[i].state == cs_spawned && SV_ClientHearsSound(&svs.clients[i], ent, origin))
                SV_SendSoundToClient(&svs.clients[i], sound_index, reliable);
    }
    SZ_Clear(&sv.multicast);
}

void SV_StartSoundPolicy(vec3_t const *origin, edict_t *ent, int channel, int sound_index, float volume,
                         float attenuation, float timeofs, soundPolicy_t const *policy) {
    SV_StartSoundPlayback(origin, ent, channel, sound_index, volume, attenuation, timeofs, policy, NULL);
}

void SV_StartSound(vec3_t const *origin, edict_t *ent, int channel, int sound_index, float volume,
                   float attenuation, float timeofs) {
    SV_StartSoundPolicy(origin, ent, channel, sound_index, volume, attenuation, timeofs, NULL);
}
