#ifndef r_async_h
#define r_async_h

/*
 * Two-stage (CPU decode on worker thread -> GL upload on main thread) asset
 * loading for the game-neutral renderer (#2308).
 *
 * Worker threads read archives/files via thread-safe ri.FS_ReadFile, decode
 * textures (BLP1/STB/PCX) and parse/pack model geometry via game renderer
 * hooks without touching OpenGL or main-thread registries. Main-thread
 * R_PollAsyncLoads uploads completed payloads within a per-frame time budget.
 */

#include "r_local.h"

#define R_DECODED_MAX_MIPS 16u // BLP1/BLP2 mip header arrays hold 16 levels

typedef struct {
    void *pixels;
    uint32_t width, height, level;
    PIXELFORMAT format;
    bool stb_owned; /* freed with stbi_image_free rather than ri.MemFree */
} decodedMip_t;

/* Pure-CPU decoded texture produced on a worker thread and uploaded on the main thread. */
typedef struct {
    uint32_t width, height, mip_count;
    decodedMip_t mips[R_DECODED_MAX_MIPS];
    bool generate_mips;  /* STB images have no authored mip chain: call glGenerateMipmap on upload */
    bool found;          /* file resolved in at least one candidate layer */
    bool already_cached; /* a candidate was already resident when the worker checked the cache */
    bool decode_failed;  /* file existed, but format was unknown or corrupt */
    uint32_t raw_magic;  /* ID_BLP2 or ID_DDS when raw_data is deferred to GL upload */
    void *raw_data;      /* archive bytes retained only for BLP2/DDS direct upload */
    uint32_t raw_size;
    uint32_t winner_index;
    PATHSTR resolved_path;
    PATHSTR load_path;
} decodedTexture_t;

/* Immutable archive-scope snapshot captured on the main thread when a job is queued. */
typedef struct {
    PATHSTR map_scope;
} assetScopeSnapshot_t;

typedef struct decodedModel_s decodedModel_t;

/* Pure-CPU texture decoders (safe on worker threads; no GL calls). */
bool R_DecodeTextureBLP1(handle_t data, uint32_t filesize, cstring_t texture_name, decodedTexture_t *out);
bool R_DecodeTexturePCX(handle_t data, uint32_t filesize, decodedTexture_t *out);
bool R_DecodeTextureSTB(handle_t data, uint32_t filesize, decodedTexture_t *out);
void R_FreeDecodedTexture(decodedTexture_t *dec);
texture_t *R_UploadDecodedTexture(decodedTexture_t *dec);
void R_DecodeTextureCandidates(assetCandidates_t const *candidates, cstring_t textureFilename, decodedTexture_t *out);
texture_t *R_CommitDecodedTexture(cstring_t textureFilename, assetCandidates_t const *candidates, decodedTexture_t *dec);

/* Thread-safe texture cache probe and main-thread registration helpers (r_texture.c). */
bool R_TextureIsCached(cstring_t name);
texture_t *R_FindCachedTexture(cstring_t textureFilename);
int R_RegisterTextureHandle(texture_t *tex);

/* Model cache lookup, commit, and scope snapshotting (r_model.c). */
void R_SnapshotAssetScope(assetScopeSnapshot_t *out);
void R_AssetCandidatesFromScope(cstring_t asset, assetScopeSnapshot_t const *scope, assetCandidates_t *out);
model_t *R_FindCachedModel(cstring_t modelFilename);
model_t *R_RegisterLoadedModelEntry(cstring_t modelFilename, cstring_t resolvedPath, model_t *model, bool optional);

/* Game-renderer two-stage model hooks (implemented in games/<game>/renderer/). */
decodedModel_t *R_DecodeModel(cstring_t modelFilename, assetScopeSnapshot_t const *scope, bool optional);
model_t *R_FinalizeDecodedModel(decodedModel_t *decoded, string_t resolvedPath, uint32_t resolvedPathSize);
bool R_StepDecodedModel(decodedModel_t *decoded); /* one texture of it on the main thread; false: none is left */
void R_FreeDecodedModel(decodedModel_t *decoded);

/* Any other work for the pool, done before the loads that wait. The owner keeps the struct in place and asks for its end;
 * what `run` touches is the worker's until then. */
typedef struct rWork_s {
    void (*run)(void *ud);
    void *ud;
    enum { R_WORK_IDLE, R_WORK_WAITS, R_WORK_RUNS, R_WORK_DONE } state;
    struct rWork_s *next;
} rWork_t;
void R_QueueWork(rWork_t *work);  /* without a pool it runs here and now */
bool R_WorkDone(rWork_t const *work);
void R_FinishWork(rWork_t *work); /* waits for it, or does it here if no worker has begun */

/* Async worker pool API (r_async.c; exposed to client via refExport_t). */
bool R_QueueModelLoad(cstring_t filename, bool optional, void (*on_done)(model_t *model, void *ud), void *ud);
bool R_QueueTextureLoad(cstring_t filename, void (*on_done)(texture_t *texture, void *ud), void *ud);
uint32_t R_PollAsyncLoads(double budget_ms);
uint32_t R_AsyncGeneration(void); /* a load whose generation is over never calls back; 0 before the first load */
void R_FlushAsyncLoads(void);
void R_CancelAsyncLoads(void);
void R_ShutdownAsync(void);

#endif
