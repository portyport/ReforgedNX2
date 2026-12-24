#ifndef UNITS_BUILD_PREVIEW_H
#define UNITS_BUILD_PREVIEW_H

#include "g_local.h"

#define WC3_BUILD_SITE_INDICATOR_ALPHA 128 // 0..255 alpha; translucent Construction Site Indicator presentation. A
                                           // structure an ally still has in hand looks the same (player/g_ally_plans.c)

/* The see-through structure on a site a builder is on its way to, or has queued with Shift (G_CreateBuildPreview,
 * units/build_preview.c). The other edicts only their owner is sent (a rally flag, a bounty's gold, the shop's arrow)
 * are no unit and have no unit's data. */
static inline bool G_IsBuildPreview(edict_t const *ent) { return (ent->svflags & SVF_OWNER_ONLY) && ent->data.UnitUI; }

#endif
