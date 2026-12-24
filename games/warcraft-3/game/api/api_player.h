#include "player/player_state.h"
#include "player/script_selection.h"
#include "session/tournament_score.h"
#include "script/player_state_events.h"
#include "units/food.h"
#include "world/g_ground.h"

extern player_t *currentplayer;

static bool TutorialTextDebugEnabledPlayer(void) {
    return WC3_TUTORIAL_DEBUG_ENABLED();
}

static void TutorialTextDebugContextPlayer(jass_t *j, int32_t *trigger_ordinal, cstring_t *caller) {
    jassContext_t const *context = jass_getcontext(j);
    if (trigger_ordinal)
        *trigger_ordinal = context && context->trigger ? (int32_t)(context->trigger - level.triggers) : -1L;
    if (caller)
        *caller = context && context->func ? jass_functionname(context->func) : NULL;
}

uint32_t SetPlayerTeam(jass_t *j) {
    player_t *whichPlayer = jass_checkhandle(j, 1, "player");
    int32_t whichTeam = jass_checkinteger(j, 2);
    /* The four built-in neutrals stay on team zero. An ordinary slot with neutral control can change teams. */
    if (whichPlayer && whichPlayer->number < PLAYER_NEUTRAL_AGGRESSIVE) whichPlayer->team = whichTeam;
    return 0;
}
uint32_t SetPlayerStartLocation(jass_t *j) {
    player_t *whichPlayer = jass_checkhandle(j, 1, "player");
    int32_t startLocIndex = jass_checkinteger(j, 2);
    if (whichPlayer) PLAYER_CLIENT(whichPlayer)->ps.start_location = startLocIndex;
    return 0;
}
/* Unlike SetPlayerStartLocation, the lobby's placement keeps a forced location (G_PlaceStartLocations). */
uint32_t ForcePlayerStartLocation(jass_t *j) {
    player_t *whichPlayer = jass_checkhandle(j, 1, "player");
    int32_t startLocIndex = jass_checkinteger(j, 2);
    if (!whichPlayer) return 0;
    PLAYER_CLIENT(whichPlayer)->ps.start_location = startLocIndex;
    PLAYER_CLIENT(whichPlayer)->ps.stats[PLAYERSTATE_PLACED] = 1;
    if (PLAYER_NUM(whichPlayer) < 32) level.setup.forced_start_locations |= 1u << PLAYER_NUM(whichPlayer);
    return 0;
}
uint32_t SetPlayerColor(jass_t *j) {
    player_t *whichPlayer = jass_checkhandle(j, 1, "player");
    uint32_t *pColor = jass_checkhandle(j, 2, "playercolor");
    if (whichPlayer && pColor) {
        uint32_t const previous_color = whichPlayer->color;
        G_ChangePlayerTeamColor(whichPlayer, previous_color, *pColor);
        whichPlayer->color = *pColor;
    }
    return 0;
}
uint32_t SetPlayerAlliance(jass_t *j) {
    player_t *sourcePlayer, *otherPlayer;
    if (!(sourcePlayer = jass_checkhandle(j, 1, "player"))) {
        fprintf(stderr, "SetPlayerAlliance(): sourcePlayer is nil\n");
        return 0;
    }
    if (!(otherPlayer = jass_checkhandle(j, 2, "player"))) {
        fprintf(stderr, "SetPlayerAlliance(): otherPlayer is nil\n");
        return 0;
    }
    PLAYERALLIANCE *whichAllianceSetting = jass_checkhandle(j, 3, "alliancetype");
    bool value = jass_checkboolean(j, 4);
    G_SetPlayerAlliance(sourcePlayer, otherPlayer, *whichAllianceSetting, value);
    return 0;
}
/* Player-configuration natives need server-owned WC3 client state. Race
 * preferences are a mask, tax is directional and resource-keyed, and controller
 * state reflects config()/lobby choices; none belong in the networked PLAYER. */
uint32_t SetPlayerTaxRate(jass_t *j) {
    player_t *source = jass_checkhandle(j, 1, "player"), *other = jass_checkhandle(j, 2, "player");
    uint32_t *resource = jass_checkhandle(j, 3, "playerstate");
    int32_t rate = jass_checkinteger(j, 4);
    if (source && other && resource && *resource <= PLAYERSTATE_LUMBER_GATHERED)
        PLAYER_CLIENT(source)->jass.tax[PLAYER_NUM(other)][*resource] = MIN(MAX(0, rate), 100);
    return 0;
}
uint32_t SetPlayerRacePreference(jass_t *j) {
    player_t *player = jass_checkhandle(j, 1, "player");
    uint32_t *pref = jass_checkhandle(j, 2, "racepreference");
    if (player && pref) PLAYER_CLIENT(player)->jass.race_pref |= *pref;
    return 0;
}
/* Reforged maps may call SetPlayerRaceSkin during player setup. Open Work Work's
 * runtime has no selectable race-skin catalog yet; accept the call as a
 * presentation-only boundary so map initialization can continue. */
