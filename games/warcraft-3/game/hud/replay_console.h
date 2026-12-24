#ifndef WC3_REPLAY_CONSOLE_H
#define WC3_REPLAY_CONSOLE_H

#include "g_local.h"

void G_RecordPlayer(edict_t *ent, bool recorded);
void UI_WritePlayerConsole(edict_t *ent, int32_t food_used, int32_t food_cap);

#endif
