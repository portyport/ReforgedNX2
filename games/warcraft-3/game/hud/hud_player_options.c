/*
 * hud_player_options.c — a player's own Options that only the game can follow: the Hero Status Bar, portraits in
 * cinematics, movement sounds and which music a map plays. The client tells each as "userinfo <cvar> <value>" before
 * begin and at each change (CVAR_USERINFO, G_UserinfoCommand); none is saved in the game, and none changes what another
 * player sees.
 */
#include "hud_local.h"

/* Bits are by game.clients index; each says the player turned something off, so a player never heard from has 3.0's
 * defaults. */
static uint32_t no_hero_bars, no_portraits, no_movement_sounds, snap_worker, auto_aim;
static uint8_t music_choice[MAX_CLIENTS]; /* wc3MusicChoice_t */

_Static_assert(MAX_CLIENTS <= 32, "one bit per client");

/* The WarCraft I and II tracks of 3.0's storage, the recorded ones; *_opl.ogg beside each is its synthesizer twin. */
#define MUSIC_DIR "sound\\music\\mp3music\\"
#define MUSIC_WAR1 MUSIC_DIR "war1\\"
#define MUSIC_WAR2 MUSIC_DIR "war2\\"
#define MUSIC_WAR2_ORC \
    MUSIC_WAR2 "orc2.ogg," MUSIC_WAR2 "orc3.ogg," MUSIC_WAR2 "orc4.ogg," MUSIC_WAR2 "orc5.ogg"
#define MUSIC_WAR2_HUMAN \
    MUSIC_WAR2 "human2.ogg," MUSIC_WAR2 "human3.ogg," MUSIC_WAR2 "human4.ogg," MUSIC_WAR2 "human5.ogg"
#define MUSIC_WAR1_ALL \
    MUSIC_WAR1 "human1.ogg," MUSIC_WAR1 "human2.ogg," MUSIC_WAR1 "human3.ogg," MUSIC_WAR1 "orc1.ogg," \
    MUSIC_WAR1 "orc2.ogg," MUSIC_WAR1 "orc3.ogg"

static cstring_t const music_lists[WC3_MUSIC_CHOICE_COUNT] = {
    [WC3_MUSIC_CHOICE_WC2] = MUSIC_WAR2_HUMAN "," MUSIC_WAR2_ORC,
    [WC3_MUSIC_CHOICE_WC2_ORC] = MUSIC_WAR2_ORC,
    [WC3_MUSIC_CHOICE_WC2_HUMAN] = MUSIC_WAR2_HUMAN,
    [WC3_MUSIC_CHOICE_WC1] = MUSIC_WAR1_ALL,
    [WC3_MUSIC_CHOICE_ALL] = MUSIC_WAR1_ALL "," MUSIC_WAR2_HUMAN "," MUSIC_WAR2_ORC,
};

static uint32_t option_client(gameClient_t const *client) {
    return client ? (uint32_t)(client - game.clients) : MAX_CLIENTS;
}

static void option_bit(uint32_t *bits, uint32_t index, bool off) {
    *bits = off ? *bits | (1u << index) : *bits & ~(1u << index);
}

static bool option_on(uint32_t bits, gameClient_t const *client) {
    uint32_t const index = option_client(client);
    return index >= MAX_CLIENTS || !(bits & (1u << index));
}

bool G_PlayerPortraits(gameClient_t const *client) { return option_on(no_portraits, client); }
bool G_PlayerHeroBars(gameClient_t const *client) { return option_on(no_hero_bars, client); }
bool G_PlayerMovementSounds(gameClient_t const *client) { return option_on(no_movement_sounds, client); }
bool G_PlayerSnapsOnDoubleClick(gameClient_t const *client) { /* off until the player turns it on */
    return option_client(client) < MAX_CLIENTS && !option_on(snap_worker, client);
}
bool G_PlayerAutoAim(gameClient_t const *client) { /* off until the player turns it on */
    return option_client(client) < MAX_CLIENTS && !option_on(auto_aim, client);
}

/* The playlist that stands for a map's race music ("Music", as Blizzard.j's melee setup asks for it) for this player;
 * NULL to play what the map asked for. A map's own named tracks stay. */
cstring_t G_PlayerMusic(gameClient_t const *client, cstring_t music_name) {
    uint32_t const index = option_client(client);
    if (index >= MAX_CLIENTS || !music_name || strcmp(music_name, "Music")) return NULL;
    return music_lists[music_choice[index]];
}

