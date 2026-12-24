#ifndef WC3_UPKEEP_NOTICE_H
#define WC3_UPKEEP_NOTICE_H

#include "g_local.h"

cstring_t UI_UpkeepLabel(uint32_t tier);
void UI_ResetUpkeepNotices(void);
void UI_QueueUpkeepNotice(uint32_t player);
void UI_UpdateUpkeepNotice(edict_t *ent);
void UI_WriteUpkeepNotice(gameClient_t const *client);

#endif
