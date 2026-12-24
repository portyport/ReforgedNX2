/* units/hero_death.h - the line units/hero_death.c prints when a Hero's death time ends; m_unit.c calls it. */
#ifndef UNITS_HERO_DEATH_H
#define UNITS_HERO_DEATH_H

#include "g_local.h"

/* Units\CommandStrings.txt's Herodeath, "<name> the <unit> (level N) has fallen.", to the Hero's owner and each player
 * allied with it both ways, in the words of each reader's race (docs/games/warcraft-3/hero-death-message.md). */
void G_HeroDeathMessage(edict_t const *hero);

#endif
