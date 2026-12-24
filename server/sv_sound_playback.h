#ifndef SV_SOUND_PLAYBACK_H
#define SV_SOUND_PLAYBACK_H

#include "server/game.h"

void SV_StartSoundPlayback(vec3_t const *origin, edict_t *ent, int channel, int sound_index, float volume,
                           float attenuation, float timeofs, soundPolicy_t const *policy, soundPlayback_t *playback);

#endif
