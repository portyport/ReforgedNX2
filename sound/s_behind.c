/*
 * s_behind.c -- Sound files read and decoded on a thread of their own while the game goes on.
 *
 * A map's sounds load with it. A kind of unit that comes into a running game brings the names of its replies, seven files
 * and more at once, and reading and decoding them held the picture for 21 ms on a fast PC and for up to 150 on a Switch 2.
 * Only the client's thread looks at s.known_sfx: this one is given a path and gives samples back.
 */
#include "s_local.h"

struct sndJob_s {
    char path[sizeof(((sfx_t *)0)->path)];
    sfxcache_t *cache;
    bool done;
    sndJob_t *next;
};

static struct {
    SDL_mutex *lock;
    SDL_cond *work, *ended;
    SDL_Thread *thread;
    sndJob_t *head, *tail;
    bool stop;
} behind;

static int S_BehindMain(void *unused) {
    (void)unused;
    SDL_LockMutex(behind.lock);
    for (;;) {
        while (!behind.head && !behind.stop) SDL_CondWait(behind.work, behind.lock);
        if (!behind.head) break;
        sndJob_t *const job = behind.head;
        if (!(behind.head = job->next)) behind.tail = NULL;
        SDL_UnlockMutex(behind.lock);
        sfxcache_t *const cache = S_ReadSound(job->path);
        SDL_LockMutex(behind.lock);
        job->cache = cache, job->done = true;
        SDL_CondBroadcast(behind.ended);
    }
    SDL_UnlockMutex(behind.lock);
    return 0;
}

void S_StopReading(void) {
    if (behind.thread) {
        SDL_LockMutex(behind.lock);
        behind.stop = true;
        SDL_CondSignal(behind.work);
        SDL_UnlockMutex(behind.lock);
        SDL_WaitThread(behind.thread, NULL);
    }
    if (behind.ended) SDL_DestroyCond(behind.ended);
    if (behind.work) SDL_DestroyCond(behind.work);
    if (behind.lock) SDL_DestroyMutex(behind.lock);
    memset(&behind, 0, sizeof(behind));
}

static bool S_StartReading(void) {
    if (behind.thread) return true;
    behind.lock = SDL_CreateMutex(), behind.work = SDL_CreateCond(), behind.ended = SDL_CreateCond();
    if (behind.lock && behind.work && behind.ended) behind.thread = SDL_CreateThread(S_BehindMain, "sound-read", NULL);
    if (!behind.thread) S_StopReading();
    return behind.thread != NULL;
}

/* False when there is no thread for it: the caller reads the file itself. */
bool S_ReadBehind(sfx_t *sfx) {
    sndJob_t *const job = S_StartReading() ? calloc(1, sizeof(*job)) : NULL;
    if (!job) return false;
    memcpy(job->path, sfx->path, sizeof(job->path));
    sfx->job = job;
    SDL_LockMutex(behind.lock);
    if (behind.tail) behind.tail->next = job;
    else behind.head = job;
    behind.tail = job;
    SDL_CondSignal(behind.work);
    SDL_UnlockMutex(behind.lock);
    return true;
}

/* Gives a sound the samples that were read for it; false while they are not there and `wait` is not set. */
bool S_TakeRead(sfx_t *sfx, bool wait) {
    sndJob_t *const job = sfx->job;
    SDL_LockMutex(behind.lock);
    while (wait && !job->done) SDL_CondWait(behind.ended, behind.lock);
    bool const done = job->done;
    SDL_UnlockMutex(behind.lock);
    if (!done) return false;
    sfx->cache = job->cache, sfx->job = NULL;
    free(job);
    return true;
}
