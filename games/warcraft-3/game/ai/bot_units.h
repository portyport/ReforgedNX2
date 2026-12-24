#ifndef BOT_UNITS_H
#define BOT_UNITS_H

#include "g_local.h"

/* FILTER_EDICTS over the units alone, in the same order. A unit freed since the list was made is still in it, so
 * CONDITION has to ask inuse, as every walk of the edicts does. */
#define FILTER_BOT_UNITS(ENT, CONDITION) \
for (edict_t *const *ENT##_at = G_BotUnits(), *ENT; (ENT = *ENT##_at); ENT##_at++) if (CONDITION)

edict_t *const *G_BotUnits(void);
void G_BotUnitsReset(void);
#ifdef BZ_TESTS
uint32_t G_TestBotUnitWalks(void);
#endif

#endif