uint32_t SetPlayerRaceSkin(jass_t *j) {
    (void)j;
    return 0;
}
uint32_t SetPlayerRaceSelectable(jass_t *j) {
    player_t *player = jass_checkhandle(j, 1, "player");
    if (player) PLAYER_CLIENT(player)->jass.race_selectable = jass_checkboolean(j, 2);
    return 0;
}
uint32_t SetPlayerController(jass_t *j) {
    player_t *player = jass_checkhandle(j, 1, "player");
    uint32_t *control = jass_checkhandle(j, 2, "mapcontrol");
    if (player && control) PLAYER_CLIENT(player)->jass.controller = *control;
    return 0;
}
uint32_t SetPlayerName(jass_t *j) {
    player_t *player = jass_checkhandle(j, 1, "player");
    if (player) {
        gameClient_t *client = PLAYER_CLIENT(player);
        strlcpy(client->jass.name, jass_checkstring(j, 2), sizeof(client->jass.name));
        client->ps.name = client->jass.name;
    }
    return 0;
}
uint32_t SetPlayerOnScoreScreen(jass_t *j) {
    player_t *player = jass_checkhandle(j, 1, "player");
    if (player) {
        gameClient_t *client = PLAYER_CLIENT(player);
        client->jass.on_score_screen = jass_checkboolean(j, 2);
        client->jass.on_score_screen_set = true;
    }
    return 0;
}
uint32_t GetPlayerTeam(jass_t *j) {
    player_t *whichPlayer = jass_checkhandle(j, 1, "player");
    if (!whichPlayer || whichPlayer->number >= PLAYER_NEUTRAL_AGGRESSIVE) return jass_pushinteger(j, 0);
    return jass_pushinteger(j, whichPlayer->team == UINT8_MAX ? -1 : whichPlayer->team);
}
uint32_t GetPlayerStartLocation(jass_t *j) {
    player_t *whichPlayer = jass_checkhandle(j, 1, "player");
    int32_t loc = whichPlayer ? PLAYER_CLIENT(whichPlayer)->ps.start_location : -1;
    return jass_pushinteger(j, loc);
}
uint32_t GetPlayerColor(jass_t *j) {
    player_t *whichPlayer = jass_checkhandle(j, 1, "player");
    uint32_t *playercolor = jass_newhandle(j, sizeof(uint32_t), "playercolor");
    *playercolor = whichPlayer ? whichPlayer->color : 0;
    return 1;
}
uint32_t GetPlayerSelectable(jass_t *j) {
    player_t *player = jass_checkhandle(j, 1, "player");
    return jass_pushboolean(j, player && PLAYER_CLIENT(player)->jass.race_selectable);
}
uint32_t GetPlayerController(jass_t *j) {
    player_t *player = jass_checkhandle(j, 1, "player");
    return JassPushMapControlHandle(j, player ? PLAYER_CLIENT(player)->jass.controller : 5);
}
uint32_t GetPlayerSlotState(jass_t *j) {
    player_t *whichPlayer = jass_checkhandle(j, 1, "player");
    return JassPushPlayerSlotStateHandle(j, G_PlayerSlotState(whichPlayer ? PLAYER_CLIENT(whichPlayer) : NULL));
}
uint32_t GetPlayerTaxRate(jass_t *j) {
    player_t *source = jass_checkhandle(j, 1, "player"), *other = jass_checkhandle(j, 2, "player");
    uint32_t *resource = jass_checkhandle(j, 3, "playerstate");
    int32_t rate = source && other && resource && *resource <= PLAYERSTATE_LUMBER_GATHERED ?
        PLAYER_CLIENT(source)->jass.tax[PLAYER_NUM(other)][*resource] : 0;
    return jass_pushinteger(j, rate);
}
uint32_t IsPlayerRacePrefSet(jass_t *j) {
    player_t *player = jass_checkhandle(j, 1, "player");
    uint32_t *pref = jass_checkhandle(j, 2, "racepreference");
    return jass_pushboolean(j, player && pref && (PLAYER_CLIENT(player)->jass.race_pref & *pref));
}
/* GetPlayerName's answer: the name a script or the lobby gave, else the map's slot name. */
static cstring_t PlayerName(player_t *player) {
    gameClient_t *client = player ? PLAYER_CLIENT(player) : NULL;
    if (client && client->jass.name[0]) return client->jass.name;
    return player && player->name ? player->name : "";
}
uint32_t GetPlayerName(jass_t *j) { return jass_pushstring(j, PlayerName(jass_checkhandle(j, 1, "player"))); }
/* JASS numbers players in the map's own layout (G_MapSlotPlayer): a classic map's Player(12-15) are the neutrals, which
 * Player(24-27) also name, and a 1.29 map's 12-23 are players. A classic map's Player(16-23) are players 16-23, empty
 * slots that still own what CreateUnit makes for them. 1.29.2 answered so on a classic map; #899 measured the 1.29
 * numbering on maps saved by 1.29's editor and gave it to every map, so Tong Hop's Player(15) rings wore player 16's
 * colour. A number past 27 gives null, and natives given null do nothing. */
uint32_t Player(jass_t *j) {
    int32_t number = jass_checkinteger(j, 1);
    uint32_t slot = (uint32_t)number, engine;
    if (number >= 0 && (G_MapSlotPlayer(slot, &engine) || (engine = slot) < PLAYER_NEUTRAL_AGGRESSIVE))
        return jass_pushlighthandle(j, G_GetPlayerByNumber(engine), "player");
    return jass_pushnullhandle(j, "player");
}
/* Each retail machine answers its own player. In one player's context (a local-player branch) that is the player;
 * in the shared context the answer differs per player and the VM keeps one lane per player. */
uint32_t GetLocalPlayer(jass_t *j) {
    if (!currentplayer) return jass_pushlocalplayer(j);
    return jass_pushlighthandle(j, (mapPlayer_t *)currentplayer, "player");
}
uint32_t IsPlayerAlly(jass_t *j) {
    player_t *whichPlayer = jass_checkhandle(j, 1, "player");
    player_t *otherPlayer = jass_checkhandle(j, 2, "player");
    if (!whichPlayer || !otherPlayer) return jass_pushboolean(j, 0);
    /* A player is its own ally, as G_PlayerTreatsPlayerAsAlly says; the alliance table has no entry for a player and
     * itself, so Element TD's IsPlayerAlly(p, Player(0)) filter left the host without a builder. */
    return jass_pushboolean(j, whichPlayer->number == otherPlayer->number ||
                               G_GetPlayerAlliance(whichPlayer, otherPlayer, ALLIANCE_PASSIVE));
}
uint32_t IsPlayerEnemy(jass_t *j) {
    player_t *whichPlayer = jass_checkhandle(j, 1, "player");
    player_t *otherPlayer = jass_checkhandle(j, 2, "player");
    if (!whichPlayer || !otherPlayer) return jass_pushboolean(j, 0);
    return jass_pushboolean(j, whichPlayer->number != otherPlayer->number &&
                               !G_GetPlayerAlliance(whichPlayer, otherPlayer, ALLIANCE_PASSIVE));
}
uint32_t IsPlayerInForce(jass_t *j) {
    player_t *whichPlayer = jass_checkhandle(j, 1, "player");
    uint32_t *whichForce = jass_checkhandle(j, 2, "force");
    return jass_pushboolean(j, whichPlayer && whichForce && ((*whichForce) & (1 << PLAYER_NUM(whichPlayer))));
}
/* A lobby observer or referee (g_observers.c); it answered false for everyone before, so Blizzard.j's melee end never
 * gave an observer its Game over. */
