#ifndef s_shadowmeld_h
#define s_shadowmeld_h

#include "../g_local.h"

/* Shadow Meld's scalar component payload persists across save/load. */
struct shadowMeld_s {
    component_t component;
    uint32_t fade_start; /* server time when the current uninterrupted stationary fade began */
    uint32_t night_ms; /* Shm2 progress in ms: night fills it and day drains it */
    uint32_t night_at; /* server time when night_ms last advanced */
    bool night_started;
    bool fading;
    bool faded; /* daylight preserves a completed stationary fade */
    bool active;
    bool hide_order_active; /* Ahid/ambush: suppress voluntary acquisition until replaced */
};

bool S_ShadowMeldActive(edict_t const *unit);
bool S_ShadowMeldHideOrdered(edict_t const *unit); /* told to Hide, by day or before it has faded too */
float S_ShadowMeldProgress(edict_t const *unit); /* 0 plain to 1 melded, for the owner's fade (world/unit_tint.c) */
void S_ShadowMeldBreak(edict_t *unit);
void S_ResetShadowMeldCache(void);

#endif
