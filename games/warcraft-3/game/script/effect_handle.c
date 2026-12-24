#include "script/effect_handle.h"
#include "script/handle_ids.h"
#include "world/minimap_icons.h"

#define EFFECT_EDICT_RESERVE 4096 // edicts; script effects leave them for units, items and missiles

bool G_EffectHandleIndex(handle_t value, uint32_t *id) {
    uintptr_t const offset = (uintptr_t)value - (uintptr_t)level.effects;
    if (offset >= level.num_effects * sizeof(scriptEffect_t) || offset % sizeof(scriptEffect_t)) return false;
    if (id) *id = offset / sizeof(scriptEffect_t);
    return true;
}

edict_t *G_EffectArt(scriptEffect_t const *handle) {
    if (!handle || handle->entity >= globals.num_edicts) return NULL;
    edict_t *art = &g_edicts[handle->entity];
    bool const effect = G_UnitHasFlag(art, UNIT_FLAG_SPECIAL_EFFECT) || G_IsMinimapIcon(art);
    return art->inuse && art->serial == handle->serial && effect ? art : NULL;
}

static uint32_t EffectTime(void) { return level.timer_at ? level.timer_at : G_Time(); }

/* The art of an effect on a unit may have gone with that unit. Destroying the effect still gives back its number. */
void G_DestroyScriptEffect(scriptEffect_t *handle) {
    edict_t *art = G_EffectArt(handle);
    if (!handle || handle->entity == UINT32_MAX || handle->entity == EFFECT_UNSEEN) return;
    G_EndJassEffectNumber(handle->script_id);
    handle->entity = UINT32_MAX;
    handle->destroyed_at = EffectTime();
    handle->timer_order = level.last_timer_start_order;
    if (!art) return;
    handle->last = art->s.origin;
    if (G_IsMinimapIcon(art)) {
        G_FreeEdict(art);
        return;
    }
    /* M_MoveFrame truncates the step. Once detached, no script can unfreeze the final sequence. */
    if (FRAMETIME * art->animation_speed < 1.0f) art->animation_speed = 1.0f;
    G_DestroyEffect(art);
}

/* At five seconds the old clock still reads the pose. A timer started after destruction reads zero. */
static bool EffectRetained(scriptEffect_t const *handle) {
    if (handle->entity != UINT32_MAX) return false;
    uint32_t const age = EffectTime() - handle->destroyed_at;
    return age < 5000 || (age == 5000 && level.timer_order <= handle->timer_order);
}

vec3_t G_EffectPosition(scriptEffect_t const *handle) {
    edict_t const *art = G_EffectArt(handle);
    if (art) return art->s.origin;
    return handle && EffectRetained(handle) ? handle->last : (vec3_t){ 0 };
}

/* After main() G_Spawn uses a freed slot only after a second, so such a slot counts as taken and one count of a full
 * table holds for the frame. */
bool G_ScriptEffectsFull(void) {
    static uint32_t full_frame; /* level.framenum + 1 */
    if (globals.num_edicts + EFFECT_EDICT_RESERVE < globals.max_edicts) return false;
    if (!G_RunningMapMain() && full_frame == level.framenum + 1) return true;
    uint32_t used = 0;
    FOR_LOOP(i, globals.num_edicts)
        used += g_edicts[i].inuse || (!G_RunningMapMain() && g_edicts[i].freetime + 1000 >= level.time);
    if (used + EFFECT_EDICT_RESERVE < globals.max_edicts) return false;
    full_frame = level.framenum + 1;
    return true;
}

/* What a script gets for an effect there is no room for: a handle, because retail always gives one and a Lua script
 * ends where it uses a null as a key. All of them are one, it shows nothing and is never destroyed. */
scriptEffect_t *G_UnseenEffectHandle(void) {
    static uint32_t at;
    if (at < level.num_effects && level.effects[at].entity == EFFECT_UNSEEN) return &level.effects[at];
    for (at = 0; at < level.num_effects; at++) if (level.effects[at].entity == EFFECT_UNSEEN) return &level.effects[at];
    if (at == MAX_ENTITIES) return NULL;
    fprintf(stderr, "JASS: no room for more effects of the map's script; the rest are not shown\n");
    level.num_effects++;
    level.effects[at] = (scriptEffect_t){ .entity = EFFECT_UNSEEN, .serial = 1, .script_id = G_AllocJassObjectId(NULL) };
    return &level.effects[at];
}

scriptEffect_t *G_NewEffectHandle(edict_t *art) {
    uint32_t i = 0;
    for (; i < level.num_effects; i++) {
        scriptEffect_t const *slot = &level.effects[i];
        if (slot->entity != EFFECT_UNSEEN && !EffectRetained(slot) && !G_EffectArt(slot)) break;
    }
    if (i == MAX_ENTITIES) {
        fprintf(stderr, "JASS: all %u effect handles still active\n", (unsigned)MAX_ENTITIES);
        G_FreeEdict(art);
        return NULL;
    }
    if (i == level.num_effects) level.num_effects++;
    scriptEffect_t *slot = &level.effects[i];
    *slot = (scriptEffect_t){
        .entity = art - g_edicts, .serial = art->serial, .script_id = G_AllocJassObjectId(NULL),
        .creation = art->s.origin, .turn = { 0, 0, art->facing }
    };
    return slot;
}