uint32_t IsPlayerObserver(jass_t *j) {
    player_t *whichPlayer = jass_checkhandle(j, 1, "player");
    return jass_pushboolean(j, whichPlayer && whichPlayer->stats[PLAYERSTATE_OBSERVER]);
}
/* Whether a point has this fog state for a player (G_FowPointState, issue #762); they all answered false before. */
static uint32_t PointFogIs(jass_t *j, vec2_t const *point, player_t const *who, uint32_t state) {
    return jass_pushboolean(j, point && who && G_FowPointState(PLAYER_NUM(who), point) == state);
}
/* The (x, y, player) forms. */
static uint32_t XYFogIs(jass_t *j, uint32_t state) {
    vec2_t const point = { .x = jass_checknumber(j, 1), .y = jass_checknumber(j, 2) };
    return PointFogIs(j, &point, jass_checkhandle(j, 3, "player"), state);
}
uint32_t IsVisibleToPlayer(jass_t *j) { return XYFogIs(j, WC3_FOG_STATE_VISIBLE); }
uint32_t IsLocationVisibleToPlayer(jass_t *j) {
    return PointFogIs(j, jass_checkhandle(j, 1, "location"), jass_checkhandle(j, 2, "player"), WC3_FOG_STATE_VISIBLE);
}
uint32_t IsFoggedToPlayer(jass_t *j) { return XYFogIs(j, WC3_FOG_STATE_FOGGED); }
uint32_t IsLocationFoggedToPlayer(jass_t *j) {
    return PointFogIs(j, jass_checkhandle(j, 1, "location"), jass_checkhandle(j, 2, "player"), WC3_FOG_STATE_FOGGED);
}
uint32_t IsMaskedToPlayer(jass_t *j) { return XYFogIs(j, WC3_FOG_STATE_MASKED); }
uint32_t IsLocationMaskedToPlayer(jass_t *j) {
    return PointFogIs(j, jass_checkhandle(j, 1, "location"), jass_checkhandle(j, 2, "player"), WC3_FOG_STATE_MASKED);
}
uint32_t GetPlayerRace(jass_t *j) {
    player_t *whichPlayer = jass_checkhandle(j, 1, "player");
    int32_t race = whichPlayer ? (int32_t)whichPlayer->race : kPlayerRaceNone;

    return JassPushRaceHandle(j, race);
}
uint32_t GetPlayerId(jass_t *j) {
    player_t *whichPlayer = jass_checkhandle(j, 1, "player");
    return jass_pushinteger(j, whichPlayer ? (int32_t)G_PlayerMapSlot(whichPlayer->number) : 0);
}
uint32_t GetPlayerUnitCount(jass_t *j) {
    player_t *whichPlayer = jass_checkhandle(j, 1, "player");
    bool includeIncomplete = jass_checkboolean(j, 2);
    int32_t count = 0;

    if (!whichPlayer) return jass_pushinteger(j, 0);

    FOR_LOOP(i, globals.num_edicts) {
        edict_t *ent = globals.edicts + i;

        if (!ent->inuse || !ent->class_id ||
            ent->s.player != PLAYER_NUM(whichPlayer) ||
            G_UnitIsStructure(ent) || M_IsDead(ent)) {
            continue;
        }
        if (!includeIncomplete && G_GetConstruction(ent)) {
            continue;
        }
        count++;
    }
    return jass_pushinteger(j, count);
}

#define TYPED_UNIT_TYPES 16 // a named type and its upgrade tiers; retail's longest chain is three (Town Hall, Keep, Castle)

/* includeUpgrades: a Keep or Castle still counts as "townhall". Collect the named type and every type its UnitFunc
 * Upgrade (uupt) lists lead to; the visited check stops a map whose overrides upgrade in a circle. */
static uint32_t PlayerTypedUnitTypes(uint32_t type, bool upgrades, uint32_t *types) {
    uint32_t count = 1, k;
    types[0] = type;
    for (uint32_t i = 0; upgrades && i < count; i++) {
        cstring_t list = G_UnitProfile(types[i])->upgrade;
        if (!list) continue;
        PARSE_LIST(list, token, parse_segment) {
            uint32_t const next = FS_SLKKey(token);
            for (k = 0; k < count && types[k] != next; k++);
            if (!next || k < count) continue;
            if (count == TYPED_UNIT_TYPES) {
                fprintf(stderr, "GetPlayerTypedUnitCount: more than %d upgrade tiers from %s\n", TYPED_UNIT_TYPES,
                        GetClassName(type));
                return count;
            }
            types[count++] = next;
        }
    }
    return count;
}

/* Blizzard.j's melee cripple check counts "townhall", "greathall", "treeoflife" and "necropolis" this way; the old
 * comparison against the localized Name ("Town Hall", "Rathaus") counted none, so every melee player was crippled. */
uint32_t GetPlayerTypedUnitCount(jass_t *j) {
    player_t *whichPlayer = jass_checkhandle(j, 1, "player");
    uint32_t const type = G_UnitIdByName(jass_checkstring(j, 2));
    bool includeIncomplete = jass_checkboolean(j, 3);
    bool includeUpgrades = jass_checkboolean(j, 4);
    uint32_t types[TYPED_UNIT_TYPES], ntypes, k;
    int32_t count = 0;

    if (!whichPlayer || !type) return jass_pushinteger(j, 0);
    ntypes = PlayerTypedUnitTypes(type, includeUpgrades, types);

    FOR_LOOP(i, globals.num_edicts) {
        edict_t *ent = globals.edicts + i;

        if (!ent->inuse || !ent->class_id ||
            ent->s.player != PLAYER_NUM(whichPlayer) || M_IsDead(ent)) {
            continue;
        }
        for (k = 0; k < ntypes && types[k] != ent->class_id; k++);
        if (k == ntypes) continue;
        if (!includeIncomplete && G_GetConstruction(ent)) {
            continue;
        }
        count++;
    }
    return jass_pushinteger(j, count);
}
/* Blizzard.j's MeleeExposePlayer: when a crippled player's countdown runs out, flag true lends its unit sight to
 * every player in the force (its enemies); flag false takes it back from them once it has a key structure again. */
