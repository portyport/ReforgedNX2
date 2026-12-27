/* The sound output of SDL's interface: the game mixes 44.1 kHz stereo, the console plays 48 kHz stereo (audout). */
#include "nx.h"
#include <math.h>

#define OUT_RATE 48000
#define OUT_BUFFERS 4    // blocks that wait to be played
#define OUT_FRAMES 512   // frames of one block, 10.7 ms
#define TAPS 16          // samples of the input behind one of the output
#define PHASES 160       // 48000 / 44100 = 160 / 147, so every position between two input samples is one of 160

static SDL_AudioSpec spec;
static pthread_mutex_t device_lock;
static pthread_t worker;
static atomic_bool running, paused = true;
static bool open_now;
static AudioOutBuffer blocks[OUT_BUFFERS];
static float (*filter)[TAPS];         /* one row for each phase */
static s16 *mixed;                    /* TAPS frames kept from the last block, then a fresh one of the game */
static int have_frames, at_frame;     /* frames in mixed; the frame the filter starts at */
static unsigned phase, phase_step;    /* position between two frames, in 1/PHASES */

static void MakeFilter(double cutoff) {
    for (int p = 0; p < PHASES; p++) {
        double sum = 0, row[TAPS];
        for (int t = 0; t < TAPS; t++) {
            double const x = t - (TAPS / 2 - 1) - (double)p / PHASES, a = M_PI * x * cutoff;
            double const window = 0.42 + 0.5 * cos(2 * M_PI * x / TAPS) + 0.08 * cos(4 * M_PI * x / TAPS);
            row[t] = (fabs(a) < 1e-9 ? 1 : sin(a) / a) * window, sum += row[t];
        }
        for (int t = 0; t < TAPS; t++) filter[p][t] = (float)(row[t] / sum);
    }
}

static void MixMore(void) {
    int const keep = have_frames - at_frame;
    memmove(mixed, mixed + 2 * at_frame, (size_t)keep * 4);
    if (atomic_load(&paused)) memset(mixed + 2 * keep, 0, (size_t)spec.samples * 4);
    else {
        pthread_mutex_lock(&device_lock);
        spec.callback(spec.userdata, (Uint8 *)(mixed + 2 * keep), spec.samples * 4);
        pthread_mutex_unlock(&device_lock);
    }
    have_frames = keep + spec.samples, at_frame = 0;
}

static void Fill(s16 *out) {
    for (int i = 0; i < OUT_FRAMES; i++) {
        if (have_frames - at_frame < TAPS) MixMore();
        float const *row = filter[phase];
        s16 const *in = mixed + 2 * at_frame;
        float l = 0, r = 0;
        for (int t = 0; t < TAPS; t++) l += row[t] * in[2 * t], r += row[t] * in[2 * t + 1];
        out[2 * i] = (s16)lrintf(fmaxf(-32768, fminf(32767, l)));
        out[2 * i + 1] = (s16)lrintf(fmaxf(-32768, fminf(32767, r)));
        phase += phase_step;
        at_frame += phase / PHASES, phase %= PHASES;
    }
}

static void *Play(void *unused) {
    Result rc = 0;
    (void)unused;
    svcSetThreadPriority(CUR_THREAD_HANDLE, 0x2A); /* above the game: a late block is heard */
    for (int i = 0; i < OUT_BUFFERS && R_SUCCEEDED(rc); i++) Fill(blocks[i].buffer), rc = audoutAppendAudioOutBuffer(blocks + i);
    while (R_SUCCEEDED(rc) && atomic_load(&running)) {
        AudioOutBuffer *released = NULL;
        u32 count = 0;
        rc = audoutGetReleasedAudioOutBuffer(&released, &count);
        if (R_SUCCEEDED(rc) && !count) audoutWaitPlayFinish(&released, &count, 100000000ull); /* no block in time: ask again */
        if (R_FAILED(rc) || !count || !released) continue;
        Fill(released->buffer);
        rc = audoutAppendAudioOutBuffer(released);
    }
    if (R_FAILED(rc)) fprintf(stderr, "[nx] sound output stopped: %#x\n", rc);
    return NULL;
}

static void FreeBlocks(void) {
    for (int i = 0; i < OUT_BUFFERS; i++) free(blocks[i].buffer), blocks[i].buffer = NULL;
    free(filter), free(mixed);
    filter = NULL, mixed = NULL;
}

SDL_AudioDeviceID SDL_OpenAudioDevice(char const *name, int capture, SDL_AudioSpec const *want, SDL_AudioSpec *have, int allowed) {
    (void)name, (void)allowed;
    if (open_now || capture || want->format != AUDIO_S16SYS || want->channels != 2 || !want->callback) return SDL_SetError("no such sound output"), 0;
    Result const rc = audoutInitialize();
    if (R_FAILED(rc)) return SDL_SetError("audout: %#x", rc), 0;
    spec = *want;
    if (!spec.samples) spec.samples = 1024;
    spec.size = spec.samples * 4u;
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr), pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&device_lock, &attr), pthread_mutexattr_destroy(&attr);
    filter = malloc(sizeof(float) * PHASES * TAPS), mixed = calloc(spec.samples + 2 * TAPS, 4);
    MakeFilter(spec.freq > OUT_RATE ? (double)OUT_RATE / spec.freq : 1);
    have_frames = TAPS, at_frame = 0, phase = 0; /* starts from silence */
    phase_step = (unsigned)((unsigned long long)spec.freq * PHASES / OUT_RATE);
    size_t const bytes = OUT_FRAMES * 4, room = (bytes + 0xFFF) & ~(size_t)0xFFF;
    for (int i = 0; i < OUT_BUFFERS; i++) blocks[i] = (AudioOutBuffer){ .buffer = aligned_alloc(0x1000, room), .buffer_size = room, .data_size = bytes };
    atomic_store(&running, true), atomic_store(&paused, true);
    open_now = true;
    if (R_FAILED(audoutStartAudioOut()) || NX_StartThread(&worker, 1u << 20, Play, NULL)) {
        atomic_store(&running, false), open_now = false;
        audoutExit();
        FreeBlocks();
        return SDL_SetError("the sound output did not start"), 0;
    }
    if (have) *have = spec;
    fprintf(stderr, "[nx] sound: %d Hz to %u Hz, %d frames a mix\n", spec.freq, OUT_RATE, spec.samples);
    return 2;
}

void SDL_CloseAudioDevice(SDL_AudioDeviceID device) {
    if (!device || !open_now) return;
    atomic_store(&running, false);
    pthread_join(worker, NULL);
    audoutStopAudioOut();
    audoutExit();
    FreeBlocks();
    open_now = false;
}
void SDL_PauseAudioDevice(SDL_AudioDeviceID device, int on) { (void)device; atomic_store(&paused, on != 0); }
void SDL_LockAudioDevice(SDL_AudioDeviceID device) { if (device && open_now) pthread_mutex_lock(&device_lock); }
void SDL_UnlockAudioDevice(SDL_AudioDeviceID device) { if (device && open_now) pthread_mutex_unlock(&device_lock); }
int SDL_GetNumAudioDevices(int capture) { return capture ? 0 : 1; }
char const *SDL_GetAudioDeviceName(int index, int capture) { return index || capture ? NULL : "Console"; }
