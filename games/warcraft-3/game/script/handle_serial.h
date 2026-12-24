#ifndef script_handle_serial_h
#define script_handle_serial_h

#include "g_local.h"

/* A handle that points at an edict slot of g_edicts; its index into *out_id when out_id is given. */
bool G_HandleIsEdict(handle_t h, uint32_t *out_id);

#endif
