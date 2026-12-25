#ifndef WC3_TRANSMISSION_LIFETIME_H
#define WC3_TRANSMISSION_LIFETIME_H

#include "g_local.h"

bool UI_UpdateTransmissionLifetime(gameClient_t *client, uint32_t paused_ms);
void UI_EndTransmission(gameClient_t *client);
void UI_SetSpokenText(gameClient_t *client, cstring_t text);

#endif