/* One "userinfo" line; false for a cvar that is none of these. */
bool G_SetPlayerOption(edict_t *ent, cstring_t name, int value) {
    uint32_t const index = option_client(ent->client);
    if (index >= MAX_CLIENTS) return false;
    if (!strcmp(name, "cl_cinematic_portraits")) {
        option_bit(&no_portraits, index, !value);
    } else if (!strcmp(name, "cl_snap_worker")) {
        option_bit(&snap_worker, index, value != 0);
    } else if (!strcmp(name, "cl_auto_aim")) {
        option_bit(&auto_aim, index, value != 0);
    } else if (!strcmp(name, "cl_movement_sounds")) {
        option_bit(&no_movement_sounds, index, !value);
    } else if (!strcmp(name, "cl_music_choice")) {
        music_choice[index] = value > 0 && value < WC3_MUSIC_CHOICE_COUNT ? (uint8_t)value : 0;
    } else if (!strcmp(name, "cl_hero_bars")) {
        bool const was = G_PlayerHeroBars(ent->client);
        option_bit(&no_hero_bars, index, !value);
        if (was != (value != 0) && ent->client->connected) UI_WriteUnitShortcutLayer(ent);
    } else {
        return false;
    }
    return true;
}

#ifdef BZ_TESTS
#include "test.h"

TEST(wc3_player_options, each_option_is_on_until_the_player_turns_it_off) {
    edict_t ent = { .client = &game.clients[1] };
    bool const connected = game.clients[1].connected;
    game.clients[1].connected = false;
    T_ASSERT(G_PlayerPortraits(ent.client) && G_PlayerHeroBars(ent.client) && G_PlayerMovementSounds(ent.client));
    T_ASSERT(G_SetPlayerOption(&ent, "cl_cinematic_portraits", 0));
    T_ASSERT(G_SetPlayerOption(&ent, "cl_hero_bars", 0));
    T_ASSERT(G_SetPlayerOption(&ent, "cl_movement_sounds", 0));
    T_ASSERT(!G_PlayerPortraits(ent.client) && !G_PlayerHeroBars(ent.client) && !G_PlayerMovementSounds(ent.client));
    T_ASSERT(G_PlayerPortraits(&game.clients[0])); /* another player's stay */
    G_SetPlayerOption(&ent, "cl_cinematic_portraits", 1);
    G_SetPlayerOption(&ent, "cl_hero_bars", 1);
    G_SetPlayerOption(&ent, "cl_movement_sounds", 1);
    T_ASSERT(G_PlayerPortraits(ent.client) && G_PlayerHeroBars(ent.client) && G_PlayerMovementSounds(ent.client));
    T_ASSERT(!G_SetPlayerOption(&ent, "cl_other", 0));
    game.clients[1].connected = connected;
}

TEST(wc3_player_options, snapping_to_a_worker_on_double_click_starts_off) {
    edict_t ent = { .client = &game.clients[1] };
    T_ASSERT(!G_PlayerSnapsOnDoubleClick(ent.client));
    T_ASSERT(G_SetPlayerOption(&ent, "cl_snap_worker", 1));
    T_ASSERT(G_PlayerSnapsOnDoubleClick(ent.client) && !G_PlayerSnapsOnDoubleClick(&game.clients[0]));
    G_SetPlayerOption(&ent, "cl_snap_worker", 0);
    T_ASSERT(!G_PlayerSnapsOnDoubleClick(ent.client));
}

TEST(wc3_player_options, auto_aim_starts_off_and_toggles_per_player) {
    edict_t ent = { .client = &game.clients[1] };
    T_ASSERT(!G_PlayerAutoAim(ent.client));
    T_ASSERT(G_SetPlayerOption(&ent, "cl_auto_aim", 1));
    T_ASSERT(G_PlayerAutoAim(ent.client) && !G_PlayerAutoAim(&game.clients[0]));
    G_SetPlayerOption(&ent, "cl_auto_aim", 0);
    T_ASSERT(!G_PlayerAutoAim(ent.client));
}

TEST(wc3_player_options, the_music_choice_replaces_only_the_race_music) {
    edict_t ent = { .client = &game.clients[1] };
    T_NULL(G_PlayerMusic(ent.client, "Music"));
    T_ASSERT(G_SetPlayerOption(&ent, "cl_music_choice", WC3_MUSIC_CHOICE_WC2_ORC));
    T_ASSERT(strstr(G_PlayerMusic(ent.client, "Music"), "war2\\orc2.ogg"));
    T_ASSERT(!strstr(G_PlayerMusic(ent.client, "Music"), "war2\\human"));
    T_NULL(G_PlayerMusic(ent.client, "IllidansTheme"));
    T_NULL(G_PlayerMusic(&game.clients[0], "Music"));
    /* The longest list reaches the client whole. */
    G_SetPlayerOption(&ent, "cl_music_choice", WC3_MUSIC_CHOICE_ALL);
    T_ASSERT(strlen(G_PlayerMusic(ent.client, "Music")) < WC3_MUSIC_NAME_MAX);
    G_SetPlayerOption(&ent, "cl_music_choice", 99);
    T_NULL(G_PlayerMusic(ent.client, "Music"));
}
#endif
