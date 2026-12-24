#ifndef tr_voice_h
#define tr_voice_h

#include "common/shared.h"

/* A spoken line and how far it is, for the face of who speaks it. */
typedef struct {
    cstring_t set, line; /* the file with the faces of its lines, and which of them; as the game names both */
    float seconds;
} voiceLine_t;

#endif
