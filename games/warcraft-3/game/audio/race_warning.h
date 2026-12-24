#ifndef WC3_RACE_WARNING_H
#define WC3_RACE_WARNING_H

#include <stdint.h>

void G_PlayHeroDeathWarning(uint32_t owner);
void G_PlayMineHarvestWarning(uint32_t owner, uint32_t previous, uint32_t remaining);
void G_PlayMineHarvestWarningForRace(uint32_t owner, const char *source_race, uint32_t previous, uint32_t remaining);

#endif
