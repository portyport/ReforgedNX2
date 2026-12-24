#ifndef WC3_GAME_OPTIONS_H
#define WC3_GAME_OPTIONS_H

#include "common/shared.h"

/* 1.29.2's map flags (common.j's mapflag, IsMapFlagSet) that a lobby's Advanced Options set. The host's setup screen
 * (menu/screens/advanced_options.c) turns its controls into these bits, the lobby carries them unread
 * (lobbyState_t.options, svc_lobby_setup), and the game seeds level.setup.map_flags with them before config() runs
 * (g_game_options.c). Which bits each control sets was measured in 1.29.2 with an IsMapFlagSet probe map
 * (docs/games/warcraft-3/lobby-options.md); three of them have no name in common.j or a name that says otherwise. */
#define WC3_MAP_FOG_HIDE_TERRAIN 0x1u // mapflag; MAP_FOG_HIDE_TERRAIN, Visibility: Hide Terrain
#define WC3_MAP_FOG_MAP_EXPLORED 0x2u // mapflag; MAP_FOG_MAP_EXPLORED, Visibility: Map Explored
#define WC3_MAP_FOG_ALWAYS_VISIBLE 0x4u // mapflag; MAP_FOG_ALWAYS_VISIBLE, Visibility: Always Visible
#define WC3_MAP_FOG_DEFAULT 0x8u // mapflag; common.j calls it MAP_USE_HANDICAPS, 1.29.2 sets it for Visibility: Default
#define WC3_MAP_OBSERVERS 0x10u // mapflag; MAP_OBSERVERS, set with OBSERVERS_ON_DEATH by Observers: Full Observers
#define WC3_MAP_OBSERVERS_ON_DEATH 0x20u // mapflag; MAP_OBSERVERS_ON_DEATH, Observers: Observers on Defeat
#define WC3_MAP_TEAMS_TOGETHER 0x40u // mapflag; no name in common.j, 1.29.2 sets it for Teams Together
#define WC3_MAP_RESOURCE_TRADING_ALLIES_ONLY 0x200u // mapflag; set with LOCK_ALLIANCE_CHANGES by Lock Teams
#define WC3_MAP_LOCK_ALLIANCE_CHANGES 0x400u // mapflag; MAP_LOCK_ALLIANCE_CHANGES, Lock Teams
#define WC3_MAP_ALLIANCE_CHANGES_HIDDEN 0x800u // mapflag; MAP_ALLIANCE_CHANGES_HIDDEN, a map's own (no lobby control)
#define WC3_MAP_LOCK_SPEED 0x4000u // mapflag; MAP_LOCK_SPEED = ConvertMapFlag(8192*2), a map's own
#define WC3_MAP_LOCK_RANDOM_SEED 0x8000u // mapflag; MAP_LOCK_RANDOM_SEED, set by Test Map
#define WC3_MAP_SHARED_ADVANCED_CONTROL 0x10000u // mapflag; MAP_SHARED_ADVANCED_CONTROL, Full Shared Unit Control
#define WC3_MAP_RANDOM_HERO 0x20000u // mapflag; MAP_RANDOM_HERO, Random Hero (Blizzard.j's melee start reads it)
#define WC3_MAP_RANDOM_RACES 0x40000u // mapflag; MAP_RANDOM_RACES, Random Races
#define WC3_MAP_REFEREES 0x400000u // mapflag; no name in common.j, 1.29.2 sets it for Observers: Referees
#define WC3_MAP_HOST_SAVES 0x01000000u // Open Work Work's own, bit 24 (1.29.2's mapflags end at 2^23): Host Keeps
                                     // Saves, every multiplayer save stays on the host's machine (#2209)
#define WC3_MAP_OBSERVERS_JOIN 0x40000000u // Open Work Work's own, no 1.29.2 mapflag uses it: Join In Progress, people
                                           // may join the running game as observers (docs: observers.md)
#define WC3_MAP_OBSERVERS_DELAY 0x30000000u // Open Work Work's own, bits 28-29 (1.29.2's mapflags end at 2^23): the
                                            // Observer Delay row (wc3_option_observer_delay) of a late observer
