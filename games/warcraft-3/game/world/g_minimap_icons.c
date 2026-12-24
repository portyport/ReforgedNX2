/*
 * g_minimap_icons.c - the icons a script puts on the minimap: the Reforged missions mark a quest's place, its giver and
 * a boss with them (CreateMinimapIcon and its siblings), and the older ones draw a way gate or a tower as an icon of
 * their own (SetAltMinimapIcon with UnitSetUsesAltIcon).
 *
 * Each is an edict hidden from the world that the snapshot carries as a minimap contact, like the camp markers
 * (g_minimap_markers.c), so a save keeps it as it keeps any edict: goalentity is the unit it follows, user_data that
 * unit's serial, vertex_color its tint and variation the least fog state it shows in.
 */
#include "world/minimap_icons.h"
#include "g_minimap_markers.h"

static bool mi_idle; /* no edict is an icon: nothing to walk for. False until a frame has looked. */

void G_MinimapIconsReset(void) { mi_idle = false; }

bool G_IsMinimapIcon(edict_t const *ent) { return ent && ent->inuse && G_UnitHasFlag(ent, UNIT_FLAG_MINIMAP_ICON); }

/* The unit it follows, or NULL once that is gone. */
static edict_t *mi_unit(edict_t const *icon) {
    edict_t *unit = icon->goalentity;
    return unit && unit->inuse && unit->serial == (uint32_t)icon->user_data ? unit : NULL;
}

static bool mi_alt(edict_t const *icon) { return G_UnitHasFlag(icon, UNIT_FLAG_USES_ALT_ICON); }

edict_t *G_SpawnMinimapIcon(minimapIcon_t const *icon) {
    int const model = icon->model && *icon->model ? G_RegisterModel(icon->model) : 0;
    edict_t *ent = model > 0 ? G_Spawn() : NULL;
    if (!ent) {
        fprintf(stderr, "WC3 minimap: no icon from '%s'\n", icon->model ? icon->model : "");
        return NULL;
    }
    ent->s.origin = MAKE(vec3_t, icon->spot.x, icon->spot.y, 0);
    if (icon->unit) ent->s.origin = icon->unit->s.origin;
    ent->s.model = (uint16_t)model;
    ent->s.scale = 1;
    ent->s.player = PLAYER_NEUTRAL_PASSIVE;
    ent->s.renderfx |= RF_HIDDEN;
    ent->s.flags |= EF_NOT_SELECTABLE;
    ent->goalentity = icon->unit;
    ent->user_data = icon->unit ? (int32_t)icon->unit->serial : 0;
    ent->vertex_color = icon->color;
    ent->variation = icon->fog;
    G_SetUnitFlag(ent, UNIT_FLAG_MINIMAP_ICON, true);
    mi_idle = false;
    return ent;
}

bool G_MinimapIconShows(edict_t const *icon) {
    edict_t const *unit = mi_unit(icon);
    if (G_UnitHasFlag(icon, UNIT_FLAG_SCRIPT_HIDDEN)) return false;
    return !mi_alt(icon) || (unit && !M_IsDead(unit) && !(unit->s.renderfx & RF_HIDDEN));
}

/* common.j's fog states grow with what is seen: an icon made with FOG_OF_WAR_MASKED shows everywhere. A unit's other
 * icon shows where the unit's contact would. */
bool G_MinimapIconSeen(uint32_t player, edict_t const *icon) {
    if (!G_MinimapIconShows(icon)) return false;
    if (player >= MAX_PLAYERS) return true;
    if (mi_alt(icon)) return G_SnapshotCanSeeEntity(player, mi_unit(icon));
    return icon->variation <= WC3_FOG_STATE_MASKED || G_FowPointState(player, &icon->s.origin2) >= icon->variation;
}

/* An icon follows its unit. When the unit is gone for good it stays where that was, unless it is to go with it. */
void G_RunMinimapIcons(void) {
    if (mi_idle) return;
    mi_idle = true;
    FOR_LOOP(i, globals.num_edicts) {
        edict_t *icon = &g_edicts[i];
        if (!G_IsMinimapIcon(icon)) continue;
        mi_idle = false;
        edict_t const *unit = mi_unit(icon);
        if (unit) icon->s.origin = unit->s.origin;
        else if (icon->goalentity && G_UnitHasFlag(icon, UNIT_FLAG_MINIMAP_ORPHAN)) G_FreeEdict(icon);
        else icon->goalentity = NULL;
    }
}

static edict_t *mi_alt_icon(edict_t const *unit) {
    FOR_LOOP(i, globals.num_edicts) {
        edict_t *icon = &g_edicts[i];
        if (G_IsMinimapIcon(icon) && mi_alt(icon) && mi_unit(icon) == unit) return icon;
    }
    return NULL;
}

bool G_UnitHasAltMinimapIcon(edict_t const *unit) {
    return G_UnitHasFlag(unit, UNIT_FLAG_USES_ALT_ICON) && !G_IsMinimapIcon(unit) && level.alt_minimap_icon[0];
}

/* The script names the icon and the units in either order, so each call makes the units that have none theirs. */
static void mi_give(edict_t *unit) {
    if (!G_UnitHasAltMinimapIcon(unit) || mi_alt_icon(unit)) return;
    edict_t *icon = G_SpawnMinimapIcon(&MAKE(minimapIcon_t, .unit = unit, .color = COLOR32_WHITE,
                                             .model = level.alt_minimap_icon, .fog = WC3_FOG_STATE_VISIBLE));
    if (icon) G_SetUnitFlag(icon, UNIT_FLAG_USES_ALT_ICON | UNIT_FLAG_MINIMAP_ORPHAN, true);
}

void G_SetUnitUsesAltIcon(edict_t *unit, bool uses) {
    edict_t *icon = uses ? NULL : mi_alt_icon(unit);
    G_SetUnitFlag(unit, UNIT_FLAG_USES_ALT_ICON, uses);
    if (icon) G_FreeEdict(icon);
    if (uses) mi_give(unit);
}

void G_SetAltMinimapIcon(cstring_t model) {
    uint32_t const count = globals.num_edicts;
    strlcpy(level.alt_minimap_icon, model ? model : "", sizeof(level.alt_minimap_icon));
    int const index = level.alt_minimap_icon[0] ? G_RegisterModel(level.alt_minimap_icon) : 0;
    FOR_LOOP(i, count) {
        edict_t *ent = &g_edicts[i];
        if (!ent->inuse || !G_UnitHasFlag(ent, UNIT_FLAG_USES_ALT_ICON)) continue;
        if (!G_IsMinimapIcon(ent)) mi_give(ent);
        else if (index > 0) ent->s.model = (uint16_t)index;
        else G_FreeEdict(ent);
    }
}
