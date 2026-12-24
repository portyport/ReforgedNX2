/*
 * widget_selection.c -- an item or a destructable a player has clicked (#3068).
 *
 * 1.29.2 selects one as it selects a unit, but alone: it takes the place of the units that were selected, Shift or not,
 * and any unit takes its place. The panel shows its portrait, its name and an item's description; it takes no order and
 * no control group. Measured with tools/parity/probes/input-select-widget.j: docs/games/warcraft-3/widget-selection.md.
 *
 * The selection is the view's bit in edict_t.selected, as a unit's is, which draws the ring. G_IsEntitySelected leaves
 * items and destructables out, so no code that walks the selected units meets one.
 */
#include <stdlib.h>
#include "player/widget_selection.h"

static bool is_widget(edict_t const *ent) {
    return G_IsItem(ent) || G_IsDestructable(ent);
}

/* TFT authors a destructable's selectability. ROC predates the column: there the debris target type decides alone. */
static bool row_selectable(DestructableData_t const *row) {
    return row->selectable || atoi(gi.CvarString ? gi.CvarString("fs_expansion", "0") : "0") == 0;
}

/* Whether the pointer finds the item or destructable: its name shows then. Destructables are scenery except for debris
 * with a selectable row, such as gates and barrels; trees, walls, bridges, spikes and decorations show no name, even when
 * they have hit points. */
bool G_WidgetTakesPointer(uint32_t player, edict_t const *ent, entityState_t const *state) {
    item_t const *item = G_ItemState(ent);
    if (item) {
        if (!item->in_world || G_ItemIsDead(ent)) return false;
    } else if (!G_IsDestructable(ent) || !G_DestructableIsAttackable(ent) || ent->targtype != TARG_DEBRIS ||
               !row_selectable(ent->data.DestructableData)) {
        return false;
    }
    return !(state->renderfx & RF_HIDDEN) && !(state->flags & EF_NOT_SELECTABLE) &&
        G_FowPlayerCanHoverEntity(player, ent);
}

bool G_WidgetCanBeSelected(gameClient_t const *client, edict_t const *ent) {
    if (!client || !ent || !ent->inuse || !is_widget(ent)) return false;
    return G_WidgetTakesPointer(client->ps.number, ent, &ent->s);
}

edict_t *G_SelectedWidget(gameClient_t const *client) {
    uint32_t const bit = G_ClientViewBit(client);
    FILTER_EDICTS(ent, (ent->selected & bit) && G_WidgetCanBeSelected(client, ent)) return ent;
    return NULL;
}

void G_DropSelectedWidget(gameClient_t *client) {
    uint32_t const bit = G_ClientViewBit(client);
    FILTER_EDICTS(ent, (ent->selected & bit) && is_widget(ent)) G_DeselectEntity(client, ent);
}

void G_SelectWidget(gameClient_t *client, edict_t *ent) {
    G_DropSelectedWidget(client);
    ent->selected |= G_ClientViewBit(client);
}
