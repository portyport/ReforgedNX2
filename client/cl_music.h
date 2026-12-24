#ifndef cl_music_h
#define cl_music_h

#include "common/common.h"

/* Long-form client music presentation (client/cl_music.c) and mixer cvar sync (client/cl_sound.c). */
void CL_MusicInit(void);
void CL_MusicReset(void);
void CL_MusicShutdown(void);
void CL_MusicPlayMenu(cstring_t playlist);
void CL_MusicPlayMenuFade(cstring_t playlist, int32_t fade_ms);
void CL_MusicStopMenu(void);
void CL_MusicUpdate(void);
void CL_SoundFrame(void); /* cl_sound.c: the s_* cvars into the mixer, every frame */
void CL_SetSoundBusGain(unsigned bus, uint8_t gain);
void CL_MenuAmbient(cstring_t path, float volume); /* cl_sound.c: menu.h's PlayAmbient */
void CL_MusicSetMap(cstring_t playlist, bool random, int32_t index, uint32_t session_id);
void CL_MusicClearMap(void);
void CL_MusicPlay(cstring_t playlist, bool random, int32_t index, int32_t start_ms, int32_t fade_ms,
                  uint32_t played_mask, uint32_t session_id);
void CL_MusicStop(bool fade_out);
void CL_MusicResume(void);
void CL_MusicPlayThematic(cstring_t playlist, int32_t index, int32_t start_ms, uint32_t session_id);
void CL_MusicEndThematic(void);
void CL_MusicSetVolume(int32_t volume);
void CL_MusicSetPosition(int32_t millisecs);
void CL_MusicSetThematicVolume(int32_t volume);
void CL_MusicSetThematicPosition(int32_t millisecs);
void CL_MusicSuspend(void);
bool CL_MusicIsSuspended(void);
void CL_MusicResumeFromSuspend(void);

#endif
