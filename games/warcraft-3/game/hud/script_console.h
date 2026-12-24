#ifndef WC3_SCRIPT_CONSOLE_H
#define WC3_SCRIPT_CONSOLE_H

#include "../g_jass_frame.h"

/* Parts of the console a map's script hides one by one through their frames (BlzFrameSetVisible). */
typedef enum {
    CONSOLE_PART_TOP = 1u << 0,
    CONSOLE_PART_BOTTOM = 1u << 1,
    CONSOLE_PART_CLOCK = 1u << 2,
    CONSOLE_PART_MENU_BUTTONS = 1u << 3,
    CONSOLE_PART_RESOURCES = 1u << 4,
    CONSOLE_PART_MINIMAP = 1u << 5,
    CONSOLE_PART_MINIMAP_BUTTON = 1u << 6, /* the first of five, top to bottom */
    CONSOLE_PARTS_ALL = (CONSOLE_PART_MINIMAP_BUTTON << 5) - 1, /* of LAYER_CONSOLE */
    CONSOLE_PART_INVENTORY_COVER = CONSOLE_PART_MINIMAP_BUTTON << 5, /* the lion over the empty inventory */
    CONSOLE_PART_BOARD_BACK = CONSOLE_PART_MINIMAP_BUTTON << 6, /* a leaderboard's panel */
    CONSOLE_PART_BOARD_TITLE = CONSOLE_PART_MINIMAP_BUTTON << 7,
} consolePart_t;

/* Where a script put one of the console's bars instead of its own place. Points are the 4:3 screen's. */
typedef struct {
    bool moved;
    jassFrameLine_t x[FPP_COUNT], y[FPP_COUNT];
} consolePlace_t;

/* The console as one player's script left it. */
typedef struct {
    uint32_t hidden; /* CONSOLE_PART_* */
    uint32_t layers; /* bits of the HUD layers gone with their frames */
    uint32_t commands; /* bits of the command card's places whose button is hidden, left to right from the top */
    consolePlace_t menu_buttons, resources;
} consoleLook_t;

consoleLook_t const *UI_ScriptConsole(gameClient_t const *client);
bool UI_ConsoleShows(gameClient_t const *client, uint32_t part);
void UI_FollowScriptConsole(void); /* once a server frame */

#endif
