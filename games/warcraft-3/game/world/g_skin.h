#ifndef WC3_G_SKIN_H
#define WC3_G_SKIN_H

#include "g_local.h"

/* edict_t.skin: whose look an object wears (g_skin.c). Each of these is the object's own row without one. */
UnitUI_t const *G_UnitLook(edict_t const *ent);
DestructableData_t const *G_DestructableLook(edict_t const *ent);
Doodads_t const *G_DoodadLook(edict_t const *ent);
ItemData_t const *G_ItemLook(edict_t const *ent);
void G_PlaceSkin(edict_t *ent, uint32_t skin);
void G_SetSkin(edict_t *ent, uint32_t skin);
void G_LeanScenery(edict_t *ent, float roll, float pitch); /* radians */
/* Whether hover_value holds turns (effect_rotation.h): an effect's, or how scenery leans. */
static inline bool G_HoldsTurns(edict_t const *ent) {
    return G_UnitHasFlag(ent, UNIT_FLAG_SPECIAL_EFFECT) || (ent->svflags & SVF_STATIC_SCENERY);
}

#endif
