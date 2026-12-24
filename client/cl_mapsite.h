/*
 * cl_mapsite.h — the map browser's network side (client/cl_mapsite.c, docs/map-browser.md): its commands, its
 * thread, and the glue screen's view of it.
 */
#ifndef cl_mapsite_h
#define cl_mapsite_h

#include "client/menu.h"
#include "common/mapsite.h"

void CL_MapSiteInit(void);
void CL_MapSiteShutdown(void);
void CL_MapSiteStatus(menuMapSite_t *out);
bool CL_MapSiteRow(uint32_t index, menuMapSiteRow_t *out);

#endif
