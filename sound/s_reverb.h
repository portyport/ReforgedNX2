#ifndef S_REVERB_H
#define S_REVERB_H

#include <stdbool.h>

/* Environmental Effects (s_reverb.c): one software reverb over the sounds that have a place in the world. */
typedef struct {
    char const *name;   /* a map's sound environment (EnvironmentSounds.slk's EnvironmentType) or a script's */
    float decay;        /* seconds until the tail has lost 60 dB */
    float damping;      /* 0..1; how fast high tones die in the tail */
    float wet;          /* 0..1; the tail's level beside the sound itself */
} reverbPreset_t;

/* The preset of an environment; "" and a name of none are the default. */
reverbPreset_t const *S_ReverbPreset(char const *name);
/* NULL: off. Another preset starts from silence. Called with the mixer locked. */
void S_ReverbSet(reverbPreset_t const *preset);
reverbPreset_t const *S_ReverbCurrent(void);
/* Adds the tail of `send` (mono) to the stereo mix `acc`. Allocates nothing. */
void S_ReverbMix(float const *send, float *acc, int frames);

#endif
