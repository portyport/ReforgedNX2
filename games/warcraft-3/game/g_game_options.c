/*
 * g_game_options.c - a lobby's Advanced Options at the start of the map, as 1.29.2 plays them.
 *
 * The host's setup screen turns its controls into 1.29.2's map flags (common/game_options.h), the lobby carries them
 * into mapInfo_t.lobbyOptions, and the game starts level.setup.map_flags with them before config() runs, so
 * IsMapFlagSet answers what the host chose (Blizzard.j's melee start reads MAP_RANDOM_HERO itself). What the game
 * applies after config() is what 1.29.2's engine applies there: the lobby's teams and their alliances, the start
 * locations (random, or Teams Together) and the starting visibility. Measured in docs/games/warcraft-3/lobby-options.md.
 */

#include "g_local.h"
#include "games/warcraft-3/common/w3_testmap.h"
#include "common/game_options.h"

#define G_TEAM_ALLIANCES ((1u << (ALLIANCE_SHARED_VISION + 1)) - 1) // alliance bits 0-5: passive, help request and
                                                                     // response, shared XP, spells and vision, what
                                                                     // 1.29.2 gives lobby teammates (measured)
#define G_START_PRIO_LOW 0 // startlocprio; MAP_LOC_PRIO_LOW = ConvertStartLocPrio(0) in common.j
#define G_START_PRIO_HIGH 1 // startlocprio; MAP_LOC_PRIO_HIGH = ConvertStartLocPrio(1) in common.j
#define G_PLACEMENT_FIXED 1 // placement; MAP_PLACEMENT_FIXED, player n on start location n
#define G_PLACEMENT_USE_MAP_SETTINGS 2 // placement; MAP_PLACEMENT_USE_MAP_SETTINGS, what the script set

void G_GameOptionsInitMap(mapInfo_t const *mapinfo) {
    level.setup.map_flags = mapinfo ? mapinfo->lobbyOptions : 0;
    level.setup.direct_random = false;
    if (!mapinfo || level.setup.campaign_session || (globals.ExternalActive && globals.ExternalActive())) return;
    FOR_LOOP(i, MAX_PLAYERS) if (mapinfo->players[i].lobbyResolved) return;
    /* A direct launch locks the sequence before race selection. An external session owns its seed. The editor's
     * Use Fixed Random Seed off (W3_TEST_FIXEDSEED "0") keeps the one stream but seeds it from this run's G_Rand,
     * without the lock flag, so each test plays other races and starts; the seed is logged to tell runs apart. */
    cstring_t const keep = gi.CvarString(W3_TEST_FIXEDSEED, "");
    bool const fixed = !*keep || atoi(keep) != 0;
    uint32_t const seed = fixed ? 0x77617233u : ((uint32_t)G_Rand() << 1) ^ (uint32_t)G_Rand(); /* 'war3', 1.29.2's */
    level.setup.direct_random = true;
    if (fixed) level.setup.map_flags |= WC3_MAP_LOCK_RANDOM_SEED;
    else fprintf(stderr, "WC3: %s 0: Test Map plays random seed %08x\n", W3_TEST_FIXEDSEED, (unsigned)seed);
    G_DirectSeed(seed);
    /* Fix (#2168): the simulation's other draws (damage dice, misses, reaction delays) follow the same seed. G_Rand
     * kept G_InitGame's clock seed, so two runs of DotA went apart at its first creep fight (tick ~1322). */
    G_SeedRandom(seed);
}

/* A player the lobby seated (a human or a computer slot) on this map; a campaign or a direct +map seats nobody. Test
 * Map's long words seat a slot as the lobby does: its handicap, which no other start without a lobby sets (mapinfo.h),
 * makes its team its own (g_test_map.c). */
static bool G_LobbySeated(gameClient_t const *client) {
    mapPlayer_t const *player = client->mapplayer;
    return player && (player->lobbyResolved || player->handicap) &&
           (player->playerType == kPlayerTypeHuman || player->playerType == kPlayerTypeComputer);
}

/* The lobby's teams are the players' own choice unless the map groups its slots by its forces (custom forces on a map
 * that is not melee); then config()'s InitCustomTeams and its alliances are the map's and stand. */
