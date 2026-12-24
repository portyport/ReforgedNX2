#ifndef WC3_HUD_CINEMATIC_LAYERS_H
#define WC3_HUD_CINEMATIC_LAYERS_H

#include "../g_local.h"

/* Layers hidden by ShowInterface(false) / CLIENT_UI_CINEMATIC (1.29.2 measured, #2771): gameplay HUD chrome,
 * hover, shortcuts, command errors, multiboards and the leaderboard that stands hide while CinematicPanel, game messages
 * (LAYER_MESSAGE, without its typed chat lines: WriteStoredMessageLayer, #2108), timer dialogs and chat input stay
 * visible. A leaderboard displayed in cinematic mode shows there (G_SetLeaderboardDisplayed). */
#define WC3_CINEMATIC_HIDDEN_UIFLAGS \
    (~((1u << LAYER_CINEMATIC) | (1u << LAYER_MESSAGE) | (1u << WC3_LAYER_TIMERDIALOG) | \
       (1u << LAYER_CLIENT_MESSAGE))) // bitmask of hidden UILAYOUTLAYERs when cinematic mode begins

/* What BlzHideOriginFrames(true) takes away: the console with all in it. Messages, boards, dialogs and the script's own
 * frames stay. Not checked against retail; maps with an interface of their own rely on it. */
#define WC3_CONSOLE_UIFLAGS \
    ((1u << LAYER_BACKGROUND) | (1u << LAYER_PORTRAIT) | (1u << LAYER_CONSOLE) | (1u << LAYER_COMMANDBAR) | \
     (1u << LAYER_INFOPANEL) | (1u << LAYER_INVENTORY) | (1u << LAYER_UNIT_SHORTCUTS))

#endif
