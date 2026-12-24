#ifndef WC3_TRANSMISSION_SUBTITLES_H
#define WC3_TRANSMISSION_SUBTITLES_H

#include "g_local.h"

typedef struct {
    bool hidden;      /* viewer's Subtitles option is off */
    bool forced;      /* map override for subsequent gameplay transmissions */
} transmissionSubtitles_t;

void UI_ForceSubtitles(uint32_t player, bool force);

#endif