static bool G_LobbyChoosesTeams(mapInfo_t const *mapinfo) {
    return !(mapinfo->flags & use_custom_forces) || (mapinfo->flags & melee_map);
}

/* config()'s InitCustomTeams puts a melee map's players in one team; 1.29.2 then gives each lobby player its lobby
 * team and allies teammates with each other both ways (alliance bits 0-5, never shared control). */
static void G_ApplyLobbyTeams(mapInfo_t const *mapinfo) {
    if (!G_LobbyChoosesTeams(mapinfo)) return;
    FOR_LOOP(i, game.max_clients) {
        gameClient_t *client = game.clients + i;
        if (G_LobbySeated(client)) client->ps.team = G_MapPlayerTeam(mapinfo, client->ps.number);
        else if (client->mapplayer && client->mapplayer->directOpponent) client->ps.team = 1;
    }
    FOR_LOOP(a, game.max_clients) FOR_LOOP(b, game.max_clients) {
        player_t const *pa = &game.clients[a].ps, *pb = &game.clients[b].ps;
        if (a == b || !G_LobbySeated(game.clients + a) || !G_LobbySeated(game.clients + b) || pa->team != pb->team)
            continue;
        level.alliances[pa->number][pb->number] |= G_TEAM_ALLIANCES;
    }
}

/* How well a free start location sits by the locations a player's team already holds: the map's ally priorities
 * (SetStartLocPrio, config()'s InitAllyPriorities) of each held location, high before low, unlisted after both. */
static int G_StartLocRank(uint32_t loc, uint32_t const *held, uint32_t count) {
    int best = 0;
    FOR_LOOP(h, count) {
        startLocationPriorities_t const *prio = &level.setup.start_prio[held[h]];
        FOR_LOOP(s, MIN(prio->count, (uint32_t)MAX_START_PRIO)) {
            if (prio->slots[s].location != loc) continue;
            if (prio->slots[s].priority == G_START_PRIO_HIGH) best = MAX(best, 2);
            else if (prio->slots[s].priority == G_START_PRIO_LOW) best = MAX(best, 1);
        }
    }
    return best;
}

/* The free location a player takes: a random one, or with Teams Together the best ranked by its placed teammates,
 * a random one among the best. TODO: 1.29.2's own order of placing teams and breaking ties is not measured; its
 * teammates came out on locations the map ranks high in every Teams Together run. */
static uint32_t G_PickStartLoc(bool const *free_loc, uint32_t locs, uint32_t const *held, uint32_t count) {
    uint32_t pick[MAX_PLAYERS], picks = 0;
    int best = -1;
    FOR_LOOP(loc, locs) {
        int const rank = free_loc[loc] ? G_StartLocRank(loc, held, count) : -1;
        if (rank < 0 || rank < best) continue;
        if (rank > best) best = rank, picks = 0;
        pick[picks++] = loc;
    }
    return picks ? pick[(uint32_t)G_Rand() % picks] : MAX_PLAYERS;
}

/* A player keeps its own start location when config() forced it (ForcePlayerStartLocation, which World Editor writes
 * for every player of a custom map), the W3I fixes it, or config() asked for fixed or the map's own placement. */
static bool G_StartLocFixed(mapInfo_t const *mapinfo, uint32_t player) {
    return (level.setup.forced_start_locations & (1u << player)) ||
           (player < MAX_PLAYERS && (mapinfo->players[player].flags & fixed_start_position)) ||
           level.setup.placement == G_PLACEMENT_FIXED || level.setup.placement == G_PLACEMENT_USE_MAP_SETTINGS;
}

/* Teams Together seats one team after another, each in the order its first player came out of the shuffle, so no
 * other team takes the locations a team's first player made its teammates' best. */
static void G_GroupByTeam(uint32_t *order, uint32_t count) {
    uint32_t grouped[MAX_CLIENTS], n = 0;
    FOR_LOOP(i, count) {
        uint32_t const team = game.clients[order[i]].ps.team;
        bool seen = false;
        FOR_LOOP(j, i) seen |= game.clients[order[j]].ps.team == team;
        if (seen) continue;
        for (uint32_t k = i; k < count; k++) if (game.clients[order[k]].ps.team == team) grouped[n++] = order[k];
    }
    memcpy(order, grouped, count * sizeof(*order));
}

