#ifndef SV_CONFIGSTRINGS_H
#define SV_CONFIGSTRINGS_H

#include "common/common.h"

/* Server-owned configstrings in sv_main.c, shared by signon, live sends and replay recording. */
cstring_t SV_ConfigStringValue(uint32_t index);
uint32_t SV_ConfigStringWireSize(uint32_t index);
void SV_WriteConfigString(sizeBuf_t *msg, uint32_t i);
void SV_AppendConfigString(sizeBuf_t *msg, uint32_t i);
void SV_QueuePendingConfigStrings(void);
void SV_SetConfigString(uint32_t index, cstring_t value, uint32_t len);

#endif
