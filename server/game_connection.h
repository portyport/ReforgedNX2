#ifndef SERVER_GAME_CONNECTION_H
#define SERVER_GAME_CONNECTION_H

/* What the server tells the game about the machines that play its players (game_export.PlayerConnection and
 * ClientView in server/game.h): a LAN player's connection mid-game, and each machine of a shared seat. */

/* Where a remote player's connection stands mid-game; the server reports each change through PlayerConnection. */
typedef enum {
    PLAYER_CONNECTION_LOST,     /* dropped or timed out; the slot waits for a rejoin, the game keeps running */
    PLAYER_CONNECTION_RETURNED, /* the same player rejoined with its token and has begun again */
    PLAYER_CONNECTION_GONE,     /* nobody reclaimed the slot in time (or rejoin is off): the player has left */
} playerConnection_t;

/* What the server tells the game about one machine's view of a client (game_export.ClientView). A client may be
 * played from several machines at once (a LOBBY_TEAM_SHARED seat): each connection is a view, numbered by
 * client_t.view from 0, and keeps its own camera and selection while the player, its units and resources stay one. */
typedef enum {
    CLIENT_VIEW_ENTER, /* the calls that follow (input, commands, begin, the snapshot) come from or go to this view */
    CLIENT_VIEW_EXIT,  /* that view's calls are done; the game's own work goes to every view again */
    CLIENT_VIEW_GONE,  /* that view's machine left while another still plays the client: the player stays */
} clientViewEvent_t;

#endif
