/* The server used to wait for every fwrite and keyframe fflush inside a tick (#2714). Only compressed
 * bytes cross to this recording's disk thread. The server can immediately reuse its deflate buffer. */
#include <stdlib.h>
#include <SDL2/SDL_mutex.h>
#include <SDL2/SDL_thread.h>

#include "replay.h"

#define BZ_REPLAY_BLOCKS 16 // slots; 1 MiB of compressed data at most, room for several writes and keyframe flushes

/* One FIFO entry. A zero length is the fflush after a complete set of keyframes. */
typedef struct {
    uint32_t size;
    uint8_t data[BZ_REPLAY_OUTPUT_SIZE];
} replayBlock_t;

/* One producer and one consumer. The head stays counted throughout its write, with the lock released. */
typedef struct replayOutput {
    FILE *file;
    SDL_Thread *thread;
    SDL_mutex *lock;
    SDL_cond *changed;
    uint32_t first, count;
    bool closing, failed;
    replayBlock_t blocks[BZ_REPLAY_BLOCKS];
} replayOutput_t;

/* A buffered write can first fail at the flush. Never publish that stream, even if a later seek succeeds. */
static bool Replay_WriteBlock(FILE *file, uint8_t const *data, uint32_t size) {
    bool const ok = size ? fwrite(data, 1, size, file) == size : !fflush(file);
    if (ok && !ferror(file)) return true;
    fprintf(stderr, "Replay: writing the replay failed (disk full?)\n");
    return false;
}

/* Either side can wait on an empty or full queue. A broken wait must release the other side too. */
static void Replay_WaitOutput(replayOutput_t *q) {
    if (!SDL_CondWait(q->changed, q->lock)) return;
    fprintf(stderr, "Replay: disk worker wait failed (%s)\n", SDL_GetError());
    q->failed = true;
    SDL_CondSignal(q->changed);
}

/* Closing ends the wait only once every queued write has finished. An error wakes a producer awaiting space. */
static int SDLCALL Replay_OutputWorker(void *arg) {
    replayOutput_t *q = arg;
    SDL_LockMutex(q->lock);
    while (!q->failed) {
        if (!q->count) {
            if (q->closing) break;
            Replay_WaitOutput(q);
            continue;
        }
        replayBlock_t const *block = &q->blocks[q->first];
        SDL_UnlockMutex(q->lock);
        bool const ok = Replay_WriteBlock(q->file, block->data, block->size);
        SDL_LockMutex(q->lock);
        if (!ok) q->failed = true;
        q->first = (q->first + 1) % BZ_REPLAY_BLOCKS;
        q->count--;
        SDL_CondSignal(q->changed);
    }
    SDL_UnlockMutex(q->lock);
    return 0;
}

static void Replay_FreeOutput(replayOutput_t *q) {
    if (q->changed) SDL_DestroyCond(q->changed);
    if (q->lock) SDL_DestroyMutex(q->lock);
    free(q);
}

/* The initial header has been accepted. From here until the join the file belongs to this worker alone. */
void Replay_StartOutput(replayWriter_t *w) {
    replayOutput_t *q = calloc(1, sizeof(*q));
    if (q) {
        q->file = w->file;
        q->lock = SDL_CreateMutex();
        q->changed = SDL_CreateCond();
        if (q->lock && q->changed) q->thread = SDL_CreateThread(Replay_OutputWorker, "replay-write", q);
        if (q->thread) {
            w->output = q;
            return;
        }
    }
    /* TODO: A machine without a worker can still save the replay by writing on the recording thread. */
    fprintf(stderr, "Replay: no disk worker (%s), writing synchronously\n", q ? SDL_GetError() : "out of memory");
    if (q) Replay_FreeOutput(q);
}

/* Apply backpressure only when the entire bounded queue is in use. Never skip or overtake a block. */
void Replay_Output(replayWriter_t *w, uint32_t size) {
    replayOutput_t *q = w->output;
    if (!q) {
        w->failed = !Replay_WriteBlock(w->file, w->out, size);
        return;
    }
    SDL_LockMutex(q->lock);
    while (q->count == BZ_REPLAY_BLOCKS && !q->failed) Replay_WaitOutput(q);
    if (q->failed) w->failed = true;
    else {
        replayBlock_t *block = &q->blocks[(q->first + q->count) % BZ_REPLAY_BLOCKS];
        block->size = size;
        memcpy(block->data, w->out, size);
        q->count++;
        SDL_CondSignal(q->changed);
    }
    SDL_UnlockMutex(q->lock);
}

/* Return the stream to Replay_Close before it seeks back to the header, even after a deflate or disk error. */
void Replay_DrainOutput(replayWriter_t *w) {
    replayOutput_t *q = w->output;
    if (!q) return;
    SDL_LockMutex(q->lock);
    q->closing = true;
    SDL_CondSignal(q->changed);
    SDL_UnlockMutex(q->lock);
    SDL_WaitThread(q->thread, NULL);
    if (q->failed) w->failed = true;
    Replay_FreeOutput(q);
    w->output = NULL;
}
