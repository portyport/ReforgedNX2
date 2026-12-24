#ifndef SKILLS_S_AI_CAST_H
#define SKILLS_S_AI_CAST_H

#include "s_skills.h"

/* What s_ai_cast.c, the ordinary cast turns, and s_ai_opener.c, the creeps' opening spells, ask each other. */
bool S_AICastUnit(edict_t const *unit);
bool S_AICastUsable(edict_t *unit, abilityitem_t const *item, uint32_t level);
bool S_AICastWasted(abilityitem_t const *item, uint32_t level, edict_t *target);
bool S_CreepSpellShares(uint32_t code);
bool S_CreepSpellWaits(edict_t const *caster, abilityProc_t proc);
bool S_CreepSpellWants(edict_t *caster, abilityProc_t proc, edict_t *enemy);
bool S_TryCreepOpener(edict_t *creep, edict_t *enemy);
bool S_SpellOnItsWay(edict_t *unit);

#endif
