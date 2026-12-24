#include "g_local.h"
#include "g_minimap_markers.h"
#include "skills/s_skills.h"
#include "games/warcraft-3/common/minimap.h"
#include "games/warcraft-3/common/player_colors.h"

#define WC3_DEFAULT_MINIMAP_INDICATOR "UI\\Minimap\\Minimap-Ping.mdl"
/* Measured in 1.29.2 at 30 frames a second (alerts-and-minimap-pings.md#measured-in-1292): each ping stayed visible
 * about 0.2 s past its duration (PingMinimap at 1 and 3 seconds showed 1.2 and 3.17), so these are the visible times
 * less that. All three were one second, an unmeasured default (issue #574). */
#define WC3_BUILD_PING_DURATION 1.35f  // seconds; a finished Farm's ping showed 1.53
#define WC3_ATTACK_PING_DURATION 2.8f  // seconds; an attacked Footman's showed 2.95, twice
#define WC3_SIGNAL_PING_DURATION 5.0f  // seconds; an Alt-click's showed 5.13

/* The ping indicator model, war3skins.txt [Default] MinimapIndicator, published once at map load (G_LoadMap).
 * Fix (#2207, docs/architecture/fog-leaks.md): each ping wrote CS_MINIMAP with its recipient's race skin, and a
 * configstring goes to every client, so every player saw the moment anyone got a ping. 1.29.2's skins set it only in
 * [Default]; the configstring is one for all clients, so a race section's own value could not apply per player. */
void G_PublishMinimapIndicator(void) {
    cstring_t model = Theme_PlayerString(NULL, "MinimapIndicator", WC3_DEFAULT_MINIMAP_INDICATOR);
    gi.configstring(CS_MINIMAP, model && model[0] ? model : WC3_DEFAULT_MINIMAP_INDICATOR);
}

/* Serialize transient minimap presentation for one connected client. */
void G_SendMinimapPing(gameClient_t *client, vec2_t const *position, float duration, color32_t color, uint32_t flags) {
    edict_t *clent;

    if (!client || !position || duration <= 0.0f || !client->connected || !gi.MinimapPing) return;
    clent = G_GetPlayerEntityByNumber(client->ps.number);
    if (!clent || !clent->client) return;
    gi.MinimapPing(clent, position, duration, color.a ? color : COLOR32_WHITE, flags);
}

/* A [PingColor] key of UI\MiscData.txt (alpha, red, green, blue, as every Misc color); retail's own value where the
 * data has none. 1.29.2 drew a finished building's and PingMinimap's ping in PingColor (green) and an attack alert in
 * PingAttackColor (red) with the player recoloured blue, so neither follows the player's colour. */
color32_t G_MinimapPingColor(cstring_t key) {
    cstring_t value = Stb_IniCacheFind(&game.config.misc, "PingColor", key);
    int v[4];
    if (value && sscanf(value, "%d,%d,%d,%d", &v[0], &v[1], &v[2], &v[3]) == 4) {
        FOR_LOOP(i, 4) v[i] = MAX(0, MIN(255, v[i]));
        return MAKE(color32_t, (uint8_t)v[1], (uint8_t)v[2], (uint8_t)v[3], (uint8_t)v[0]);
    }
    return strcmp(key, "PingAttackColor") ? MAKE(color32_t, 0, 255, 0, 255) : MAKE(color32_t, 255, 0, 0, 255);
}

/* Derive owner alerts from the completed entity so no alert state enters save/load. */
void G_SendOwnerMinimapAlert(edict_t *ent) {
    gameClient_t *client;

    if (!ent || ent->s.player >= MAX_PLAYERS) return;
    client = G_GetPlayerClientByNumber(ent->s.player);
    if (!client || client->ps.number != ent->s.player) return;
    /* Measured for a finished building; training and research share the alert, unmeasured. */
    G_SendMinimapPing(client, &ent->s.origin2, WC3_BUILD_PING_DURATION, G_MinimapPingColor("PingColor"), MINIMAP_PING_REMEMBER);
}


