/* hud_window_state.h — an open window and the HUD under it (hud_window_state.c). */
#ifndef hud_window_state_h
#define hud_window_state_h

#include "../g_local.h"

/* The keys of 1.29.2's four windows, as share/config.cfg binds them. */
#define HUD_KEY_F9 136 // key code, client/keys.h's K_F9: Quests
#define HUD_KEY_F10 137 // key code, K_F10: the Game Menu
#define HUD_KEY_F11 138 // key code, K_F11: Allies
#define HUD_KEY_F12 139 // key code, K_F12: the Message Log, or Messaging in a multiplayer game

struct uiFrameDef_s; /* common/stb_fdf.h's frameDef_t */

bool UI_HudBlocked(gameClient_t const *client); /* a window or a script's dialog is open: the HUD's writers grey */
void UI_HudBlockedChanged(edict_t *player); /* G_SetClientModal: the first one opened or the last one closed */
void UI_SetWindowKey(struct uiFrameDef_s *window, uint32_t key, cstring_t action);

#endif
