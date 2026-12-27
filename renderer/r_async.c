/*
 * r_async.c — Game-neutral background decode worker pool for models and textures (#2308).
 *
 * Workers run archive reads (thread-safe FS_ReadFile), BLP/STB/PCX image decode,
 * and game-hooked model parse/vertex packing off the main thread. The main thread
 * drains completed payloads in R_PollAsyncLoads within a per-frame budget to
 * upload GL textures/buffers and deliver callbacks without mid-game hitches.
 */
#include "r_local.h"
#include "r_async.h"
#include "r_blp.h"
#include <stdlib.h>

#define R_ASYNC_MAX_WORKERS 4 // threads; decodes models/textures in parallel without starving simulation or rendering

typedef enum {
    R_ASYNC_JOB_MODEL,
    R_ASYNC_JOB_TEXTURE,
} rAsyncJobKind_t;

typedef struct rAsyncJob_s {
    rAsyncJobKind_t kind;
    bool optional;
    uint32_t generation;
    PATHSTR filename;
    assetScopeSnapshot_t scope;
    assetCandidates_t tex_candidates;
    decodedTexture_t dec_tex;
    decodedModel_t *dec_model;
    void (*model_done)(model_t *, void *);
    void (*tex_done)(texture_t *, void *);
    void *ud;
    struct rAsyncJob_s *next;
} rAsyncJob_t;

static struct {
    SDL_mutex *lock;
    SDL_cond *work_cond;
    SDL_cond *done_cond;
    SDL_Thread *workers[R_ASYNC_MAX_WORKERS];
    uint32_t worker_count;
    uint32_t active_workers;
    uint32_t generation;
    bool initialized;
    bool shutting_down;
    rAsyncJob_t *pending_head, *pending_tail;
    rAsyncJob_t *ready_head, *ready_tail;
    rWork_t *work_head, *work_tail;
} r_async;

static bool R_AsyncPathHasExt(cstring_t path, cstring_t ext) {
    size_t plen = path ? strlen(path) : 0, elen = ext ? strlen(ext) : 0;
    return plen >= elen && !strcasecmp(path + plen - elen, ext);
}

/* Decode raw texture file bytes on a worker thread (no GL calls). Takes ownership of buffer. */
static void R_DecodeTextureBytes(void *buffer, uint32_t fileSize, cstring_t textureFilename,
                                 cstring_t load_path, decodedTexture_t *out) {
    uint32_t const magic = fileSize >= sizeof(uint32_t) ? *(uint32_t *)buffer : 0;
    bool ok = false;

    out->found = true;
    snprintf(out->load_path, sizeof(out->load_path), "%s", load_path ? load_path : "");
    switch (magic) {
        case ID_BLP1:
            ok = R_DecodeTextureBLP1(buffer, fileSize, textureFilename, out);
            ri.FS_FreeFile(buffer);
            break;
        case ID_BLP2:
        case ID_DDS:
            /* Keep raw archive bytes for main-thread GL upload; archive read/inflate already ran off-thread. */
            out->raw_magic = magic;
            out->raw_data = buffer;
            out->raw_size = fileSize;
            ok = true;
            break;
        default:
            if (R_IsTexturePCX(buffer, fileSize) || R_AsyncPathHasExt(load_path, ".pcx"))
                ok = R_DecodeTexturePCX(buffer, fileSize, out);
            else if (R_AsyncPathHasExt(load_path, ".tga") || R_AsyncPathHasExt(load_path, ".png") ||
                     R_AsyncPathHasExt(load_path, ".jpg") || R_AsyncPathHasExt(load_path, ".jpeg"))
                ok = R_DecodeTextureSTB(buffer, fileSize, out);
            ri.FS_FreeFile(buffer);
            break;
    }
    if (!ok) out->decode_failed = true;
}

/* Resolve candidates and decode the first hit on a worker thread. Skips I/O if already resident in r_image_cache. */
void R_DecodeTextureCandidates(assetCandidates_t const *candidates, cstring_t textureFilename, decodedTexture_t *out) {
    memset(out, 0, sizeof(*out));
    if (!candidates || !candidates->count || !textureFilename || !*textureFilename) return;
    FOR_LOOP(i, candidates->count) {
        if (R_TextureIsCached(candidates->path[i])) {
            out->already_cached = true;
            out->found = true;
            out->winner_index = i;
            snprintf(out->resolved_path, sizeof(out->resolved_path), "%s", candidates->path[i]);
            return;
        }
    }
    FOR_LOOP(i, candidates->count) {
        void *buffer = NULL;
        PATHSTR load_path = { 0 };
        int const fileSize = R_ReadTextureFile(candidates->path[i], load_path, &buffer);
        if (fileSize < 0 || !buffer) continue;
        out->winner_index = i;
        snprintf(out->resolved_path, sizeof(out->resolved_path), "%s", candidates->path[i]);
        R_DecodeTextureBytes(buffer, (uint32_t)fileSize, candidates->path[i], load_path, out);
        return;
    }
}

