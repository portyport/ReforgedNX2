/*
 * selectable.c -- which units a player can select, and what stays selected while a unit is inside something (#3314).
 *
 * A worker in a Gold Mine or in the building it builds stays selected, whoever owns it, and takes orders there. A
 * control group selects its player's builder there, but no miner. A unit that boards a transport, an Orc Burrow or an
 * Entangled Gold Mine leaves the selection, and that holder takes the place of its player's last one. A Blademaster that
 * Mirror Image hides stays in its player's selection too, and nothing selects it meanwhile (#3342). Measured with
 * tools/parity/probes/input-mine-select.j and input-mirror-select.j:
 * docs/games/warcraft-3/selection-and-control.md#inside-a-mine-or-a-transport.
 */
#include "player/selectable.h"
#include "skills/s_skills.h"
#include "units/construction_finish.h"

/* Whether a selected unit that is out of sight inside something counts as selected still. Fix (#2768): Orc Peons and
 * non-Ancient Night Elf Wisps stay selected inside construction; deselecting them triggered G_SyncClientSelection ->
 * Get_Commands_f and exited Shift build placement mode. Consuming Ancients still deselect their Wisp. Fix (#3314): a
 * miner did not count, so its panel and card went for a second of every trip and no order of the player reached it
 * inside; nor did another player's builder. Fix (#3342): a Blademaster left the selection at each Mirror Image. Another
 * player's does: 1.29.2 drew no ring under the one that had been looked at, nor its panel, once it had landed. */
bool G_SelectionLastsInside(gameClient_t *client, edict_t const *ent) {
    return S_GoldMineWorkerIsInside(ent) || G_UnitIsBuildingInside(ent) ||
        (S_MirrorImageHides(ent) && G_UnitCanControl(client, ent));
}

/* The rules for a unit to select, and for one that is selected to stay so. */
static bool unit_selectable(gameClient_t *client, edict_t const *ent, bool selected) {
    if (!client || !ent || !ent->inuse || !(ent->svflags & SVF_MONSTER)) return false;
    if ((ent->svflags & SVF_DEADMONSTER) || ent->health.value <= 0.0f || !G_UnitIsWorldActive(ent) ||
        (ent->s.flags & EF_NOT_SELECTABLE)) return false;
    if ((ent->s.renderfx & RF_HIDDEN) &&
        !(selected ? G_SelectionLastsInside(client, ent)
                   : G_UnitIsBuildingInside(ent) && G_UnitCanControl(client, ent)) &&
        (!S_UnitUsesInvisibilityRenderFlag(ent) || S_UnitIsInvisibleToPlayer(ent, client->ps.number))) return false;
    return G_FowPlayerCanHoverEntity(client->ps.number, ent);
}

bool G_UnitCanBeSelected(gameClient_t *client, edict_t const *ent) { return unit_selectable(client, ent, false); }

bool G_UnitStaysSelected(gameClient_t *client, edict_t const *ent) { return unit_selectable(client, ent, true); }

/* The holder that took in the last selected unit, `unit`, is selected in its place, with no selection event for either;
 * another player's is not. Fix (#3314): ours left nothing selected. */
void G_SelectHolderOf(gameClient_t *client, edict_t const *unit) {
    edict_t *const holder = unit && !M_IsDead(unit) ? S_CargoTransportForUnit(unit) : NULL;
    if (holder && G_UnitCanControl(client, holder) && G_UnitCanBeSelected(client, holder)) G_SelectEntity(client, holder);
}
