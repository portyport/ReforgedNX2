#ifndef WC3_S_FORM_AUTOCAST_H
#define WC3_S_FORM_AUTOCAST_H

#include "g_local.h"

uint32_t S_UnitAutoAbility(edict_t *ent); /* the ability the unit has for its type's `auto` cell, 0 for none */
void S_RiseAutocastOrder(edict_t *ent); /* the new form's autocast order, during a takeoff's hold */
/* `techid` went from one level to another for `player`, and may be what its units' default autocasts waited for. */
void S_ResearchAutocasts(uint32_t player, uint32_t techid, int32_t old_level, int32_t new_level);

#endif
