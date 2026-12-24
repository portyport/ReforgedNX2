/*
 * g_lightning.c - the lightning bolts of spells and of AddLightning, as the clients are sent them (world/lightning.h,
 * docs/games/warcraft-3/lightning.md).
 */
#include "g_local.h"
#include "skills/s_skills.h"

/* Reject pointers outside the stable level registry before any native mutates a handle. */
bool G_LightningValid(gLightning_t const *effect) {
    uintptr_t pointer = (uintptr_t)effect, base = (uintptr_t)level.lightning_effects;
    return effect && pointer >= base && pointer < base + sizeof(level.lightning_effects) &&
        (pointer - base) % sizeof(*effect) == 0 && effect->inuse;
}

/* Allocate one save-stable lightning slot and initialize its presentation state. */
gLightning_t *G_LightningAdd(lightningAddParams_t const *params) {
    gLightning_t *effect = NULL;
    uint32_t now;

    if (!params || !params->effect_id || !params->source || !params->target) return NULL;
    FOR_LOOP(i, MAX_LIGHTNING_EFFECTS) {
        if (!level.lightning_effects[i].inuse) {
            effect = level.lightning_effects + i;
            break;
        }
    }
    if (!effect) {
        fprintf(stderr, "WC3 Lightning: presentation registry is full (%u slots)\n", (unsigned)MAX_LIGHTNING_EFFECTS);
        return NULL;
    }
    memset(effect, 0, sizeof(*effect));
    effect->inuse = true;
    if (++level.next_lightning_id == 0) level.next_lightning_id = 1;
    now = G_Time();
    effect->state.handle = level.next_lightning_id;
    effect->state.effect_id = params->effect_id;
    effect->state.source = *params->source;
    effect->state.target = *params->target;
    effect->state.color = params->color;
    effect->script_color[0] = BYTE2FLOAT(params->color.r); effect->script_color[1] = BYTE2FLOAT(params->color.g);
    effect->script_color[2] = BYTE2FLOAT(params->color.b); effect->script_color[3] = BYTE2FLOAT(params->color.a);
    effect->state.start_time = now;
    effect->state.end_time = params->duration_ms ? now + params->duration_ms : 0;
    effect->fade_ms = params->fade_ms;
    return effect;
}

/* Replace explicit coordinates without changing an attached endpoint contract. */
void G_LightningMove(gLightning_t *effect, vec3_t const *source, vec3_t const *target) {
    if (!G_LightningValid(effect)) return;
    if (source) effect->state.source = *source;
    if (target) effect->state.target = *target;
}

/* Validate an endpoint's spawn generation before copying its current origin. */
static bool G_LightningEntityValid(edict_t *entity, uint32_t spawn_time) {
    return entity && entity->inuse && entity->spawn_time == spawn_time;
}

vec3_t G_UnitLaunchPoint(edict_t const *unit) {
    vec3_t const origin = G_UnitLaunchOrigin(unit->class_id);
    mat4_t matrix;
    M_GetEntityMatrix(&unit->s, &matrix);
    return Matrix4_multiply_vector3(&matrix, &origin);
}

vec3_t G_UnitImpactPoint(edict_t const *unit) {
    vec3_t at = unit->s.origin;
    at.z += G_UnitImpactZ(unit->class_id);
    return at;
}

/* Refresh one endpoint or clear it when its edict was freed or reused. Fix (#3165): both ends used to lie half a
 * selection radius above the unit's origin. 1.29.2's bolts leave the caster where its missiles do and reach the target
 * where they hit (tools/parity/probes/input-lightning-spells.j), and follow both. */
static void G_LightningEndpoint(edict_t * *entity, uint32_t *spawn_time, vec3_t *position, bool launch) {
    if (!G_LightningEntityValid(*entity, *spawn_time)) {
        *entity = NULL; *spawn_time = 0;
        return;
    }
    *position = launch ? G_UnitLaunchPoint(*entity) : G_UnitImpactPoint(*entity);
}

/* Attach a spell bolt to the units that own its two moving endpoints. */
void G_LightningAttach(gLightning_t *effect, edict_t const *source, edict_t const *target) {
    if (!G_LightningValid(effect)) return;
    effect->source_entity = (edict_t *)source;
    effect->source_spawn_time = source ? source->spawn_time : 0;
    effect->target_entity = (edict_t *)target;
    effect->target_spawn_time = target ? target->spawn_time : 0;
    G_LightningUpdateAttached(effect);
}

/* Refresh both attached endpoints before the next client datagram is emitted. */
void G_LightningUpdateAttached(gLightning_t *effect) {
    if (!G_LightningValid(effect)) return;
    G_LightningEndpoint(&effect->source_entity, &effect->source_spawn_time, &effect->state.source, effect->launch);
    G_LightningEndpoint(&effect->target_entity, &effect->target_spawn_time, &effect->state.target, false);
}

/* Update the byte colour used by the renderer and the precise JASS colour cache. */
void G_LightningColor(gLightning_t *effect, color32_t color) {
    if (!G_LightningValid(effect)) return;
    effect->state.color = color;
    effect->script_color[0] = BYTE2FLOAT(color.r); effect->script_color[1] = BYTE2FLOAT(color.g);
    effect->script_color[2] = BYTE2FLOAT(color.b); effect->script_color[3] = BYTE2FLOAT(color.a);
}

/* Store JASS's unclamped colour values alongside the wire-compatible bytes. */
void G_LightningScriptColor(gLightning_t *effect, color32_t color, float const *precise) {
    if (!G_LightningValid(effect)) return;
    effect->state.color = color;
    if (precise) memcpy(effect->script_color, precise, sizeof(effect->script_color));
}

/* Release a lightning slot so its stable registry ordinal can be reused. */
void G_LightningRemove(gLightning_t *effect) {
    if (!G_LightningValid(effect)) return;
    memset(effect, 0, sizeof(*effect));
}

/* Fix (#3165): the fade is a result like any other, so the server authors it. Clients used to fade every bolt over the
 * last quarter of its life or of LightningData's Duration, which 1.29.2 ignores. Its spells' bolts lose brightness from
 * their first tick on, in even steps of a tenth of a second, and a drain's or a Finger of Death's keeps it. */
lightningEffect_t G_LightningPresented(gLightning_t const *effect) {
    lightningEffect_t state = effect->state;
    uint32_t const age = G_Time() - state.start_time;
    if (effect->fade_ms)
        state.color.a = (uint8_t)(state.color.a * (effect->fade_ms - MIN(age, effect->fade_ms)) / effect->fade_ms);
    return state;
}

/* Resolve and attach one ability-selected bolt to its caster and target. */
gLightning_t *G_SpawnAbilityLightning(abilityLightningParams_t const *params) {
    gLightning_t *effect;
    uint32_t effect_id;

    if (!params || !params->source || !params->target) return NULL;
    effect_id = G_AbilityLightningId(params->ability_id, params->index);
    if (!effect_id) return NULL;
    effect = G_LightningAdd(&(lightningAddParams_t){
        .effect_id = effect_id, .source = &params->source->s.origin, .target = &params->target->s.origin,
        .color = COLOR32_WHITE, .duration_ms = params->duration_ms, .fade_ms = params->fade_ms,
    });
    if (effect) effect->launch = !params->linked;
    G_LightningAttach(effect, params->source, params->target); /* puts both ends where they belong */
    return effect;
}
