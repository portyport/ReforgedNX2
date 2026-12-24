#include "server.h"
#include <stdlib.h>

static bool SV_LobbyEnsureTeams(mapInfo_t *info, uint32_t num_teams) {
    mapTeam_t *teams;

    if (!info) {
        return false;
    }
    if (num_teams <= info->num_teams) {
        return true;
    }
    if (num_teams > MAX_PLAYERS) {
        num_teams = MAX_PLAYERS;
    }
    teams = MemAlloc(sizeof(*teams) * num_teams);
    if (!teams) {
        return false;
    }
    memset(teams, 0, sizeof(*teams) * num_teams);
    if (info->teams && info->num_teams > 0) {
        memcpy(teams, info->teams, sizeof(*teams) * info->num_teams);
        MemFree(info->teams);
    }
    info->teams = teams;
    info->num_teams = num_teams;
    return true;
}

static void SV_LobbyClearPlayerTeams(mapInfo_t *info, uint32_t player) {
    if (!info || !info->teams || player >= MAX_PLAYERS) {
        return;
    }
    FOR_LOOP(i, info->num_teams) {
        info->teams[i].playerMasks &= ~(1u << player);
    }
}

/* A map player into a team of its own choosing, out of the one it was in; the teams grow to hold it. The lobby's
 * slots and the game's Test Map slots (gi.MovePlayerToTeam, g_test_map.c) both seat teams through it. */
void SV_LobbyMovePlayerToTeam(mapInfo_t *info, uint32_t player, uint32_t team) {
    if (!info || player >= MAX_PLAYERS || team >= MAX_PLAYERS) {
        return;
    }
    if (!SV_LobbyEnsureTeams(info, team + 1)) {
        return;
    }
    SV_LobbyClearPlayerTeams(info, player);
    info->teams[team].playerMasks |= 1u << player;
}

static uint32_t SV_LobbyMapPlayerTeam(mapInfo_t const *info, uint32_t player) {
    if (!info || !info->teams || player >= MAX_PLAYERS) {
        return player;
    }
    FOR_LOOP(i, info->num_teams) {
        if (info->teams[i].playerMasks & (1u << player)) {
            return i;
        }
    }
    return player;
}