/* Commit a worker-decoded texture on the main thread, mirroring R_LoadTexture's caching, aliasing and diagnostics. */
texture_t *R_CommitDecodedTexture(cstring_t textureFilename, assetCandidates_t const *candidates, decodedTexture_t *dec) {
    texture_t *texture = NULL;
    if (!textureFilename || !*textureFilename) {
        R_FreeDecodedTexture(dec);
        return tr.texture[TEX_PLACEHOLDER];
    }
    if (candidates) {
        FOR_LOOP(i, candidates->count) {
            texture = R_FindLoadedTexture(candidates->path[i]);
            if (texture) {
                R_FreeDecodedTexture(dec);
                if (i && candidates->scoped) R_CacheLoadedTexture(candidates->path[0], texture);
                return texture;
            }
        }
    }
    if (!dec || !dec->found) {
        R_FreeDecodedTexture(dec);
        fprintf(stderr, "R_LoadTexture: not found: %s\n", textureFilename);
        R_CacheLoadedTexture(textureFilename, tr.texture[TEX_PLACEHOLDER]);
        if (candidates && candidates->scoped) R_CacheLoadedTexture(candidates->path[0], tr.texture[TEX_PLACEHOLDER]);
        return tr.texture[TEX_PLACEHOLDER];
    }
    if (dec->already_cached) {
        R_FreeDecodedTexture(dec);
        return R_LoadTexture(textureFilename);
    }
    if (dec->decode_failed) {
        fprintf(stderr, "Unknown texture format in file %s\n", dec->load_path[0] ? dec->load_path : textureFilename);
        R_FreeDecodedTexture(dec);
        texture = tr.texture[TEX_PLACEHOLDER];
    } else {
        texture = R_UploadDecodedTexture(dec);
        if (!texture) texture = tr.texture[TEX_PLACEHOLDER];
    }
    cstring_t const key = dec->resolved_path[0] ? dec->resolved_path : textureFilename;
    R_CacheLoadedTexture(key, texture);
    if (candidates && candidates->scoped && dec->winner_index)
        R_CacheLoadedTexture(candidates->path[0], texture);
    return texture;
}

static void R_FreeAsyncJob(rAsyncJob_t *job) {
    if (!job) return;
    if (job->kind == R_ASYNC_JOB_TEXTURE) R_FreeDecodedTexture(&job->dec_tex);
    else if (job->dec_model) R_FreeDecodedModel(job->dec_model);
    free(job);
}

static void R_FreeAsyncList(rAsyncJob_t *head) {
    while (head) {
        rAsyncJob_t *next = head->next;
        R_FreeAsyncJob(head);
        head = next;
    }
}

static void R_PushReadyLocked(rAsyncJob_t *job) {
    job->next = NULL;
    if (r_async.ready_tail) r_async.ready_tail->next = job;
    else r_async.ready_head = job;
    r_async.ready_tail = job;
}

static int R_AsyncWorkerMain(void *unused) {
    (void)unused;
    for (;;) {
        SDL_LockMutex(r_async.lock);
        while (!r_async.pending_head && !r_async.work_head && !r_async.shutting_down)
            SDL_CondWait(r_async.work_cond, r_async.lock);
        if (r_async.work_head) { /* also while shutting down: its owner may be waiting */
            rWork_t *work = r_async.work_head;
            r_async.work_head = work->next;
            if (!r_async.work_head) r_async.work_tail = NULL;
            work->next = NULL, work->state = R_WORK_RUNS;
            SDL_UnlockMutex(r_async.lock);
            work->run(work->ud);
            SDL_LockMutex(r_async.lock);
            work->state = R_WORK_DONE;
            SDL_CondBroadcast(r_async.done_cond);
            SDL_UnlockMutex(r_async.lock);
            continue;
        }
        if (r_async.shutting_down) {
            SDL_UnlockMutex(r_async.lock);
            return 0;
        }
        rAsyncJob_t *job = r_async.pending_head;
        r_async.pending_head = job->next;
        if (!r_async.pending_head) r_async.pending_tail = NULL;
        job->next = NULL;
        if (job->generation != r_async.generation) {
            SDL_UnlockMutex(r_async.lock);
            free(job);
            continue;
        }
        r_async.active_workers++;
        SDL_UnlockMutex(r_async.lock);

        if (job->kind == R_ASYNC_JOB_TEXTURE)
            R_DecodeTextureCandidates(&job->tex_candidates, job->filename, &job->dec_tex);
        else
            job->dec_model = R_DecodeModel(job->filename, &job->scope, job->optional);

        SDL_LockMutex(r_async.lock);
        r_async.active_workers--;
        R_PushReadyLocked(job);
        SDL_CondBroadcast(r_async.done_cond);
        SDL_UnlockMutex(r_async.lock);
    }
}

