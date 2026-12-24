#ifndef event_filters_h
#define event_filters_h

#include "g_local.h"

bool G_EventFilterPasses(event_t const *registration, gameEvent_t const *evt);
bool G_FilterUnitEventRuns(EVENTTYPE type);

#endif
