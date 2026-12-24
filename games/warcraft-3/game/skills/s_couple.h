#ifndef S_COUPLE_H
#define S_COUPLE_H

#include "server/game.h"
#include "core/component.h"

/* A unit's part in a pair that Couple Instant makes one (#3079, s_couple_instant.c): added as it takes its order and
 * freed as it leaves it, dies or the two become one. */
typedef struct {
    component_t component;
    uint32_t other;       /* edict number of the other of the pair */
    uint32_t other_spawn; /* its spawn_time: a reused slot is not the other */
    bool called;          /* it stands for a partner it told to come: the end of either's order ends both */
} couple_t;

/* s_couple.c: the older targeted abilities (Acoa, Acoh), and the AI's MergeUnits for every kind. */
bool S_CastNearestCouplePartner(edict_t *caster, uint32_t code);
bool S_CastCoupleWith(edict_t *caster, uint32_t code, edict_t *partner);

/* s_couple_instant.c */
bool S_CoupleCast(edict_t *unit, uint32_t code); /* the button or `coupleinstant`: the nearest partner */
bool S_CoupleOrder(edict_t *unit, uint32_t code, edict_t *other); /* the same at a partner the caller names */
bool S_CoupleStartNow(edict_t *unit); /* an accepted order's own event is out; false: the unit is in no pair */
bool S_CoupleActive(edict_t const *unit);
uint32_t S_CoupleResult(edict_t *unit); /* the type the pair on its way that `unit` is in becomes, 0 for none */

#endif
