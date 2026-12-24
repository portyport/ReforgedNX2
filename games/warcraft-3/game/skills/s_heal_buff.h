#ifndef WC3_S_HEAL_BUFF_H
#define WC3_S_HEAL_BUFF_H

#include "s_skills.h"

#define HEAL_BUFF_SECS 2.0f // seconds; Heal's Bhea after a heal, measured, no row holds it (heal-once.j)

/* What a heal leaves on the unit it healed: the buff that `code` names at `rank`, laid by `caster` for `secs`. */
typedef struct {
    edict_t *caster;
    uint32_t code, rank;
    float secs;
} healBuff_t;

void S_LeaveHealBuff(edict_t *target, healBuff_t const *heal);
void S_TakeHealBuff(edict_t *target, healBuff_t const *heal);

#endif
