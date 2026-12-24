/*
 * sv_lobby_picks.c -- what each player sets on its own lobby slot. Retail 1.29.2 lets every player pick its own race,
 * team, colour and handicap unless the map fixes them, and refuses a colour another player holds (measured, issue
 * #572; docs/architecture/lobby-picks.md). The host's game decides per slot what its player may pick and how many
 * teams there are (lobby_picks, after its slots); a guest asks for its own slot with lobby_pick, and the server checks
 * the request against that, the colours in play and the countdown before every player gets the slot.
 */
#include "server.h"
#include <stdlib.h>

/* The host's game says what each slot's own player may change (LOBBY_PICK_*) and how many teams there are. */
void SV_LobbySetPicks(uint32_t teams, uint32_t const *picks, uint32_t count) {
    if (!svs.lobby.active || teams > MAX_PLAYERS || count > MAX_PLAYERS) {
        fprintf(stderr, "SV_LobbySetPicks: refused: %u teams, %u slots (most %u each)\n", (unsigned)teams,
                (unsigned)count, (unsigned)MAX_PLAYERS);
        return;
    }
    svs.lobby.teams = teams;
    FOR_LOOP(i, count) svs.lobby.slots[i].picks = picks[i];
    svs.lobby.revision++;
}

/* Whether another slot plays in this colour: a computer, or a human slot a player holds. An open slot holds none, and
 * neither does an observer's or a shared row's (its colour is the row's it shares). */
static bool SV_LobbyColorHeld(uint32_t slotnum, uint32_t color) {
    FOR_LOOP(i, svs.lobby.slot_count) {
        lobbySlot_t const *slot = &svs.lobby.slots[i];
        bool const plays = slot->team != LOBBY_TEAM_OBSERVER && slot->team != LOBBY_TEAM_SHARED &&
                           (slot->type == LOBBY_SLOT_COMPUTER || (slot->type == LOBBY_SLOT_HUMAN && slot->occupied));
        if (i != slotnum && slot->visible && plays && slot->color == color) return true;
    }
    return false;
}

/* The first player colour no other slot plays, for a slot that gets a new player; its own when all are taken. */
uint32_t SV_LobbyFreeColor(uint32_t slotnum) {
    FOR_LOOP(color, MAP_WIDE_PLAYER_SLOTS)
        if (!SV_LobbyColorHeld(slotnum, color)) return color;
    return svs.lobby.slots[slotnum].color;
}

/* Whether the slot's player may move to `team`: one of the lobby's teams with LOBBY_PICK_TEAM, the observers' with
 * LOBBY_PICK_OBSERVE. */
static bool SV_LobbyMayJoinTeam(lobbySlot_t const *slot, uint32_t team) {
    return team == LOBBY_TEAM_OBSERVER ? slot->picks & LOBBY_PICK_OBSERVE
                                       : (slot->picks & LOBBY_PICK_TEAM) && team < svs.lobby.teams;
}

/* What makes a guest's pick refused, or NULL: each field it changes must be one the host's game left open, the team
 * one of the lobby's (or the observers'), the colour one nobody else plays and the race one of playerRace_t's. */
static cstring_t SV_LobbyPickRefusal(uint32_t clientnum, uint32_t slotnum, lobbySlot_t const *pick) {
    lobbySlot_t const *slot = &svs.lobby.slots[slotnum < MAX_PLAYERS ? slotnum : 0];

    if (sv.state != ss_lobby || !svs.lobby.active || slotnum >= svs.lobby.slot_count || !slot->occupied ||
        slot->client != clientnum || slot->type != LOBBY_SLOT_HUMAN)
        return "the player holds no slot in a lobby";
    if (pick->race != slot->race && (!(slot->picks & LOBBY_PICK_RACE) || pick->race > kPlayerRaceNightElf))
        return "race";
    if (pick->team != slot->team && !SV_LobbyMayJoinTeam(slot, pick->team))
        return "team";
    if (pick->color != slot->color && (!(slot->picks & LOBBY_PICK_COLOR) || pick->color >= MAP_WIDE_PLAYER_SLOTS))
        return "colour";
    /* A player back from the observers plays its colour again on a free map, so it must be one nobody else plays.
     * Under custom forces (LOBBY_PICK_SEAT) SV_LobbyMoveSeat moves into a force slot instead of reusing the observer
     * row's colour, so another slot holding that colour must not block returning from Observers. */
    if ((pick->color != slot->color || (slot->team == LOBBY_TEAM_OBSERVER && !(slot->picks & LOBBY_PICK_SEAT))) &&
        pick->team != LOBBY_TEAM_OBSERVER && SV_LobbyColorHeld(slotnum, pick->color))
        return "colour";
    if (pick->handicap != slot->handicap && !(slot->picks & LOBBY_PICK_HANDICAP))
        return "handicap";
    return NULL;
}

/* A team that belongs to its slots (LOBBY_PICK_SEAT, a map's custom forces): the player moves to the team's first open
 * slot and leaves its own open, as 1.29.2 does on WarChasers (issue #634); its own team gives the next open slot after
 * its own, wrapping (1.29.2's Team popup, WarChasers 1->2->3->4->1, issue #1204). Closed, computer and taken slots are
 * never open. A team without an open slot is refused, and so is any move once Start locked the lobby. The new slot
 * keeps the race, colour and handicap the host set for it. */