/* A seated player begins at its start location as config() left it, view and camera: DefineStartLocation may have
 * moved it from the W3I's place, where G_SpawnEntities put the camera (DotA v6.78c moves every one to its taverns). */
static void G_StartAt(gameClient_t *client, mapInfo_t const *mapinfo, uint32_t loc) {
    vec2_t const pos = mapinfo->players[loc].startingPosition;
    client->ps.start_location = (int32_t)loc;
    client->ps.vieworigin = G_MakeServerOrigin(pos.x, pos.y, 0.0f);
    client->camera.state.position = pos;
}

/* Each direct team shuffles the still available locations in map order, even a team with only forced players.
 * The number of draws also determines where main() begins in the shared stream. */
static uint32_t G_ShuffleDirectStarts(bool const *available, uint32_t *order) {
    uint32_t count = 0;
    FOR_LOOP(i, PLAYER_NEUTRAL_AGGRESSIVE) {
        if (!available[i]) continue;
        uint32_t const j = count ? (uint32_t)G_DirectInteger(0, (int32_t)count) : 0;
        if (j != count) order[count] = order[j];
        order[j] = i;
        count++;
    }
    return count;
}

static void G_PlaceDirectStarts(mapInfo_t const *info) {
    bool available[MAX_PLAYERS] = { 0 }, seated[MAX_CLIENTS] = { 0 }, fixed[MAX_CLIENTS] = { 0 };
    FOR_LOOP(i, PLAYER_NEUTRAL_AGGRESSIVE)
        available[i] = info->players[i].used && info->players[i].playerType != kPlayerTypeNeutral;
    FOR_LOOP(i, game.max_clients) {
        gameClient_t *client = game.clients + i;
        mapPlayer_t const *slot = client->mapplayer;
        if (!slot || client->ps.number >= PLAYER_NEUTRAL_AGGRESSIVE || !slot->used) continue;
        seated[i] = slot->playerType == kPlayerTypeHuman || slot->playerType == kPlayerTypeComputer;
        /* config() owns the forced positions. World Editor emits ForcePlayerStartLocation for the W3I bit. */
        fixed[i] = (level.setup.forced_start_locations & (1u << client->ps.number)) ||
                   level.setup.placement == G_PLACEMENT_FIXED || level.setup.placement == G_PLACEMENT_USE_MAP_SETTINGS;
        uint32_t const loc = (uint32_t)client->ps.start_location;
        if (!fixed[i] || loc >= MAX_PLAYERS) continue;
        available[loc] = false;
        if (seated[i]) G_StartAt(client, info, loc);
    }
    FOR_LOOP(i, game.max_clients) {
        if (!seated[i]) continue;
        uint32_t order[MAX_PLAYERS], next = 0, count = G_ShuffleDirectStarts(available, order);
        for (uint32_t j = i; j < game.max_clients; j++) {
            gameClient_t *client = game.clients + j;
            if (!seated[j] || client->ps.team != game.clients[i].ps.team) continue;
            seated[j] = false;
            if (fixed[j]) continue;
            if (next == count) {
                fprintf(stderr, "G_PlaceDirectStarts: no free start for player %u\n", (unsigned)client->ps.number);
                continue;
            }
            uint32_t const loc = order[next++];
            available[loc] = false;
            G_StartAt(client, info, loc);
        }
    }
}

/* 1.29.2 draws a lobby game's start locations: a melee map's players (config(): SetGamePlacement Teams Together)
 * started on random ones in every measured run, whatever its SetPlayerStartLocation said. Teams Together seats each
 * team on locations the map ranks as near (G_PickStartLoc). */
