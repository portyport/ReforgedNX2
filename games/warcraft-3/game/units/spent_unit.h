#ifndef SPENT_UNIT_H
#define SPENT_UNIT_H

#include "server/game.h"

/* A unit an ability uses up dies: its death event names `killer` (NULL for none), it is hidden at once, nobody can
 * raise it, and its handle reads a dead unit until its type's death time is over (spent_unit.c). */
void G_SpendUnit(edict_t *unit, edict_t *killer);

#endif
