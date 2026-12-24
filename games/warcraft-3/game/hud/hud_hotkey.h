#ifndef WC3_HUD_HOTKEY_H
#define WC3_HUD_HOTKEY_H

#include "g_local.h"

/* Command-card hotkey parsing and normalization (hud/hud_hotkey.c, issue #2761):
 * selects the level's entry, resolves war3map.wts TRIGSTR_ references, strips quotes/whitespace/
 * inline comments, and maps Escape keycodes (27, 512) to ASCII ESC (27). */
bool G_CommandIsCancel(cstring_t code);
char G_ResolveCommandHotkey(cstring_t raw, uint32_t level, bool is_cancel);

#endif
