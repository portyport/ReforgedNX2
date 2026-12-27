#include "r_local.h"
#include "r_async.h"
#include "r_game.h"
#include <strings.h>

#define MAX_MOD_KNOWN (MAX_MODELS * 4)

typedef struct {
    PATHSTR name;
    model_t *model;
    uint32_t references;
    uint32_t registration_sequence;
} knownModel_t;

static knownModel_t mod_known[MAX_MOD_KNOWN];
static bool mod_shut; // R_ShutdownModels freed them all
static uint32_t mod_registration_sequence = 1;
static PATHSTR r_map_asset_scope;

/* Build map-scoped path candidate against an explicit scope string (safe on worker threads). */
static bool R_MapAssetCandidateForScope(cstring_t asset, cstring_t scope, string_t candidate, uint32_t candidate_size) {
    size_t scope_len;
    int written;

    if (!asset || !*asset || !candidate || candidate_size == 0 || !scope || !*scope) return false;
    scope_len = strlen(scope);
    if (strlen(asset) > scope_len && !strncasecmp(asset, scope, scope_len) &&
        (asset[scope_len] == '\\' || asset[scope_len] == '/')) return false;
    if (asset[0] == '/' || asset[0] == '\\' || (asset[0] && asset[1] == ':')) return false;
    written = snprintf(candidate, candidate_size, "%s\\%s", scope, asset);
    return written > 0 && (uint32_t)written < candidate_size;
}

/* A game renderer may install an archive/directory scope for map-local assets.
 * Shared model/texture caches use the resolved scoped path as their identity. */
bool R_MapAssetCandidate(cstring_t asset, string_t candidate, uint32_t candidate_size) {
    return R_MapAssetCandidateForScope(asset, r_map_asset_scope, candidate, candidate_size);
}

void R_SnapshotAssetScope(assetScopeSnapshot_t *out) {
    if (!out) return;
    snprintf(out->map_scope, sizeof(out->map_scope), "%s", r_map_asset_scope);
}

/* Shared asset lookup order using a snapshotted scope (safe on worker threads). */
void R_AssetCandidatesFromScope(cstring_t asset, assetScopeSnapshot_t const *scope, assetCandidates_t *out) {
    memset(out, 0, sizeof(*out));
    if (!asset || !*asset) return;
    out->scoped = scope && R_MapAssetCandidateForScope(asset, scope->map_scope, out->path[out->count], sizeof(out->path[0]));
    if (out->scoped) out->count++;
    if (R_GameAssetCandidate(asset, out->path[out->count], sizeof(out->path[0]))) out->count++;
    snprintf(out->path[out->count++], sizeof(out->path[0]), "%s", asset);
}

/* Shared asset lookup order: map import, then the game's archive layer, then base data. Retail WC3 has the
 * same precedence for the map archive, the tileset archive and War3(x).mpq. */
void R_AssetCandidates(cstring_t asset, assetCandidates_t *out) {
    assetScopeSnapshot_t snap;
    R_SnapshotAssetScope(&snap);
    R_AssetCandidatesFromScope(asset, &snap, out);
}

void R_SetMapAssetScope(cstring_t scope) {
    cstring_t next = scope ? scope : "";
    if (!strcmp(r_map_asset_scope, next)) return;
    R_CancelAsyncLoads();
    r_map_asset_scope[0] = '\0';
    if (*next) snprintf(r_map_asset_scope, sizeof(r_map_asset_scope), "%s", next);
}

/* Missing files remain valid cached handles, matching Quake II registration semantics. A NULL reason is a name the
 * game spells "no asset" with (R_GameNamesNoAsset): nothing is missing, so nothing is reported. */
static model_t *R_LoadEmptyModel(cstring_t modelFilename, cstring_t reason) {
    model_t *model;
    if (reason) fprintf(stderr, "R_LoadModel: %s: %s, using empty model\n", reason, modelFilename);
    model = ri.MemAlloc(sizeof(*model));
    memset(model, 0, sizeof(*model));
    return model;
}

