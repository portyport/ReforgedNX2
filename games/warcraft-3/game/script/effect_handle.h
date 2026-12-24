#ifndef script_effect_handle_h
#define script_effect_handle_h

#include "g_local.h"

#define EFFECT_UNSEEN (UINT32_MAX - 1) // scriptEffect_t.entity of the handle every effect without room gets

bool G_EffectHandleIndex(handle_t value, uint32_t *id);
scriptEffect_t *G_NewEffectHandle(edict_t *art);
bool G_ScriptEffectsFull(void);
scriptEffect_t *G_UnseenEffectHandle(void);
void G_DestroyScriptEffect(scriptEffect_t *handle);
edict_t *G_EffectArt(scriptEffect_t const *handle);
vec3_t G_EffectPosition(scriptEffect_t const *handle);

#endif
