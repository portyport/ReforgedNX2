#ifndef WC3_CORPSE_DECAY_H
#define WC3_CORPSE_DECAY_H

#include "g_local.h"

/* The moves unit_die starts: an ordinary death, and one that leaves no corpse. */
extern umove_t unit_move_death;
extern umove_t unit_move_decay_remove;

void G_LayCorpse(edict_t *corpse, bool tell);
edict_t *G_CreateCorpse(uint32_t player, uint32_t type, vec2_t const *at, float facing);
void G_SuspendDecay(edict_t *corpse, bool suspend);
void G_FreshCorpse(edict_t *corpse);
bool G_UnitIsHeroCorpse(edict_t const *self); // a Hero CreateCorpse laid: no Altar and no Hero button knows him

#endif
