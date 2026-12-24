/*
 * s_audiofile.c - a FLAC or Ogg Vorbis file as the mixer's samples: 44.1 kHz S16, mono for the one-shot cache and
 * stereo for the music stream. Another rate is converted with a windowed sinc filter: 3.0.1's classic voices are at
 * 22.05 kHz, and repeating their samples, as the WAV path does, mirrors the voice into a hiss above 11 kHz.
 */
#include "s_codec.h"
#include "s_local.h"
#include <limits.h>
#include <math.h>
#include <stdlib.h>

#define AUDIO_CHUNK 1024       // frames handled at a time; small enough for the caller's stack
#define AUDIO_TAPS 48          // samples a filter spans at the lower of the two rates: flat to 0.85 of its half
#define AUDIO_MAX_TAPS 512     // samples; enough for 384 kHz, past which some high tones fold back
#define AUDIO_PHASES 1024      // filters between two samples when the rates' ratio asks for more
#define AUDIO_CUTOFF 0.92      // of half the lower rate; where the filter is 6 dB down
#define AUDIO_BETA 8.0         // the Kaiser window's shape; 80 dB between what passes and what does not
#define AUDIO_MIN_RATE 1000    // Hz; below it a small damaged file would unfold into gigabytes
#define AUDIO_MAX_RATE 768000  // Hz

struct audioFile_s {
    audioInfo_t *info;
    flacDecoder_t *flac;
    vorbisDecoder_t *vorbis;
    uint32_t channels;             /* of the output */
    int32_t const *ints[AUDIO_CHANNELS];
    float const *floats[AUDIO_CHANNELS];
    uint32_t block, taken;         /* frames of the decoder's block, and those already used */
    bool ended;
    /* The rate converter, unless the file is at 44.1 kHz already (filter NULL). Output frame n is at n * step / unit
     * of the source; rest is that position's fraction in units. */
    uint32_t unit, step, rest, phases, taps;
    float *filter, *window;        /* window: source frames of each channel, `taps` past `at` for the next output */
    uint32_t size, filled, at, stop; /* stop: where in the window the source ends; UINT32_MAX until it does */
};

static uint32_t S_AudioOffset(uint8_t const *data, uint32_t size) {
    if (size < 10 || memcmp(data, "ID3", 3)) return 0;
    uint32_t const tag = (data[6] & 127) << 21 | (data[7] & 127) << 14 | (data[8] & 127) << 7 | (data[9] & 127);
    return MIN(size, 10 + tag);
}

bool S_IsCodecFile(uint8_t const *data, uint32_t size) {
    uint32_t const at = S_AudioOffset(data, size);
    return size - at >= 4 && (!memcmp(data + at, "fLaC", 4) || !memcmp(data + at, "OggS", 4));
}

/* The modified Bessel function the Kaiser window is made of. */
static double S_Bessel(double x) {
    double sum = 1, term = 1;
    for (uint32_t i = 1; term > sum * 1e-12; i++) term *= x * x / (4.0 * i * i), sum += term;
    return sum;
}

/* One filter for each position between two source samples that an output sample can have. */
static bool S_AudioFilters(audioFile_t *f, uint32_t rate) {
    uint32_t a = rate, b = AUDIO_RATE;
    double const pi = 3.14159265358979323846, lower = MIN(1.0, (double)AUDIO_RATE / rate), cut = AUDIO_CUTOFF * lower;

    while (b) { uint32_t const c = a % b; a = b, b = c; }
    f->unit = AUDIO_RATE / a, f->step = rate / a;
    f->phases = MIN(f->unit, AUDIO_PHASES), f->taps = MIN(((uint32_t)(AUDIO_TAPS / lower) + 3) & ~3u, AUDIO_MAX_TAPS);
    f->size = f->taps + AUDIO_CHUNK;
    f->filter = malloc((size_t)f->phases * f->taps * sizeof(float));
    f->window = malloc((size_t)f->size * f->channels * sizeof(float));
    if (!f->filter || !f->window) return false;
    FOR_LOOP(p, f->phases) {
        float *to = f->filter + (size_t)p * f->taps;
        double sum = 0;
        FOR_LOOP(i, f->taps) {
            double const x = (double)i - (f->taps / 2 - 1) - (double)p / f->phases, edge = x / (f->taps / 2);
            double const sinc = fabs(x) < 1e-9 ? cut : sin(pi * x * cut) / (pi * x);
            double const v = edge * edge < 1 ? sinc * S_Bessel(AUDIO_BETA * sqrt(1 - edge * edge)) : 0;
            to[i] = (float)v, sum += v;
        }
        FOR_LOOP(i, f->taps) to[i] = (float)(to[i] / sum); /* no level change, whatever the phase */
    }
    return true;
}