static cstring_t SV_LobbyBaseName(cstring_t path) {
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

static void SV_LobbySanitizeText(cstring_t in, string_t out, uint32_t out_size) {
    uint32_t write = 0;

    if (!out || out_size == 0) {
        return;
    }
    out[0] = '\0';
    if (!in) {
        return;
    }
    for (; *in && write + 1 < out_size; in++) {
        unsigned char c = (unsigned char)*in;

        if (c == '\\' || c == '"' || c == '\n' || c == '\r') {
            c = ' ';
        }
        if (c < 32) {
            continue;
        }
        out[write++] = (char)c;
    }
    out[write] = '\0';
}

/* One "\\key\\value" from a connect request's userinfo; empty when absent. */
cstring_t SV_UserinfoValue(cstring_t userinfo, cstring_t key, string_t out, uint32_t out_size) {
    uint32_t key_len;

    if (!out || out_size == 0) {
        return "";
    }
    out[0] = '\0';
    if (!userinfo || !key || !key[0]) {
        return out;
    }
    key_len = (uint32_t)strlen(key);
    for (cstring_t p = userinfo; *p;) {
        cstring_t k;
        cstring_t v;
        uint32_t len = 0;

        if (*p == '\\') {
            p++;
        }
        k = p;
        while (*p && *p != '\\') {
            p++;
        }
        if ((uint32_t)(p - k) != key_len || strncmp(k, key, key_len)) {
            if (*p == '\\') {
                p++;
            }
            while (*p && *p != '\\') {
                p++;
            }
            continue;
        }
        if (*p == '\\') {
            p++;
        }
        v = p;
        while (v[len] && v[len] != '\\' && len + 1 < out_size) {
            len++;
        }
        memcpy(out, v, len);
        out[len] = '\0';
        return out;
    }
    return out;
}

static playerType_t SV_LobbySlotPlayerType(lobbySlot_t const *slot) {
    if (!slot) {
        return kPlayerTypeNone;
    }
    if (slot->type == LOBBY_SLOT_COMPUTER) {
        return kPlayerTypeComputer;
    }
    if (slot->type == LOBBY_SLOT_HUMAN && slot->occupied) {
        return kPlayerTypeHuman;
    }
    return kPlayerTypeNone;
}

static cstring_t SV_LobbySlotTypeName(lobbySlotType_t type) {
    switch (type) {
        case LOBBY_SLOT_OPEN: return "open";
        case LOBBY_SLOT_HUMAN: return "human";
        case LOBBY_SLOT_COMPUTER: return "computer";
        case LOBBY_SLOT_CLOSED: return "closed";
    }
    return "unknown";
}

static cstring_t SV_PlayerTypeName(playerType_t type) {
    switch (type) {
        case kPlayerTypeNone: return "none";
        case kPlayerTypeHuman: return "human";
        case kPlayerTypeComputer: return "computer";
        case kPlayerTypeNeutral: return "neutral";
        case kPlayerTypeRescuable: return "rescuable";
    }
    return "unknown";
}

static void SV_LobbySendChat(client_t *client, uint32_t clientnum, uint32_t sender_client, cstring_t text) {
    uint8_t payload_buf[MAX_MSGLEN];
    sizeBuf_t payload;

    if (!client || !text || !text[0]) {
        return;
    }
    if (client->state != cs_connected && client->state != cs_spawned) {
        return;
    }
    SZ_Init(&payload, payload_buf, sizeof(payload_buf));
    MSG_WriteByte(&payload, clientnum == sender_client ? 1 : 0);
    MSG_WriteString(&payload, text);
    SV_WritePayload(&client->netchan.message, svc_lobby_chat, &payload);
    Netchan_MessageToReliable(&client->netchan);
    Netchan_Transmit(NS_SERVER, &client->netchan);
}

static void SV_LobbyClearClientAssignment(uint32_t clientnum) {
    client_t *cl;

    if (clientnum >= svs.num_clients) {
        return;
    }
    cl = &svs.clients[clientnum];
    cl->lobby_slot = MAX_PLAYERS;
    cl->playernum = MAX_PLAYERS;
}

/* Release a departing client's lobby slot while keeping its map-player policy available for reassignment. */
void SV_LobbyRemoveClient(uint32_t clientnum) {
    bool changed = false;
    if (clientnum >= svs.num_clients) return;
    if (svs.lobby.active) {
        FOR_LOOP(i, svs.lobby.slot_count) {
            lobbySlot_t *slot = &svs.lobby.slots[i];
            if (!slot->occupied || slot->client != clientnum) continue;
            slot->occupied = false;
            slot->client = MAX_CLIENTS;
            if (slot->type == LOBBY_SLOT_HUMAN) {
                slot->type = LOBBY_SLOT_OPEN;
                snprintf(slot->name, sizeof(slot->name), "Open");
            }
            changed = true;
        }
    }
    SV_LobbyClearClientAssignment(clientnum);
    if (changed) {
        svs.lobby.revision++;
        SV_LobbyBroadcastSetup();
    }
}

/* Seats a client in a slot as its human player; the caller has freed the client's old slot. */
bool SV_LobbyAssignClientToSlot(uint32_t clientnum, uint32_t slotnum) {
    client_t *cl;
    lobbySlot_t *slot;

    if (clientnum >= svs.num_clients || slotnum >= MAX_PLAYERS) {
        return false;
    }
    cl = &svs.clients[clientnum];
    slot = &svs.lobby.slots[slotnum];
    if (!slot->visible || slot->map_player >= MAX_PLAYERS) {
        return false;
    }
    /* A player taking an open slot gets the first colour nobody plays, as 1.29.2 gives a joining guest (issue #635):
     * the colour the open slot showed may be another player's by now. A map that fixes the colours keeps the slot's. */
    if (slot->type == LOBBY_SLOT_OPEN && (slot->picks & LOBBY_PICK_COLOR) && slot->team != LOBBY_TEAM_OBSERVER)
        slot->color = SV_LobbyFreeColor(slotnum);
    slot->occupied = true;
    slot->client = clientnum;
    slot->type = LOBBY_SLOT_HUMAN;
    snprintf(slot->name, sizeof(slot->name), "%s", cl->name[0] ? cl->name : "Player");
    cl->lobby_slot = slotnum;
    cl->playernum = slot->map_player;
    return true;
}

static bool SV_LobbyClientAssigned(uint32_t clientnum) {
    FOR_LOOP(i, svs.lobby.slot_count) {
        lobbySlot_t const *slot = &svs.lobby.slots[i];

        if (slot->visible && slot->occupied && slot->client == clientnum) {
            return true;
        }
    }
    return false;
}

/* The display name a connect request asks for, as the lobby shows it; a rejoin must repeat the same name. */
void SV_UserinfoName(cstring_t userinfo, string_t out, uint32_t out_size) {
    UINAME raw_name;

    SV_UserinfoValue(userinfo, "name", raw_name, sizeof(raw_name));
    if (!raw_name[0]) snprintf(raw_name, sizeof(raw_name), "%s", Cvar_String("name", "Player"));
    SV_LobbySanitizeText(raw_name, out, out_size);
    if (!out[0]) snprintf(out, out_size, "Player");
}

void SV_LobbyClientInit(client_t *cl, cstring_t userinfo) {
    if (!cl) {
        return;
    }
    cl->playernum = MAX_PLAYERS;
    cl->lobby_slot = MAX_PLAYERS;
    snprintf(cl->userinfo, sizeof(cl->userinfo), "%s", userinfo ? userinfo : "");
    SV_UserinfoName(userinfo, cl->name, sizeof(cl->name));
}

void SV_LobbyInit(cstring_t mapFilename) {
    memset(&svs.lobby, 0, sizeof(svs.lobby));
    svs.lobby.active = true;
    snprintf(svs.lobby.map_path, sizeof(svs.lobby.map_path), "%s", mapFilename ? mapFilename : "");
    snprintf(svs.lobby.map_name, sizeof(svs.lobby.map_name), "%s", SV_LobbyBaseName(mapFilename));
    svs.lobby.game_speed = (uint32_t)Cvar_Integer("sv_game_speed", 2);
    svs.lobby.local_slot = MAX_PLAYERS;
}

bool SV_LobbyAssignClient(uint32_t clientnum, bool host) {
    uint32_t fallback = MAX_PLAYERS;

    if (!svs.lobby.active || clientnum >= svs.num_clients) {
        return true;
    }
    if (SV_LobbyClientAssigned(clientnum)) {
        return true;
    }
    FOR_LOOP(i, svs.lobby.slot_count) {
        lobbySlot_t const *slot = &svs.lobby.slots[i];

        if (!slot->visible || slot->occupied) {
            continue;
        }
        if (host && slot->type == LOBBY_SLOT_HUMAN) {
            return SV_LobbyAssignClientToSlot(clientnum, i);
        }
        if (slot->type == LOBBY_SLOT_OPEN && fallback == MAX_PLAYERS) {
            fallback = i;
        }
    }
    if (fallback != MAX_PLAYERS) {
        return SV_LobbyAssignClientToSlot(clientnum, fallback);
    }
    return false;
}

void SV_LobbyWriteSetup(client_t *cl) {
    uint8_t payload_buf[MAX_MSGLEN];
    sizeBuf_t payload;
    uint32_t local_slot = cl ? cl->lobby_slot : MAX_PLAYERS;

    if (!cl) {
        return;
    }
    SZ_Init(&payload, payload_buf, sizeof(payload_buf));
    MSG_WriteString(&payload, svs.lobby.map_path);
    MSG_WriteString(&payload, svs.lobby.map_name);
    MSG_WriteByte(&payload, (int)svs.lobby.game_speed);
    MSG_WriteLong(&payload, (int)svs.lobby.options);
    MSG_WriteByte(&payload, (int)svs.lobby.slot_count);
    MSG_WriteByte(&payload, local_slot < MAX_PLAYERS ? (int)local_slot : 255);
    MSG_WriteLong(&payload, (int)svs.lobby.revision);
    MSG_WriteByte(&payload, svs.lobby.starting ? 1 : 0);
    MSG_WriteByte(&payload, (int)svs.lobby.countdown);
    MSG_WriteByte(&payload, (int)svs.lobby.teams);
    FOR_LOOP(i, svs.lobby.slot_count) {
        lobbySlot_t const *slot = &svs.lobby.slots[i];

        MSG_WriteByte(&payload, slot->visible ? 1 : 0);
        MSG_WriteByte(&payload, slot->occupied ? 1 : 0);
        MSG_WriteByte(&payload, slot->visible && slot->client < MAX_CLIENTS ? (int)slot->client : 255);
        MSG_WriteByte(&payload, slot->visible && slot->map_player < MAX_PLAYERS ? (int)slot->map_player : 255);
        MSG_WriteByte(&payload, (int)slot->type);
        MSG_WriteByte(&payload, (int)slot->race);
        MSG_WriteByte(&payload, (int)slot->team);
        MSG_WriteByte(&payload, (int)slot->color);
        MSG_WriteByte(&payload, (int)slot->difficulty);
        MSG_WriteByte(&payload, (int)slot->handicap);
        MSG_WriteByte(&payload, (int)slot->picks);
        MSG_WriteString(&payload, slot->name);
    }
    SV_WritePayload(&cl->netchan.message, svc_lobby_setup, &payload);
    /* Fix (#2997): the setup is sent only when the lobby changes. A guest that missed the one naming its map never
     * confirmed it, and the host could not start. */
    Netchan_MessageToReliable(&cl->netchan);
}

void SV_LobbyBroadcastSetup(void) {
    SV_LobbyUpdateWaiting();
    if (sv.state != ss_lobby || !svs.lobby.active) {
        return;
    }
    FOR_LOOP(i, svs.num_clients) {
        client_t *cl = &svs.clients[i];

        if (cl->state != cs_connected && cl->state != cs_spawned) {
            continue;
        }
        SV_LobbyWriteSetup(cl);
        Netchan_Transmit(NS_SERVER, &cl->netchan);
    }
}

void SV_LobbySetConfig(uint32_t speed, uint32_t slots, cstring_t map_name) {
    if (!svs.lobby.active || svs.lobby.starting) { /* the start countdown keeps the lobby as it was at Start */
        return;
    }
    if (slots > MAX_PLAYERS) {
        slots = MAX_PLAYERS;
    }
    char speed_text[16];
    svs.lobby.game_speed = speed;
    snprintf(speed_text, sizeof(speed_text), "%u", (unsigned)speed);
    Cvar_Set("sv_game_speed", speed_text);
    svs.lobby.slot_count = slots;
    SV_LobbySanitizeText(map_name && map_name[0] ? map_name : SV_LobbyBaseName(svs.lobby.map_path),
                         svs.lobby.map_name,
                         sizeof(svs.lobby.map_name));
    svs.lobby.revision++;
}

/* The host's game options; like the slots they are fixed once the start countdown runs. */
void SV_LobbySetOptions(uint32_t options) {
    if (!svs.lobby.active || svs.lobby.starting) return;
    svs.lobby.options = options;
    svs.lobby.revision++;
}

/* Whether `clientnum` is the listen server's local loopback host client, whose slot cannot be overwritten or kicked. */
static bool SV_LobbyIsLocalClient(uint32_t clientnum) {
    return clientnum < svs.num_clients &&
           svs.clients[clientnum].state >= cs_connected &&
           svs.clients[clientnum].netchan.remote_address.type == NA_LOOPBACK;
}

void SV_LobbySetSlot(uint32_t slotnum, lobbySlot_t const *config) {
    lobbySlot_t old;
    lobbySlot_t *slot;
    uint32_t kick_client = MAX_CLIENTS;

    if (!svs.lobby.active || !config || slotnum >= MAX_PLAYERS) {
        return;
    }
    /* Both go out as one byte each, and a handicap of 0 would leave the player's units without hit points. */
    if (config->handicap < 1 || config->handicap > 100 || config->difficulty > 255) {
        fprintf(stderr, "SV_LobbySetSlot: slot %u refused: handicap %u%% (1..100) or difficulty %u (0..255)\n",
                (unsigned)slotnum, (unsigned)config->handicap, (unsigned)config->difficulty);
        return;
    }
    if (!SV_LobbyCountdownAllows(&svs.lobby.slots[slotnum], config)) {
        fprintf(stderr, "SV_LobbySetSlot: slot %u is locked while the game starts\n", (unsigned)slotnum);
        return;
    }
    if (svs.lobby.slots[slotnum].occupied && SV_LobbyIsLocalClient(svs.lobby.slots[slotnum].client) &&
        (config->type != LOBBY_SLOT_HUMAN || !config->visible)) {
        fprintf(stderr, "SV_LobbySetSlot: slot %u refused: cannot replace the host's own slot\n", (unsigned)slotnum);
        return;
    }
    if (slotnum >= svs.lobby.slot_count) {
        svs.lobby.slot_count = slotnum + 1;
    }
    slot = &svs.lobby.slots[slotnum];
    old = *slot;
    *slot = *config;
    slot->client = old.client;
    slot->occupied = old.occupied;
    slot->picks = old.picks; /* only lobby_picks sets what the slot's player may change */
    if (slot->type != LOBBY_SLOT_HUMAN || !slot->visible || !old.occupied) {
        slot->occupied = false;
        slot->client = MAX_CLIENTS;
        if (old.occupied) {
            /* Previously only cleared cl->lobby_slot, leaving displaced guests connected and stranded in the lobby
             * (#2817); drop remote guests after updating the slot so SV_LobbyRemoveClient keeps the new slot type. */
            kick_client = old.client;
        }
    } else if (old.occupied && old.client < svs.num_clients) {
        client_t *cl = &svs.clients[old.client];

        slot->map_player = config->map_player;
        cl->lobby_slot = slotnum;
        cl->playernum = slot->map_player;
        snprintf(slot->name, sizeof(slot->name), "%s", cl->name[0] ? cl->name : config->name);
    }
    if (slot->type == LOBBY_SLOT_HUMAN && !slot->occupied) {
        SV_LobbyAssignClient(0, true);
    }
    if (slot->type == LOBBY_SLOT_OPEN) {
        slot->occupied = false;
        slot->client = MAX_CLIENTS;
    }
    if (!slot->name[0]) {
        snprintf(slot->name, sizeof(slot->name), "%s",
                 slot->type == LOBBY_SLOT_COMPUTER ? "Computer" :
                 slot->type == LOBBY_SLOT_CLOSED ? "Closed" :
                 slot->type == LOBBY_SLOT_HUMAN ? "Player" : "Open");
    }
    svs.lobby.revision++;
    if (kick_client < svs.num_clients) {
        client_t *kicked = &svs.clients[kick_client];

        SV_LobbyClearClientAssignment(kick_client);
        if (kicked->state == cs_connected || kicked->state == cs_spawned) {
            fprintf(stderr, "SV_LobbySetSlot: kicking client %u (%s) from slot %u (%s)\n",
                    (unsigned)kick_client, kicked->name[0] ? kicked->name : "Player",
                    (unsigned)slotnum, SV_LobbySlotTypeName(slot->type));
            SV_DropClient(kicked);
        }
        SV_LobbyUpdateWaiting();
    }
}

/* The lobby's name for a map player, over the W3I's ("Player 1"); an empty name keeps the map's. */
static void SV_LobbyNamePlayer(mapPlayer_t *player, cstring_t name) {
    if (!name[0]) return;
    SAFE_DELETE(player->playerName, MemFree);
    player->playerName = MemAlloc(strlen(name) + 1);
    memcpy(player->playerName, name, strlen(name) + 1);
}

/* A slot on LOBBY_TEAM_OBSERVER: its player watches from the slot's map player, which spawns nothing (type none, in
 * no team), and the game reads lobbyObserver. An open observer row seats nobody. */
static void SV_LobbySeatObserver(mapInfo_t *info, lobbySlot_t const *slot) {
    mapPlayer_t *player = &info->players[slot->map_player];
    SV_LobbyClearPlayerTeams(info, slot->map_player);
    player->playerType = kPlayerTypeNone, player->lobbyResolved = true;
    player->lobbyObserver = SV_LobbySlotPlayerType(slot) == kPlayerTypeHuman;
    if (player->lobbyObserver) SV_LobbyNamePlayer(player, slot->name);
}

void SV_ApplyLobbySettings(mapInfo_t *info) {
    if (!info) {
        return;
    }
    FOR_LOOP(i, MAX_PLAYERS) {
        info->players[i].color = i;
        info->players[i].lobbyResolved = info->players[i].lobbyObserver = false;
        info->players[i].handicap = info->players[i].difficulty = 0; /* no slot chose: the game's defaults */
    }
    info->lobbyOptions = 0; /* no lobby: the map plays with no option set */
    if (!svs.lobby.active || svs.lobby.slot_count == 0) {
        return;
    }
    info->lobbyOptions = svs.lobby.options;
    FOR_LOOP(i, MAX_PLAYERS) {
        if (info->players[i].used &&
            info->players[i].playerType != kPlayerTypeNeutral &&
            info->players[i].playerType != kPlayerTypeRescuable) {
            info->players[i].playerType = kPlayerTypeNone;
            info->players[i].lobbyResolved = true;
            SV_LobbyClearPlayerTeams(info, i);
        }
    }
    FOR_LOOP(slotnum, svs.lobby.slot_count) {
        lobbySlot_t const *slot = &svs.lobby.slots[slotnum];
        mapPlayer_t *player;
        playerType_t type;

        /* A shared row's player is the row's that plays the map player; its own name, race and type are not the
         * map's. */
        if (!slot->visible || slot->map_player >= MAX_PLAYERS || slot->team == LOBBY_TEAM_SHARED) {
            continue;
        }
        player = &info->players[slot->map_player];
        if (!player->used && slot->team != LOBBY_TEAM_OBSERVER) {
            continue; /* an observer's row may hold a map player the map does not use */
        }
        type = SV_LobbySlotPlayerType(slot);
        fprintf(stderr,
                "  lobby slot %u: visible=%d occupied=%d client=%u map_player=%u slot_type=%s applied_type=%s race=%u team=%u color=%u difficulty=%u handicap=%u name=\"%s\"\n",
                (unsigned)slotnum,
                slot->visible ? 1 : 0,
                slot->occupied ? 1 : 0,
                (unsigned)slot->client,
                (unsigned)slot->map_player,
                SV_LobbySlotTypeName(slot->type),
                SV_PlayerTypeName(type),
                (unsigned)slot->race,
                (unsigned)slot->team,
                (unsigned)slot->color,
                (unsigned)slot->difficulty,
                (unsigned)slot->handicap,
                slot->name);
        if (slot->team == LOBBY_TEAM_OBSERVER) {
            SV_LobbySeatObserver(info, slot);
            continue;
        }
        player->playerType = type;
        player->lobbyResolved = true;
        player->playerRace = slot->race;
        player->color = slot->color % MAX_CLIENTS;
        player->handicap = slot->handicap;
        player->difficulty = slot->difficulty;
        SV_LobbyNamePlayer(player, slot->name);
        if (type == kPlayerTypeNone) {
            SV_LobbyClearPlayerTeams(info, slot->map_player);
        } else {
            SV_LobbyMovePlayerToTeam(info, slot->map_player, slot->team);
        }
    }
    FOR_LOOP(i, MAX_PLAYERS) {
        mapPlayer_t const *player = &info->players[i];

        if (!player->used && player->playerType == kPlayerTypeNone) {
            continue;
        }
        fprintf(stderr,
                "  map player %u: used=%d type=%s race=%u team=%u color=%u start=(%.1f %.1f) name=\"%s\"\n",
                (unsigned)i,
                player->used ? 1 : 0,
                SV_PlayerTypeName(player->playerType),
                (unsigned)player->playerRace,
                (unsigned)SV_LobbyMapPlayerTeam(info, i),
                (unsigned)player->color,
                player->startingPosition.x,
                player->startingPosition.y,
                player->playerName ? player->playerName : "");
    }
}

void SV_LobbyBroadcastChatFrom(uint32_t sender_client, cstring_t sender, cstring_t text) {
    char clean_sender[64];
    char clean_text[256];
    char line[384];

    if (sv.state != ss_lobby || !text || !text[0]) {
        return;
    }
    SV_LobbySanitizeText(text, clean_text, sizeof(clean_text));
    if (!clean_text[0]) {
        return;
    }
    if (sender && sender[0]) {
        SV_LobbySanitizeText(sender, clean_sender, sizeof(clean_sender));
        snprintf(line, sizeof(line), "%s: %s", clean_sender[0] ? clean_sender : "Player", clean_text);
    } else {
        /* Unprefixed system/status notice (e.g. map transfer): keep server game-neutral without fake speaker name. */
        snprintf(line, sizeof(line), "%s", clean_text);
    }
    FOR_LOOP(i, svs.num_clients) {
        SV_LobbySendChat(&svs.clients[i], i, sender_client, line);
    }
}

void SV_LobbyBroadcastChat(cstring_t sender, cstring_t text) {
    SV_LobbyBroadcastChatFrom(MAX_CLIENTS, sender, text);
}

/* Host-side lobby_say: use client 0's player name (previously hardcoded "Player", diverging from the host's slot). */
void SV_LobbySayHost(cstring_t text) {
    cstring_t const sender = svs.num_clients && svs.clients[0].name[0] ? svs.clients[0].name : Cvar_String("name", "Player");
    SV_LobbyBroadcastChatFrom(0, sender, text);
}

#ifndef TOOL_COMMON_NO_MPQ
static void SV_LobbySay_f(void) {
    SV_LobbySayHost(Cmd_ArgsFrom(1));
}

static void SV_LobbyConfig_f(void) {
    uint32_t speed;
    uint32_t slots;

    if (Cmd_Argc() < 4) {
        fprintf(stderr, "usage: lobby_config <speed> <slots> <map_name>\n");
        return;
    }
    speed = (uint32_t)atoi(Cmd_Argv(1));
    slots = (uint32_t)atoi(Cmd_Argv(2));
    SV_LobbySetConfig(speed, slots, Cmd_ArgsFrom(3));
    SV_LobbyBroadcastSetup();
}

static void SV_LobbyOptions_f(void) {
    if (Cmd_Argc() != 2) {
        fprintf(stderr, "usage: lobby_options <bits>\n");
        return;
    }
    SV_LobbySetOptions((uint32_t)strtoul(Cmd_Argv(1), NULL, 0));
    SV_LobbyBroadcastSetup();
}

static void SV_LobbySlot_f(void) {
    lobbySlot_t slot;
    uint32_t slotnum;

    if (Cmd_Argc() < 11) {
        fprintf(stderr, "usage: lobby_slot <slot> <visible> <map_player> <type> <race> <team> <color> <difficulty> "
                        "<handicap> <name>\n");
        return;
    }
    memset(&slot, 0, sizeof(slot));
    slotnum = (uint32_t)atoi(Cmd_Argv(1));
    slot.visible = atoi(Cmd_Argv(2)) != 0;
    slot.map_player = (uint32_t)atoi(Cmd_Argv(3));
    slot.type = (lobbySlotType_t)atoi(Cmd_Argv(4));
    slot.race = (playerRace_t)atoi(Cmd_Argv(5));
    slot.team = (uint32_t)atoi(Cmd_Argv(6));
    slot.color = (uint32_t)atoi(Cmd_Argv(7));
    slot.difficulty = (uint32_t)atoi(Cmd_Argv(8));
    slot.handicap = (uint32_t)atoi(Cmd_Argv(9));
    slot.client = MAX_CLIENTS;
    SV_LobbySanitizeText(Cmd_ArgsFrom(10), slot.name, sizeof(slot.name));
    SV_LobbySetSlot(slotnum, &slot);
    SV_LobbyBroadcastSetup();
}
#endif

void SV_LobbyAddCommands(void) {
#ifndef TOOL_COMMON_NO_MPQ
    Cmd_AddCommand("lobby_config", SV_LobbyConfig_f);
    Cmd_AddCommand("lobby_slot", SV_LobbySlot_f);
    Cmd_AddCommand("lobby_options", SV_LobbyOptions_f);
    Cmd_AddCommand("lobby_picks", SV_LobbyPicks_f);
    Cmd_AddCommand("lobby_say", SV_LobbySay_f);
    Cmd_AddCommand("lobby_countdown", SV_LobbyCountdown_f);
    Cmd_AddCommand("lobby_load", SV_LobbyLoad_f);
#endif
}
