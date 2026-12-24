#ifndef S_CHANNEL_PULSE_H
#define S_CHANNEL_PULSE_H

#include "../g_local.h"

/* The visual scatter uses its own seed. It must not move any damage deadline. */
static inline float S_ChannelRandom(uint32_t *state) {
    *state = *state * 1664525u + 1013904223u;
    return (float)(*state >> 8) * (1.0f / 16777216.0f);
}

bool S_AreaChannelContinues(edict_t *area, uint32_t serial);
void S_RefreshChannelPulses(edict_t *area, edict_t *caster);
void S_ChannelPulseThink(edict_t *pulse);

#endif
