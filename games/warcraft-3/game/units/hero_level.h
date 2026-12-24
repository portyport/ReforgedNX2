#ifndef WC3_HERO_LEVEL_H
#define WC3_HERO_LEVEL_H

#include "g_local.h"

void G_HeroSetXPWithPresentation(edict_t *hero, uint32_t xp, bool show);
void G_HeroSetLevelWithPresentation(edict_t *hero, uint32_t level, bool show);
void G_HeroPresentLevelGain(edict_t *hero);

#endif
