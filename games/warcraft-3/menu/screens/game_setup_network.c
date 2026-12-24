/* game_setup_network.c — a LAN host's lobby says where the other players can find the game, and says it again when
 * this computer's network changes: a VPN switched on, Wi-Fi lost (issue #2902).
 *
 * Beyond retail, whose lobby names no address. The lines go into the lobby's chat, where 1.29.2 reports what happens
 * to the lobby: the pane under the map is full once the Advanced Options are listed. Only the host reads them, on its
 * own computer; nothing is sent. */
#include "../menu_local.h"
#include "../menu_screen.h"

static uint32_t game_setup_network; /* LAN_Addresses's serial of the last line, 0: none said in this lobby yet */

void GameSetup_ResetNetwork(void) { game_setup_network = 0; }

void GameSetup_FollowNetwork(void) {
    char addresses[128], line[256]; /* up to seven addresses; the log names them all */
    uint32_t const serial = mi.LAN_Addresses ? mi.LAN_Addresses(addresses, sizeof(addresses)) : 0;

    if (!serial || serial == game_setup_network) return;
    if (!addresses[0])
        snprintf(line, sizeof(line), "This computer has no network. Other players cannot find this game.");
    else if (!game_setup_network)
        snprintf(line, sizeof(line), "Players on your network find this game at %s. It leaves their list once it starts.", addresses);
    else
        snprintf(line, sizeof(line), "Your network changed. Players now find this game at %s.", addresses);
    game_setup_network = serial;
    GameSetup_AddChatMessage(line, false);
}
