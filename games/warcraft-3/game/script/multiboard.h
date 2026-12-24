/* script/multiboard.h - the multiboards' lifetimes (script/g_multiboard.c) for the JASS host (api/api_hashtable.h). */
#ifndef SCRIPT_MULTIBOARD_H
#define SCRIPT_MULTIBOARD_H

#include "common/shared.h"

/* A board slot's serial, 0 once destroyed and for anything that is not a board slot: G_JassHandleSerial answers it,
 * so a destroyed board's handle ends (docs/games/warcraft-3/custom-map-script-contracts.md). */
uint32_t G_MultiboardSerial(handle_t value);

#endif