uint32_t CripplePlayer(jass_t *j) {
    player_t *whichPlayer = jass_checkhandle(j, 1, "player");
    uint32_t *force = jass_checkhandle(j, 2, "force");
    bool flag = jass_checkboolean(j, 3);
    uint32_t *exposed;
    if (!whichPlayer || !force || PLAYER_NUM(whichPlayer) >= MAX_PLAYERS) return 0;
    exposed = &level.exposed[PLAYER_NUM(whichPlayer)];
    *exposed = flag ? *exposed | *force : *exposed & ~*force;
    return 0;
}
uint32_t GetPlayerStructureCount(jass_t *j) {
    player_t *whichPlayer = jass_checkhandle(j, 1, "player");
    bool includeIncomplete = jass_checkboolean(j, 2);
    int32_t count = 0;

    if (!whichPlayer) return jass_pushinteger(j, 0);

    FOR_LOOP(i, globals.num_edicts) {
        edict_t *ent = globals.edicts + i;

        if (!ent->inuse || !ent->class_id ||
            ent->s.player != PLAYER_NUM(whichPlayer) ||
            !G_UnitIsStructure(ent) || M_IsDead(ent)) {
            continue;
        }
        if (!includeIncomplete && G_GetConstruction(ent)) {
            continue;
        }
        count++;
    }
    return jass_pushinteger(j, count);
}
uint32_t GetTournamentScore(jass_t *j) {
    player_t const *player = jass_checkhandle(j, 1, "player");
    return jass_pushinteger(j, player ? G_TournamentScore(PLAYER_NUM(player)) : 0);
}

uint32_t GetPlayerScore(jass_t *j) {
    player_t *whichPlayer = jass_checkhandle(j, 1, "player");
    uint32_t *whichScore = jass_checkhandle(j, 2, "playerscore");
    int32_t value;

    if (!whichPlayer || !whichScore ||
        !G_GetPlayerScoreValue(PLAYER_CLIENT(whichPlayer), *whichScore, &value)) {
        jass_rterror(j, "GetPlayerScore: requested score is not implemented");
        return jass_pushinteger(j, 0);
    }
    return jass_pushinteger(j, value);
}

uint32_t GetPlayerState(jass_t *j) {
    player_t *whichPlayer = jass_checkhandle(j, 1, "player");
    PLAYERSTATE *whichPlayerState = jass_checkhandle(j, 2, "playerstate");
    gameClient_t *client = whichPlayer ? PLAYER_CLIENT(whichPlayer) : NULL;
    uint32_t const *slot = client && whichPlayerState ? G_PlayerStateSlot(client, *whichPlayerState) : NULL;
    if (!slot) return jass_pushinteger(j, 0);
    return jass_pushinteger(j, (int32_t)(G_PlayerStateIsUpkeep(*whichPlayerState) ? 100u - *slot : *slot));
}
uint32_t GetPlayerAlliance(jass_t *j) {
    player_t *sourcePlayer = jass_checkhandle(j, 1, "player");
    player_t *otherPlayer = jass_checkhandle(j, 2, "player");
    PLAYERALLIANCE *whichAllianceSetting = jass_checkhandle(j, 3, "alliancetype");
    return jass_pushboolean(j, sourcePlayer && otherPlayer && whichAllianceSetting &&
                               G_GetPlayerAlliance(sourcePlayer, otherPlayer, *whichAllianceSetting));
}
uint32_t GetPlayerHandicap(jass_t *j) {
    player_t *player = jass_checkhandle(j, 1, "player");
    /* A multiplier (GetPlayerHandicapBJ multiplies it by 100); it used to default to 100.0, so the BJ read 10000%. */
    return jass_pushnumber(j, player ? PLAYER_CLIENT(player)->jass.handicap : 1.0f);
}
uint32_t GetPlayerHandicapXP(jass_t *j) {
    player_t *player = jass_checkhandle(j, 1, "player");
    return jass_pushnumber(j, player ? PLAYER_CLIENT(player)->jass.handicap_xp : 1.0f);
}
uint32_t SetPlayerHandicap(jass_t *j) {
    player_t *player = jass_checkhandle(j, 1, "player");
    if (player) G_SetPlayerHandicap(PLAYER_CLIENT(player), MAX(0.01f, jass_checknumber(j, 2)));
    return 0;
}
uint32_t SetPlayerHandicapXP(jass_t *j) {
    player_t *player = jass_checkhandle(j, 1, "player");
    if (player) PLAYER_CLIENT(player)->jass.handicap_xp = MAX(0, jass_checknumber(j, 2));
    return 0;
}
uint32_t SetPlayerTechMaxAllowed(jass_t *j) {
    player_t *whichPlayer = jass_checkhandle(j, 1, "player");
    int32_t techid = jass_checkinteger(j, 2);
    int32_t maximum = jass_checkinteger(j, 3);
    if (whichPlayer) G_SetPlayerTechMaxAllowed(PLAYER_CLIENT(whichPlayer), (uint32_t)techid, maximum);
    return 0;
}
uint32_t GetPlayerTechMaxAllowed(jass_t *j) {
    player_t *whichPlayer = jass_checkhandle(j, 1, "player");
    int32_t techid = jass_checkinteger(j, 2);
    int32_t maximum = whichPlayer ? G_GetPlayerTechMaxAllowed(PLAYER_CLIENT(whichPlayer), (uint32_t)techid) : -1;
    return jass_pushinteger(j, whichPlayer && maximum < 0 ? INT32_MAX : maximum);
}
uint32_t AddPlayerTechResearched(jass_t *j) {
    player_t *whichPlayer = jass_checkhandle(j, 1, "player");
    int32_t techid = jass_checkinteger(j, 2);
    int32_t levels = jass_checkinteger(j, 3);
    if (whichPlayer) G_AddPlayerTechResearched(PLAYER_CLIENT(whichPlayer), (uint32_t)techid, levels);
    return 0;
}
uint32_t SetPlayerTechResearched(jass_t *j) {
    player_t *whichPlayer = jass_checkhandle(j, 1, "player");
    int32_t techid = jass_checkinteger(j, 2);
    int32_t setToLevel = jass_checkinteger(j, 3);
    int32_t const maxLevel = G_UpgradeData((uint32_t)techid)->maxLevel;
    /* An upgrade holds at its maximum: 1.29.2 left a Sorceress at Adept Training 2's 405 life when a script set the
     * two-level upgrade to 3; the extra level applied here (#1805). A tech with no levels (a unit type) is kept. */
    if (maxLevel > 0) setToLevel = MIN(setToLevel, maxLevel);
    if (whichPlayer) G_SetPlayerTechResearched(PLAYER_CLIENT(whichPlayer), (uint32_t)techid, setToLevel);
    return 0;
}
/* The inverse of AddPlayerTechResearched: the same level change, clamped at 0, takes back the upgrade's unit
 * effects and offers the next level on the command card again at that level's cost. */
