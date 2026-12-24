#ifndef AUDIO_SCRIPT_PLAYBACK_H
#define AUDIO_SCRIPT_PLAYBACK_H

#include "jass/jass.h"

void G_ResetScriptPlayback(void);
void G_SeedScriptPitch(uint32_t seed);
void G_InitScriptLabelPitch(jass_t *j, gsound_t const *sound);
int G_ResolveScriptSoundSource(gsound_t const *sound, float *base_rate);
void G_StartScriptSound(jass_t *j, gsound_t *sound);
void G_StopScriptSound(jass_t *j, gsound_t *sound, bool kill_when_done, bool fade);
void G_KillScriptSoundWhenDone(jass_t *j, gsound_t *sound);
void G_SetScriptSoundPitch(jass_t *j, gsound_t *sound, float pitch);
void G_SeekScriptSound(jass_t *j, gsound_t *sound, int32_t position);
bool G_ScriptSoundIsPlaying(jass_t *j, gsound_t *sound);
bool G_ScriptSoundDisposed(jass_t *j);

#endif