static model_t *R_LoadRegisteredModelPath(cstring_t modelFilename, bool cache_missing) {
    knownModel_t *entry = NULL;
    model_t *model;

    FOR_LOOP(i, MAX_MOD_KNOWN) {
        if (mod_known[i].model && !strcasecmp(mod_known[i].name, modelFilename)) {
            mod_known[i].references++;
            mod_known[i].registration_sequence = mod_registration_sequence;
            return mod_known[i].model;
        }
        if (!entry && !mod_known[i].model) entry = &mod_known[i];
    }
    if (!entry) {
        ri.error("R_LoadModel: MAX_MOD_KNOWN (%u) reached", MAX_MOD_KNOWN);
        return cache_missing ? R_LoadEmptyModel(modelFilename, "model registry exhausted") : NULL;
    }
    R_LoadBegins();
    model = R_LoadModel(modelFilename);
    R_LoadEnds(modelFilename);
    if (!model && !cache_missing) return NULL;
    if (!model) model = R_LoadEmptyModel(modelFilename, R_GameNamesNoAsset(modelFilename) ? NULL : "not found");
    snprintf(entry->name, sizeof(entry->name), "%s", modelFilename);
    entry->model = model;
    entry->references = 1;
    mod_shut = false;
    entry->registration_sequence = mod_registration_sequence;
    return model;
}

/* Quake II keeps one renderer model entry per resolved filename and marks it during registration. */
model_t *R_LoadRegisteredModel(cstring_t modelFilename) {
    assetCandidates_t candidates;
    model_t *model;

    if (!modelFilename || !*modelFilename) return R_LoadEmptyModel("<empty>", "empty filename");
    R_AssetCandidates(modelFilename, &candidates);
    FOR_LOOP(i, candidates.count - 1) {
        model = R_LoadRegisteredModelPath(candidates.path[i], false);
        if (model) return model;
    }
    return R_LoadRegisteredModelPath(modelFilename, true);
}

/* Release drops caller ownership; stale resident images are reclaimed at the next registration boundary. After the
 * shutdown nothing is left to release: whoever still holds a model holds a freed one. */
void R_ReleaseRegisteredModel(model_t *model) {
    if (!model || mod_shut) return;
    FOR_LOOP(i, MAX_MOD_KNOWN)
        if (mod_known[i].model == model) {
            if (mod_known[i].references) mod_known[i].references--;
            return;
        }
    R_ReleaseModel(model);
}

/* A file of that name has new bytes (R_ForgetFile): the entry loses its name, so the next load reads the file again,
 * while whoever holds the model keeps a valid one. Unnamed, it leaves residency as any other once its references are
 * released, at the next registration boundary (R_FreeUnusedModels). */
void R_ForgetModel(cstring_t name) {
    FOR_LOOP(i, MAX_MOD_KNOWN) if (mod_known[i].model && !strcasecmp(mod_known[i].name, name)) mod_known[i].name[0] = '\0';
}

/* End-of-registration cleanup mirrors Mod_FreeUnused: only unreferenced, unmarked models leave residency. */
static void R_FreeUnusedModels(bool shutdown) {
    FOR_LOOP(i, MAX_MOD_KNOWN) {
        knownModel_t *entry = &mod_known[i];
        if (!entry->model || (!shutdown && (entry->references ||
            entry->registration_sequence == mod_registration_sequence))) continue;
        R_ReleaseModel(entry->model);
        memset(entry, 0, sizeof(*entry));
    }
}

void R_ForgetAllModels(void) {
    FOR_LOOP(i, MAX_MOD_KNOWN) mod_known[i].name[0] = '\0';
}

/* Before R_TrimTextures and R_ReclaimStreamedTextures: what the resident models draw with stays. */
void R_MarkModelTextures(uint32_t generation) {
    R_ForgetTextureSets();
    FOR_LOOP(i, MAX_MOD_KNOWN) if (mod_known[i].model) R_KeepModelTextures(mod_known[i].model, generation);
}

