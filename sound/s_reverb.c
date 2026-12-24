/*
 * s_reverb.c -- Environmental Effects: Schroeder's reverb (four damped comb filters side by side, then two all-pass
 * filters in a row) over a mono send. Some tens of multiplications a frame and fixed buffers, small beside the mixer.
 * The presets are our own values.
 */
#include <math.h>
#include <string.h>
#include <strings.h>

#include "s_reverb.h"

#define REVERB_RATE 44100.0f // Hz; the mixer's
#define COMBS 4
#define ALLPASSES 2
#define ALLPASS_GAIN 0.5f
#define QUIET 1e-15f // below any audible level; a tail is set to 0 here, before it reaches the slow denormals

/* Delays in frames, between 9 and 37 ms and without common divisors, so that their echoes do not pile up. */
#define COMB_MAX 1617
#define ALLPASS_MAX 556
static int const comb_length[COMBS] = { 1557, COMB_MAX, 1491, 1423 };
static int const allpass_length[ALLPASSES] = { ALLPASS_MAX, 441 };

static reverbPreset_t const presets[] = {
    { "Default", 1.4f, 0.55f, 0.14f },   /* open country: a short, dull tail */
    { "lake", 1.6f, 0.30f, 0.16f },      /* water carries the high tones */
    { "Dungeon", 2.4f, 0.20f, 0.30f },   /* stone walls */
    { "psychotic", 5.0f, 0.10f, 0.40f },
};

static struct {
    reverbPreset_t const *preset;
    float comb[COMBS][COMB_MAX], allpass[ALLPASSES][ALLPASS_MAX];
    float feedback[COMBS], low[COMBS];
    int comb_at[COMBS], allpass_at[ALLPASSES];
} reverb;

reverbPreset_t const *S_ReverbPreset(char const *name) {
    for (size_t i = 0; name && i < sizeof(presets) / sizeof(*presets); i++)
        if (!strcasecmp(name, presets[i].name)) return presets + i;
    return presets;
}

reverbPreset_t const *S_ReverbCurrent(void) { return reverb.preset; }

void S_ReverbSet(reverbPreset_t const *preset) {
    if (preset == reverb.preset) return;
    memset(&reverb, 0, sizeof(reverb));
    reverb.preset = preset;
    for (int i = 0; preset && i < COMBS; i++) /* each pass through a comb takes its share of the 60 dB */
        reverb.feedback[i] = powf(10.0f, -3.0f * comb_length[i] / (preset->decay * REVERB_RATE));
}

void S_ReverbMix(float const *send, float *acc, int frames) {
    if (!reverb.preset) return;
    float const damping = reverb.preset->damping, wet = reverb.preset->wet;
    for (int n = 0; n < frames; n++) {
        float out = 0;
        for (int i = 0; i < COMBS; i++) {
            float const echo = reverb.comb[i][reverb.comb_at[i]];
            reverb.low[i] = echo + (reverb.low[i] - echo) * damping;
            if (fabsf(reverb.low[i]) < QUIET) reverb.low[i] = 0;
            reverb.comb[i][reverb.comb_at[i]] = send[n] + reverb.low[i] * reverb.feedback[i];
            if (++reverb.comb_at[i] == comb_length[i]) reverb.comb_at[i] = 0;
            out += echo;
        }
        out /= COMBS;
        for (int i = 0; i < ALLPASSES; i++) {
            float const echo = reverb.allpass[i][reverb.allpass_at[i]];
            float const in = out + echo * ALLPASS_GAIN;
            out = echo - in * ALLPASS_GAIN;
            reverb.allpass[i][reverb.allpass_at[i]] = fabsf(in) < QUIET ? 0 : in;
            if (++reverb.allpass_at[i] == allpass_length[i]) reverb.allpass_at[i] = 0;
        }
        acc[n * 2] += out * wet, acc[n * 2 + 1] += out * wet;
    }
}

#ifdef BZ_TESTS
#include "test.h"

#define TEST_BLOCK 512

/* The loudest sample of `seconds` of the reverb's answer to one block of `level`, then silence. */
static float reverb_peak(float level, float seconds, int from_block) {
    float send[TEST_BLOCK], acc[TEST_BLOCK * 2], peak = 0;
    int const blocks = (int)(seconds * REVERB_RATE) / TEST_BLOCK;
    for (int b = 0; b < blocks; b++) {
        for (int i = 0; i < TEST_BLOCK; i++) send[i] = b ? 0 : level;
        memset(acc, 0, sizeof(acc));
        S_ReverbMix(send, acc, TEST_BLOCK);
        for (int i = 0; i < TEST_BLOCK * 2 && b >= from_block; i++) peak = fmaxf(peak, fabsf(acc[i]));
    }
    return peak;
}

TEST(sound, reverb_silence_in_silence_out) {
    S_ReverbSet(S_ReverbPreset("Dungeon"));
    T_FEQ(reverb_peak(0, 1, 0), 0, 0);
    S_ReverbSet(NULL);
    T_FEQ(reverb_peak(20000, 1, 0), 0, 0); /* off adds nothing */
}

TEST(sound, reverb_tail_stays_bounded_and_decays) {
    for (size_t p = 0; p < sizeof(presets) / sizeof(*presets); p++) {
        S_ReverbSet(NULL), S_ReverbSet(presets + p);
        float const first = reverb_peak(32767, 0.3f, 0);
        T_ASSERT(first > 100 && first < 32767);
        S_ReverbSet(NULL), S_ReverbSet(presets + p);
        /* Past its decay time and half again, a thousandth of the sound is the most left. */
        float const late = reverb_peak(32767, presets[p].decay * 1.5f + 0.5f,
                                       (int)((presets[p].decay * 1.5f) * REVERB_RATE) / TEST_BLOCK);
        T_ASSERT(late < 33);
    }
    S_ReverbSet(NULL);
}

TEST(sound, reverb_preset_of_an_unknown_environment_is_the_default) {
    T_ASSERT(S_ReverbPreset("") == presets && S_ReverbPreset("nowhere") == presets && S_ReverbPreset(NULL) == presets);
    T_STREQ(S_ReverbPreset("dungeon")->name, "Dungeon");
}
#endif
