/*
 * s_sound.c — Sound system modelled after Quake 2's snd_dma/snd_mem.
 *
 * Named UISounds.slk kits and raw file paths are the two handle types.
 * Both carry a sfxcache_t* that is NULL until first use (lazy load).
 * The file's content picks the codec: RIFF/WAVE (PCM, float, IMA ADPCM or
 * MPEG Layer III frames, any channel count) resamples like Q2's ResampleSfx,
 * FLAC and Ogg Vorbis go to s_audiofile.c, anything else goes to minimp3;
 * all fill the S16, 44100 Hz, mono cache.
 */
#include "s_local.h"
#include "s_reverb.h"
#include <ctype.h>
#include <limits.h>
#include "common/audio_name.h"
#include "common/stb_slk.h"
#include "common/map_load_debug.h"
#ifdef __EMSCRIPTEN__
#include <emscripten/em_asm.h>
#include <stdatomic.h>
#endif

sState_t s;

#ifdef DEBUG_MAP_LOAD
static struct {
    uint32_t requests, unique_paths, new_handles, cache_hits, failed_reads, failed_loads;
    uint32_t wav_files, mp3_files, codec_files; /* codec: FLAC and Ogg Vorbis */
    uint64_t bytes_read;
    double lookup_ms, file_read_ms, wav_decode_ms, mp3_decode_ms, max_mp3_decode_ms, codec_decode_ms, load_ms;
    bool active;
} s_map_load_sound_stats;
/* S_LoadRegistered's threads add to the read and decode sums together; those sums are thread time, load_ms is wall. */
static SDL_SpinLock s_map_load_sound_lock;
#endif

#define S_LOAD_THREADS 8 // threads, the caller included; a campaign map decodes ~150 MP3 dialogue files at load

#ifdef __EMSCRIPTEN__
/* One producer owns the write index; the AudioWorklet owns the read index.
 * The indices and samples live in shared WebAssembly memory. */
#define WEB_AUDIO_FRAMES 16384u
#define WEB_AUDIO_CHUNK 512u
static int16_t web_audio_samples[WEB_AUDIO_FRAMES * 2];
static _Atomic int32_t web_audio_write, web_audio_read;
static SDL_mutex *web_audio_mutex;
static SDL_Thread *web_audio_thread;
static SDL_atomic_t web_audio_running;

static void S_Lock(void) { if (web_audio_mutex) SDL_LockMutex(web_audio_mutex); }
static void S_Unlock(void) { if (web_audio_mutex) SDL_UnlockMutex(web_audio_mutex); }
#else
static void S_Lock(void) { SDL_LockAudioDevice(s.device); }
static void S_Unlock(void) { SDL_UnlockAudioDevice(s.device); }
#endif


/* Main thread reserves room for every active channel's remaining notifications.
 * The audio callback only appends; it never allocates or calls game/network code. */
static soundEvent_t *sound_events;
static size_t sound_event_read, sound_event_count, sound_event_capacity;
static void S_EndChannel(int ch);

static void S_ReserveSoundEvents(void) {
    S_Lock();
    if (sound_event_read) {
        memmove(sound_events, sound_events + sound_event_read,
                (sound_event_count - sound_event_read) * sizeof(*sound_events));
        sound_event_count -= sound_event_read; sound_event_read = 0;
    }
    size_t need = sound_event_count + 2 * S_MAX_CHANNELS + S_MAX_LATER + 3;
    if (need > sound_event_capacity) {
        size_t capacity = MAX(need, sound_event_capacity * 2);
        void *events = realloc(sound_events, capacity * sizeof(*sound_events));
        if (!events) { fprintf(stderr, "S_ReserveSoundEvents: out of memory\n"); abort(); }
        sound_events = events; sound_event_capacity = capacity;
    }
    S_Unlock();
}

static void S_SoundEvent(soundPolicy_t const *policy, uint32_t event) {
    if (!policy || !policy->request) return;
    if (sound_event_count == sound_event_capacity) {
        fprintf(stderr, "S_SoundEvent: missing notification reservation\n"); abort();
    }
    sound_events[sound_event_count++] = (soundEvent_t){policy->user, policy->request, event};
}

/* Under the mixer's lock: a sound that waited for its file is not to be heard. */
static void S_Refuse(sLater_t const *later) {
    if (later->has_policy) S_SoundEvent(&later->policy, SOUND_REJECTED);
}

bool S_PollSoundEvent(soundEvent_t *event) {
    S_Lock();
    bool found = sound_event_read < sound_event_count;
    if (found) *event = sound_events[sound_event_read++];
    if (sound_event_read == sound_event_count) sound_event_read = sound_event_count = 0;
    S_Unlock();
    return found;
}

void S_ClearSoundEvents(void) {
    S_Lock();
    sound_event_read = sound_event_count = 0;
    S_Unlock();
}

/* =========================================================================
 * Audio files: the codec comes from the content, never the extension
 * ========================================================================= */

/* WAVE fmt tags S_LoadWav decodes, with mmreg.h's values (its WAVE_FORMAT_* names collide on Windows builds);
 * any other tag is reported with the file. */
typedef enum {
    WAV_PCM = 0x0001,           /* integer PCM, unsigned 8-bit or signed 16-, 24- or 32-bit */
    WAV_IEEE_FLOAT = 0x0003,    /* 32-bit float PCM in [-1, 1] */
    WAV_IMA_ADPCM = 0x0011,     /* 4-bit IMA (DVI) ADPCM blocks */
    WAV_MPEG_LAYER3 = 0x0055,   /* MPEG Layer III frames, what ACM's MP3 codec writes into a RIFF file */
    WAV_EXTENSIBLE = 0xFFFE,    /* the real tag is the first two bytes of the SubFormat GUID */
} wavFormat_t;

static uint32_t const wav_tag_riff = MAKEFOURCC('R', 'I', 'F', 'F');
static uint32_t const wav_tag_wave = MAKEFOURCC('W', 'A', 'V', 'E');
static uint32_t const wav_tag_fmt = MAKEFOURCC('f', 'm', 't', ' ');
static uint32_t const wav_tag_fact = MAKEFOURCC('f', 'a', 'c', 't');
static uint32_t const wav_tag_cue = MAKEFOURCC('c', 'u', 'e', ' ');
static uint32_t const wav_tag_data = MAKEFOURCC('d', 'a', 't', 'a');

/* IMA ADPCM step sizes, and the step-index change for each nibble magnitude (IMA/DVI ADPCM recommendation). */
static int16_t const ima_steps[89] = {
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97,
    107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796,
    876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871,
    5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623,
    27086, 29794, 32767
};
static int8_t const ima_index[8] = { -1, -1, -1, -1, 2, 4, 6, 8 };

/* One RIFF/WAVE file as S_ParseWav found it; lives for one S_LoadWav call. */
typedef struct {
    uint8_t const *data;    /* data chunk payload */
    uint32_t size;          /* payload bytes, clamped to what the file holds */
    uint32_t rate;          /* frames per second */
    uint32_t frames;        /* fact chunk frame count, 0 when absent */
    int loopstart;          /* first cue point's sample offset, -1 for none */
    uint16_t format, channels, bits, align;
} wavinfo_t;