/* How long an attack alert waits before the next of its kind, measured in 1.29.2 with a unit hit every 0.3 s or so
 * (alerts-and-minimap-pings.md#how-often-an-attack-alerts, #750): a map's AttackNotifyDelay of 2, 5 and 10 waited
 * 3.1, 6.3 and 12.7 s, and 20, 30 (the stock Units\MiscData.txt value) and 50 all 18.2 to 18.7 s. Every alert
 * waited the whole AttackNotifyDelay here, 30 s in a stock game. */
#define WC3_ATTACK_NOTIFY_DELAY_SCALE 1.25f // share of AttackNotifyDelay an alert waits; 10 s waited 12.7
#define WC3_ATTACK_NOTIFY_WAIT_MAX 18.0f    // seconds; the longest wait, whatever the delay; 30 and 50 waited 18.4

/* Automatic attack-alert policy is WC3 game logic, not a generic minimap feature. Each recipient waits for each kind
 * of alert apart (G_AttackAlertKind): a Farm attacked 5 s after a Footman alerted at once, and each repeated on its
 * own rhythm (measured, #750); every kind shared one wait. */
static struct {
    uint32_t until; // ms of game time; the kind's next alert waits for it
    uint32_t near_until; // ms of game time; until then nothing near `at` alerts, of any kind
    vec2_t at; // world; the last victim of the kind
} wc3_attack_alerts[MAX_PLAYERS][4];

/* An alert's kind, its index into wc3_attack_alerts: town or not, own or an ally's, each with its own sound and
 * cooldown. Measured apart across all four kinds in 1.29.2 (alerts-and-minimap-pings.md#measured-in-1292, #750, #2810). */
static uint32_t G_AttackAlertKind(bool allied, bool town) { return (allied ? 2 : 0) + town; }

void G_ResetAttackAlerts(void) {
    memset(wc3_attack_alerts, 0, sizeof(wc3_attack_alerts));
}

/* Whether an attack on `victim` lies within `range` of `point`, counted to the unit's edge as 1.29.2 counts both of the
 * distances below (alerts-and-minimap-pings.md#how-near-an-attack-stays-silent, #2867): its collision size in the data,
 * not edict_t.collision, which for a building is its footprint's. A Peasant, a Footman, a Farm and an Ancient Protector
 * 16, 31, 72 and 144 past the range were still silent, and 4 farther out they alerted. */
static bool G_AttackAlertNear(edict_t const *victim, vec2_t const *point, float range) {
    return Vector2_distance(&victim->s.origin2, point) - G_UnitCollision(victim->class_id) <= range;
}

/* An attack within AttackNotifyRange of the point the view looks at stays silent, on the screen or not, and never
 * farther out than this: 1.29.2 drew the same line with 1250 (stock) and 3000. Only the key counted here, so in a stock
 * game attacks up to 1250 from the view gave no alert, and a map's 3000 silenced most of a small map. */
#define WC3_ATTACK_NOTIFY_RANGE_MAX 1000.0f // world units from the camera's target to the unit's edge

static bool G_AttackAlertRecipientInRange(gameClient_t const *recipient, edict_t const *victim) {
    float const range = MIN(game.constants.attackNotifyRange, WC3_ATTACK_NOTIFY_RANGE_MAX);
    return range > 0.0f && G_AttackAlertNear(victim, &recipient->camera.state.position, range);
}

/* For three seconds after an alert nothing near it alerts again, whatever its kind and whatever AttackNotifyRange and
 * AttackNotifyDelay say (#2867): in 1.29.2 a Footman hit 1.5 s after a Farm was silent 628 away and alerted 634 away, a
 * Farm after a Footman at 670 and 674, and one 250 away was silent at 2.95 s and alerted at 3.05. Each kind minded only
 * its own wait, so one fight beside a building gave a unit and a town alert at once. */
