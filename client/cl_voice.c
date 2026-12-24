/*
 * cl_voice.c -- What a portrait says, and how far it is (docs/nx/faces.md#in-time-with-the-voice).
 *
 * A portrait's frame has the animation in its text and, while somebody speaks whose face is known, the voice behind it:
 * "Portrait Talk\t<sound>\t<file of faces>\t<line>". How far the voice is, only the mixer knows. It mixes some 23 ms at
 * once, longer than a frame lasts, so between two blocks the time goes on by itself.
 *
 * The one who speaks in a scene has the same face on its model in the world: CS_SPEAKER says who that is.
 */
#include "cl_voice.h"
#include "cl_tables.h"
#include "sound/s_local.h"
#include <math.h>
#include <stdlib.h>

#define VOICE_APART 0.1f // seconds from the mixer's time at which this one is wrong: a new line, or one wound on
#define VOICE_PULL 5.0f // how much of what is left between the two goes in a second

static struct { uint32_t sound, now; float seconds; } heard;

static float CL_VoiceSeconds(uint32_t sound, uint32_t now) {
    float const mixed = S_PlayedSeconds(CL_SoundName(sound)), step = (float)(now - heard.now) / 1000;
    if (mixed < 0) { heard.sound = 0; return -1; }
    if (heard.sound == sound && fabsf(mixed - heard.seconds - step) < VOICE_APART) {
        heard.seconds += step;
        heard.seconds += (mixed - heard.seconds) * MIN(1, step * VOICE_PULL);
    } else {
        heard.seconds = mixed;
    }
    heard.sound = sound;
    heard.now = now;
    return heard.seconds;
}

/* The next part of the text into `out`, whole or not at all. */
static cstring_t CL_VoicePart(cstring_t text, char *out, size_t size) {
    size_t const length = strcspn(text, "\t");
    snprintf(out, size, "%.*s", length < size ? (int)length : 0, text);
    return text[length] ? text + length + 1 : text + length;
}

typedef struct { char set[MAX_PATHLEN], line[MAX_PATHLEN]; } voiceText_t; /* voiceLine_t's are to stay for the frame */

/* "<sound>\t<set>\t<line>" */
static bool CL_ReadVoice(cstring_t text, uint32_t now, voiceText_t *own, voiceLine_t *voice) {
    char sound[16];
    text = CL_VoicePart(text, sound, sizeof(sound));
    text = CL_VoicePart(text, own->set, sizeof(own->set));
    CL_VoicePart(text, own->line, sizeof(own->line));
    if (!*own->set || !*own->line) return false;
    *voice = (voiceLine_t){ own->set, own->line, CL_VoiceSeconds((uint32_t)strtoul(sound, NULL, 10), now) };
    return voice->seconds >= 0;
}

bool CL_PortraitVoice(cstring_t text, uint32_t now, string_t animation, size_t size, voiceLine_t *voice) {
    static voiceText_t own;
    text = CL_VoicePart(text && *text ? text : "Portrait", animation, size);
    return *text && CL_ReadVoice(text, now, &own, voice);
}

voiceLine_t const *CL_EntityVoice(uint32_t number, uint32_t now) {
    static voiceText_t own;
    static voiceLine_t voice;
    char *text;
    cstring_t const speaker = cl.configstrings[CS_SPEAKER];
    if (!*speaker || strtoul(speaker, &text, 10) != number || *text != '\t') return NULL;
    return CL_ReadVoice(text + 1, now, &own, &voice) ? &voice : NULL;
}