#define WC3_MAP_OBSERVERS_DELAY_SHIFT 28 // bits; where the Observer Delay row's index starts in the options word
#define WC3_MAP_CAMPAIGN_SESSION 0x80000000u // Open Work Work's own, bit 31: the host opened the lobby from the
                                             // campaign screen, so the mission plays as its campaign (coop-campaign.md)

#define WC3_MAP_FOG_MASK (WC3_MAP_FOG_HIDE_TERRAIN | WC3_MAP_FOG_MAP_EXPLORED | WC3_MAP_FOG_ALWAYS_VISIBLE | \
                          WC3_MAP_FOG_DEFAULT) // the Visibility popup's bits; exactly one is set in a lobby's options
#define WC3_MAP_OBSERVER_MASK (WC3_MAP_OBSERVERS | WC3_MAP_OBSERVERS_ON_DEATH | WC3_MAP_REFEREES) // the Observers popup's

/* One Advanced Options checkbox (AdvancedOptionsPane.fdf, top to bottom) and the map flags it sets when checked. */
typedef struct {
    cstring_t label;  /* the AdvancedOptionsDisplay.fdf value frame that shows it in a lobby */
    uint32_t flags;
    bool lan_only;    /* single player's custom game disables it (measured: Random Races) */
} wc3GameOptionCheck_t;

enum { WC3_OPT_LOCK_TEAMS, WC3_OPT_TEAMS_TOGETHER, WC3_OPT_FULL_SHARED, WC3_OPT_RANDOM_RACES, WC3_OPT_RANDOM_HERO,
       WC3_OPT_CHECKS };

static wc3GameOptionCheck_t const wc3_option_checks[WC3_OPT_CHECKS] = {
    { "LockTeamsValue", WC3_MAP_LOCK_ALLIANCE_CHANGES | WC3_MAP_RESOURCE_TRADING_ALLIES_ONLY, false },
    { "TeamsTogetherValue", WC3_MAP_TEAMS_TOGETHER, false },
    { "AdvSharedControlValue", WC3_MAP_SHARED_ADVANCED_CONTROL, false },
    { "RandomRacesValue", WC3_MAP_RANDOM_RACES, true },
    { "RandomHeroValue", WC3_MAP_RANDOM_HERO, false },
};

/* The Observers popup's rows in AdvancedOptionsPane.fdf's order with their GlobalStrings key and map flags. */
static struct { cstring_t key; uint32_t flags; } const wc3_option_observers[] = {
    { "FULL_OBSERVERS", WC3_MAP_OBSERVERS | WC3_MAP_OBSERVERS_ON_DEATH },
    { "OBSERVERS_ON_DEFEAT", WC3_MAP_OBSERVERS_ON_DEATH },
    { "REFEREES", WC3_MAP_REFEREES },
    { "NO_OBSERVERS", 0 },
};

/* The Visibility popup's rows in AdvancedOptionsPane.fdf's order. */
static struct { cstring_t key; uint32_t flags; } const wc3_option_visibility[] = {
    { "DEFAULT", WC3_MAP_FOG_DEFAULT },
    { "HIDE_TERRAIN", WC3_MAP_FOG_HIDE_TERRAIN },
    { "MAP_EXPLORED", WC3_MAP_FOG_MAP_EXPLORED },
    { "ALWAYS_VISIBLE", WC3_MAP_FOG_ALWAYS_VISIBLE },
};

/* The Observer Delay popup's rows (Open Work Work's own, under Join In Progress): how far behind the game a late
 * observer watches, so it cannot tell a player what the others do now (server/sv_delay.c). None is the first row and a
 * new game's, as Join In Progress itself starts off. */
static struct { cstring_t label; uint32_t seconds; } const wc3_option_observer_delay[] = {
    { "None", 0 },
    { "1 Minute", 60 },
    { "2 Minutes", 120 },
    { "5 Minutes", 300 },
};

/* What a new custom or LAN game starts with in 1.29.2: Lock Teams and Teams Together checked, No Observers,
 * Visibility Default. */
#define WC3_GAME_OPTIONS_DEFAULT (WC3_MAP_LOCK_ALLIANCE_CHANGES | WC3_MAP_RESOURCE_TRADING_ALLIES_ONLY | \
                                  WC3_MAP_TEAMS_TOGETHER | WC3_MAP_FOG_DEFAULT) // map flags; retail's starting options

#endif
