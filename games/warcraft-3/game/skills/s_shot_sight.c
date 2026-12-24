#include "s_skills.h"

/* A shot from fog lights the launch point before impact, even if the Archer
 * disappears in flight (shot-sight.j). Reuse the saved area timer without
 * Far Sight's detection or presentation. */
void S_RevealShot(edict_t const *attacker, edict_t const *target) {
    uint32_t const viewer = target->s.player;
    if (!(target->svflags & SVF_MONSTER) || viewer >= MAX_PLAYERS ||
        G_FowPointState(viewer, &attacker->s.origin2) == WC3_FOG_STATE_VISIBLE) return;
    cstring_t const radius = Stb_IniCacheFind(&game.config.misc, "Misc", "FoggedAttackRevealRadius");
    cstring_t const duration = Stb_IniCacheFind(&game.config.misc, "Misc", "FogFlashTime");
    /* BZ_HARDCODED_DATA_FALLBACK: Units/MiscData.txt defaults in both RoC and TFT. */
    float const area = radius ? atof(radius) : 200.0f;
    float const seconds = duration ? atof(duration) : 3.0f;
    if (!isfinite(area) || area <= 0 || !isfinite(seconds) || seconds <= 0 ||
        seconds * 1000.0 >= UINT32_MAX - G_Time()) return;
    edict_t *flash = G_Spawn();
    if (!flash) {
        fprintf(stderr, "WC3 Attack: no edict for fog reveal\n");
        return;
    }
    flash->svflags |= SVF_NOCLIENT;
    flash->class_id = BZ_AATK;
    flash->s.player = viewer;
    flash->s.origin2 = attacker->s.origin2;
    flash->collision = area;
    flash->spawn_time = G_Time() + (uint32_t)(seconds * 1000.0f);
    flash->think = far_sight_think;
    far_sight_think(flash);
}
