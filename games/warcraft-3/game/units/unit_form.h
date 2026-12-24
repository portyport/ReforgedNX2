#ifndef WC3_UNIT_FORM_H
#define WC3_UNIT_FORM_H

#include "g_local.h"

/* A zero previous type denotes a newly created unit. */
void G_SpawnUnitForm(edict_t *unit, uint32_t previous_type);
void G_ApplyFormAutocast(edict_t *unit, uint32_t previous_type);
float G_FormMana(edict_t const *unit, edictStat_t old, float training);

#endif
