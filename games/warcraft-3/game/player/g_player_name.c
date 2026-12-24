/* Names of the player slots: what a slot is called before a script renames it, and whether that is a name at all. */
#include "player/player_name.h"
#include "hud/hud_local.h"

/* Nobody plays the slot: the map does not list it, leaves it open, or gives it type none to anyone but a lobby observer,
 * who is a person on a slot that spawns nothing (often past the map's players). */
static bool G_PlayerSlotIsOpen(mapPlayer_t const *player) {
    return !player || (!player->lobbyObserver && (!player->used || player->playerType == kPlayerTypeNone));
}

static void G_OpenSlotName(gameClient_t const *client, string_t out, size_t size) {
    snprintf(out, size, "%s %u", UI_GetString("PLAYER"), client->ps.number + 1);
}

/* A player's name at the start, before a script renames it. An empty slot or a player the map does not list is
 * GlobalStrings' PLAYER and its number, as 1.29.2's GetPlayerName says ("Player 3", Neutral Hostile "Player 25"),
 * even when the W3I names the slot (Tree Tag's "Tony"). A lobby observer keeps its lobby name, which its resource bar
 * and chat show; it was "Player N" too. Writes client->jass.name for the player numbered client->ps.number. */
void G_PlayerSlotName(gameClient_t *client, mapPlayer_t const *player, cstring_t name) {
    if (G_PlayerSlotIsOpen(player)) G_OpenSlotName(client, client->jass.name, sizeof(client->jass.name));
    else strlcpy(client->jass.name, name ? name : "", sizeof(client->jass.name));
}

/* The name a person, a computer or a script gave the player, NULL without one. 1.29.2 keeps an empty slot's name empty
 * and only GetPlayerName answers "Player 3": the label over such a player's unit stays empty until SetPlayerName.
 * HACK: jass.name holds "Player 3" from the start, so a script that gives an empty slot that very name is taken for
 * the default. 1.29.2 shows it (stage s67 of input-hover-label.j). */
cstring_t G_PlayerOwnName(gameClient_t const *client) {
    char open[sizeof(client->jass.name)];
    if (!client || !*client->jass.name) return NULL;
    if (!G_PlayerSlotIsOpen(client->mapplayer)) return client->jass.name;
    G_OpenSlotName(client, open, sizeof(open));
    return strcmp(client->jass.name, open) ? client->jass.name : NULL;
}
