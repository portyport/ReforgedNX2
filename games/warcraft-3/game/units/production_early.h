#ifndef UNITS_PRODUCTION_EARLY_H
#define UNITS_PRODUCTION_EARLY_H

#include "g_local.h"

/* Ends the building's only training, research, revival or upgrade now, ahead of its own turn in this frame, when
 * 1.29.2 had it done by this time (#2342). False when there is none or it is not due. */
bool G_FinishProductionDue(edict_t *building);

#endif