uint32_t BlzDecPlayerTechResearched(jass_t *j) {
    player_t *whichPlayer = jass_checkhandle(j, 1, "player");
    int32_t techid = jass_checkinteger(j, 2);
    int32_t levels = jass_checkinteger(j, 3);
    if (whichPlayer && levels > 0) G_AddPlayerTechResearched(PLAYER_CLIENT(whichPlayer), (uint32_t)techid, -levels);
    return 0;
}
uint32_t GetPlayerTechResearched(jass_t *j) {
    player_t *whichPlayer = jass_checkhandle(j, 1, "player");
    int32_t techid = jass_checkinteger(j, 2);
    bool specificonly = jass_checkboolean(j, 3);
    /* TODO: model Warcraft technology-equivalence groups. Until that data is
     * represented, both specificonly modes address the exact rawcode only. */
    (void)specificonly;
    return jass_pushboolean(j, whichPlayer &&
        G_GetPlayerTechResearchedLevel(PLAYER_CLIENT(whichPlayer), (uint32_t)techid) > 0);
}
uint32_t GetPlayerTechCount(jass_t *j) {
    player_t *whichPlayer = jass_checkhandle(j, 1, "player");
    int32_t techid = jass_checkinteger(j, 2);
    bool specificonly = jass_checkboolean(j, 3);
    /* TODO: model Warcraft technology-equivalence groups. Until that data is
     * represented, both specificonly modes address the exact rawcode only. */
    (void)specificonly;
    return jass_pushinteger(j, whichPlayer ? G_GetPlayerTechCountValue(PLAYER_CLIENT(whichPlayer), (uint32_t)techid) : 0);
}
/* #2020: 1.29.2 returns without transferring units, even after defeat (owner-control.j).
 * Calling SetUnitOwner for each unit would change group membership and fire ownership triggers. */
