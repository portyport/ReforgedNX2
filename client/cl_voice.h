#ifndef cl_voice_h
#define cl_voice_h

#include "client.h"

/* cl_voice.c: splits the text of a portrait's frame into its animation and what it says. False: nothing is heard. */
bool CL_PortraitVoice(cstring_t text, uint32_t now, string_t animation, size_t size, voiceLine_t *voice);
/* What this entity says now, or NULL: the CS_SPEAKER of a scene. Good until the next call. */
voiceLine_t const *CL_EntityVoice(uint32_t number, uint32_t now);

#endif