audioFile_t *S_AudioOpen(uint8_t const *data, uint32_t size, uint32_t channels, audioInfo_t *info) {
    uint32_t const at = S_AudioOffset(data, size);
    audioFile_t *f = calloc(1, sizeof(*f));

    *info = (audioInfo_t){ .why = "out of memory" };
    if (!f) return NULL;
    f->info = info, f->channels = channels, f->stop = UINT32_MAX;
    if (size - at >= 4 && !memcmp(data + at, "OggS", 4)) f->vorbis = Vorbis_Open(data + at, size - at, info);
    else f->flac = Flac_Open(data + at, size - at, info);
    if (!f->flac && !f->vorbis) return S_AudioClose(f), NULL;
    if (info->rate < AUDIO_MIN_RATE || info->rate > AUDIO_MAX_RATE) info->why = "a sample rate that is not supported";
    else if (info->rate != AUDIO_RATE && !S_AudioFilters(f, info->rate)) info->why = "out of memory";
    if (info->why || !S_AudioSeek(f, 0)) return S_AudioClose(f), NULL;
    return f;
}

void S_AudioClose(audioFile_t *f) {
    if (!f) return;
    Flac_Close(f->flac), Vorbis_Close(f->vorbis);
    free(f->filter), free(f->window), free(f);
}

/* ------------------------------------------------------------------------------------------------------ source */

/* `frames` of the decoder's block from `at` on as one channel of the output, in units of S16. */
static void S_AudioMix(audioFile_t const *f, uint32_t channel, uint32_t at, float *out, uint32_t frames) {
    uint32_t const from = f->channels == 1 || f->info->channels == 1 ? 0 : channel;
    uint32_t const count = f->channels == 1 ? f->info->channels : 1;
    float const scale = (f->flac ? ldexpf(1, 16 - (int)f->info->bits) : 32768.0f) / (float)count;
    memset(out, 0, frames * sizeof(*out));
    for (uint32_t c = from; c < from + count; c++) {
        if (f->flac) FOR_LOOP(i, frames) out[i] += (float)f->ints[c][at + i];
        else FOR_LOOP(i, frames) out[i] += f->floats[c][at + i];
    }
    FOR_LOOP(i, frames) out[i] *= scale;
}

/* The next source frames, each channel `stride` floats after the one before (out NULL: pass over them). Fewer than
 * asked only at the end. */
static uint32_t S_AudioSource(audioFile_t *f, float *out, uint32_t stride, uint32_t frames) {
    uint32_t done = 0;
    while (done < frames) {
        if (f->taken == f->block) {
            int const got = f->ended ? 0 : f->flac ? Flac_Block(f->flac, f->ints) : Vorbis_Block(f->vorbis, f->floats);
            f->block = (uint32_t)MAX(got, 0), f->taken = 0;
            if (got > 0) continue;
            f->ended = true;
            break;
        }
        uint32_t const take = MIN(frames - done, f->block - f->taken);
        if (out) FOR_LOOP(c, f->channels) S_AudioMix(f, c, f->taken, out + c * stride + done, take);
        f->taken += take, done += take;
    }
    return done;
}

/* --------------------------------------------------------------------------------------------------- converter */

static inline int16_t S_AudioSample(float v) { return v > -32768.0f ? v < 32767.0f ? (int16_t)lrintf(v) : 32767 : -32768; }

/* Drop the frames the filter is past and fill the window up, with silence after the source's end. */
static void S_AudioRefill(audioFile_t *f) {
    uint32_t const past = MIN(f->at, f->filled), kept = f->filled - past;
    FOR_LOOP(c, f->channels) memmove(f->window + c * f->size, f->window + c * f->size + past, kept * sizeof(float));
    f->at -= past;
    if (f->stop != UINT32_MAX) f->stop -= MIN(past, f->stop);
    uint32_t const got = f->stop == UINT32_MAX ? S_AudioSource(f, f->window + kept, f->size, f->size - kept) : 0;
    if (f->stop == UINT32_MAX && kept + got < f->size) f->stop = kept + got;
    FOR_LOOP(c, f->channels) memset(f->window + c * f->size + kept + got, 0, (f->size - kept - got) * sizeof(float));
    f->filled = f->size;
}

