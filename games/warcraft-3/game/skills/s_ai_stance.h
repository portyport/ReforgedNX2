#ifndef WC3_S_AI_STANCE_H
#define WC3_S_AI_STANCE_H

#include "../g_local.h"

void S_AIStanceHit(edict_t *unit, uint32_t atk); /* before a hit of attackType_t `atk` is worked out; runs triggers */
void S_AIStanceFrame(edict_t *unit);

#endif
