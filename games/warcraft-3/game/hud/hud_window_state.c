/*
 * hud_window_state.c — what an open window does to the HUD under it, and the key that closes it again (#2957,
 * docs/games/warcraft-3/pause-and-modal-ui.md#what-an-open-window-changes).
 */
#include "hud_local.h"
#include "hud_window_state.h"
#include "command_card_refresh.h"

#define WINDOW_KEY_NAME "WindowKey" // the key frame's name; one per window template, found again by it

/* Whether a window or a script's dialog keeps `client` from the HUD. 1.29.2 then greys the upper bar, the command card,
 * the items and the Hero and idle worker icons. The client reports its modal windows (`pause`); a dialog is ours. */
bool UI_HudBlocked(gameClient_t const *client) { return client && client->modal_flags; }

/* The HUD's layers are cached, and the open window may have stopped the game's ticks, so send those that grey at once. */
void UI_HudBlockedChanged(edict_t *player) {
    gameClient_t *client = player->client;
    client->resourcebar.gold = -1; /* the bar's cache key: any other value resends it */
    G_RefreshResourceBar(player);
    if (client->menu.refresh && !client->menu.on_entity_selected && !client->menu.on_location_selected)
        client->menu.refresh(player); /* an open submenu draws itself */
    else
        G_RefreshCommandCardPreservingMode(player);
    G_RefreshInventoryLayer(player);
    UI_WriteUnitShortcutLayer(player);
}

/* The key that opens `window` runs `action` while it is open: F9 to F12 each close their own window in 1.29.2, and F10
 * goes back from a page of the Game Menu. The other three do nothing there, as the window takes every key. The client
 * needs no new rule: the action sits on a frame of no size, which only its hotkey can reach. */
void UI_SetWindowKey(frameDef_t *window, uint32_t key, cstring_t action) {
    frameDef_t *frame = UI_FindChildFrame(window, WINDOW_KEY_NAME);
    if (!frame) {
        if (!(frame = UI_Spawn(FT_FRAME, window))) return; /* UI_Spawn reports a full frame pool */
        snprintf(frame->Name, sizeof(frame->Name), "%s", WINDOW_KEY_NAME);
        UI_SetPoint(frame, FRAMEPOINT_TOPLEFT, window, FRAMEPOINT_TOPLEFT, 0.0f, 0.0f);
    }
    snprintf(frame->Control.ShortcutKey, sizeof(frame->Control.ShortcutKey), "%c", (char)key);
    UI_SetOnClick(frame, "%s", action);
}