/* Fast cache-only lookup across scope candidates (no archive I/O or decode); increments reference on hit. */
model_t *R_FindCachedModel(cstring_t modelFilename) {
    assetCandidates_t candidates;
    if (!modelFilename || !*modelFilename) return NULL;
    R_AssetCandidates(modelFilename, &candidates);
    FOR_LOOP(c, candidates.count) {
        FOR_LOOP(i, MAX_MOD_KNOWN) {
            if (mod_known[i].model && !strcasecmp(mod_known[i].name, candidates.path[c])) {
                mod_known[i].references++;
                mod_known[i].registration_sequence = mod_registration_sequence;
                return mod_known[i].model;
            }
        }
    }
    return NULL;
}

/* Commit an asynchronously finalized model into mod_known (main thread). If another load registered the same
 * key while in flight, reuse the existing handle and release the duplicate. Optional misses return NULL without
 * caching an empty placeholder or logging a missing-asset error. */
model_t *R_RegisterLoadedModelEntry(cstring_t modelFilename, cstring_t resolvedPath, model_t *model, bool optional) {
    knownModel_t *entry = NULL;
    cstring_t key = resolvedPath && *resolvedPath ? resolvedPath : modelFilename;

    if (!key || !*key) {
        if (model) R_ReleaseModel(model);
        return optional ? NULL : R_LoadEmptyModel("<empty>", "empty filename");
    }
    FOR_LOOP(i, MAX_MOD_KNOWN) {
        if (mod_known[i].model && !strcasecmp(mod_known[i].name, key)) {
            if (model) R_ReleaseModel(model);
            mod_known[i].references++;
            mod_known[i].registration_sequence = mod_registration_sequence;
            return mod_known[i].model;
        }
        if (!entry && !mod_known[i].model) entry = &mod_known[i];
    }
    if (!model) {
        if (optional) return NULL;
        model = R_LoadEmptyModel(key, R_GameNamesNoAsset(key) ? NULL : "not found");
    }
    if (!entry) {
        ri.error("R_LoadModel: MAX_MOD_KNOWN (%u) reached", MAX_MOD_KNOWN);
        return model;
    }
    snprintf(entry->name, sizeof(entry->name), "%s", key);
    entry->model = model;
    entry->references = 1;
    mod_shut = false;
    entry->registration_sequence = mod_registration_sequence;
    return model;
}

/* Maps loaded from here on show the graphics the storage was last set to (FS_UseGraphics). Whoever holds an old model
 * or texture keeps it, under no name. */
bool R_FollowGraphics(void) {
    static int shown = -1;
    int const mode = ri.CvarString ? atoi(ri.CvarString("fs_graphics", "0")) * 2 + atoi(ri.CvarString("fs_reduced_violence", "0")) +
                                     (atoi(ri.CvarString("fs_quenching", "0")) + atoi(ri.CvarString("fs_classic_art", "0")) * 4) * 8 : 0;
    if (mode == shown) return false;
    bool const changed = shown >= 0;
    shown = mode;
    if (changed) R_ForgetAllTextures(), R_ForgetAllModels();
    return changed;
}

void R_RegisterMapAssets(cstring_t mapFileName) {
    R_CancelAsyncLoads();
    R_ClearEntityCameraParticleScenes();
    if (!mapFileName || !*mapFileName) R_SetMapAssetScope(NULL);
    mod_registration_sequence++;
    if (!mod_registration_sequence) mod_registration_sequence = 1;
    bool const changed = R_FollowGraphics();
    R_AdvanceTextureGeneration();
    if (mapFileName && *mapFileName) R_RegisterMap(mapFileName);
    R_FreeUnusedModels(false);
    int budget = ri.CvarString ? atoi(ri.CvarString("r_texture_budget", "1536")) : 1536;
#ifdef __SWITCH__
    budget = MIN(budget, 768); /* the console's one memory holds these beside a large map's 2 GB (docs/nx/vulkan.md#memory) */
#endif
    R_TrimTextures(changed ? 0 : (uint64_t)MAX(budget, 0) << 20);
    if (mapFileName && *mapFileName) R_GameMapReady();
}

void R_ShutdownModels(void) {
    R_ShutdownAsync();
    R_SetMapAssetScope(NULL);
    R_FreeUnusedModels(true);
    mod_shut = true;
}
