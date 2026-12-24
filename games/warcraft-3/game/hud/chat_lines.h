#ifndef WC3_HUD_CHAT_LINES_H
#define WC3_HUD_CHAT_LINES_H

#include "g_local.h"

void UI_ShowChatLine(edict_t *ent, cstring_t text, bool record_in_log);
void UI_WriteChatLines(gameClient_t const *client);
bool UI_UpdateChatLines(gameClient_t const *client, uint32_t paused_ms);
void UI_ClearChatLines(gameClient_t const *client);
void UI_ResetChatLines(void);

#ifdef BZ_TESTS
cstring_t UI_TestChatLine(gameClient_t const *client, uint32_t age);
#endif

#endif
