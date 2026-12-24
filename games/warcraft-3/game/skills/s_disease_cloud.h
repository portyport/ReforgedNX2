#ifndef s_disease_cloud_h
#define s_disease_cloud_h

#include "s_skills.h"

edict_t *S_SummonAbilityOnSpot(edict_t *caster, uint32_t code, uint32_t unit_id, vec2_t const *loc); /* s_summon.c */
edict_t *S_PlagueWardAt(edict_t *source, abilityAliasRef_t ability, vec2_t const *at);

#endif
