/* world/lightning.h - lightning bolts (world/g_lightning.c, docs/games/warcraft-3/lightning.md). */
#ifndef WORLD_LIGHTNING_H
#define WORLD_LIGHTNING_H

#include "common/weather.h"
#include "server/game.h"

/* Script lightning handle and endpoint/color state used by presentation serialization. */
typedef struct glightning_s {
    bool inuse;
    lightningEffect_t state;
    edict_t *source_entity;
    uint32_t source_spawn_time;
    edict_t *target_entity;
    uint32_t target_spawn_time;
    float script_color[4];
    uint32_t fade_ms; /* ms in which its brightness falls from full to none; 0: it keeps it */
    bool launch; /* the source end is the source unit's launch point, not the point a missile would hit it at */
} gLightning_t;

/* Generic game lightning creation inputs passed by JASS and ability helpers. */
typedef struct lightningaddparams_s {
    uint32_t effect_id;
    vec3_t const *source, *target;
    color32_t color;
    uint32_t duration_ms, fade_ms; /* gLightning_t: 0 lasts until it is removed, 0 does not fade */
} lightningAddParams_t;

#define LIGHTNING_FADE_MS 1000u // ms; most spells' bolts fade at this rate in 1.29.2, also those that end sooner (#3165)

/* Ability-specific lightning art/attachment request resolved through authored data. It goes from the source's launch
 * point, or with `linked` from the point where a missile would hit it, to that point of the target. */
typedef struct abilityLightningParams_s {
    uint32_t ability_id, index;
    edict_t const *source, *target;
    uint32_t duration_ms, fade_ms; /* as in lightningAddParams_t */
    bool linked;
} abilityLightningParams_t;

gLightning_t *G_LightningAdd(lightningAddParams_t const *params);
bool G_LightningValid(gLightning_t const *effect);
void G_LightningAttach(gLightning_t *effect, edict_t const *source, edict_t const *target);
void G_LightningUpdateAttached(gLightning_t *effect);
void G_LightningMove(gLightning_t *effect, vec3_t const *source, vec3_t const *target);
void G_LightningColor(gLightning_t *effect, color32_t color);
void G_LightningScriptColor(gLightning_t *effect, color32_t color, float const *precise);
void G_LightningRemove(gLightning_t *effect);
/* A life or a fade out of ability data for the two params above, where 0 ms would last until the bolt is removed. */
static inline uint32_t G_LightningMs(float seconds) { return (uint32_t)MAX(1.0f, seconds * 1000.0f); }
/* What a client is sent of a bolt now: its state with the fade in the colour's alpha. */
lightningEffect_t G_LightningPresented(gLightning_t const *effect);
/* Where missiles leave a unit (UnitWeapons' launchX, launchY and launchZ, turned with it) and where they hit it. */
vec3_t G_UnitLaunchPoint(edict_t const *unit);
vec3_t G_UnitImpactPoint(edict_t const *unit);
gLightning_t *G_SpawnAbilityLightning(abilityLightningParams_t const *params);

#endif