static bool SV_LobbyMoveSeat(uint32_t clientnum, uint32_t from, uint32_t team) {
    lobbySlot_t *own = &svs.lobby.slots[from];
    uint32_t const start = team == own->team ? from + 1 : 0;

    FOR_LOOP(step, svs.lobby.starting ? 0 : svs.lobby.slot_count) {
        uint32_t const i = (start + step) % svs.lobby.slot_count;
        if (!svs.lobby.slots[i].visible || svs.lobby.slots[i].type != LOBBY_SLOT_OPEN || svs.lobby.slots[i].team != team)
            continue;
        own->occupied = false, own->client = MAX_CLIENTS, own->type = LOBBY_SLOT_OPEN;
        snprintf(own->name, sizeof(own->name), "Open");
        svs.lobby.revision++;
        return SV_LobbyAssignClientToSlot(clientnum, i);
    }
    fprintf(stderr, "SV_LobbyPick: client %u's move refused: team %u has no open slot%s\n", (unsigned)clientnum,
            (unsigned)team, svs.lobby.starting ? " while the game starts" : "");
    return false;
}

/* A guest's own race, team, colour and handicap. SV_LobbySetSlot still checks the handicap's range and the start
 * countdown's locks; a refused pick leaves the slot as it was, and the guest's screen keeps showing what it got. */
bool SV_LobbyPick(uint32_t clientnum, lobbySlot_t const *pick) {
    uint32_t const slotnum = clientnum < svs.num_clients ? svs.clients[clientnum].lobby_slot : MAX_PLAYERS;
    cstring_t const refusal = SV_LobbyPickRefusal(clientnum, slotnum, pick);
    lobbySlot_t config;

    if (refusal) {
        fprintf(stderr, "SV_LobbyPick: client %u's pick refused: %s\n", (unsigned)clientnum, refusal);
        return false;
    }
    if (pick->team != svs.lobby.slots[slotnum].team && (svs.lobby.slots[slotnum].picks & LOBBY_PICK_SEAT))
        return SV_LobbyMoveSeat(clientnum, slotnum, pick->team);
    config = svs.lobby.slots[slotnum];
    config.race = pick->race, config.team = pick->team, config.color = pick->color, config.handicap = pick->handicap;
    SV_LobbySetSlot(slotnum, &config);
    config = svs.lobby.slots[slotnum];
    return config.race == pick->race && config.team == pick->team && config.color == pick->color &&
           config.handicap == pick->handicap;
}

/* A player's move within the map's forces (lobby_seat): to `team`'s first open slot, or for its own team the next one.
 * A move is its own command so that a lobby_pick of the slot's own team (a race, a handicap, the same settings again)
 * never moves anyone. Only a seated player whose slot has LOBBY_PICK_SEAT moves: a saved game's lobby has no picks. */
bool SV_LobbySeat(uint32_t clientnum, uint32_t team) {
    uint32_t const slotnum = clientnum < svs.num_clients ? svs.clients[clientnum].lobby_slot : MAX_PLAYERS;
    lobbySlot_t pick = svs.lobby.slots[slotnum < MAX_PLAYERS ? slotnum : 0];
    cstring_t refusal = (pick.team = team, SV_LobbyPickRefusal(clientnum, slotnum, &pick));

    if (!refusal && (!(pick.picks & LOBBY_PICK_SEAT) || !SV_LobbyMayJoinTeam(&pick, team)))
        refusal = "the slot's team is not a seat to move between";
    if (refusal) {
        fprintf(stderr, "SV_LobbySeat: client %u's move refused: %s\n", (unsigned)clientnum, refusal);
        return false;
    }
    return SV_LobbyMoveSeat(clientnum, slotnum, team);
}

#ifndef TOOL_COMMON_NO_MPQ
/* lobby_picks <teams> <picks of slot 0> <picks of slot 1> ...: the host's game, after its lobby_slot lines. */
void SV_LobbyPicks_f(void) {
    uint32_t picks[MAX_PLAYERS] = { 0 };
    uint32_t const count = Cmd_Argc() > 2 ? MIN((uint32_t)Cmd_Argc() - 2, MAX_PLAYERS) : 0;

    if (Cmd_Argc() < 2) {
        fprintf(stderr, "usage: lobby_picks <teams> <picks of slot 0> ...\n");
        return;
    }
    FOR_LOOP(i, count) picks[i] = (uint32_t)strtoul(Cmd_Argv(i + 2), NULL, 0);
    SV_LobbySetPicks((uint32_t)atoi(Cmd_Argv(1)), picks, count);
    SV_LobbyBroadcastSetup();
}
#endif

/* lobby_pick <race> <team> <color> <handicap>, a guest's command for its own slot (sv_user.c's ucmds). */
void SV_LobbyPickClient_f(client_t *cl, int argc, cstring_t *argv) {
    lobbySlot_t pick = { 0 };

    if (argc < 5 || !argv || !cl) {
        fprintf(stderr, "SV_LobbyPickClient_f: lobby_pick needs <race> <team> <color> <handicap>\n");
        return;
    }
    pick.race = (playerRace_t)strtoul(argv[1], NULL, 10);
    pick.team = (uint32_t)strtoul(argv[2], NULL, 10);
    pick.color = (uint32_t)strtoul(argv[3], NULL, 10);
    pick.handicap = (uint32_t)strtoul(argv[4], NULL, 10);
    if (SV_LobbyPick((uint32_t)(cl - svs.clients), &pick)) SV_LobbyBroadcastSetup();
}

/* lobby_seat <team>, a player's command to move within the map's forces (sv_user.c's ucmds). */
void SV_LobbySeatClient_f(client_t *cl, int argc, cstring_t *argv) {
    if (argc < 2 || !argv || !cl) {
        fprintf(stderr, "SV_LobbySeatClient_f: lobby_seat needs <team>\n");
        return;
    }
    if (SV_LobbySeat((uint32_t)(cl - svs.clients), (uint32_t)strtoul(argv[1], NULL, 10))) SV_LobbyBroadcastSetup();
}
