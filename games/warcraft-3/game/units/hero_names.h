#ifndef BZ_HERO_NAMES_H
#define BZ_HERO_NAMES_H

#include "g_local.h"

void G_ClearHeroNames(void);
bool G_WriteHeroNames(FILE *f);
bool G_ReadHeroNames(FILE *f);

#endif