static bool R_EnsureAsyncPool(void) {
    if (!R_CvarEnabled("r_async_load", "1")) return false;
    if (r_async.initialized) return r_async.worker_count > 0;
    r_async.lock = SDL_CreateMutex();
    r_async.work_cond = SDL_CreateCond();
    r_async.done_cond = SDL_CreateCond();
    if (!r_async.lock || !r_async.work_cond || !r_async.done_cond) {
        if (r_async.lock) SDL_DestroyMutex(r_async.lock);
        if (r_async.work_cond) SDL_DestroyCond(r_async.work_cond);
        if (r_async.done_cond) SDL_DestroyCond(r_async.done_cond);
        memset(&r_async, 0, sizeof(r_async));
        return false;
    }
    r_async.generation = 1;
    r_async.initialized = true;
    int const cpus = SDL_GetCPUCount();
    uint32_t const want = (uint32_t)MIN(R_ASYNC_MAX_WORKERS, MAX(1, cpus / 2));
    FOR_LOOP(i, want) {
        SDL_Thread *t = SDL_CreateThread(R_AsyncWorkerMain, "asset-decode", NULL);
        if (!t) break;
        r_async.workers[r_async.worker_count++] = t;
    }
    if (!r_async.worker_count) {
        R_ShutdownAsync();
        return false;
    }
    return true;
}

static void R_EnqueueJob(rAsyncJob_t *job) {
    SDL_LockMutex(r_async.lock);
    job->generation = r_async.generation;
    job->next = NULL;
    if (r_async.pending_tail) r_async.pending_tail->next = job;
    else r_async.pending_head = job;
    r_async.pending_tail = job;
    SDL_CondSignal(r_async.work_cond);
    SDL_UnlockMutex(r_async.lock);
}

void R_QueueWork(rWork_t *work) {
    work->next = NULL;
    if (!R_EnsureAsyncPool()) {
        work->run(work->ud);
        work->state = R_WORK_DONE;
        return;
    }
    SDL_LockMutex(r_async.lock);
    work->state = R_WORK_WAITS;
    if (r_async.work_tail) r_async.work_tail->next = work;
    else r_async.work_head = work;
    r_async.work_tail = work;
    SDL_CondSignal(r_async.work_cond);
    SDL_UnlockMutex(r_async.lock);
}

bool R_WorkDone(rWork_t const *work) {
    if (!r_async.initialized) return work->state == R_WORK_DONE;
    SDL_LockMutex(r_async.lock);
    bool const done = work->state == R_WORK_DONE;
    SDL_UnlockMutex(r_async.lock);
    return done;
}

void R_FinishWork(rWork_t *work) {
    if (!r_async.initialized) return; /* the pool ends with nothing left in it */
    SDL_LockMutex(r_async.lock);
    if (work->state == R_WORK_WAITS) {
        rWork_t *before = NULL;
        for (rWork_t *other = r_async.work_head; other != work; other = other->next) before = other;
        if (before) before->next = work->next;
        else r_async.work_head = work->next;
        if (r_async.work_tail == work) r_async.work_tail = before;
        work->next = NULL, work->state = R_WORK_DONE;
        SDL_UnlockMutex(r_async.lock);
        work->run(work->ud);
        return;
    }
    while (work->state == R_WORK_RUNS) SDL_CondWait(r_async.done_cond, r_async.lock);
    SDL_UnlockMutex(r_async.lock);
}

bool R_QueueModelLoad(cstring_t filename, bool optional, void (*on_done)(model_t *model, void *ud), void *ud) {
    if (!filename || !*filename || !R_EnsureAsyncPool()) return false;
    rAsyncJob_t *job = calloc(1, sizeof(*job));
    if (!job) return false;
    job->kind = R_ASYNC_JOB_MODEL;
    job->optional = optional;
    snprintf(job->filename, sizeof(job->filename), "%s", filename);
    R_SnapshotAssetScope(&job->scope);
    job->model_done = on_done;
    job->ud = ud;
    R_EnqueueJob(job);
    return true;
}

bool R_QueueTextureLoad(cstring_t filename, void (*on_done)(texture_t *texture, void *ud), void *ud) {
    if (!filename || !*filename || !R_EnsureAsyncPool()) return false;
    rAsyncJob_t *job = calloc(1, sizeof(*job));
    if (!job) return false;
    job->kind = R_ASYNC_JOB_TEXTURE;
    snprintf(job->filename, sizeof(job->filename), "%s", filename);
    R_AssetCandidates(filename, &job->tex_candidates);
    job->tex_done = on_done;
    job->ud = ud;
    R_EnqueueJob(job);
    return true;
}

