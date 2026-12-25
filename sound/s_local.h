#ifndef s_local_h
#define s_local_h

#include "common/common.h"
#include "s_codec.h"
#include <SDL2/SDL.h>

/* Files per named sound kit (UISounds.slk FileNames lists). */
#define SENTRY_MAX_FILES    10

#define S_MAX_KITS          8192
#define S_MAX_CHANNELS      24
#define S_HASH_BUCKETS      256
#define S_MIX_BLOCK         1024 // stereo frames; one SDL callback's worth (S_Init asks for 1024), mixed per pass

/* Every bus and the master at full volume, the mix a fresh mixer starts with. */
#define S_MIX_DEFAULT ((soundMix_t){ .master = 1, .bus = { 1, 1, 1, 1 } })

typedef enum {
    S_STREAM_MOVIE = 0,
    S_STREAM_MUSIC,
    S_STREAM_COUNT
} sStreamId_t;

typedef struct {
    short *data;
    uint32_t capacity; /* stereo frames */
    uint32_t read_pos;
    uint32_t write_pos;
    uint32_t count;
    uint64_t played_frames; /* frames consumed by the device since S_StreamStart */
    float volume;
    bool active;
    bool paused;
} sStreamState_t;

/* Decoded PCM cache entry — always S16, 44100 Hz, mono (mirrors Q2 sfxcache_t).
 * Allocated as: malloc(sizeof(sfxcache_t) + length * sizeof(short)) */
typedef struct {
    int   length;    /* sample count */
    int   loopstart; /* -1 = no loop */
    short data[1];   /* S16 samples at 44100 Hz mono */
} sfxcache_t;

typedef struct sndJob_s sndJob_t;

/* Path-keyed sound handle (mirrors Q2 sfx_t). */
typedef struct {
    char         path[512];
    sfxcache_t  *cache;
    sndJob_t    *job; /* its file is being read (s_behind.c) */
    int          registration_sequence;
    int          load_attempt_sequence;
    bool         load_attempted;
} sfx_t;

/* Named kit entry. Each play picks one file variant; decoded PCM lives on that variant's path-keyed sfx_t. */
typedef struct {
    uint32_t        id;
    uint32_t        type;
    cstring_t       name;
    cstring_t       files[SENTRY_MAX_FILES];
    uint32_t        freq[SENTRY_MAX_FILES]; /* relative variant weights; all zero means uniform */
    cstring_t       directoryBase;
    float        volume;
    uint32_t        flags;
    int          registration_sequence;
} sSoundKit_t;

typedef struct sHashNode_s {
    uint32_t kit_id;
    struct sHashNode_s *next;
} sHashNode_t;

/* A sound asked for before its file was read: S_Frame starts it once it is. */
#define S_MAX_LATER 64
typedef struct {
    char            path[512];
    vec2_t          origin;
    float           volume, attenuation, timeofs;
    int             channel;
    int32_t         seek_ms; /* below 0: from its start */
    uint32_t        asked;   /* SDL_GetTicks */
    soundBus_t      bus;
    soundPolicy_t   policy;
    soundPlayback_t playback;
    bool            has_origin, is_positional, has_policy, has_playback;
} sLater_t;

typedef struct {
    /* Named sound kits (UISounds.slk rows) */
    sSoundKit_t  kits[S_MAX_KITS];
    uint32_t        kit_count;
    sHashNode_t *hash_buckets[S_HASH_BUCKETS];
    sHashNode_t  hash_pool[S_MAX_KITS];
    uint32_t        hash_pool_used;

    /* Path-keyed sfx table (mirrors Q2 known_sfx[]). It grows instead of stopping at Q2's 512, because one map's
     * sound configstrings can number about a thousand. Holders keep an sfx_t * only within one call, since growth
     * moves the table; S_EndRegistration compacts it. */
    ARRAY(sfx_t, known_sfx);
    uint32_t     known_sfx_capacity;

    /* Registration sequence — bump on map load to free stale caches */
    int          registration_sequence;
    bool         registering; /* between S_BeginRegistration and S_EndRegistration: S_RegisterSound only names */

    /* Listener state for spatialization — set each frame from the camera */
    struct {
        vec2_t origin;
        vec2_t right;   /* normalized right vector in world XY */
    } listener;

    /* Active playback channels */
    struct {
        sfxcache_t *sc;
        double      pos;
        float       master_vol;
        float       leftvol;
        float       rightvol;
        vec2_t     origin;
        float       attenuation;
        int         channel;
        unsigned    priority;
        soundPolicy_t policy;
        soundPlayback_t playback;
        struct {
            unsigned step_frames, frames_left;
            uint8_t count, step;
            uint8_t gain[SOUND_MAX_FADE_STEPS];
        } fade;
        uint64_t serial;
        uint32_t started;
        int         delay;
        uint32_t       entity;
        uint32_t       loop_generation;
        soundBus_t  bus;
        bool        looping;
        bool        is_positional;
        bool        active, notified_start;
    } channels[S_MAX_CHANNELS];
    uint32_t loop_generation;
    uint64_t sound_serial;
    struct { uint32_t end; bool active; } user_cooldown[MAX_GAME_ENTITIES];
    sLater_t later[S_MAX_LATER];
    uint32_t num_later;
    bool     reads_behind; /* S_ReadsBehind */

    /* Client-owned long-form PCM streams: stereo S16 at the mixer rate.
     * Keep movie and music lifetime independent so one presentation source
     * cannot reset the other's decoder buffer. */
    sStreamState_t streams[S_STREAM_COUNT];

    SDL_AudioDeviceID device;
    soundMix_t        mix;            /* the player's mix (S_SetMix); read by the mixer under the device lock */
    float             gain;           /* master gain the last block ended on; the next ramps from it to mix.master */
    float             envelope;       /* Audio Mode's level follower: peak of the mix, 0..1 of full scale */
    uint16_t          muted_flags;    /* soundPolicy_t flags refused by S_PlaySoundPolicy (S_MuteSounds) */
    bool              initialized;
    void         *slk_rows;       /* UISounds.slk rows backing the named kits */
    uint32_t      slk_row_count;
} sState_t;

