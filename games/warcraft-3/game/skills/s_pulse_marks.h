#ifndef S_PULSE_MARKS_H
#define S_PULSE_MARKS_H

#include "../g_local.h"

/* s_pulse_marks.c: the buff a pulse of area damage leaves on each unit it hits, and the pulses that buff keeps away
 * (docs/games/warcraft-3/status-effects.md, "One source of a kind"). */

/* The pulses that leave their carrier's own buff on the units they hit. Every Immolation is one kind. */
typedef enum { PULSE_IMMOLATION = 1, PULSE_BLADESTORM, PULSE_LIGHTNING_SHIELD } pulseKind_t;

/* One such pulse of `source` at one unit. `ms`: until its next. `first`: it has only just begun to pulse, so a mark it
 * left before that counts as another's. `ultimate`: S_SpellDamageUltimate's, else S_SpellDamage's. */
typedef struct {
    edict_t *source;
    uint32_t buff, rank, ms;
    pulseKind_t kind;
    float damage;
    bool ultimate, first;
} pulseHit_t;
bool S_PulseDamage(edict_t *target, pulseHit_t const *hit);
bool S_UnitHasPulseMark(edict_t const *unit, uint32_t buff);

/* One wave of an area spell at one unit. `wave`: the spell's thinker. `buff`: what its row leaves on the unit for `secs`,
 * until the next wave; NULL or 0 s leave nothing. */
typedef struct {
    edict_t *wave;
    cstring_t buff;
    uint32_t rank;
    float secs;
} waveHit_t;
bool S_WaveLands(edict_t *target, waveHit_t const *hit);

#endif