#define WC3_ATTACK_NOTIFY_NEAR_RANGE 600.0f // world units from the last alert to the next victim's edge
#define WC3_ATTACK_NOTIFY_NEAR_TIME 3000    // ms from the last alert

static bool G_AttackAlertCanNotify(gameClient_t const *recipient, edict_t const *victim, uint32_t kind) {
    uint32_t player;
    if (!recipient || !recipient->connected) return false;
    player = recipient->ps.number;
    if (player >= MAX_PLAYERS || G_Time() < wc3_attack_alerts[player][kind].until ||
        G_AttackAlertRecipientInRange(recipient, victim)) return false;
    FOR_LOOP(k, 4)
        if (G_Time() < wc3_attack_alerts[player][k].near_until &&
            G_AttackAlertNear(victim, &wc3_attack_alerts[player][k].at, WC3_ATTACK_NOTIFY_NEAR_RANGE)) return false;
    return true;
}

static void G_AttackAlertCommitCooldown(gameClient_t const *recipient, vec2_t const *position, uint32_t kind) {
    float wait;
    if (!recipient || recipient->ps.number >= MAX_PLAYERS) return;
    wait = MIN(MAX(0.0f, game.constants.attackNotifyDelay) * WC3_ATTACK_NOTIFY_DELAY_SCALE, WC3_ATTACK_NOTIFY_WAIT_MAX);
    wc3_attack_alerts[recipient->ps.number][kind].until = G_Time() + (uint32_t)(wait * 1000.0f);
    wc3_attack_alerts[recipient->ps.number][kind].near_until = G_Time() + WC3_ATTACK_NOTIFY_NEAR_TIME;
    wc3_attack_alerts[recipient->ps.number][kind].at = *position;
}

static void G_AttackAlertPlaySound(gameClient_t *recipient, bool allied, bool town) {
    edict_t *clent;
    cstring_t skin_key, alias;
    if (!recipient) return;
    skin_key = allied
        ? (town ? "AllyTownUnderAttackSound" : "AllyUnderAttackSound")
        : (town ? "TownAttackSound" : "UnderAttackSound");
    alias = Theme_PlayerString(recipient, skin_key, NULL);
    clent = G_GetPlayerEntityByNumber(recipient->ps.number);
    if (clent && alias && alias[0]) G_PlayUISoundForPlayer(clent, alias);
}

/* Measured in 1.29.2 (#2810): town classification follows authored building status (isbldg), excluding uprooted
 * Night Elf Ancients, and ignores runtime UnitAddType/UnitRemoveType(UNIT_TYPE_STRUCTURE). */
static bool G_AttackAlertIsTown(edict_t const *victim) {
    return G_UnitIsBuilding(victim->class_id) && (!S_AncientHasRootAbility(victim) || S_AncientIsRooted(victim));
}

/* Measured in 1.29.2 (#2810): allied building alerts require owner->recipient ALLIANCE_HELP_REQUEST and
 * recipient->owner ALLIANCE_HELP_RESPONSE (neither ALLIANCE_PASSIVE nor ALLIANCE_SHARED_VISION is required).
 * Allied non-buildings (units, workers, Heroes, computer wave allies) stay silent unless owner->recipient also
 * grants ALLIANCE_SHARED_ADVANCED_CONTROL. Previously every passive + help-request ally was alerted on unit hits,
 * spamming Allyunderattack text and pings on custom Hero/TD/AoS maps. */
static bool G_AttackAlertRecipientEligible(gameClient_t const *owner, gameClient_t const *recipient, bool town) {
    if (!G_GetPlayerAlliance(&owner->ps, &recipient->ps, ALLIANCE_HELP_REQUEST) ||
        !G_GetPlayerAlliance(&recipient->ps, &owner->ps, ALLIANCE_HELP_RESPONSE))
        return false;
    return town || G_GetPlayerAlliance(&owner->ps, &recipient->ps, ALLIANCE_SHARED_ADVANCED_CONTROL);
}