extern sState_t s;

/* s_sound.c */
uint8_t *S_ReadAudioFile(cstring_t path, uint32_t *size);
sfxcache_t *S_ReadSound(cstring_t path); /* a whole file, decoded; on any thread */
sfxcache_t *s_mp3_decode(uint8_t const *data, uint32_t size);
/* A FLAC or Ogg Vorbis file, whole (s_audiofile.c). A damaged one plays up to the damage, with info->why set; NULL
 * when nothing of it plays. */
sfxcache_t *S_DecodeCodec(uint8_t const *data, uint32_t size, audioInfo_t *info);
/* s_behind.c */
bool S_ReadBehind(sfx_t *sfx);
bool S_TakeRead(sfx_t *sfx, bool wait);
void S_StopReading(void);
/* s_sound.c */
void S_LoadSoundEntries(void);
void S_BeginRegistration(void);
void S_EndRegistration(void);
void S_RegisterSound(cstring_t path);
void S_PlaySoundByNameVolume(cstring_t name, float scale);
void S_PlaySoundFile(cstring_t path);
void S_PlaySoundFileVolume(cstring_t path, float volume);
void S_ForgetFile(cstring_t path);
void S_PlaySoundAt(cstring_t path, vec2_t const *origin);
void S_PlaySoundPacket(cstring_t path, vec3_t const *origin, bool positioned, int channel, float volume, float attenuation,
                       float timeofs);
bool S_PollSoundEvent(soundEvent_t *event);
void S_ClearSoundEvents(void);
bool S_PlaySoundPolicy(cstring_t path, vec3_t const *origin, bool positioned, int channel, float volume, float attenuation, float timeofs, soundPolicy_t const *policy);
bool S_PlaySoundPlayback(cstring_t path, vec3_t const *origin, bool positioned, int channel, float volume,
                         float attenuation, float timeofs, soundPolicy_t const *policy,
                         soundPlayback_t const *playback);
void S_StopPlayback(uint32_t group, uint32_t sequence, unsigned step_ms, uint8_t count, uint8_t const *gains);
/* Seconds into the file that the last start of it is, or a number below 0 when it does not play. */
float S_PlayedSeconds(cstring_t path);
void S_SetPlaybackRate(uint32_t group, uint32_t sequence, float rate);
void S_SeekPlayback(uint32_t group, uint32_t sequence, int32_t position_ms);
#ifdef BZ_TESTS
void S_TestMix(int16_t *out, uint32_t frames);
#endif
void S_BeginLoopingSounds(void);
void S_UpdateLoopingSound(uint32_t entity, cstring_t path, vec2_t const *origin, float volume, float attenuation,
                          soundBus_t bus);
void S_EndLoopingSounds(void);
void S_SetListener(vec2_t const *origin, vec2_t const *right);
/* The reverb of the sounds in the world (s_reverb.h); NULL: none. */
void S_SetEnvironment(cstring_t name);
void S_StreamStart(sStreamId_t stream);
uint32_t S_StreamSamples(sStreamId_t stream, int16_t const *samples, uint32_t frames);
uint32_t S_StreamBufferedFrames(sStreamId_t stream);
uint64_t S_StreamPlayedFrames(sStreamId_t stream);
void S_StreamSetVolume(sStreamId_t stream, float volume);
void S_StreamSetPaused(sStreamId_t stream, bool paused);
void S_StreamStop(sStreamId_t stream);

#endif
