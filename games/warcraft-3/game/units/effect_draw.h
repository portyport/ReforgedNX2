#ifndef UNITS_EFFECT_DRAW_H
#define UNITS_EFFECT_DRAW_H

#include "g_local.h"

/* Preserve the colour of point effects in the recipient's model presentation. */
void G_CustomizeEffectBoundary(edict_t const *entity, entityState_t *state);

/* Tell the viewer where the unit's selection ring lies: in the air, on the water or on the ground. */
void G_CustomizeRing(edict_t const *unit, entityState_t *state);

/* Where the client draws the unit's model, which is not on the unit's position for every footprint. */
vec3_t G_UnitDrawPlace(edict_t const *unit);

/* Give state the size and place of the art that effect is on its unit; other entities keep theirs. */
void G_PoseAttachedEffect(edict_t const *effect, entityState_t *state);

/* Whose words name the point of the unit's model that art hangs on (effect_socket.c). */
typedef enum {
    SOCKET_DATA,     /* the data's Targetattach and its like: "hand,left" */
    SOCKET_DATA_ONE, /* the same for one of several arts, which only the point with exactly its words takes */
    SOCKET_SCRIPT,   /* a script's: "hand left" */
} effectSocket_t;

/* Hang the art that follows a unit on the named point of the unit's model. Without a name, and on an item, destructable
 * or doodad, it stays at the origin. */
void G_HangEffect(edict_t *effect, cstring_t name, effectSocket_t kind);

/* The entity that the art is on, also while its Death plays. NULL for art at a point, and once that entity is gone. */
edict_t *G_EffectWearer(edict_t const *effect);

#endif