uint32_t SetPlayerUnitsOwner(jass_t *j) {
    jass_checkhandle(j, 1, "player");
    jass_checkinteger(j, 2);
    return 0;
}
uint32_t SetPlayerAbilityAvailable(jass_t *j) {
    player_t *whichPlayer = jass_checkhandle(j, 1, "player");
    int32_t abilid = jass_checkinteger(j, 2);
    bool avail = jass_checkboolean(j, 3);
    if (whichPlayer) G_SetPlayerAbilityAvailable(PLAYER_CLIENT(whichPlayer), (uint32_t)abilid, avail);
    return 0;
}
uint32_t SetPlayerState(jass_t *j) {
    player_t *whichPlayer = jass_checkhandle(j, 1, "player");
    PLAYERSTATE *whichPlayerState = jass_checkhandle(j, 2, "playerstate");
    int32_t value = jass_checkinteger(j, 3);
    gameClient_t *client = whichPlayer ? PLAYER_CLIENT(whichPlayer) : NULL;
    uint32_t *slot = client && whichPlayerState ? G_PlayerStateSlot(client, *whichPlayerState) : NULL;
    uint32_t changed = 0;
    bool resource;

    if (!slot) return 0;
    resource = *whichPlayerState == PLAYERSTATE_RESOURCE_GOLD || *whichPlayerState == PLAYERSTATE_RESOURCE_LUMBER;
    if (resource &&
        client->mapplayer && client->mapplayer->playerType == kPlayerTypeHuman &&
        gi.CvarString && atoi(gi.CvarString("wc3_cheat_starting_resources", "0"))) {
        fprintf(stderr,
            "WC3_CHEAT_RESOURCES SetPlayerState player=%u state=%ld before=%u requested=%ld\n",
            (unsigned)whichPlayer->number, (long)*whichPlayerState,
            (unsigned)*slot, (long)value);
    }
    uint32_t const before = *slot;
    if (resource) {
        /* Retail converts to signed 32-bit tenths before clamping. Multiply unsigned to define the wrap. */
        uint32_t const tenths = (uint32_t)value * 10u;
        *slot = tenths > INT32_MAX ? 0 : G_ClampResource(tenths / 10u);
        client->jass.tenths[*whichPlayerState == PLAYERSTATE_RESOURCE_LUMBER] = 0;
    } else {
        *slot = *whichPlayerState == PLAYERSTATE_RESOURCE_FOOD_USED ? (uint32_t)value : (uint32_t)MAX(0, value);
    }
    if (G_PlayerStateIsUpkeep(*whichPlayerState)) *slot = 100u - *slot;
    if (before != *slot) changed |= UINT32_C(1) << *whichPlayerState;
    /* The mined gold of the score moves by as much, before and after upkeep alike (#2139, upkeep-gains.j). Ours set the
     * one before upkeep to the new sum and left the other, so AdjustPlayerStateBJ's gold did not reach it. */
    if (*whichPlayerState == PLAYERSTATE_GOLD_GATHERED) {
        client->score.values[WC3_PLAYER_SCORE_GOLD_MINED_TOTAL] += *slot - before;
        client->score.values[WC3_PLAYER_SCORE_GOLD_MINED_UPKEEP] += *slot - before;
    }
    if (*whichPlayerState == PLAYERSTATE_RESOURCE_FOOD_USED) {
        uint32_t const gold = client->ps.stats[PLAYERSTATE_GOLD_UPKEEP_RATE];
        uint32_t const lumber = client->ps.stats[PLAYERSTATE_LUMBER_UPKEEP_RATE];
        G_UpdateUpkeepAfterFoodChange(client, (int32_t)before);
        if (gold != client->ps.stats[PLAYERSTATE_GOLD_UPKEEP_RATE]) changed |= UINT32_C(1) << PLAYERSTATE_GOLD_UPKEEP_RATE;
        if (lumber != client->ps.stats[PLAYERSTATE_LUMBER_UPKEEP_RATE]) changed |= UINT32_C(1) << PLAYERSTATE_LUMBER_UPKEEP_RATE;
    }
    /* A hero token changes what a hero costs, so the card that shows the price is rebuilt with it. */
    if (*whichPlayerState == PLAYERSTATE_RESOURCE_FOOD_USED ||
        *whichPlayerState == PLAYERSTATE_RESOURCE_FOOD_CAP ||
        *whichPlayerState == PLAYERSTATE_FOOD_CAP_CEILING ||
        *whichPlayerState == PLAYERSTATE_RESOURCE_HERO_TOKENS) {
        G_InvalidateCommands(client);
    }
    G_RunPlayerStateEventsNow(PLAYER_NUM(whichPlayer), changed);
    return 0;
}
uint32_t RemovePlayer(jass_t *j) {
    /* Warcraft records a per-player result and transitions that slot to LEFT.
     * The shared result helper also backs developer win/lose cheats so both
     * routes publish the same player events and use the same result UI path. */
    player_t *whichPlayer = jass_checkhandle(j, 1, "player");
    uint32_t *gameResult = jass_checkhandle(j, 2, "playergameresult");

    BZ_WC3_SCORE_LOG("RemovePlayer enter player_handle=%p result_handle=%p result=%ld events=%u/%u",
        (void *)whichPlayer, (void *)gameResult,
        gameResult ? (long)*gameResult : -1L,
        (unsigned)level.events.read, (unsigned)level.events.write);

    if (!whichPlayer || !gameResult || *gameResult > 3) {
        BZ_WC3_SCORE_LOG("RemovePlayer ignored reason=invalid_args player=%p result=%ld",
            (void *)whichPlayer, gameResult ? (long)*gameResult : -1L);
        return 0;
    }

    if (G_RemovePlayerWithResult(PLAYER_NUM(whichPlayer), *gameResult) && *gameResult == 0)
        G_CampaignProgressRecordVictory(PLAYER_NUM(whichPlayer));
    return 0;
}
uint32_t CachePlayerHeroData(jass_t *j) {
    //player_t *whichPlayer = jass_checkhandle(j, 1, "player");
    return 0;
}
uint32_t SetFogStateRect(jass_t *j) {
    player_t *forWhichPlayer = jass_checkhandle(j, 1, "player");
    uint32_t *whichState = jass_checkhandle(j, 2, "fogstate");
    box2_t const *where = jass_checkhandle(j, 3, "rect");
    bool useSharedVision = jass_checkboolean(j, 4);
    if (forWhichPlayer && whichState && where) {
        fogWrite_t fog = { PLAYER_NUM(forWhichPlayer), *whichState, useSharedVision };
        G_FowSetStateRect(&fog, where);
    }
    return 0;
}
uint32_t SetFogStateRadius(jass_t *j) {
    player_t *forWhichPlayer = jass_checkhandle(j, 1, "player");
    uint32_t *whichState = jass_checkhandle(j, 2, "fogstate");
    vec2_t center = { jass_checknumber(j, 3), jass_checknumber(j, 4) };
    float radius = jass_checknumber(j, 5);
    bool useSharedVision = jass_checkboolean(j, 6);
    /* 1.29.2 writes the whole tiles of a radius modifier, once (tools/parity/probes/fog-state-radius.j). */
    if (forWhichPlayer && whichState)
        G_FowSetStateRadius(&(fogWrite_t){ PLAYER_NUM(forWhichPlayer), *whichState, useSharedVision }, &center, radius);
    return 0;
}
uint32_t SetFogStateRadiusLoc(jass_t *j) {
    player_t *forWhichPlayer = jass_checkhandle(j, 1, "player");
    uint32_t *whichState = jass_checkhandle(j, 2, "fogstate");
    vec2_t const *center = jass_checkhandle(j, 3, "location");
    float radius = jass_checknumber(j, 4);
    bool useSharedVision = jass_checkboolean(j, 5);
    if (forWhichPlayer && whichState && center)
        G_FowSetStateRadius(&(fogWrite_t){ PLAYER_NUM(forWhichPlayer), *whichState, useSharedVision }, center, radius);
    return 0;
}
/* A view switch from a script: the local player's view under GetLocalPlayer, else every player's. */
static uint32_t api_set_view_flag(uint32_t flag, bool set) {
    if (currentplayer) {
        SET_FLAG(PLAYER_CLIENT(currentplayer)->ps.rdflags, flag, set);
    } else FOR_LOOP(i, game.max_clients) {
        SET_FLAG(game.clients[i].ps.rdflags, flag, set);
    }
    return 0;
}
uint32_t FogMaskEnable(jass_t *j) { return api_set_view_flag(RDF_NOFOGMASK, !jass_checkboolean(j, 1)); }
uint32_t FogEnable(jass_t *j) { return api_set_view_flag(RDF_NOFOG, !jass_checkboolean(j, 1)); }
/* The boundary tint: ground outside the playable area drawn dark (#1676); CinematicModeBJ turns it off. */
uint32_t EnableWorldFogBoundary(jass_t *j) { return api_set_view_flag(RDF_NOFOGBOUNDARY, !jass_checkboolean(j, 1)); }
uint32_t IsFogMaskEnabled(jass_t *j) {
    API_EACH_PLAYER(IsFogMaskEnabled);
    return jass_pushboolean(j, !(PLAYER_CLIENT(currentplayer)->ps.rdflags & RDF_NOFOGMASK));
}
uint32_t IsFogEnabled(jass_t *j) {
    API_EACH_PLAYER(IsFogEnabled);
    return jass_pushboolean(j, !(PLAYER_CLIENT(currentplayer)->ps.rdflags & RDF_NOFOG));
}
static fogModifier_t *G_NewFogModifier(jass_t *j, player_t *player, uint32_t *state, bool useShared) {
    fogModifier_t *fogmodifier = G_FogModifierCreate(player ? PLAYER_NUM(player) : 0,
                                                     state ? *state : 0, useShared);
    if (!fogmodifier) {
        jass_pushnullhandle(j, "fogmodifier");
        return NULL;
    }
    jass_pushlighthandle(j, fogmodifier, "fogmodifier");
    return fogmodifier;
}
uint32_t CreateFogModifierRect(jass_t *j) {
    player_t *forWhichPlayer = jass_checkhandle(j, 1, "player");
    uint32_t *whichState = jass_checkhandle(j, 2, "fogstate");
    box2_t const *where = jass_checkhandle(j, 3, "rect");
    bool useSharedVision = jass_checkboolean(j, 4);
    bool afterUnits = jass_checkboolean(j, 5);
    /* A modifier for a null player used to fall back to player 0 and reveal for Red. */
    if (!forWhichPlayer) return jass_pushnullhandle(j, "fogmodifier");
    fogModifier_t *mod = G_NewFogModifier(j, forWhichPlayer, whichState, useSharedVision);
    if (mod && where) {
        mod->is_rect = true;
        mod->after_units = afterUnits;
        mod->rect = *where;
        G_FowApplyModifierImmediately(mod);
    }
    return 1;
}
uint32_t CreateFogModifierRadius(jass_t *j) {
    player_t *forWhichPlayer = jass_checkhandle(j, 1, "player");
    uint32_t *whichState = jass_checkhandle(j, 2, "fogstate");
    float centerx = jass_checknumber(j, 3);
    float centerY = jass_checknumber(j, 4);
    float radius = jass_checknumber(j, 5);
    bool useSharedVision = jass_checkboolean(j, 6);
    bool afterUnits = jass_checkboolean(j, 7);
    /* A modifier for a null player used to fall back to player 0 and reveal for Red. */
    if (!forWhichPlayer) return jass_pushnullhandle(j, "fogmodifier");
    fogModifier_t *mod = G_NewFogModifier(j, forWhichPlayer, whichState, useSharedVision);
    if (mod) {
        mod->after_units = afterUnits;
        mod->center = MAKE(vec2_t, centerx, centerY);
        mod->radius = radius;
        G_FowApplyModifierImmediately(mod);
    }
    return 1;
}
uint32_t CreateFogModifierRadiusLoc(jass_t *j) {
    player_t *forWhichPlayer = jass_checkhandle(j, 1, "player");
    uint32_t *whichState = jass_checkhandle(j, 2, "fogstate");
    vec2_t const *center = jass_checkhandle(j, 3, "location");
    float radius = jass_checknumber(j, 4);
    bool useSharedVision = jass_checkboolean(j, 5);
    bool afterUnits = jass_checkboolean(j, 6);
    /* A modifier for a null player used to fall back to player 0 and reveal for Red. */
    if (!forWhichPlayer) return jass_pushnullhandle(j, "fogmodifier");
    fogModifier_t *mod = G_NewFogModifier(j, forWhichPlayer, whichState, useSharedVision);
    if (mod && center) {
        mod->after_units = afterUnits;
        mod->center = *center;
        mod->radius = radius;
        G_FowApplyModifierImmediately(mod);
    }
    return 1;
}
uint32_t DestroyFogModifier(jass_t *j) {
    fogModifier_t *whichFogModifier = jass_checkhandle(j, 1, "fogmodifier");
    if (whichFogModifier) G_EndJassNumber(whichFogModifier->script_id);
    G_FogModifierDestroy(whichFogModifier);
    return 0;
}
uint32_t FogModifierStart(jass_t *j) {
    fogModifier_t *whichFogModifier = jass_checkhandle(j, 1, "fogmodifier");
    G_FogModifierStart(whichFogModifier);
    return 0;
}
uint32_t FogModifierStop(jass_t *j) {
    fogModifier_t *whichFogModifier = jass_checkhandle(j, 1, "fogmodifier");
    G_FogModifierStop(whichFogModifier);
    return 0;
}
/* Retail runs a text addressed to one player on every machine and only that player's own machine shows it. In one
 * player's context (a GetLocalPlayer() branch, or a run per player for a per-player argument) the text reaches the
 * target only when the context is the target's; every run showed it, so a per-player message repeated once per player
 * with each player's words. */
