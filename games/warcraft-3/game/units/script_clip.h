#ifndef UNITS_SCRIPT_CLIP_H
#define UNITS_SCRIPT_CLIP_H

#include "g_local.h"

/* g_model.c: a model's clip by its place, and the one for a script's words and a type's authored animation names */
animation_t const *G_ModelAnimation(uint32_t modelindex, uint32_t index);
animation_t const *G_ScriptAnimation(uint32_t modelindex, cstring_t animname, cstring_t authored, bool randomize);

/* The animation natives for units; a name or an index the unit does not take changes nothing. */
void G_ScriptSetClip(edict_t *unit, cstring_t name, bool rare);
void G_ScriptSetClipIndex(edict_t *unit, int32_t index);
void G_ScriptQueueClip(edict_t *unit, cstring_t name);
float G_ScriptClipSeconds(edict_t *unit, cstring_t name, int32_t index); /* by index without a name */
void G_ScriptSetEffectClip(edict_t *effect, cstring_t name);
void G_ScriptQueueEffectClip(edict_t *effect, cstring_t name);
void G_ScriptAddAnimationProperties(edict_t *unit, cstring_t properties, bool add);

/* g_effects.c: persistent art that is not being destroyed, and art shown again after its one-shot stand */
bool G_EffectLives(edict_t const *effect);
void G_ReviveEffectArt(edict_t *effect);

bool G_StoppedUnitStands(edict_t *unit);
bool G_KeepsScriptClip(edict_t const *unit, umove_t const *next);
bool G_StandingClipEnds(edict_t *unit);
animation_t const *G_SavedUnitClip(edict_t *unit);

#endif