static void G_PlaceStartLocations(mapInfo_t const *mapinfo) {
    bool const together = level.setup.map_flags & WC3_MAP_TEAMS_TOGETHER;
    bool free_loc[MAX_PLAYERS] = { 0 }, placed[MAX_CLIENTS] = { 0 };
    uint32_t locs = 0, order[MAX_CLIENTS], count = 0;
    FOR_LOOP(i, MAX_PLAYERS) if (mapinfo->players[i].used && mapinfo->players[i].playerType != kPlayerTypeNeutral)
        free_loc[i] = true, locs = i + 1;
    FOR_LOOP(i, game.max_clients) {
        gameClient_t *client = game.clients + i;
        if (!G_LobbySeated(client)) continue;
        if (G_StartLocFixed(mapinfo, client->ps.number)) {
            /* A kept location moves the camera too; it stayed at the W3I's place before. */
            if ((uint32_t)client->ps.start_location < MAX_PLAYERS)
                free_loc[client->ps.start_location] = false, G_StartAt(client, mapinfo, (uint32_t)client->ps.start_location);
            placed[i] = true;
            continue;
        }
        order[count++] = i;
    }
    FOR_LOOP(i, count) { /* a random order of players, so no slot gets the first pick */
        uint32_t const j = i + (uint32_t)G_Rand() % (count - i), t = order[i];
        order[i] = order[j], order[j] = t;
    }
    if (together) G_GroupByTeam(order, count);
    FOR_LOOP(i, count) {
        gameClient_t *client = game.clients + order[i];
        uint32_t held[MAX_PLAYERS], mates = 0, loc;
        FOR_LOOP(k, game.max_clients) { /* where the team already stands, fixed or placed */
            player_t const *mate = &game.clients[k].ps;
            if (together && placed[k] && mate->team == client->ps.team && (uint32_t)mate->start_location < MAX_PLAYERS)
                held[mates++] = (uint32_t)mate->start_location;
        }
        if ((loc = G_PickStartLoc(free_loc, locs, held, mates)) >= MAX_PLAYERS) {
            fprintf(stderr, "G_PlaceStartLocations: no start location left for player %u, it keeps %d\n",
                    (unsigned)client->ps.number, (int)client->ps.start_location);
            continue;
        }
        free_loc[loc] = false, placed[order[i]] = true;
        G_StartAt(client, mapinfo, loc);
    }
}

/* Visibility: Always Visible turns fog and its black mask off for everyone (1.29.2: IsFogEnabled and
 * IsFogMaskEnabled false); Map Explored starts every cell explored, so only fog covers what no unit sees; Default and
 * Hide Terrain keep the black mask (an enemy's start was masked in both). */
static void G_ApplyStartVisibility(void) {
    FOR_LOOP(i, game.max_clients) {
        gameClient_t *client = game.clients + i;
        if (level.setup.map_flags & WC3_MAP_FOG_ALWAYS_VISIBLE) client->ps.rdflags |= RDF_NOFOG | RDF_NOFOGMASK;
        if (level.setup.map_flags & WC3_MAP_FOG_MAP_EXPLORED) /* G_SpawnEntities sized the grid before config() */
            G_FowSetStateRect(&(fogWrite_t){ client->ps.number, WC3_FOG_STATE_FOGGED, false }, &level.fow.bounds);
    }
}

/* Between config() and main(), Test Map also assigns a team to its computer unless custom forces choose it. */
void G_GameOptionsAfterConfig(void) {
    mapInfo_t const *mapinfo = level.mapinfo;
    if (!mapinfo) return;
    G_ApplyLobbyTeams(mapinfo);
    /* Test Map clears config()'s team on empty slots. Do this once, since main() may assign them again. */
    FOR_LOOP(i, game.max_clients) {
        gameClient_t *client = game.clients + i;
        mapPlayer_t const *slot = client->mapplayer;
        if (!slot || slot->lobbyResolved || client->ps.number >= PLAYER_NEUTRAL_AGGRESSIVE) continue;
        if (slot->playerType != kPlayerTypeHuman && slot->playerType != kPlayerTypeComputer)
            client->ps.team = UINT8_MAX;
    }
    if (level.setup.direct_random) G_PlaceDirectStarts(mapinfo);
    else G_PlaceStartLocations(mapinfo);
    G_ApplyStartVisibility();
    G_ObserversAfterConfig();
}
