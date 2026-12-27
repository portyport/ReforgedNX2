/* hud_menu_options.h — the in-game Options dialog's pages (hud_menu_options.c) and its commands (hud_menu.c). */
#ifndef hud_menu_options_h
#define hud_menu_options_h

#include "hud_local.h"

#define ESC_WIDTH 0.78f  // FDF units: the dialog with tabs, as wide as the narrowest window lets it be
#define ESC_HEIGHT 0.55f

/* A tab's action, the page's name after it: begins the client's edit of its settings and opens the page. STEP is
 * for a button on a page, whose own page is a part of that page's edit and leads back to it. */
#define MENU_OPTIONS_COMMAND "wc3_menu_options"
#define MENU_OPTIONS_PAGE_COMMAND UI_WINDOW_CVAR_TX_BEGIN_COMMAND_PREFIX MENU_OPTIONS_COMMAND "_"
#define MENU_OPTIONS_STEP_COMMAND UI_WINDOW_CVAR_TX_STEP_COMMAND_PREFIX MENU_OPTIONS_COMMAND "_"

#define MENU_CHEATS_COMMAND "wc3_menu_cheats" // [sheet, from 1 [code [number]]]: runs a cheat code, then shows the sheet; 0 shows none

void UI_ShowCheatStates(EscMenuOptionsPanel_t const *options, gameClient_t const *client);
void UI_ConfigureGameMenuOptions(EscMenuOptionsPanel_t *options);
bool UI_GameMenuOptionsWide(menuOptionsPanel_t page);
frameDef_t *UI_GameMenuOptionsPanel(EscMenuOptionsPanel_t const *options, menuOptionsPanel_t page, uint32_t sheet);
/* hud_menu.c: "wc3_menu_options" shows Gameplay, "wc3_menu_options_<page>" that page (common/options_pages.h). */
void UI_GameMenuOptionsCommand(edict_t *ent, uint32_t argc, cstring_t argv[]);
void UI_GameMenuCheatsCommand(edict_t *ent, uint32_t argc, cstring_t argv[]);

#endif
