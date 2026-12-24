#ifndef player_state_events_h
#define player_state_events_h

#include <stdint.h>

void G_RunPlayerStateEventsNow(uint32_t player, uint32_t states);
void G_RunAllianceEventsNow(uint32_t player, uint32_t setting); /* alliancetype; only for a setting that changed */

#endif