/* Only the main thread changes it. */
uint32_t R_AsyncGeneration(void) { return r_async.generation; }

static bool R_StepModel(rAsyncJob_t *job) {
    R_LoadBegins();
    bool const stepped = R_StepDecodedModel(job->dec_model);
    R_LoadEnds(job->filename);
    return stepped;
}

/* Upload ready decoded assets on the main thread, respecting budget_ms (>0) after at least one upload. A model takes as
 * many turns as it has textures, and is there after the last. */
uint32_t R_PollAsyncLoads(double budget_ms) {
    uint32_t completed = 0;
    if (!r_async.initialized) return 0;
    uint64_t const freq = budget_ms > 0.0 ? SDL_GetPerformanceFrequency() : 0;
    uint64_t const start = freq ? SDL_GetPerformanceCounter() : 0;

    for (;;) {
        SDL_LockMutex(r_async.lock);
        rAsyncJob_t *job = r_async.ready_head;
        uint32_t const gen = r_async.generation;
        if (job) {
            r_async.ready_head = job->next;
            if (!r_async.ready_head) r_async.ready_tail = NULL;
            job->next = NULL;
        }
        SDL_UnlockMutex(r_async.lock);
        if (!job) break;

        if (job->generation != gen) {
            R_FreeAsyncJob(job);
            continue;
        }
        if (job->kind == R_ASYNC_JOB_TEXTURE) {
            R_LoadBegins();
            texture_t *tex = R_CommitDecodedTexture(job->filename, &job->tex_candidates, &job->dec_tex);
            R_LoadEnds(job->filename);
            void (*cb)(texture_t *, void *) = job->tex_done;
            void *ud = job->ud;
            free(job);
            if (cb) cb(tex, ud);
        } else if (freq && job->dec_model && R_StepModel(job)) {
            SDL_LockMutex(r_async.lock); /* first again: its other textures, or the rest of it */
            if (!(job->next = r_async.ready_head)) r_async.ready_tail = job;
            r_async.ready_head = job;
            SDL_UnlockMutex(r_async.lock);
        } else {
            PATHSTR resolved = { 0 };
            R_LoadBegins();
            model_t *m = job->dec_model ? R_FinalizeDecodedModel(job->dec_model, resolved, sizeof(resolved)) : NULL;
            job->dec_model = NULL;
            model_t *reg = R_RegisterLoadedModelEntry(job->filename, resolved, m, job->optional);
            R_LoadEnds(job->filename);
            void (*cb)(model_t *, void *) = job->model_done;
            void *ud = job->ud;
            free(job);
            if (cb) cb(reg, ud);
        }
        completed++;
        if (freq && ((double)(SDL_GetPerformanceCounter() - start) * 1000.0 / (double)freq) >= budget_ms)
            break;
    }
    return completed;
}

void R_FlushAsyncLoads(void) {
    if (!r_async.initialized) return;
    for (;;) {
        R_PollAsyncLoads(0.0);
        SDL_LockMutex(r_async.lock);
        if (!r_async.pending_head && !r_async.ready_head && !r_async.active_workers) {
            SDL_UnlockMutex(r_async.lock);
            return;
        }
        if (!r_async.ready_head) SDL_CondWait(r_async.done_cond, r_async.lock);
        SDL_UnlockMutex(r_async.lock);
    }
}

void R_CancelAsyncLoads(void) {
    rAsyncJob_t *pending, *ready;
    if (!r_async.initialized) return;
    SDL_LockMutex(r_async.lock);
    if (++r_async.generation == 0) r_async.generation = 1;
    pending = r_async.pending_head;
    r_async.pending_head = r_async.pending_tail = NULL;
    while (r_async.active_workers > 0) SDL_CondWait(r_async.done_cond, r_async.lock);
    ready = r_async.ready_head;
    r_async.ready_head = r_async.ready_tail = NULL;
    SDL_UnlockMutex(r_async.lock);
    R_FreeAsyncList(pending);
    R_FreeAsyncList(ready);
}

void R_ShutdownAsync(void) {
    if (!r_async.initialized) return;
    R_CancelAsyncLoads();
    SDL_LockMutex(r_async.lock);
    r_async.shutting_down = true;
    SDL_CondBroadcast(r_async.work_cond);
    SDL_UnlockMutex(r_async.lock);
    FOR_LOOP(i, r_async.worker_count) SDL_WaitThread(r_async.workers[i], NULL);
    R_FreeAsyncList(r_async.pending_head);
    R_FreeAsyncList(r_async.ready_head);
    SDL_DestroyCond(r_async.work_cond);
    SDL_DestroyCond(r_async.done_cond);
    SDL_DestroyMutex(r_async.lock);
    memset(&r_async, 0, sizeof(r_async));
}
