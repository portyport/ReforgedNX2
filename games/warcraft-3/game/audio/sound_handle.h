#ifndef AUDIO_SOUND_HANDLE_H
#define AUDIO_SOUND_HANDLE_H

#include "g_local.h"

/* What a script's sound handle (gsound_t) answers about its file (audio/g_sound.c). The file's length is read once
 * per sound index and kept until the next map. */

/* The length in ms GetSoundDuration answers: the sound file's, as 1.29.2 reads it whatever SetSoundDuration set
 * (#1838); a sound whose file has no length answers the duration the script set. */
int32_t G_JassSoundLength(handle_t sound);

/* Whether GetSoundIsPlaying answers true: started and not stopped, and looping or within its length (#1836). */
bool G_JassSoundIsPlaying(handle_t sound);

/* Ordinary SetSoundVolume levels use their measured script gain. Catalog rows use their own authored gains. */
float G_JassSoundGainForVolume(int32_t volume);

#endif