static void G_AttackAlertNotify(gameClient_t *recipient, edict_t *victim, bool allied, bool town) {
    color32_t const color = G_MinimapPingColor("PingAttackColor");
    uint32_t const kind = G_AttackAlertKind(allied, town);
    if (!recipient || !victim || !G_AttackAlertCanNotify(recipient, victim, kind)) return;
    G_AttackAlertPlaySound(recipient, allied, town);
    /* None of the four attack alerts emits advisor text in 1.29.2 (#2073, #2810); previously allied units printed
     * CommandStrings Allyunderattack ("%s is under attack."). */
    /* An alert opens with the converging wedges (MINIMAP_PING_ALERT, measured, #749); it opened as a plain ping. */
    uint32_t const flags = MINIMAP_PING_REMEMBER | MINIMAP_PING_ALERT;
    G_SendMinimapPing(recipient, &victim->s.origin2, WC3_ATTACK_PING_DURATION, color, flags);
    G_AttackAlertCommitCooldown(recipient, &victim->s.origin2, kind);
}

/* Every hit on a unit but a buff's damage over time calls this (T_DamageInternal, #2959), a hit for nothing too.
 * UnitIgnoreAlarm has no say here (#2868): a Farm with the flag alerted its owner in 1.29.2 like one without it
 * (tools/parity/probes/ignore-alarm-alert.j). The flag muted every alert about its unit. */
void G_WC3_AttackAlert(edict_t *victim, edict_t *attacker) {
    gameClient_t *owner;
    bool town;

    if (!victim || !attacker || victim->s.player >= PLAYER_NEUTRAL_AGGRESSIVE || attacker->s.player >= MAX_PLAYERS ||
        victim->s.player == attacker->s.player || !S_SpellIsEnemy(attacker, victim)) return;
    owner = G_GetPlayerClientByNumber(victim->s.player);
    if (!owner || owner->ps.number != victim->s.player) return;

    town = G_AttackAlertIsTown(victim);
    G_AttackAlertNotify(owner, victim, false, town);

    FOR_LOOP(i, game.max_clients) {
        gameClient_t *recipient = game.clients + i;
        if (recipient == owner || recipient->ps.number >= PLAYER_NEUTRAL_AGGRESSIVE ||
            recipient->ps.number == attacker->s.player) continue;
        if (!G_AttackAlertRecipientEligible(owner, recipient, town)) continue;
        G_AttackAlertNotify(recipient, victim, true, town);
    }
}

/* Cursor color follows the skin's team-color image, not a hardcoded RGB palette. */
uint32_t G_SignalColorImage(gameClient_t *client) {
    cstring_t prefix = Theme_PlayerString(client, "TeamColor", NULL);
    cstring_t count_text = Theme_PlayerString(client, "TeamColors", NULL);
    uint32_t count = count_text ? strtoul(count_text, NULL, 10) : 0;
    uint32_t color = client->ps.color;
    PATHSTR path;
    if (!prefix || !*prefix || !count) {
        fprintf(stderr, "WC3 signal: missing or invalid TeamColor/TeamColors skin fields\n");
        return 0;
    }
    color %= count;
    if (client->ps.stats[WC3_PLAYERSTAT_MINIMAP_ALLY_COLOR] == WC3_MINIMAP_ALLY_COLOR_WORLD) {
        if (!G_TeamColorFilter("ColorIndexPlayer", &color)) return 0;
        if (color >= count) {
            fprintf(stderr, "WC3 signal: ColorIndexPlayer %u exceeds TeamColors %u\n", color, count);
            return 0;
        }
    }
    snprintf(path, sizeof(path), "%s%02u.blp", prefix, color);
    return GI_ImageIndex(&gi, path);
}

/* The right button on the minimap while an order, a building or a dragged item waits for its place moves the view and
 * keeps the mode, as in 1.29.2 (#2901). The command cancelled it, as it does in the world, so a player could not look
 * round the map before choosing. The client marks a minimap click with the word "minimap". */
