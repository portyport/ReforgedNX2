#ifndef WORLD_MINIMAP_ICONS_H
#define WORLD_MINIMAP_ICONS_H

/* The icons a script puts on the minimap (world/g_minimap_icons.c, docs/games/warcraft-3/minimap-markers.md). */

#include "g_local.h"

typedef struct {
    edict_t *unit;   /* the icon follows it; NULL: it stays at spot */
    vec2_t spot;
    color32_t color;
    cstring_t model; /* a Minimap-*.mdl, as the skin names it */
    uint32_t fog;    /* WC3_FOG_STATE_*: the least a player must see of the place */
} minimapIcon_t;

edict_t *G_SpawnMinimapIcon(minimapIcon_t const *icon);
bool G_IsMinimapIcon(edict_t const *ent);
bool G_MinimapIconShows(edict_t const *icon);                 /* neither hidden by the script nor without its unit */
bool G_MinimapIconSeen(uint32_t player, edict_t const *icon); /* for a snapshot */
void G_RunMinimapIcons(void); /* each frame, after the units have moved */
void G_MinimapIconsReset(void); /* a new map or a load */

void G_SetAltMinimapIcon(cstring_t model); /* what a unit with UnitSetUsesAltIcon is drawn as */
void G_SetUnitUsesAltIcon(edict_t *unit, bool uses);
bool G_UnitHasAltMinimapIcon(edict_t const *unit); /* drawn by its icon and not as a contact of its own */

#endif
