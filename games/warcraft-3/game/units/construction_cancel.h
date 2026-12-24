#ifndef UNITS_CONSTRUCTION_CANCEL_H
#define UNITS_CONSTRUCTION_CANCEL_H

#include "g_local.h"

/* The end of a building that is not finished (construction_cancel.c,
 * docs/games/warcraft-3/building-construction/spawned-construction-cancellation.md). */

/* A number from the [Misc] table, `stock` when the data has no such key (g_building.c). */
double G_MiscRate(cstring_t key, double stock);

/* The builder leaves the game: the site it is inside of is cancelled. False when it is inside none. */
bool G_CancelSiteOfBuilder(edict_t *worker);

/* What a death does to a site before the dying unit's own events: a builder inside cancels it, an Ancient's site takes
 * its Wisp along. */
void G_DeathAtSite(edict_t *dying);

#endif
