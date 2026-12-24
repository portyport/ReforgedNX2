#ifndef BOT_SITE_H
#define BOT_SITE_H

#include "g_local.h"

/* What one building of a SetProduce request came to. G_BotProduce dispatches on it. */
typedef enum {
    BOT_BUILD_NONE, /* no worker or no site, the request stops */
    BOT_BUILD_STARTED, /* a worker took the order */
    BOT_BUILD_HELD, /* refused over the computer's own unit, the next request asks again */
} botBuild_t;

/* A computer's build-site search, centred between the hall and mine or at ShiftTownSpot. */
typedef struct {
    vec2_t center;
    ARRAY(edict_t *, crew);
    uint32_t class_id;
} botSiteQuery_t;

botBuild_t G_BotOrderBuilding(botSiteQuery_t const *query);
uint32_t G_BotWorkerRegion(edict_t const *worker);

#endif