static bool G_TextReachesMachine(player_t const *to) {
    return to && (!currentplayer || PLAYER_NUM(currentplayer) == PLAYER_NUM(to));
}

uint32_t DisplayTextToPlayer(jass_t *j) {
    player_t *toPlayer = jass_checkhandle(j, 1, "player");
    float x = jass_checknumber(j, 2);
    float y = jass_checknumber(j, 3);
    cstring_t message = jass_checkstring(j, 4);
    if (TutorialTextDebugEnabledPlayer()) {
        int32_t trigger_ordinal;
        cstring_t caller;
        TutorialTextDebugContextPlayer(j, &trigger_ordinal, &caller);
        fprintf(stderr,
                "WC3_TUTORIAL_TEXT native=DisplayTextToPlayer trigger=%ld caller=\"%s\" player=%d x=%.3f y=%.3f duration=auto raw=\"%s\" resolved=\"%s\"\n",
                (long)trigger_ordinal, caller ? caller : "(native/root)",
                toPlayer ? (int)PLAYER_NUM(toPlayer) : -1, x, y,
                message ? message : "", G_LevelString(message) ? G_LevelString(message) : "");
    }
    G_TestMapText(j, message); /* Test Map's Play tab in the editor (g_test_map.c) */
    if (G_TextReachesMachine(toPlayer)) UI_ShowText(PLAYER_ENT(toPlayer), &MAKE(vec2_t, x, y), message, UI_MessageDuration(message));
    return 0;
}
uint32_t DisplayTimedTextToPlayer(jass_t *j) {
    player_t *toPlayer = jass_checkhandle(j, 1, "player");
    float x = jass_checknumber(j, 2);
    float y = jass_checknumber(j, 3);
    float duration = jass_checknumber(j, 4);
    cstring_t message = jass_checkstring(j, 5);
    if (TutorialTextDebugEnabledPlayer()) {
        int32_t trigger_ordinal;
        cstring_t caller;
        TutorialTextDebugContextPlayer(j, &trigger_ordinal, &caller);
        fprintf(stderr,
                "WC3_TUTORIAL_TEXT native=DisplayTimedTextToPlayer trigger=%ld caller=\"%s\" player=%d x=%.3f y=%.3f duration=%.3f raw=\"%s\" resolved=\"%s\"\n",
                (long)trigger_ordinal, caller ? caller : "(native/root)",
                toPlayer ? (int)PLAYER_NUM(toPlayer) : -1, x, y, duration,
                message ? message : "", G_LevelString(message) ? G_LevelString(message) : "");
    }
    G_TestMapText(j, message); /* Test Map's Play tab in the editor (g_test_map.c) */
    if (G_TextReachesMachine(toPlayer)) UI_ShowText(PLAYER_ENT(toPlayer), &MAKE(vec2_t, x, y), message, duration);
    return 0;
}
uint32_t DisplayTimedTextFromPlayer(jass_t *j) {
    player_t *toPlayer = jass_checkhandle(j, 1, "player");
    float x = jass_checknumber(j, 2);
    float y = jass_checknumber(j, 3);
    float duration = jass_checknumber(j, 4);
    cstring_t message = jass_checkstring(j, 5);
    if (TutorialTextDebugEnabledPlayer()) {
        int32_t trigger_ordinal;
        cstring_t caller;
        TutorialTextDebugContextPlayer(j, &trigger_ordinal, &caller);
        fprintf(stderr,
                "WC3_TUTORIAL_TEXT native=DisplayTimedTextFromPlayer trigger=%ld caller=\"%s\" player=%d x=%.3f y=%.3f duration=%.3f raw=\"%s\" resolved=\"%s\"\n",
                (long)trigger_ordinal, caller ? caller : "(native/root)",
                toPlayer ? (int)PLAYER_NUM(toPlayer) : -1, x, y, duration,
                message ? message : "", G_LevelString(message) ? G_LevelString(message) : "");
    }
    /* toPlayer names the sender, not the recipient (CustomDefeatBJ's PLAYER_DEFEATED, GameOverDialogBJ's
     * PLAYER_LEFT_GAME): retail shows the text to every player, or to the one machine of a GetLocalPlayer branch, with
     * GetPlayerName(toPlayer), uncoloured, for the first %s. A later %s or other formatter prints garbage on retail
     * and stays as written here. Showing it to toPlayer alone with %s left in was the old behaviour. */
    G_TestMapText(j, message); /* Test Map's Play tab in the editor (g_test_map.c) */
    if (toPlayer) {
        char text[sizeof(((messageLine_t *)0)->text)];
        cstring_t const resolved = G_LevelString(message) ? G_LevelString(message) : "";
        cstring_t const mark = strstr(resolved, "%s");
        snprintf(text, sizeof(text), "%.*s%s%s", mark ? (int)(mark - resolved) : (int)strlen(resolved), resolved,
                 mark ? PlayerName(toPlayer) : "", mark ? mark + 2 : "");
        FOR_LOOP(i, game.max_clients) {
            edict_t *ent = G_GetPlayerEntityByNumber(i);
            if (ent && ent->client && (!currentplayer || PLAYER_ENT(currentplayer) == ent))
                UI_ShowText(ent, &MAKE(vec2_t, x, y), text, duration);
        }
    }
    return 0;
}
uint32_t ClearTextMessages(jass_t *j) {
    if (currentplayer) {
        UI_ClearTextMessages(PLAYER_ENT(currentplayer));
    } else {
        FOR_LOOP(i, game.max_clients) {
            edict_t *ent = G_GetPlayerEntityByNumber(i);
            if (ent && ent->client) UI_ClearTextMessages(ent);
        }
    }
    return 0;
}
uint32_t StartMeleeAI(jass_t *j) {
    player_t *player = jass_checkhandle(j, 1, "player");
    if (!player) return 0;
    gameClient_t const *client = PLAYER_CLIENT(player);
    int32_t const slot = G_PlayerSlotState(client);
    /* A user in EMPTY or PLAYING and a computer in EMPTY leave the AI slot alone. */
    if ((client->jass.controller == 0 && slot < 2) ||
        (client->jass.controller == 1 && slot == 0)) return 0;
    cstring_t script = jass_checkstring(j, 2);
    if (G_BotStart(player, script, BOT_MELEE)) G_BotRunNow(player);
    return 0;
}
uint32_t StartCampaignAI(jass_t *j) {
    player_t *player = jass_checkhandle(j, 1, "player");
    cstring_t script = jass_checkstring(j, 2);
    if (G_BotStart(player, script, BOT_CAMPAIGN)) G_BotRunNow(player);
    return 0;
}
uint32_t CommandAI(jass_t *j) {
    player_t *player = jass_checkhandle(j, 1, "player");
    G_BotPushCommand(player, jass_checkinteger(j, 2), jass_checkinteger(j, 3));
    return 0;
}
uint32_t PauseCompAI(jass_t *j) {
    player_t *player = jass_checkhandle(j, 1, "player");
    bool pause = jass_checkboolean(j, 2);
    if (player) G_BotPause(PLAYER_NUM(player), pause);
    return 0;
}
uint32_t RemoveAllGuardPositions(jass_t *j) {
    player_t *player = jass_checkhandle(j, 1, "player");
    if (player) G_BotRemoveAllGuardPositions(player);
    return 0;
}
uint32_t SetTerrainType(jass_t *j) {
    vec2_t const point = { jass_checknumber(j, 1), jass_checknumber(j, 2) };
    G_PaintGround(&point, &(groundBrush_t){ .type = (uint32_t)jass_checkinteger(j, 3),
                                           .variation = jass_checkinteger(j, 4),
                                           .size = jass_checkinteger(j, 5), .square = jass_checkinteger(j, 6) != 0 });
    return 0;
}
uint32_t SetBlight(jass_t *j) {
    player_t *whichPlayer = jass_checkhandle(j, 1, "player");
    vec2_t point = { jass_checknumber(j, 2), jass_checknumber(j, 3) };
    float radius = jass_checknumber(j, 4);
    bool addBlight = jass_checkboolean(j, 5);
    (void)whichPlayer; /* Blight is global terrain state; player is API-compatible ownership context. */
    G_SetBlightRadius(&point, radius, addBlight);
    return 0;
}
uint32_t SetBlightRect(jass_t *j) {
    player_t *whichPlayer = jass_checkhandle(j, 1, "player");
    box2_t const *r = jass_checkhandle(j, 2, "rect");
    bool addBlight = jass_checkboolean(j, 3);
    (void)whichPlayer;
    if (r) G_SetBlightRect(r, addBlight);
    return 0;
}
uint32_t SetBlightPoint(jass_t *j) {
    player_t *whichPlayer = jass_checkhandle(j, 1, "player");
    vec2_t point = { jass_checknumber(j, 2), jass_checknumber(j, 3) };
    bool addBlight = jass_checkboolean(j, 4);
    (void)whichPlayer;
    G_SetBlightPoint(&point, addBlight);
    return 0;
}
uint32_t SetBlightLoc(jass_t *j) {
    player_t *whichPlayer = jass_checkhandle(j, 1, "player");
    vec2_t const *whichLocation = jass_checkhandle(j, 2, "location");
    float radius = jass_checknumber(j, 3);
    bool addBlight = jass_checkboolean(j, 4);
    (void)whichPlayer;
    if (whichLocation) G_SetBlightRadius(whichLocation, radius, addBlight);
    return 0;
}

uint32_t ClearSelection(jass_t *j) {
    (void)j;
    G_ScriptClearSelection(currentplayer);
    return 0;
}
uint32_t SelectUnit(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    bool flag = jass_checkboolean(j, 2);
    if (whichUnit) G_ScriptSelectUnit(currentplayer, whichUnit, flag);
    return 0;
}
/* Scales the owner's Hero revive time (G_HeroReviveTime); 1 is the authored time. */
uint32_t SetPlayerHandicapReviveTime(jass_t *j) {
    player_t *player = jass_checkhandle(j, 1, "player");
    if (player) PLAYER_CLIENT(player)->jass.handicap_revive = MAX(0, jass_checknumber(j, 2));
    return 0;
}
uint32_t GetPlayerHandicapReviveTime(jass_t *j) {
    player_t *player = jass_checkhandle(j, 1, "player");
    return jass_pushnumber(j, player ? PLAYER_CLIENT(player)->jass.handicap_revive : 1.0f);
}