static uint16_t S_LE16(uint8_t const *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t S_LE32(uint8_t const *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

/* Walk the RIFF chunks once with every read bounded by the file. A data chunk that claims more bytes than the file
 * holds keeps the bytes that are there instead of reading past the buffer. */
static wavinfo_t S_ParseWav(uint8_t const *file, uint32_t size) {
    wavinfo_t w = { .loopstart = -1 };

    for (uint32_t ofs = 12; ofs + 8 <= size; ) {
        uint8_t const *p = file + ofs + 8;
        uint32_t tag = S_LE32(file + ofs), len = MIN(S_LE32(file + ofs + 4), size - ofs - 8);

        if (tag == wav_tag_fmt && len >= 16) {
            w.format = len >= 40 && S_LE16(p) == WAV_EXTENSIBLE ? S_LE16(p + 24) : S_LE16(p);
            w.channels = S_LE16(p + 2), w.rate = S_LE32(p + 4), w.align = S_LE16(p + 12), w.bits = S_LE16(p + 14);
        } else if (tag == wav_tag_fact && len >= 4) {
            w.frames = S_LE32(p);
        } else if (tag == wav_tag_cue && len >= 28) {
            w.loopstart = (int)S_LE32(p + 24); /* dwSampleOffset of the first cue point, as Q2's GetWavinfo */
        } else if (tag == wav_tag_data && !w.data) {
            w.data = p, w.size = len;
        }
        ofs += 8 + len + (len & 1);
    }
    return w;
}

/* Why S_LoadWav cannot decode w, or NULL when it can. */
static cstring_t S_WavUnsupported(wavinfo_t const *w) {
    bool pcm = w->format == WAV_PCM && (w->bits == 8 || w->bits == 16 || w->bits == 24 || w->bits == 32);
    bool ieee = w->format == WAV_IEEE_FLOAT && w->bits == 32;

    if (!w->channels || !w->rate) return "missing or empty fmt chunk";
    if (!w->data) return "missing data chunk";
    if (pcm || ieee) return w->align >= w->channels * (w->bits / 8) ? NULL : "block align smaller than one frame";
    if (w->format == WAV_IMA_ADPCM) return w->align > 4 * w->channels ? NULL : "IMA ADPCM block too small";
    return w->format == WAV_MPEG_LAYER3 ? NULL : "unsupported WAV format";
}

/* One PCM or float sample as S16: unsigned 8-bit is centred, wider integers keep their top 16 bits. */
static int S_WavSample(wavinfo_t const *w, uint8_t const *p) {
    union { uint32_t u; float f; } v;

    if (w->format != WAV_IEEE_FLOAT)
        return w->bits == 8 ? ((int)p[0] - 128) * 256 : (int16_t)S_LE16(p + w->bits / 8 - 2);
    v.u = S_LE32(p);
    return v.f >= 1.0f ? 32767 : v.f > -1.0f ? (int)(v.f * 32767.0f) : -32767;
}

/* Resample a PCM or float WAV to the 44.1-kHz mono cache, averaging each frame's channels (Q2's ResampleSfx).
 * The source position is 64-bit: a 24.8 int overflowed after about three minutes of output. */
static sfxcache_t *S_ResampleWav(wavinfo_t const *w) {
    float stepscale = (float)w->rate / 44100.0f;
    double frames = (double)(w->size / w->align) / stepscale;
    int outcount = frames >= 1.0 && frames < INT_MAX / 2 ? (int)frames : 0;
    uint64_t fracstep = (uint64_t)(stepscale * 256.0f), samplefrac = 0;
    sfxcache_t *sc = outcount ? malloc(sizeof(*sc) + (outcount - 1) * sizeof(short)) : NULL;

    if (!sc) return NULL;
    sc->length = outcount;
    sc->loopstart = w->loopstart != -1 ? (int)((float)w->loopstart / stepscale) : -1;
    for (int i = 0; i < outcount; i++, samplefrac += fracstep) {
        uint8_t const *frame = w->data + (samplefrac >> 8) * w->align;
        int64_t sample = 0;
        FOR_LOOP(c, w->channels) sample += S_WavSample(w, frame + c * (w->bits / 8));
        sc->data[i] = (short)(sample / w->channels);
    }
    return sc;
}

/* Decode IMA ADPCM into a mono PCM16 buffer and point w at it. Each block opens with a header per channel (first
 * sample, step index), then 4-byte groups of eight nibbles per channel, low nibble first; the fact chunk trims the
 * padding of the last block. Returns the buffer for the caller to free, NULL when out of memory. */
static uint8_t *S_DecodeImaAdpcm(wavinfo_t *w) {
    uint32_t ch = w->channels, head = 4 * ch, spb = (w->align - head) * 2 / ch + 1;
    uint32_t blocks = w->size / w->align + (w->size % w->align >= head), frames = blocks * spb;
    int64_t *acc = calloc(spb, sizeof(*acc));
    uint8_t *out;

    frames = w->frames ? MIN(frames, w->frames) : frames;
    if (!acc || !frames || !(out = malloc(frames * 2))) { free(acc); return NULL; }
    for (uint32_t b = 0; b * spb < frames; b++) {
        uint8_t const *blk = w->data + b * w->align;
        uint32_t len = MIN(w->align, w->size - b * w->align), n = MIN(spb, frames - b * spb);

        memset(acc, 0, spb * sizeof(*acc));
        for (uint32_t c = 0; c < ch; c++) {
            int pred = (int16_t)S_LE16(blk + 4 * c), index = MIN(blk[4 * c + 2], 88);
            acc[0] += pred;
            for (uint32_t k = 1; k < n; k++) {
                uint32_t j = k - 1, at = head * (1 + j / 8) + 4 * c + j % 8 / 2;
                if (at >= len) break;
                int nibble = blk[at] >> (j % 2 * 4) & 15, step = ima_steps[index];
                int diff = (step >> 3) + (nibble & 4 ? step : 0) + (nibble & 2 ? step >> 1 : 0)
                         + (nibble & 1 ? step >> 2 : 0);
                pred = MAX(-32768, MIN(32767, nibble & 8 ? pred - diff : pred + diff));
                index = MAX(0, MIN(88, index + ima_index[nibble & 7]));
                acc[k] += pred;
            }
        }
        FOR_LOOP(k, n) {
            int v = (int)(acc[k] / ch);
            out[2 * (b * spb + k)] = v & 255, out[2 * (b * spb + k) + 1] = (v >> 8) & 255;
        }
    }
    free(acc);
    *w = (wavinfo_t){ .data = out, .size = frames * 2, .rate = w->rate, .loopstart = w->loopstart,
                      .format = WAV_PCM, .channels = 1, .bits = 16, .align = 2 };
    return out;
}

/* Decode a RIFF/WAVE file whatever its extension: PCM and float at any width and channel count (downmixed), IMA
 * ADPCM, and MPEG Layer III frames in a RIFF wrapper, as Windows' ACM MP3 encoder writes them. */
static sfxcache_t *S_LoadWav(cstring_t path, uint8_t const *file, uint32_t size) {
    wavinfo_t w = S_ParseWav(file, size);
    cstring_t why = S_WavUnsupported(&w);
    sfxcache_t *sc = NULL;
    uint8_t *pcm = NULL;

    if (why)
        fprintf(stderr, "[sound] %s: %s (format 0x%04x, %u channels, %u bits)\n", path, why, w.format, w.channels, w.bits);
    else if (w.format == WAV_MPEG_LAYER3)
        sc = s_mp3_decode(w.data, w.size);
    else if (w.format != WAV_IMA_ADPCM || (pcm = S_DecodeImaAdpcm(&w)))
        sc = S_ResampleWav(&w);
    free(pcm);
    if (!why && !sc) fprintf(stderr, "[sound] %s: WAV format 0x%04x holds no decodable audio\n", path, w.format);
    return sc;
}

uint8_t *S_ReadAudioFile(cstring_t path, uint32_t *size) {
    uint8_t *data = FS_ReadFile(path, size);
    char other[512];
    for (uint32_t i = 0; !data && Audio_OtherName(path, i, other, sizeof(other)); i++) data = FS_ReadFile(other, size);
    return data;
}

/* A FLAC or Ogg Vorbis file, or what comes before its damage: a WAV whose data ends early plays as far too. */
static sfxcache_t *S_LoadCodec(cstring_t path, uint8_t const *file, uint32_t size) {
    audioInfo_t info;
    sfxcache_t *sc = S_DecodeCodec(file, size, &info);
    if (!sc || info.why)
        fprintf(stderr, "[sound] %s: %s%s\n", path, info.why ? info.why : "holds no audio", sc ? ", plays up to there" : "");
    return sc;
}

/* Decode one audio file into the one-shot cache. The codec comes from the content, never the name: map importers
 * keep whatever their encoder wrote, so MP3 frames arrive named .wav and RIFF/WAVE files named .mp3, and the
 * original audio backends read the header the same way. A RIFF/WAVE header selects S_LoadWav, a fLaC or OggS one
 * S_LoadCodec; anything else goes to minimp3, which finds the MPEG frame sync past ID3 tags and padding. S_LoadSfx
 * remembers a failure for the registration, so each failing file is reported once with its reason. */
sfxcache_t *S_ReadSound(cstring_t path) {
    uint32_t file_size = 0;
    sfxcache_t *sc;
    bool wav, codec;
#ifdef DEBUG_MAP_LOAD
    double phase_start = MAP_LOAD_NOW();
#endif
    uint8_t *file_data = S_ReadAudioFile(path, &file_size);
#ifdef DEBUG_MAP_LOAD
    SDL_AtomicLock(&s_map_load_sound_lock);
    if (s_map_load_sound_stats.active) {
        s_map_load_sound_stats.file_read_ms += MAP_LOAD_NOW() - phase_start;
        if (file_data) s_map_load_sound_stats.bytes_read += file_size;
        else s_map_load_sound_stats.failed_reads++;
    }
    SDL_AtomicUnlock(&s_map_load_sound_lock);
    phase_start = MAP_LOAD_NOW();
#endif
    if (!file_data || !file_size) {
        fprintf(stderr, "[sound] %s: failed to read audio file\n", path);
        FS_FreeFile(file_data);
        return NULL;
    }
    wav = file_size >= 12 && S_LE32(file_data) == wav_tag_riff && S_LE32(file_data + 8) == wav_tag_wave;
    codec = !wav && S_IsCodecFile(file_data, file_size);
    sc = wav ? S_LoadWav(path, file_data, file_size) : codec ? S_LoadCodec(path, file_data, file_size) : s_mp3_decode(file_data, file_size);
    if (!wav && !codec && !sc) fprintf(stderr, "[sound] %s: no RIFF/WAVE, FLAC or Ogg file, nor MPEG audio frames\n", path);
#ifdef DEBUG_MAP_LOAD
    SDL_AtomicLock(&s_map_load_sound_lock);
    if (s_map_load_sound_stats.active) {
        double const decode_ms = MAP_LOAD_NOW() - phase_start;
        if (wav) {
            s_map_load_sound_stats.wav_files++, s_map_load_sound_stats.wav_decode_ms += decode_ms;
        } else if (codec) {
            s_map_load_sound_stats.codec_files++, s_map_load_sound_stats.codec_decode_ms += decode_ms;
        } else {
            s_map_load_sound_stats.mp3_files++, s_map_load_sound_stats.mp3_decode_ms += decode_ms;
            s_map_load_sound_stats.max_mp3_decode_ms = MAX(s_map_load_sound_stats.max_mp3_decode_ms, decode_ms);
        }
    }
    SDL_AtomicUnlock(&s_map_load_sound_lock);
#endif
    FS_FreeFile(file_data);
    return sc;
}

/* =========================================================================
 * Name hash (for kit lookup by name)
 * ========================================================================= */

static uint32_t S_HashString(cstring_t str) {
    uint32_t hash = 5381;
    /* Fold case to match S_FindByName's strcasecmp; otherwise differently cased names miss their bucket. */
    for (; *str; str++) hash = ((hash << 5) + hash) + (unsigned char)tolower((unsigned char)*str);
    return hash & (S_HASH_BUCKETS - 1);
}

static sHashNode_t *S_FindByName(cstring_t name) {
    uint32_t bucket = S_HashString(name);
    for (sHashNode_t *n = s.hash_buckets[bucket]; n; n = n->next)
        if (n->kit_id && s.kits[n->kit_id].name && !strcasecmp(s.kits[n->kit_id].name, name))
            return n;
    return NULL;
}

static void S_InsertHash(uint32_t kit_id, cstring_t name) {
    if (!name || !*name) return;
    uint32_t bucket = S_HashString(name);
    sHashNode_t *n = &s.hash_pool[s.hash_pool_used++];
    n->kit_id = kit_id;
    n->next   = s.hash_buckets[bucket];
    s.hash_buckets[bucket] = n;
}

/* =========================================================================
 * Load cache — mirrors Q2's S_LoadSound
 * ========================================================================= */

/* Load (or return cached) PCM for a path-keyed sfx handle. */
static sfxcache_t *S_LoadSfx(sfx_t *sfx) {
    if (!sfx || !sfx->path[0]) return NULL;
    if (sfx->job) S_TakeRead(sfx, true);
    if (sfx->cache) return sfx->cache;
    if (sfx->load_attempted && sfx->load_attempt_sequence == s.registration_sequence) return NULL;
    sfx->load_attempted = true;
    sfx->load_attempt_sequence = s.registration_sequence;
    sfx->cache = S_ReadSound(sfx->path);
    return sfx->cache;
}

/* False while the thread of s_behind.c has the file; what was not asked for yet goes there. */
static bool S_IsRead(sfx_t *sfx) {
    if (sfx->job) return S_TakeRead(sfx, false);
    if (!s.reads_behind || s.registering || sfx->cache) return true;
    if (sfx->load_attempted && sfx->load_attempt_sequence == s.registration_sequence) return true;
    if (!S_ReadBehind(sfx)) return true;
    sfx->load_attempted = true;
    sfx->load_attempt_sequence = s.registration_sequence;
    return false;
}

/* Before the table is given to other threads, or the files change that the thread reads. */
static void S_FinishReading(void) {
    FOR_LOOP(i, ARRAY_COUNT(s.known_sfx)) if (s.known_sfx[i].job) S_TakeRead(&s.known_sfx[i], true);
}

void S_ReadsBehind(void) { s.reads_behind = s.initialized; }

static sfx_t *S_FindSfx(cstring_t path, bool create);

/* Choose a kit variant: SoundEntries freq weights when authored, otherwise uniform (UISounds FileNames). */
static cstring_t S_PickKitFile(sSoundKit_t const *k) {
    uint32_t count = 0, total = 0, pick;

    while (count < SENTRY_MAX_FILES && k->files[count] && *k->files[count]) total += k->freq[count++];
    if (!count) return NULL;
    if (!total) return k->files[(uint32_t)rand() % count];
    pick = (uint32_t)rand() % total;
    FOR_LOOP(i, count) {
        if (pick < k->freq[i]) return k->files[i];
        pick -= k->freq[i];
    }
    return k->files[count - 1];
}

/* One randomly chosen variant of a kit. */
static sfx_t *S_KitSfx(sSoundKit_t *k) {
    cstring_t file = k && k->id ? S_PickKitFile(k) : NULL;
    char path[512];
    sfx_t *sfx;

    if (!file) return NULL;
    if (k->directoryBase && *k->directoryBase && *k->directoryBase != '(')
        snprintf(path, sizeof(path), "%s\\%s", k->directoryBase, file);
    else
        snprintf(path, sizeof(path), "%s", file);
    if (!(sfx = S_FindSfx(path, true))) return NULL;
    sfx->registration_sequence = s.registration_sequence;
    return sfx;
}

/* Find or create a path-keyed sfx handle (mirrors Q2 S_FindName); the table doubles when full. */
static sfx_t *S_FindSfx(cstring_t path, bool create) {
    sfx_t *sfx;

    FOR_LOOP(i, ARRAY_COUNT(s.known_sfx))
        if (!strcasecmp(s.known_sfx[i].path, path))
            return &s.known_sfx[i];
    if (!create) return NULL;
    if (ARRAY_COUNT(s.known_sfx) == s.known_sfx_capacity) {
        uint32_t capacity = MAX(64, s.known_sfx_capacity * 2);
        if (!(sfx = realloc(s.known_sfx, capacity * sizeof(*sfx)))) {
            fprintf(stderr, "[sound] %s: out of memory for %u sound handles\n", path, capacity);
            return NULL;
        }
        s.known_sfx = sfx, s.known_sfx_capacity = capacity;
    }
    sfx = &s.known_sfx[ARRAY_COUNT(s.known_sfx)++];
    memset(sfx, 0, sizeof(*sfx));
    strncpy(sfx->path, path, sizeof(sfx->path) - 1);
    sfx->registration_sequence = s.registration_sequence;
    return sfx;
}

/* =========================================================================
 * UISounds.slk loader
 * ========================================================================= */

/* Warcraft III names its interface sounds in UI\SoundInfo\UISounds.slk. Registering
 * those rows as kits lets every menu use the same imported PlaySoundByName("GlueScreenClick") path. */
typedef struct {
    cstring_t name, FileNames, DirectoryBase;
    float Volume;
} sSlkSound_t;

static slkField_t const s_slk_sound_schema[] = {
    { "",              offsetof(sSlkSound_t, name),          STB_SLK_STR   },
    { "FileNames",     offsetof(sSlkSound_t, FileNames),     STB_SLK_STR   },
    { "DirectoryBase", offsetof(sSlkSound_t, DirectoryBase), STB_SLK_STR   },
    { "Volume",        offsetof(sSlkSound_t, Volume),        STB_SLK_FLOAT },
    { NULL },
};

static void S_LoadUISoundsSlk(void) {
    sSlkSound_t *rows = NULL;
    uint32_t count = Stb_SlkLoad("UI\\SoundInfo\\UISounds.slk", s_slk_sound_schema, (void **)&rows,
                                 sizeof(*rows));

    if (!count || !rows) return;
    s.slk_rows = rows;
    s.slk_row_count = count;
    FOR_LOOP(i, count) {
        sSlkSound_t *row = rows + i;
        uint32_t id = s.kit_count ? s.kit_count : 1;
        sSoundKit_t *k;
        string_t files = (string_t)row->FileNames, dir = (string_t)row->DirectoryBase;
        uint32_t nfiles = 0;

        if (!row->name || !*row->name || !files || !*files || id >= S_MAX_KITS) continue;
        /* S_KitSfx inserts its own separator between DirectoryBase and the file. */
        for (size_t len = dir ? strlen(dir) : 0; len && (dir[len - 1] == '\\' || dir[len - 1] == '/'); )
            dir[--len] = '\0';
        k = &s.kits[id];
        memset(k, 0, sizeof(*k));
        k->id = id;
        k->name = row->name;
        for (string_t file = files; file && nfiles < SENTRY_MAX_FILES; ) {
            string_t comma = strchr(file, ',');
            if (comma) *comma = '\0';
            if (*file) k->files[nfiles++] = file;
            file = comma ? comma + 1 : NULL;
        }
        k->directoryBase = dir;
        k->volume = MAX(0.0f, MIN(1.0f, row->Volume / 127.0f)); /* SLK Volume is 0..127 */
        k->registration_sequence = s.registration_sequence;
        s.kit_count = id + 1;
        S_InsertHash(id, k->name);
    }
}

void S_LoadSoundEntries(void) {
    S_LoadUISoundsSlk();
}

/* =========================================================================
 * Registration (mirrors Q2 S_BeginRegistration / S_EndRegistration)
 * ========================================================================= */

void S_BeginRegistration(void) {
    static int classic; /* fs_classic_art when the cached sounds were read: another reads other files */
    int const now = Cvar_Integer("fs_classic_art", 0);
    S_FinishReading();
    if (now != classic) FOR_LOOP(i, ARRAY_COUNT(s.known_sfx)) S_ForgetFile(s.known_sfx[i].path);
    classic = now;
    s.registration_sequence++;
    s.registering = true;
#ifdef DEBUG_MAP_LOAD
    memset(&s_map_load_sound_stats, 0, sizeof(s_map_load_sound_stats));
    s_map_load_sound_stats.active = true;
#endif
}

/* Each thread takes the next sfx of the table and loads it if this registration named it. */
static int S_LoadRegisteredWorker(void *next) {
    for (int i; (i = SDL_AtomicAdd(next, 1)) < (int)ARRAY_COUNT(s.known_sfx);)
        if (s.known_sfx[i].registration_sequence == s.registration_sequence) S_LoadSfx(&s.known_sfx[i]);
    return 0;
}

/* Load what this registration named on several threads: only reading compressed bytes is archive-locked, so
 * unpacking MPQ sectors, MP3 dialogue, IMA ADPCM and resampling run side by side. One at a time, OrcX01's 427 files
 * took 1.6-2.4 s of the campaign's load. Nothing else touches the table meanwhile: the caller waits here, the mixer
 * reads only channels' caches, and the editor, whose FS overlay is single-threaded, never registers. The caller loads
 * too, so a platform without threads loads everything as before. */
static void S_LoadRegistered(void) {
    S_FinishReading();
    SDL_atomic_t next = { 0 };
    SDL_Thread *threads[S_LOAD_THREADS - 1];
    int const want = MIN(S_LOAD_THREADS, MAX(1, SDL_GetCPUCount())) - 1;
    int started = 0;
#ifdef DEBUG_MAP_LOAD
    double const load_start = MAP_LOAD_NOW();
#endif
    while (started < want && (threads[started] = SDL_CreateThread(S_LoadRegisteredWorker, "sound-load", &next)))
        started++;
    S_LoadRegisteredWorker(&next);
    FOR_LOOP(i, started) SDL_WaitThread(threads[i], NULL);
#ifdef DEBUG_MAP_LOAD
    s_map_load_sound_stats.load_ms += MAP_LOAD_NOW() - load_start;
    FOR_LOOP(i, ARRAY_COUNT(s.known_sfx)) s_map_load_sound_stats.failed_loads +=
        s.known_sfx[i].registration_sequence == s.registration_sequence && !s.known_sfx[i].cache;
#endif
}

void S_EndRegistration(void) {
    if (s.registering) S_LoadRegistered();
    s.registering = false;
#ifdef DEBUG_MAP_LOAD
    if (s_map_load_sound_stats.active) {
        MAP_LOAD_LOG("phase=client-sound-detail requests=%u unique-paths=%u new-handles=%u cache-hits=%u failed-reads=%u failed-loads=%u wav=%u mp3=%u bytes=%llu lookup-ms=%.3f read-ms=%.3f wav-decode-ms=%.3f mp3-decode-ms=%.3f max-mp3-decode-ms=%.3f codec=%u codec-decode-ms=%.3f load-ms=%.3f\n",
                         s_map_load_sound_stats.requests, s_map_load_sound_stats.unique_paths,
                         s_map_load_sound_stats.new_handles, s_map_load_sound_stats.cache_hits,
                         s_map_load_sound_stats.failed_reads, s_map_load_sound_stats.failed_loads,
                         s_map_load_sound_stats.wav_files, s_map_load_sound_stats.mp3_files,
                         (unsigned long long)s_map_load_sound_stats.bytes_read,
                         s_map_load_sound_stats.lookup_ms, s_map_load_sound_stats.file_read_ms,
                         s_map_load_sound_stats.wav_decode_ms,
                         s_map_load_sound_stats.mp3_decode_ms, s_map_load_sound_stats.max_mp3_decode_ms,
                         s_map_load_sound_stats.codec_files, s_map_load_sound_stats.codec_decode_ms,
                         s_map_load_sound_stats.load_ms);
        s_map_load_sound_stats.active = false;
    }
#endif
    /* Free path-keyed sfx not used in this registration sequence and compact the table */
    uint32_t dst = 0;
    FOR_LOOP(i, ARRAY_COUNT(s.known_sfx)) {
        if (s.known_sfx[i].registration_sequence == s.registration_sequence)
            s.known_sfx[dst++] = s.known_sfx[i];
        else
            free(s.known_sfx[i].cache);
    }
    ARRAY_COUNT(s.known_sfx) = dst;

}

/* =========================================================================
 * Stop all sounds (mirrors Q2 S_StopAllSounds)
 * ========================================================================= */

void S_StopAllSounds(void) {
    if (!s.initialized) return;
    S_FinishReading();
    S_Lock();
    FOR_LOOP(i, s.num_later) S_Refuse(s.later + i);
    s.num_later = 0;
    FOR_LOOP(ch, S_MAX_CHANNELS) S_EndChannel(ch);
    memset(s.channels, 0, sizeof(s.channels));
    S_ReverbSet(NULL); /* no tail into the next screen */
    memset(s.user_cooldown, 0, sizeof(s.user_cooldown));
    S_Unlock();
}

/* =========================================================================
 * Spatialization
 * =========================================================================
 * Full volume within S_FULL_DIST world units; linear falloff to silence at
 * S_CUTOFF_DIST.  Stereo pan from dot-product of source direction vs the
 * listener's right vector (mirrors Quake 2 S_SpatializeOrigin). */

#define S_FULL_DIST   400.0f
#define S_CUTOFF_DIST 3000.0f
#define S_AMBIENT_PAN_DISTANCE 4800.0f // world units to full pan from measured lateral loop balance

/* Use the spatializer's cutoff for loop admission. An everywhere loop has no origin. */
static bool S_LoopInRange(vec2_t const *origin) {
    if (!origin) return true;
    float const dx = origin->x - s.listener.origin.x;
    float const dy = origin->y - s.listener.origin.y;
    return dx * dx + dy * dy < S_CUTOFF_DIST * S_CUTOFF_DIST;
}

static void S_SpatializeChannel(int ch) {
    if (!s.channels[ch].is_positional) {
        s.channels[ch].leftvol = s.channels[ch].rightvol = s.channels[ch].master_vol;
        return;
    }
    float dx   = s.channels[ch].origin.x - s.listener.origin.x;
    float dy   = s.channels[ch].origin.y - s.listener.origin.y;
    float dist = sqrtf(dx * dx + dy * dy);

    if (s.channels[ch].attenuation != 0.0f && dist >= S_CUTOFF_DIST) {
        s.channels[ch].leftvol = s.channels[ch].rightvol = 0.0f;
        return;
    }
    float att = (dist <= S_FULL_DIST)
        ? 1.0f
        : (S_CUTOFF_DIST - dist) / (S_CUTOFF_DIST - S_FULL_DIST);

    if (s.channels[ch].attenuation == 0.0f) att = 1.0f;
    else if (s.channels[ch].attenuation > 1.0f) att = powf(att, s.channels[ch].attenuation);
    /* Normalizing by distance hard-panned even a nearby ambient loop. Its measured balance
     * follows lateral displacement, with both channels audible throughout the falloff. */
    float dot = 0.0f;
    if (s.channels[ch].looping && s.channels[ch].bus == S_BUS_AMBIENT)
        dot = (dx * s.listener.right.x + dy * s.listener.right.y) / S_AMBIENT_PAN_DISTANCE;
    else if (dist > 1.0f)
        dot = (dx / dist) * s.listener.right.x + (dy / dist) * s.listener.right.y;
    if (s.mix.centred) dot = 0.0f;

    s.channels[ch].leftvol  = s.channels[ch].master_vol * att * (0.5f * (1.0f - dot));
    s.channels[ch].rightvol = s.channels[ch].master_vol * att * (0.5f * (1.0f + dot));
}

/* =========================================================================
 * SDL audio mixer callback — stereo interleaved S16
 * ========================================================================= */

/* Device completion and admission preemption share the same lifetime path. */
static void S_EndChannel(int ch) {
    soundPolicy_t const *p = &s.channels[ch].policy;
    if (s.channels[ch].active && p->cooldown_ms && p->user < MAX_GAME_ENTITIES) {
        s.user_cooldown[p->user].end = SDL_GetTicks() + p->cooldown_ms;
        s.user_cooldown[p->user].active = true;
    }
    if (s.channels[ch].active) S_SoundEvent(p, SOUND_ENDED);
    s.channels[ch].active = false;
}

/* Audio Mode's compressor per soundRange_t: above `thresh` dB of full scale the level rises 1/`ratio` as fast, then
 * `makeup` dB lifts the whole mix back. Wide passes the mix through. Night is for low listening levels: a -40 dB
 * whisper comes up about 12 dB and a -6 dB blast goes down about 7, so the two end up within about 15 dB. */
static struct { float thresh, ratio, makeup; } const s_ranges[S_RANGE_COUNT] = {
    [S_RANGE_WIDE] = { 0, 1, 0 },
    [S_RANGE_NORMAL] = { -20, 2, 4 },
    [S_RANGE_NIGHT] = { -32, 4, 12 },
};

#define S_RANGE_ATTACK 0.005f // seconds; the level follower's rise time, fast enough to catch an impact's first hit
#define S_RANGE_RELEASE 0.15f // seconds; its fall time, slow enough that the gain does not pump within a sound
#define S_KNEE 0.8f // share of full scale where the limiter starts to bend sums; below it the mix is untouched

/* The limiter: a sum past S_KNEE bends smoothly toward full scale instead of clipping flat, so three loud sounds
 * still play louder than two. */
static float S_Limit(float x) {
    float const mag = fabsf(x);
    return mag <= S_KNEE ? x : copysignf(S_KNEE + (1 - S_KNEE) * tanhf((mag - S_KNEE) / (1 - S_KNEE)), x);
}

/* Mono, Audio Mode, the master's ramp from the last block's gain, and the limiter, onto the device's samples. The
 * accumulator holds the sum of every stream and channel in sample units. */
static void S_FinishMix(float *acc, Sint16 *out, int frames) {
    float const att = expf(-1.0f / (S_RANGE_ATTACK * 44100)), rel = expf(-1.0f / (S_RANGE_RELEASE * 44100));
    float const start = s.gain;
    soundRange_t const range = s.mix.range;
    for (int i = 0; i < frames; i++) {
        float l = acc[i * 2] / 32768.0f, r = acc[i * 2 + 1] / 32768.0f;
        float const gain = start + (s.mix.master - start) * (float)(i + 1) / (float)frames;
        if (s.mix.mono) l = r = 0.5f * (l + r);
        if (range != S_RANGE_WIDE) {
            float const peak = MAX(fabsf(l), fabsf(r)), k = peak > s.envelope ? att : rel;
            float const level = 20 * log10f(MAX(s.envelope = k * s.envelope + (1 - k) * peak, 1e-6f));
            float const over = MAX(0, level - s_ranges[range].thresh);
            float const comp = powf(10, (s_ranges[range].makeup - over * (1 - 1 / s_ranges[range].ratio)) / 20);
            l *= comp, r *= comp;
        }
        out[i * 2] = (Sint16)lrintf(S_Limit(l * gain) * 32767);
        out[i * 2 + 1] = (Sint16)lrintf(S_Limit(r * gain) * 32767);
    }
    s.gain = s.mix.master;
}

static float S_PlaybackSample(sfxcache_t const *sc, double pos, int loop_start) {
    int const index = (int)pos;
    float const fraction = (float)(pos - index);
    if (fraction == 0) return sc->data[index];
    int const next = index + 1 < sc->length ? index + 1 : loop_start;
    float const right = next < 0 ? sc->data[index] : sc->data[next];
    return sc->data[index] + (right - sc->data[index]) * fraction;
}

static float S_PlaybackFadeGain(int ch) {
    if (!s.channels[ch].fade.count) return 1.0f;
    float const gain = s.channels[ch].fade.gain[s.channels[ch].fade.step] / 255.0f;
    if (!--s.channels[ch].fade.frames_left) {
        s.channels[ch].fade.frames_left = s.channels[ch].fade.step_frames;
        if (++s.channels[ch].fade.step == s.channels[ch].fade.count) S_EndChannel(ch);
    }
    return gain;
}

/* One block of at most S_MIX_BLOCK frames: streams and channels summed in floats, each channel scaled by its bus,
 * then finished as a whole (S_FinishMix). */
static void S_MixBlock(Sint16 *out, int frames) {
    static float acc[S_MIX_BLOCK * 2], send[S_MIX_BLOCK]; /* send: what the sounds in the world give the reverb */
    memset(acc, 0, sizeof(float) * 2 * frames);
    memset(send, 0, sizeof(float) * frames);

    FOR_LOOP(stream_id, S_STREAM_COUNT) {
        sStreamState_t *stream_state = &s.streams[stream_id];
        if (!stream_state->active || stream_state->paused || !stream_state->data) continue;
        uint32_t take = MIN((uint32_t)frames, stream_state->count);
        for (uint32_t i = 0; i < take; i++) {
            uint32_t frame = stream_state->read_pos;
            acc[i * 2] += stream_state->data[frame * 2] * stream_state->volume;
            acc[i * 2 + 1] += stream_state->data[frame * 2 + 1] * stream_state->volume;
            stream_state->read_pos = (stream_state->read_pos + 1) % stream_state->capacity;
        }
        stream_state->count -= take;
        stream_state->played_frames += take;
    }

    for (int ch = 0; ch < S_MAX_CHANNELS; ch++) {
        if (!s.channels[ch].active || !s.channels[ch].sc) continue;
        S_SpatializeChannel(ch);
        sfxcache_t *sc   = s.channels[ch].sc;
        soundPolicy_t const *policy = &s.channels[ch].policy;
        float gain = s.mix.bus[s.channels[ch].bus];
        /* Apply each block so an active sound follows script changes without restarting. */
        if (policy->max_total && policy->group < S_GAIN_GROUPS)
            gain *= (255 - s.mix.group_loss[policy->group]) / 255.0f;
        float const lvol = s.channels[ch].leftvol * gain;
        float const rvol = s.channels[ch].rightvol * gain;
        float const echo = s.channels[ch].is_positional ? (lvol + rvol) * 0.5f : 0.0f;
        double      pos  = s.channels[ch].pos;
        float const rate = s.channels[ch].playback.rate > 0 ? s.channels[ch].playback.rate : 1.0f;
        bool const repeat = s.channels[ch].looping || (s.channels[ch].playback.flags & SOUND_PLAYBACK_LOOP);
        int const loop_start = repeat ? (sc->loopstart >= 0 && sc->loopstart < sc->length ? sc->loopstart : 0) : -1;
        int         skip = MIN(frames, s.channels[ch].delay);
        s.channels[ch].delay -= skip;
        if (skip == frames) continue;
        if (!s.channels[ch].notified_start) {
            S_SoundEvent(&s.channels[ch].policy, SOUND_STARTED);
            s.channels[ch].notified_start = true;
        }

        for (int i = skip; i < frames && s.channels[ch].active; i++) {
            if (pos >= sc->length) {
                if (repeat && sc->length > 0) {
                    pos = loop_start + fmod(pos - sc->length, sc->length - loop_start);
                } else {
                    S_EndChannel(ch);
                    break;
                }
            }
            float const samp = S_PlaybackSample(sc, pos, loop_start) * S_PlaybackFadeGain(ch);
            pos += rate;
            acc[i * 2] += samp * lvol, acc[i * 2 + 1] += samp * rvol, send[i] += samp * echo;
        }
        s.channels[ch].pos = pos;
        if (!repeat && pos >= sc->length) S_EndChannel(ch);
    }
    S_ReverbMix(send, acc, frames);
    S_FinishMix(acc, out, frames);
}

static void SDLCALL S_MixAudio(void *userdata, Uint8 *stream, int len) {
    Sint16 *out = (Sint16 *)stream;
    (void)userdata;
    for (int frames = len / (int)(2 * sizeof(Sint16)), n; frames > 0; frames -= n, out += 2 * n)
        S_MixBlock(out, n = MIN(frames, S_MIX_BLOCK));
}

#ifdef BZ_TESTS
void S_TestMix(int16_t *out, uint32_t frames) { S_MixAudio(NULL, (Uint8 *)out, frames * 2 * sizeof(int16_t)); }
#endif

#ifdef __EMSCRIPTEN__
static int S_WebAudioProduce(void *arg) {
    (void)arg;
    int16_t mixed[WEB_AUDIO_CHUNK * 2];
    while (SDL_AtomicGet(&web_audio_running)) {
        int32_t read = atomic_load_explicit(&web_audio_read, memory_order_acquire);
        int32_t write = atomic_load_explicit(&web_audio_write, memory_order_relaxed);
        uint32_t queued = (uint32_t)(write - read);
        if (queued > WEB_AUDIO_FRAMES - WEB_AUDIO_CHUNK || queued >= 4096) {
            SDL_Delay(5);
            continue;
        }
        S_Lock();
        S_MixAudio(NULL, (Uint8 *)mixed, sizeof(mixed));
        S_Unlock();
        for (uint32_t i = 0; i < WEB_AUDIO_CHUNK; ++i) {
            uint32_t dst = ((uint32_t)write + i) & (WEB_AUDIO_FRAMES - 1);
            web_audio_samples[dst * 2] = mixed[i * 2];
            web_audio_samples[dst * 2 + 1] = mixed[i * 2 + 1];
        }
        atomic_store_explicit(&web_audio_write, write + WEB_AUDIO_CHUNK,
                              memory_order_release);
        SDL_Delay(2);
    }
    return 0;
}
#endif

/* =========================================================================
 * Init / Shutdown
 * ========================================================================= */

#ifndef __EMSCRIPTEN__
/* Open and start the output: 44.1 kHz stereo S16 in S_MIX_BLOCK-frame callbacks, SDL converting for a device that
 * wants another format. NULL is the system's default device. */
static SDL_AudioDeviceID S_OpenDevice(cstring_t name) {
    SDL_AudioSpec have, want = { .freq = 44100, .format = AUDIO_S16SYS, .channels = 2, .samples = S_MIX_BLOCK,
                                 .callback = S_MixAudio };
    SDL_AudioDeviceID const device = SDL_OpenAudioDevice(name, 0, &want, &have, 0);
    if (device) SDL_PauseAudioDevice(device, 0);
    return device;
}
#endif

/* A hidden run (vid_hidden 1: scripted shots, the parity harness, an agent's probe) opens no audio device, as Quake
 * 2's s_initsound 0 does, so it never plays on the desktop's speakers; every sound path already copes with a machine
 * that has no device, and the game hears "rejected" for a sound that asked for a receipt. s_hidden 1 has it all the
 * same, for a picture of somebody speaking; tools/nx/shot.sh gives it to SDL's driver that plays nothing. */
bool S_Init(void) {
    memset(&s, 0, sizeof(s));
    if (Cvar_Integer("vid_hidden", 0) && !Cvar_Integer("s_hidden", 0)) {
        fprintf(stderr, "[sound] off: a hidden run (vid_hidden 1) opens no audio device\n");
        return false;
    }
#ifdef __EMSCRIPTEN__
    web_audio_mutex = SDL_CreateMutex();
    if (!web_audio_mutex) return false;
    s.mix = S_MIX_DEFAULT, s.gain = 1;
    S_LoadSoundEntries();
    s.initialized = true;
    atomic_store(&web_audio_read, 0);
    atomic_store(&web_audio_write, 0);
    SDL_AtomicSet(&web_audio_running, 1);
    web_audio_thread = SDL_CreateThread(S_WebAudioProduce, "oww-audio", NULL);
    if (!web_audio_thread) {
        SDL_AtomicSet(&web_audio_running, 0);
        s.initialized = false;
        SDL_DestroyMutex(web_audio_mutex);
        web_audio_mutex = NULL;
        return false;
    }
    /* The browser main thread owns AudioContext, while the worklet reads the
     * shared WASM heap without invoking the game thread or SDL audio APIs. */
    MAIN_THREAD_ASYNC_EM_ASM({
        if (window.owwAudioAttach)
            window.owwAudioAttach(HEAPU8.buffer, $0, $1, $2, $3, $4);
    }, web_audio_samples, WEB_AUDIO_FRAMES, &web_audio_write,
       &web_audio_read, 44100);
    return true;
#else
    if (SDL_Init(SDL_INIT_AUDIO) != 0) {
        fprintf(stderr, "[sound] SDL_Init: %s\n", SDL_GetError());
        return false;
    }
    s.device = S_OpenDevice(NULL);
    if (s.device == 0) {
        fprintf(stderr, "[sound] SDL_OpenAudioDevice: %s\n", SDL_GetError());
        return false;
    }
    s.mix = S_MIX_DEFAULT, s.gain = 1;
    S_LoadSoundEntries();
    s.initialized = true;
    return true;
#endif
}

void S_Shutdown(void) {
    if (!s.initialized) return;
    S_StopAllSounds();
#ifdef __EMSCRIPTEN__
    SDL_AtomicSet(&web_audio_running, 0);
    if (web_audio_thread) SDL_WaitThread(web_audio_thread, NULL);
    web_audio_thread = NULL;
    MAIN_THREAD_ASYNC_EM_ASM({
        if (window.owwAudioDetach) window.owwAudioDetach();
    });
#else
    SDL_CloseAudioDevice(s.device);
#endif
    S_StopReading();
    FOR_LOOP(i, ARRAY_COUNT(s.known_sfx)) free(s.known_sfx[i].cache);
    free(s.known_sfx);
    FS_SLKFreeRows(s_slk_sound_schema, s.slk_rows, s.slk_row_count, sizeof(sSlkSound_t));
    FOR_LOOP(stream_id, S_STREAM_COUNT) free(s.streams[stream_id].data);
    memset(&s, 0, sizeof(s));
#ifdef __EMSCRIPTEN__
    SDL_DestroyMutex(web_audio_mutex);
    web_audio_mutex = NULL;
#endif
}

/* =========================================================================
 * Playback helpers
 * ========================================================================= */

/* Called under the device lock. List heads are the lowest-priority instances;
 * equal priorities insert at the head (newest first). Retail 1.27.1 admission: 6f0af5e0.
 * The policy's limits are between one-shots. Snapshot loops fill whatever slots are left, so they count toward none of
 * them and give one up when no slot is free. They were counted as voices at priority zero: 24 ambient loops refused
 * every campaign line, unit reply and combat sound near them (#2913). */
static int S_AdmitSound(sfxcache_t *sc, soundPolicy_t const *p) {
    int free_slot = -1, loop_slot = -1, count = 0, group_count = 0, duplicates = 0;
    int head = -1, oldest = -1, group_head = -1, group_oldest = -1, duplicate = -1;
    FOR_LOOP(i, S_MAX_CHANNELS) {
        if (!s.channels[i].active) { if (free_slot < 0) free_slot = i; continue; }
        if (s.channels[i].looping) { if (loop_slot < 0) loop_slot = i; continue; }
        count++;
        if (head < 0 || s.channels[i].priority < s.channels[head].priority ||
            (s.channels[i].priority == s.channels[head].priority &&
             (s.channels[i].policy.group < s.channels[head].policy.group ||
              (s.channels[i].policy.group == s.channels[head].policy.group && s.channels[i].serial > s.channels[head].serial)))) head = i;
        if (oldest < 0 || s.channels[i].serial < s.channels[oldest].serial) oldest = i;
        if (s.channels[i].sc == sc) {
            duplicates++;
            if (duplicate < 0 || s.channels[i].serial < s.channels[duplicate].serial) duplicate = i;
        }
        if (s.channels[i].policy.max_total && s.channels[i].policy.group == p->group) {
            group_count++;
            if (group_head < 0 || s.channels[i].priority < s.channels[group_head].priority ||
                (s.channels[i].priority == s.channels[group_head].priority && s.channels[i].serial > s.channels[group_head].serial)) group_head = i;
            if (s.channels[i].priority <= p->priority &&
                (group_oldest < 0 || s.channels[i].started < s.channels[group_oldest].started ||
                 (s.channels[i].started == s.channels[group_oldest].started &&
                  (s.channels[i].priority < s.channels[group_oldest].priority ||
                   (s.channels[i].priority == s.channels[group_oldest].priority && s.channels[i].serial > s.channels[group_oldest].serial))))) group_oldest = i;
        }
    }
    /* Duplicate identity preemption happens before capacity checks and stops
     * every matching instance, without a priority comparison. Zero is also an ID. */
    if (p->flags & SOUND_NO_DUPLICATE_USERS) {
        int user_slot = -1;
        FOR_LOOP(i, S_MAX_CHANNELS) if (s.channels[i].active && s.channels[i].policy.max_total &&
            !(s.channels[i].policy.flags & SOUND_IGNORE_USER) && s.channels[i].policy.user == p->user) {
            if (!(p->flags & SOUND_USER_PREEMPT)) return -1;
            if (user_slot < 0) user_slot = i;
        }
        if (user_slot >= 0) {
            FOR_LOOP(i, S_MAX_CHANNELS) if (s.channels[i].active && s.channels[i].policy.max_total &&
            !(s.channels[i].policy.flags & SOUND_IGNORE_USER) && s.channels[i].policy.user == p->user)
                S_EndChannel(i);
            return user_slot;
        }
    }
    if (duplicate >= 0 && (p->flags & SOUND_NO_DUPLICATES))
        return (p->flags & SOUND_DUPLICATE_PREEMPT) && s.channels[duplicate].priority < p->priority ? duplicate : -1;
    if (count >= p->max_total) {
        if (p->flags & SOUND_LIST_OLDEST) return oldest;
        return (p->flags & SOUND_LIST_PREEMPT) && head >= 0 && s.channels[head].priority <= p->priority ? head : -1;
    }
    if (group_count >= p->max_channel) {
        if ((p->flags & SOUND_CHANNEL_OLDEST) && group_oldest >= 0) return group_oldest;
        return (p->flags & SOUND_CHANNEL_PREEMPT) && group_head >= 0 && s.channels[group_head].priority < p->priority ? group_head : -1;
    }
    if (p->max_duplicates && duplicates >= p->max_duplicates)
        return p->flags & SOUND_CHANNEL_OLDEST ? duplicate : -1;
    return free_slot >= 0 ? free_slot : loop_slot;
}

static bool S_StartSound(sfxcache_t *sc, float volume, vec2_t const *origin, bool is_positional, int channel,
                         float attenuation, float timeofs, soundPolicy_t const *policy, soundBus_t bus,
                         soundPlayback_t const *playback) {
    int selected = -1, loop_slot = -1;
    unsigned priority = policy ? policy->priority : SOUND_PRIORITY(channel);
    if (!sc) return false;
    S_Lock();
    if (policy && policy->cooldown_ms && s.user_cooldown[policy->user].active &&
        (int32_t)(s.user_cooldown[policy->user].end - SDL_GetTicks()) > 0) {
        S_Unlock();
        return false;
    }
    if (policy) selected = S_AdmitSound(sc, policy);
    else for (int ch = 0; ch < S_MAX_CHANNELS; ch++) {
        if (!s.channels[ch].active) { selected = ch; break; }
        if (s.channels[ch].priority < priority &&
            (selected < 0 || s.channels[ch].priority < s.channels[selected].priority)) selected = ch;
        /* Idle loops may occupy every slot at priority zero. The next snapshot can restore a displaced loop. */
        if (loop_slot < 0 && s.channels[ch].looping) loop_slot = ch;
    }
    if (selected < 0) selected = loop_slot;
    if (selected >= 0) {
        int ch = selected;
        S_EndChannel(ch);
        memset(&s.channels[ch], 0, sizeof(s.channels[ch]));
        s.channels[ch].sc           = sc;
        s.channels[ch].pos          = 0;
        s.channels[ch].master_vol   = volume;
        s.channels[ch].leftvol      = volume;
        s.channels[ch].rightvol     = volume;
        s.channels[ch].origin       = origin ? *origin : (vec2_t){ 0.0f, 0.0f };
        s.channels[ch].attenuation  = attenuation;
        s.channels[ch].channel      = channel & 7;
        s.channels[ch].priority     = priority;
        s.channels[ch].policy = policy ? *policy : (soundPolicy_t){0};
        if (playback) s.channels[ch].playback = *playback;
        s.channels[ch].serial = ++s.sound_serial;
        s.channels[ch].started = SDL_GetTicks();
        s.channels[ch].delay        = (int)(timeofs * 44100.0f);
        s.channels[ch].entity       = 0;
        s.channels[ch].loop_generation = 0;
        s.channels[ch].bus          = bus;
        s.channels[ch].looping      = false;
        s.channels[ch].is_positional = is_positional;
        s.channels[ch].active       = true;
        S_SoundEvent(policy, SOUND_ACCEPTED);
        S_Unlock();
        return true;
    }
    S_Unlock();
    return false;
}

/* A sound whose file is still being read is kept, and counts as started: true. */
static bool S_StartSfx(sfx_t *sfx, float volume, vec2_t const *origin, bool is_positional, int channel, float attenuation,
                       float timeofs, soundPolicy_t const *policy, soundBus_t bus, soundPlayback_t const *playback) {
    if (!sfx) return false;
    if (S_IsRead(sfx))
        return S_StartSound(S_LoadSfx(sfx), volume, origin, is_positional, channel, attenuation, timeofs, policy, bus, playback);
    if (s.num_later == S_MAX_LATER) return false;
    sLater_t *const later = s.later + s.num_later++;
    *later = (sLater_t){ .origin = origin ? *origin : (vec2_t){0}, .has_origin = origin, .is_positional = is_positional,
                         .volume = volume, .attenuation = attenuation, .timeofs = timeofs, .channel = channel, .bus = bus,
                         .seek_ms = -1, .asked = SDL_GetTicks(), .has_policy = policy, .has_playback = playback };
    memcpy(later->path, sfx->path, sizeof(later->path));
    if (policy) later->policy = *policy;
    if (playback) later->playback = *playback;
    return true;
}

static void S_StartLater(sLater_t const *later, sfx_t *sfx) {
    soundPolicy_t const *const policy = later->has_policy ? &later->policy : NULL;
    float const waited = (float)(SDL_GetTicks() - later->asked) / 1000;
    bool const muted = policy && (policy->flags & s.muted_flags);
    if (policy && policy->request) S_ReserveSoundEvents();
    if (sfx && !muted && S_StartSound(S_LoadSfx(sfx), later->volume, later->has_origin ? &later->origin : NULL, later->is_positional,
                     later->channel, later->attenuation, MAX(0, later->timeofs - waited), policy, later->bus,
                     later->has_playback ? &later->playback : NULL)) {
        if (later->seek_ms >= 0) S_SeekPlayback(later->playback.group, later->playback.sequence, later->seek_ms);
        return;
    }
    S_Lock();
    S_Refuse(later);
    S_Unlock();
}

void S_Frame(void) {
    uint32_t const count = s.num_later;
    uint32_t left = 0;
    if (!s.initialized || !count) return;
    s.num_later = 0; /* what starts below looks at the ones that wait */
    FOR_LOOP(i, count) {
        sfx_t *const sfx = S_FindSfx(s.later[i].path, false);
        if (!sfx || S_IsRead(sfx)) S_StartLater(s.later + i, sfx);
        else s.later[left++] = s.later[i];
    }
    s.num_later = left;
}

/* =========================================================================
 * Public API
 * ========================================================================= */

static float S_Unit(float value) { return MAX(0.0f, MIN(value, 1.0f)); }

static void S_PlayKitScaled(uint32_t kit_id, float scale) {
    float const gain = S_Unit(scale);
    if (!s.initialized || kit_id == 0 || kit_id >= S_MAX_KITS || gain <= 0.0f) return;
    sSoundKit_t *k = &s.kits[kit_id];
    if (k->id != kit_id) return;
    k->registration_sequence = s.registration_sequence;
    float const vol = (k->volume > 0.0f ? k->volume : 1.0f) * gain;
    S_StartSfx(S_KitSfx(k), vol, NULL, false, 0, DEFAULT_SOUND_PACKET_ATTENUATION, 0, NULL, S_BUS_INTERFACE, NULL);
}

void S_PlaySound(uint32_t kit_id) { S_PlayKitScaled(kit_id, 1.0f); }

/* Play a named UISounds.slk kit scaled by an explicit linear gain (0..1). */
void S_PlaySoundByNameVolume(cstring_t name, float scale) {
    static char last_missing[64];
    if (!s.initialized || !name || !*name || S_Unit(scale) <= 0.0f) return;
    sHashNode_t *n = S_FindByName(name);
    if (n) {
        S_PlayKitScaled(n->kit_id, scale);
    } else if (strcmp(last_missing, name)) {
        /* Name each unresolved sound once so missing kit data is visible without flooding stderr. */
        snprintf(last_missing, sizeof(last_missing), "%s", name);
        fprintf(stderr, "[sound] warning: no sound kit named '%s'\n", name);
    }
}

void S_PlaySoundByName(cstring_t name) { S_PlaySoundByNameVolume(name, 1.0f); }

/* Preload a server-configstring sound so playback never blocks on archive I/O. */
void S_RegisterSound(cstring_t path) {
    if (!s.initialized || !path || !*path) return;
#ifdef DEBUG_MAP_LOAD
    double const lookup_start = MAP_LOAD_NOW();
    uint32_t const old_count = ARRAY_COUNT(s.known_sfx);
#endif
    sfx_t *sfx = S_FindSfx(path, true);
#ifdef DEBUG_MAP_LOAD
    if (s_map_load_sound_stats.active) {
        s_map_load_sound_stats.requests++;
        s_map_load_sound_stats.lookup_ms += MAP_LOAD_NOW() - lookup_start;
        if (ARRAY_COUNT(s.known_sfx) > old_count) {
            s_map_load_sound_stats.new_handles++;
            s_map_load_sound_stats.unique_paths++;
        }
    }
#endif
    if (!sfx) return;
#ifdef DEBUG_MAP_LOAD
    if (s_map_load_sound_stats.active) {
        if (sfx->registration_sequence != s.registration_sequence) {
            s_map_load_sound_stats.unique_paths++;
            if (sfx->cache) s_map_load_sound_stats.cache_hits++;
        }
    }
#endif
    sfx->registration_sequence = s.registration_sequence;
    /* Within a registration S_EndRegistration loads every named sound at once (S_LoadRegistered); a sound named
     * later, mid-game, loads here. */
    if (!s.registering && S_IsRead(sfx)) S_LoadSfx(sfx);
}

/* Play a sound by raw MPQ-relative path at an explicit linear gain (0..1) — non-positional (voice, UI, JASS). */
void S_PlaySoundFileVolume(cstring_t path, float volume) {
    float const gain = S_Unit(volume);
    if (!s.initialized || !path || !*path || gain <= 0.0f) return;
    sfx_t *sfx = S_FindSfx(path, true);
    if (!sfx) return;
    sfx->registration_sequence = s.registration_sequence;
    S_StartSfx(sfx, gain, NULL, false, 0, DEFAULT_SOUND_PACKET_ATTENUATION, 0, NULL, S_BUS_INTERFACE, NULL);
}

void S_PlaySoundFile(cstring_t path) { S_PlaySoundFileVolume(path, 1.0f); }

/* A sound file has new bytes, or is gone (the map editor's import): its decoded sound, and a failure remembered for
 * it, are let go so the next play reads the file again. A channel playing the old sound ends first, under the mixer's
 * lock, so the mixer never reads freed samples. */
void S_ForgetFile(cstring_t path) {
    sfx_t *sfx = path ? S_FindSfx(path, false) : NULL;
    if (!sfx) return;
    if (sfx->job) S_TakeRead(sfx, true);
    if (s.initialized) S_Lock();
    FOR_LOOP(ch, S_MAX_CHANNELS)
        if (sfx->cache && s.channels[ch].sc == sfx->cache) S_EndChannel(ch), s.channels[ch].sc = NULL;
    free(sfx->cache), sfx->cache = NULL, sfx->load_attempted = false;
    if (s.initialized) S_Unlock();
}

/* Play a positional sound at a 2D world origin (distance attenuation + stereo pan). */
void S_PlaySoundAt(cstring_t path, vec2_t const *origin) {
    if (!s.initialized || !path || !*path) return;
    sfx_t *sfx = S_FindSfx(path, true);
    if (!sfx) return;
    sfx->registration_sequence = s.registration_sequence;
    S_StartSfx(sfx, 1.0f, origin, true, 0, DEFAULT_SOUND_PACKET_ATTENUATION, 0, NULL, S_BUS_EFFECTS, NULL);
}

void S_PlaySoundPacket(cstring_t path, vec3_t const *origin, bool positioned, int channel, float volume,
                       float attenuation, float timeofs) {
    S_PlaySoundPlayback(path, origin, positioned, channel, volume, attenuation, timeofs, NULL, NULL);
}

/* A control names all of a group's starts up to the issuing sequence, even if a newer start is already mixed. */
static bool S_MatchesPlayback(int ch, uint32_t group, uint32_t sequence) {
    return s.channels[ch].active && s.channels[ch].playback.group == group &&
           s.channels[ch].playback.sequence <= sequence;
}

static bool S_MatchesLater(sLater_t const *later, uint32_t group, uint32_t sequence) {
    return later->has_playback && later->playback.group == group && later->playback.sequence <= sequence;
}

void S_StopPlayback(uint32_t group, uint32_t sequence, unsigned step_ms, uint8_t count, uint8_t const *gains) {
    if (!group || !sequence || count > SOUND_MAX_FADE_STEPS || (count && (!step_ms || !gains))) return;
    S_Lock();
    uint32_t left = 0;
    FOR_LOOP(i, s.num_later) {
        if (S_MatchesLater(s.later + i, group, sequence)) S_Refuse(s.later + i);
        else s.later[left++] = s.later[i];
    }
    s.num_later = left;
    FOR_LOOP(ch, S_MAX_CHANNELS) {
        if (!S_MatchesPlayback(ch, group, sequence)) continue;
        if (!count || s.channels[ch].delay) {
            S_EndChannel(ch);
            continue;
        }
        s.channels[ch].fade.count = count;
        s.channels[ch].fade.step = 0;
        s.channels[ch].fade.step_frames = s.channels[ch].fade.frames_left = (uint64_t)step_ms * 44100 / 1000;
        memcpy(s.channels[ch].fade.gain, gains, count);
    }
    S_Unlock();
}

float S_PlayedSeconds(cstring_t path) {
    sfx_t const *sfx = s.initialized && path && *path ? S_FindSfx(path, false) : NULL;
    double frames = -1;
    uint64_t last = 0;
    if (!sfx || !sfx->cache) return -1;
    S_Lock();
    FOR_LOOP(ch, S_MAX_CHANNELS) {
        if (!s.channels[ch].active || s.channels[ch].sc != sfx->cache || s.channels[ch].delay || s.channels[ch].serial < last) continue;
        last = s.channels[ch].serial;
        frames = s.channels[ch].pos;
    }
    S_Unlock();
    return frames < 0 ? -1 : (float)(frames / 44100);
}

void S_SetPlaybackRate(uint32_t group, uint32_t sequence, float rate) {
    if (!group || !sequence || !isfinite(rate) || rate <= 0) return;
    FOR_LOOP(i, s.num_later) if (S_MatchesLater(s.later + i, group, sequence)) s.later[i].playback.rate = rate;
    S_Lock();
    FOR_LOOP(ch, S_MAX_CHANNELS) {
        if (S_MatchesPlayback(ch, group, sequence)) s.channels[ch].playback.rate = rate;
    }
    S_Unlock();
}

void S_SeekPlayback(uint32_t group, uint32_t sequence, int32_t position_ms) {
    if (!group || !sequence || position_ms < 0) return;
    FOR_LOOP(i, s.num_later)
        if (S_MatchesLater(s.later + i, group, sequence) && s.later[i].playback.sequence == sequence) s.later[i].seek_ms = position_ms;
    /* The cache is resampled to 44100 Hz. Rate scales playback, not the source position. */
    double const pos = (double)position_ms * 44100 / 1000;
    S_Lock();
    FOR_LOOP(ch, S_MAX_CHANNELS) {
        if (!S_MatchesPlayback(ch, group, sequence) || s.channels[ch].playback.sequence != sequence) continue;
        sfxcache_t const *sample = s.channels[ch].sc;
        if (sample && pos < sample->length) s.channels[ch].pos = pos;
    }
    S_Unlock();
}

void S_BeginLoopingSounds(void) {
    if (!s.initialized) return;
    if (++s.loop_generation == 0) ++s.loop_generation;
}

void S_UpdateLoopingSound(uint32_t entity, cstring_t path, vec2_t const *origin, float volume, float attenuation,
                          soundBus_t bus) {
    sfx_t *sfx;
    sfxcache_t *sc;
    int free_channel = -1;

    if (!s.initialized || !entity || !path || !*path) return;
    sfx = S_FindSfx(path, true);
    if (!sfx) return;
    sfx->registration_sequence = s.registration_sequence;
    if (!S_IsRead(sfx)) return; /* the next snapshot asks again */
    sc = S_LoadSfx(sfx);
    if (!sc) return;

    S_Lock();
    bool const in_range = S_LoopInRange(origin);
    FOR_LOOP(ch, S_MAX_CHANNELS) {
        if (s.channels[ch].active && s.channels[ch].looping && s.channels[ch].entity == entity) {
            /* A moving emitter can go silent before the end of this snapshot's loop pass. Free its slot now. */
            if (!in_range) {
                S_EndChannel(ch);
                S_Unlock();
                return;
            }
            if (s.channels[ch].sc != sc) {
                s.channels[ch].sc = sc;
                s.channels[ch].pos = 0;
            }
            s.channels[ch].origin = origin ? *origin : (vec2_t){0};
            s.channels[ch].master_vol = volume;
            s.channels[ch].attenuation = attenuation;
            s.channels[ch].is_positional = origin != NULL;
            s.channels[ch].loop_generation = s.loop_generation;
            s.channels[ch].bus = bus;
            S_Unlock();
            return;
        }
        if (!s.channels[ch].active && free_channel < 0) free_channel = ch;
    }
    if (in_range && free_channel >= 0) {
        int ch = free_channel;
        memset(&s.channels[ch], 0, sizeof(s.channels[ch]));
        s.channels[ch].sc = sc;
        s.channels[ch].master_vol = volume;
        s.channels[ch].leftvol = s.channels[ch].rightvol = volume;
        s.channels[ch].origin = origin ? *origin : (vec2_t){0};
        s.channels[ch].attenuation = attenuation;
        s.channels[ch].entity = entity;
        s.channels[ch].loop_generation = s.loop_generation;
        s.channels[ch].looping = true;
        s.channels[ch].bus = bus;
        s.channels[ch].is_positional = origin != NULL;
        s.channels[ch].active = true;
    }
    S_Unlock();
}

void S_EndLoopingSounds(void) {
    if (!s.initialized) return;
    S_Lock();
    FOR_LOOP(ch, S_MAX_CHANNELS) {
        if (s.channels[ch].active && s.channels[ch].looping &&
            s.channels[ch].loop_generation != s.loop_generation)
            memset(&s.channels[ch], 0, sizeof(s.channels[ch]));
    }
    S_Unlock();
}

/* Client-owned long-form PCM streams (movie/music), stereo S16 at 44.1 kHz. */
static bool S_ValidStream(sStreamId_t stream) {
    return (uint32_t)stream < (uint32_t)S_STREAM_COUNT;
}

void S_StreamStart(sStreamId_t stream) {
    if (!s.initialized || !S_ValidStream(stream)) return;
    S_Lock();
    if (!s.streams[stream].data) {
        s.streams[stream].capacity = 44100 * 2; /* two seconds keeps decoder jitter away from the callback */
        s.streams[stream].data = calloc((size_t)s.streams[stream].capacity * 2, sizeof(short));
    }
    s.streams[stream].read_pos = s.streams[stream].write_pos = s.streams[stream].count = 0;
    s.streams[stream].played_frames = 0;
    s.streams[stream].volume = 1.0f;
    s.streams[stream].paused = false;
    s.streams[stream].active = s.streams[stream].data != NULL;
    S_Unlock();
}

uint32_t S_StreamSamples(sStreamId_t stream, int16_t const *samples, uint32_t frames) {
    uint32_t written = 0;

    if (!s.initialized || !S_ValidStream(stream) || !samples || !frames ||
        !s.streams[stream].active || !s.streams[stream].data) return 0;
    S_Lock();
    while (written < frames && s.streams[stream].count < s.streams[stream].capacity) {
        uint32_t dst = s.streams[stream].write_pos;
        s.streams[stream].data[dst * 2] = samples[written * 2];
        s.streams[stream].data[dst * 2 + 1] = samples[written * 2 + 1];
        s.streams[stream].write_pos = (s.streams[stream].write_pos + 1) % s.streams[stream].capacity;
        s.streams[stream].count++;
        written++;
    }
    S_Unlock();
    return written;
}

uint32_t S_StreamBufferedFrames(sStreamId_t stream) {
    uint32_t count = 0;
    if (!s.initialized || !S_ValidStream(stream) || !s.streams[stream].active) return 0;
    S_Lock();
    count = s.streams[stream].count;
    S_Unlock();
    return count;
}

uint64_t S_StreamPlayedFrames(sStreamId_t stream) {
    uint64_t frames = 0;
    if (!s.initialized || !S_ValidStream(stream) || !s.streams[stream].active) return 0;
    S_Lock();
    frames = s.streams[stream].played_frames;
    S_Unlock();
    return frames;
}

void S_StreamSetVolume(sStreamId_t stream, float volume) {
    if (!s.initialized || !S_ValidStream(stream)) return;
    S_Lock();
    s.streams[stream].volume = MAX(0.0f, MIN(volume, 1.0f));
    S_Unlock();
}

void S_StreamSetPaused(sStreamId_t stream, bool paused) {
    if (!s.initialized || !S_ValidStream(stream)) return;
    S_Lock();
    s.streams[stream].paused = paused;
    S_Unlock();
}

void S_StreamStop(sStreamId_t stream) {
    if (!s.initialized || !S_ValidStream(stream)) return;
    S_Lock();
    s.streams[stream].active = false;
    s.streams[stream].paused = false;
    s.streams[stream].read_pos = s.streams[stream].write_pos = s.streams[stream].count = 0;
    s.streams[stream].played_frames = 0;
    S_Unlock();
}

void S_SetEnvironment(cstring_t name) {
    reverbPreset_t const *preset = name ? S_ReverbPreset(name) : NULL;
    if (!s.initialized || preset == S_ReverbCurrent()) return;
    S_Lock();
    S_ReverbSet(preset);
    S_Unlock();
}

/* The mixer reads the listener on the audio thread (S_SpatializeChannel); ThreadSanitizer caught the unlocked write. */
void S_SetListener(vec2_t const *origin, vec2_t const *right) {
    S_Lock();
    s.listener.origin = *origin;
    s.listener.right  = *right;
    /* Release loops left behind by a camera move before the snapshot submits its newly audible sources. */
    FOR_LOOP(ch, S_MAX_CHANNELS)
        if (s.channels[ch].active && s.channels[ch].looping && s.channels[ch].is_positional &&
            !S_LoopInRange(&s.channels[ch].origin)) S_EndChannel(ch);
    S_Unlock();
}

void S_MuteSounds(uint16_t flags) { s.muted_flags = flags; }

/* The bus a game-sent sound plays on, from its policy flags: speech (a unit's reply is speech too), interface,
 * otherwise effects. */
static soundBus_t S_PolicyBus(uint16_t flags) {
    return flags & (SOUND_VOICE | SOUND_RESPONSE) ? S_BUS_VOICE : flags & SOUND_INTERFACE ? S_BUS_INTERFACE : S_BUS_EFFECTS;
}

void S_SetMix(soundMix_t const *mix) {
    soundMix_t next = { .master = S_Unit(mix->master), .mono = mix->mono, .centred = mix->centred,
                        .range = mix->range < S_RANGE_COUNT ? mix->range : S_RANGE_WIDE };
    FOR_LOOP(i, S_BUS_COUNT) next.bus[i] = S_Unit(mix->bus[i]);
    memcpy(next.group_loss, mix->group_loss, sizeof(next.group_loss));
    if (!s.initialized || !memcmp(&next, &s.mix, sizeof(next))) return;
#ifndef __EMSCRIPTEN__
    if (!s.device) {
        s.mix = next;
        return;
    }
#endif
    S_Lock();
    s.mix = next;
    S_Unlock();
}

cstring_t S_DeviceName(uint32_t index) {
#ifdef __EMSCRIPTEN__
    (void)index;
    return NULL; /* the browser plays through its own output; the page has no device to choose */
#else
    return s.initialized && (int)index < SDL_GetNumAudioDevices(0) ? SDL_GetAudioDeviceName((int)index, 0) : NULL;
#endif
}

/* Close the output and open it on the named device, the system's default for "" or when the named one will not
 * open (unplugged since the setting was saved). Channels, streams and the mix carry over: only the device changes. */
void S_SetDevice(cstring_t name) {
#ifdef __EMSCRIPTEN__
    (void)name;
#else
    if (!s.initialized || !s.device) return;
    SDL_CloseAudioDevice(s.device);
    if (!(s.device = S_OpenDevice(name && *name ? name : NULL)) && name && *name) {
        fprintf(stderr, "[sound] output device '%s' did not open; using the system's default\n", name);
        s.device = S_OpenDevice(NULL);
    }
    if (!s.device) fprintf(stderr, "[sound] no output device opened: %s\n", SDL_GetError());
#endif
}


bool S_PlaySoundPlayback(cstring_t path, vec3_t const *origin, bool positioned, int channel, float volume,
                         float attenuation, float timeofs, soundPolicy_t const *policy,
                         soundPlayback_t const *playback) {
    sfx_t *sfx;
    if (policy && policy->request) S_ReserveSoundEvents();
    if (!s.initialized) goto rejected;
    if (!path || !*path) {
        if (policy) fprintf(stderr, "S_PlaySoundPolicy: unresolved sound path (request %u)\n", policy->request);
        goto rejected;
    }
    if (policy && (!policy->max_total || policy->max_total > S_MAX_CHANNELS || !policy->max_channel ||
        (policy->cooldown_ms && policy->user >= MAX_GAME_ENTITIES))) {
        fprintf(stderr, "S_PlaySoundPolicy: invalid admission limits for %s\n", path);
        goto rejected;
    }
    if (policy && (policy->flags & s.muted_flags)) goto rejected;
    if (playback && (!playback->group || !playback->sequence ||
                     !isfinite(playback->rate) || playback->rate <= 0)) goto rejected;
    if (!(sfx = S_FindSfx(path, true))) goto rejected;
    sfx->registration_sequence = s.registration_sequence;
    if (S_StartSfx(sfx, volume, positioned ? &(vec2_t){ origin->x, origin->y } : NULL,
                     positioned, channel, attenuation, timeofs, policy,
                     policy ? S_PolicyBus(policy->flags) : S_BUS_EFFECTS, playback)) return true;
rejected:
    S_Lock();
    S_SoundEvent(policy, SOUND_REJECTED);
    S_Unlock();
    return false;
}

bool S_PlaySoundPolicy(cstring_t path, vec3_t const *origin, bool positioned, int channel, float volume,
                       float attenuation, float timeofs, soundPolicy_t const *policy) {
    return policy && S_PlaySoundPlayback(path, origin, positioned, channel, volume, attenuation, timeofs, policy, NULL);
}