static bool minimap_look(edict_t *ent, uint32_t argc, cstring_t argv[]) {
    menu_t const *menu = &ent->client->menu;
    bool minimap = false;
    if (strcmp(argv[0], "smartpoint") || (!menu->on_entity_selected && !menu->on_location_selected)) return false;
    for (uint32_t i = 3; i < argc; i++) minimap |= !strcmp(argv[i], "minimap");
    if (minimap) G_ClientSetCameraPosition(ent, &MAKE(vec2_t, (float)atoi(argv[1]), (float)atoi(argv[2])));
    return minimap;
}

/* Signal is an overlay, not a replacement target callback. Right click/Esc
 * pops it; a left click emits an ally ping and restores the underlying command. */
bool G_SignalCommand(edict_t *ent, uint32_t argc, cstring_t argv[]) {
    gameClient_t *client = ent ? ent->client : NULL;
    vec2_t position;
    color32_t color;
    uint32_t rgb;
    if (!client || !argc) return false;
    if (!strcmp(argv[0], "signal")) {
        client->cursor_signal = true;
        return true;
    }
    if (!client->cursor_signal) return minimap_look(ent, argc, argv);
    /* Escape over a waiting command is its Cancel button: it ended that command and left the signal (1.29.2: the
     * signal goes first). */
    if (!strcmp(argv[0], "cancel") || !strcmp(argv[0], "smart") || !strcmp(argv[0], "smartpoint") ||
        (!strcmp(argv[0], "button") && argc >= 2 && !strcmp(argv[1], STR_CmdCancel))) {
        client->cursor_signal = false;
        return true;
    }
    if (!strcmp(argv[0], "point") && argc >= 3) {
        position = (vec2_t){atof(argv[1]), atof(argv[2])};
        if (!isfinite(position.x) || !isfinite(position.y)) return true;
    } else if (!strcmp(argv[0], "select") && argc >= 2) {
        char *end;
        unsigned long number = strtoul(argv[1], &end, 10);
        /* Only a unit the sender sees, as a click can select (#2199): a forged number pinged any unit's spot in fog. */
        if (*end || !number || number >= globals.num_edicts || !g_edicts[number].inuse ||
            !G_FowPlayerCanHoverEntity(client->ps.number, &g_edicts[number]))
            return true;
        position = g_edicts[number].s.origin2;
    } else return false;
    client->cursor_signal = false;
    /* 1.29.2 drew an Alt-click in the pinging player's own colour (blue after SetPlayerColor(Player(0), blue)); it was
     * white for one second (issue #574). */
    rgb = WC3_PlayerColorRGB(WC3_PLAYER_COLORS_DEFAULT, G_PlayerTeamColor(client->ps.number));
    color = MAKE(color32_t, (uint8_t)(rgb >> 16), (uint8_t)(rgb >> 8), (uint8_t)rgb, 255);
    /* It opens with the "!" and the expanding circle, as PingMinimapEx's extra effects (#749); it opened plain. */
    uint32_t const flags = MINIMAP_PING_REMEMBER | MINIMAP_PING_EXTRA_EFFECTS;
    FOR_LOOP(i, game.max_clients) {
        gameClient_t *recipient = game.clients + i;
        if (recipient == client || G_GetPlayerAlliance(&client->ps, &recipient->ps, ALLIANCE_PASSIVE))
            G_SendMinimapPing(recipient, &position, WC3_SIGNAL_PING_DURATION, color, flags);
    }
    return true;
}

/* The ally-colour filter is per-player presentation. Its Ally Color Mode button rides the console layer, so a
 * change drops the console cache and the next resource-bar pass re-sends the button with the new art. */
void G_SetMinimapAllyColor(gameClient_t *client, uint32_t mode) {
    client->ps.stats[WC3_PLAYERSTAT_MINIMAP_ALLY_COLOR] = (uint16_t)MIN(mode, WC3_MINIMAP_ALLY_COLOR_WORLD);
    client->resourcebar.gold = -1;
}
