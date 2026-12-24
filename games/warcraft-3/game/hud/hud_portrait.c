#include "hud_local.h"
#include "hud_portrait.h"
#include "world/unit_tint.h"

/* The tint each view's portrait was sent with, by selection bit as the ship panel's health bytes are. */
static color32_t sent_tint[sizeof(uint32_t) * CHAR_BIT];

/* The unit whose portrait the client shows: the selection's main unit, NULL without a selection. */
edict_t *HUD_PortraitUnit(gameClient_t *client) {
    edict_t *selected[MAX_SELECTED_ENTITIES], *unit;
    /* Asked every frame: with a main unit no search of all entities is needed (12% of a tick on a 12-player map). */
    uint32_t const *const focus = client ? G_SelectionFocusSlot(client) : NULL;
    if (focus && *focus > 0 && *focus < globals.num_edicts && G_IsEntitySelected(client, globals.edicts + *focus))
        return globals.edicts + *focus;
    if (!G_GetOrderedSelectedUnits(client, selected, MAX_SELECTED_ENTITIES)) return NULL;
    unit = G_GetMainSelectedUnit(client);
    return unit ? unit : selected[0];
}

/* 1.29.2 draws the portrait in the colour the viewer sees the body in, whatever made it: a script's vertex colour,
 * invisibility, Shadow Meld, Banish, an illusion (portrait-fade.j, #2943). Only the vertex colour reached it, so an
 * invisible Shade had an opaque portrait. */
color32_t HUD_PortraitTint(edict_t *viewer, edict_t const *unit) {
    color32_t *sent = sent_tint + __builtin_ctz(G_ClientViewBit(viewer->client));
    if (!G_UnitTint(viewer, unit, sent)) *sent = COLOR32_WHITE;
    return *sent;
}

/* A state that starts, fades or ends tells no one, so compare the tint once per frame. True only on a change: the
 * layer is written again then, at most once a frame while a fade runs. */
bool HUD_PortraitTintChanged(edict_t *viewer) {
    edict_t const *unit = viewer && viewer->client ? HUD_PortraitUnit(viewer->client) : NULL;
    if (!unit) return false;
    color32_t const sent = sent_tint[__builtin_ctz(G_ClientViewBit(viewer->client))];
    color32_t const now = HUD_PortraitTint(viewer, unit);
    return memcmp(&now, &sent, sizeof(now)) != 0;
}