static float S_AudioApply(float const *restrict x, float const *restrict filter, uint32_t taps) {
    float a = 0, b = 0, c = 0, d = 0; /* four sums, which do not wait for each other */
    for (uint32_t i = 0; i < taps; i += 4)
        a += x[i] * filter[i], b += x[i + 1] * filter[i + 1], c += x[i + 2] * filter[i + 2], d += x[i + 3] * filter[i + 3];
    return a + b + c + d;
}

static uint32_t S_AudioConvert(audioFile_t *f, int16_t *out, uint32_t frames) {
    uint32_t done = 0;
    for (; done < frames; done++) {
        while (f->at + f->taps > f->filled) S_AudioRefill(f);
        if (f->stop != UINT32_MAX && f->at + f->taps / 2 - 1 >= f->stop) break; /* the frame it is for is past the end */
        float const *filter = f->filter + (size_t)((uint64_t)f->rest * f->phases / f->unit) * f->taps;
        FOR_LOOP(c, f->channels) *out++ = S_AudioSample(S_AudioApply(f->window + c * f->size + f->at, filter, f->taps));
        uint64_t const next = (uint64_t)f->rest + f->step;
        f->at += (uint32_t)(next / f->unit), f->rest = (uint32_t)(next % f->unit);
    }
    return done;
}

uint32_t S_AudioRead(audioFile_t *f, int16_t *out, uint32_t frames) {
    float chunk[2 * AUDIO_CHUNK];
    uint32_t done = 0;

    if (f->filter) return S_AudioConvert(f, out, frames);
    while (done < frames) {
        uint32_t const got = S_AudioSource(f, chunk, AUDIO_CHUNK, MIN(frames - done, AUDIO_CHUNK));
        if (!got) break;
        FOR_LOOP(i, got) FOR_LOOP(c, f->channels) *out++ = S_AudioSample(chunk[c * AUDIO_CHUNK + i]);
        done += got;
    }
    return done;
}

/* The converter's window then starts half a filter before the frame, so what follows is what reading on would give. */
bool S_AudioSeek(audioFile_t *f, uint64_t frame) {
    uint64_t source = frame, before = 0;
    if (f->filter) {
        source = frame * f->step / f->unit, f->rest = (uint32_t)(frame * f->step % f->unit);
        before = f->taps / 2 - 1;
    }
    uint32_t const silent = source < before ? (uint32_t)(before - source) : 0;
    uint64_t const from = source - (before - silent), at = f->flac ? Flac_Skip(f->flac, from) : Vorbis_Skip(f->vorbis, from);
    f->block = f->taken = 0, f->ended = false, f->info->why = NULL;
    f->at = 0, f->filled = silent, f->stop = UINT32_MAX;
    if (f->window) memset(f->window, 0, (size_t)f->size * f->channels * sizeof(float));
    for (uint64_t left = from - MIN(at, from); left;) {
        uint32_t const got = S_AudioSource(f, NULL, 0, (uint32_t)MIN(left, INT_MAX));
        if (!got) return false; /* the file ends before it */
        left -= got;
    }
    return true;
}

sfxcache_t *S_DecodeCodec(uint8_t const *data, uint32_t size, audioInfo_t *info) {
    audioFile_t *f = S_AudioOpen(data, size, 1, info);
    /* What the file says it holds, but no more than 24 s at once: a damaged one may say anything. */
    size_t capacity = f ? (size_t)MAX(MIN(info->frames * AUDIO_RATE / info->rate + 1, 1u << 20), AUDIO_CHUNK) : 0;
    sfxcache_t *sc = NULL;
    uint32_t got = 0;

    if (!f) return NULL;
    for (size_t length = 0;; capacity = length * 2) {
        sfxcache_t *grown = capacity > INT_MAX ? NULL : realloc(sc, sizeof(*sc) + capacity * sizeof(short));
        if (!grown) { info->why = "out of memory"; free(sc); return S_AudioClose(f), NULL; }
        sc = grown;
        length += got = S_AudioRead(f, sc->data + length, (uint32_t)(capacity - length));
        sc->length = (int)length;
        if (length < capacity) break;
    }
    S_AudioClose(f);
    if (!sc->length) {
        if (!info->why) info->why = "the file holds no audio";
        return free(sc), NULL;
    }
    sfxcache_t *fitted = realloc(sc, sizeof(*sc) + (size_t)sc->length * sizeof(short));
    sc = fitted ? fitted : sc;
    sc->loopstart = -1;
    return sc;
}
