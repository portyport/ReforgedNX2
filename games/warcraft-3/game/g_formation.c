/*
 * g_formation.c -- formation movement: each player's preference and the one order Alt flips it for.
 *
 * In 1.29.2 a group move walks at its slowest member's speed while the player's formation preference is on, the
 * default; the minimap's Formation button and Alt-F turn it off, and each unit then walks at its own speed. Alt held
 * on an order flips the preference for that order, when the player's Formation toggle option is on; the client then
 * ends the order in "formation" (docs/games/warcraft-3/formation-movement.md). Both are input state, never saved.
 */
#include "g_local.h"

static bool formation_off[MAX_PLAYERS];    /* on unless the player turned it off; each map starts with it on */
static gameClient_t const *formation_flip; /* the client whose command in dispatch ended in "formation" */

/* The Formation button rides the console layer and shows this state, so a change drops the affected consoles' cache
 * (gold -1) and the next resource-bar pass sends the button with its new art, as the Creep Display button does. */
void G_SetFormationOn(int32_t player, bool on) {
    FOR_LOOP(i, MAX_PLAYERS) if (player < 0 || (uint32_t)player == i) formation_off[i] = !on;
    FOR_LOOP(i, game.max_clients) if (player < 0 || game.clients[i].ps.number == (uint32_t)player)
        game.clients[i].resourcebar.gold = -1;
}

bool G_FormationOn(uint32_t player) { return player < MAX_PLAYERS && !formation_off[player]; }

/* Set around one command's dispatch (G_ClientCommand); returns the flip it replaces, so a nested command keeps it. */
gameClient_t const *G_SetFormationFlip(gameClient_t const *client) {
    gameClient_t const *outer = formation_flip;
    formation_flip = client;
    return outer;
}

/* Whether the order in dispatch moves the player's group in formation: the preference, flipped by Alt. */
bool G_OrderKeepsFormation(gameClient_t const *client) {
    return client && G_FormationOn(client->ps.number) != (formation_flip == client);
}
