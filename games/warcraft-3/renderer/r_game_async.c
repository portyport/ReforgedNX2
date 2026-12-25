/*
 * r_game_async.c — Warcraft III two-stage (worker CPU decode -> main-thread GL upload)
 * MDX model loader (#2308). Keeps all MDLX format details inside the game renderer.
 */
#include "renderer/r_local.h"
#include "renderer/r_async.h"
#include "renderer/r_game.h"
#include "mdx/r_mdx_classic.h"
#include "mdx/r_mdx_popcorn.h"
#include <ctype.h>
#include <stdlib.h>

typedef struct {
    assetCandidates_t candidates;
    decodedTexture_t dec;
    bool active;
} wc3DecodedModelTex_t;

struct decodedModel_s {
    mdxModel_t *mdx;
    struct decodedModel_s *classic; /* the companion that brings its effects, or NULL */
    mdxGeometryPack_t geom;
    wc3DecodedModelTex_t *textures;
    uint32_t num_textures;
    PATHSTR resolved_path;
};

static bool W3_AsyncEndsWithMdl(cstring_t path) {
    size_t const len = path ? strlen(path) : 0;
    return len >= 4 && !strcasecmp(path + len - 4, ".mdl");
}

/* Read one candidate MDX path with the same stem/digit/.mdx retry semantics as R_LoadModel. */
static void *W3_ReadModelCandidate(cstring_t candidate, uint32_t *out_size, bool *out_bad_format, char bad_tag[4]) {
    void *buffer = NULL;
    int fileSize = ri.FS_ReadFile(candidate, &buffer);

    if (fileSize < 0) {
        PATHSTR alt = { 0 };
        cstring_t dot = strrchr(candidate, '.');
        cstring_t stem_end = dot ? dot : candidate + strlen(candidate);
        if (stem_end > candidate && isdigit((unsigned char)*(stem_end - 1))) stem_end--;
        size_t stem_len = MIN((size_t)(stem_end - candidate), sizeof(alt) - 5);
        memcpy(alt, candidate, stem_len);
        memcpy(alt + stem_len, ".mdx", 5);
        fileSize = ri.FS_ReadFile(alt, &buffer);
    }
    if (fileSize < 0 || !buffer) return NULL;
    if ((uint32_t)fileSize >= sizeof(uint32_t) && *(uint32_t *)buffer == ID_MDLX) {
        *out_size = (uint32_t)fileSize;
        return buffer;
    }
    if (W3_AsyncEndsWithMdl(candidate)) {
        PATHSTR alt = { 0 };
        size_t stem_len = MIN(strlen(candidate) - 4, sizeof(alt) - 5);
        memcpy(alt, candidate, stem_len);
        memcpy(alt + stem_len, ".mdx", 5);
        ri.FS_FreeFile(buffer);
        buffer = NULL;
        fileSize = ri.FS_ReadFile(alt, &buffer);
        if (fileSize >= (int)sizeof(uint32_t) && buffer && *(uint32_t *)buffer == ID_MDLX) {
            *out_size = (uint32_t)fileSize;
            return buffer;
        }
        if (buffer) ri.FS_FreeFile(buffer);
        return NULL;
    }
    if (out_bad_format) *out_bad_format = true;
    if (bad_tag) memcpy(bad_tag, buffer, MIN((size_t)fileSize, 4u));
    ri.FS_FreeFile(buffer);
    return NULL;
}

/* Worker-thread pure-CPU model decode: reads MDLX, parses blocks, packs vertices/UVs, and decodes all
 * uncached textures (BLP1/STB/PCX) without calling OpenGL or mutating main-thread renderer state. */
static decodedModel_t *W3_DecodeModel(cstring_t modelFilename, assetScopeSnapshot_t const *scope, mdxModel_t *parent);

/* The Classic version of a model whose effects are PopcornFX's. */
static decodedModel_t *W3_DecodeClassic(mdxModel_t *mdx, cstring_t path, assetScopeSnapshot_t const *scope) {
    PATHSTR name;
    if (!MDLX_WantsClassic(mdx, path)) return NULL;
    snprintf(name, sizeof(name), CLASSIC_ART_PREFIX "%s", path);
    return W3_DecodeModel(name, scope, mdx);
}

decodedModel_t *R_DecodeModel(cstring_t modelFilename, assetScopeSnapshot_t const *scope, bool optional) {
    (void)optional;
    return W3_DecodeModel(modelFilename, scope, NULL);
}

/* `parent` is the model this one is read for as its companion. */
static decodedModel_t *W3_DecodeModel(cstring_t modelFilename, assetScopeSnapshot_t const *scope, mdxModel_t *parent) {
    assetCandidates_t candidates;
    void *buffer = NULL;
    uint32_t fileSize = 0;
    PATHSTR winner = { 0 };
    bool bad_format = false;
    char bad_tag[4] = { 0 };

    if (!modelFilename || !*modelFilename) return NULL;
    R_AssetCandidatesFromScope(modelFilename, scope, &candidates);
    FOR_LOOP(i, candidates.count) {
        buffer = W3_ReadModelCandidate(candidates.path[i], &fileSize, &bad_format, bad_tag);
        if (buffer) {
            snprintf(winner, sizeof(winner), "%s", candidates.path[i]);
            break;
        }
        if (bad_format) {
            fprintf(stderr, "Unknown model format %.4s in file %s\n", bad_tag, candidates.path[i]);
            return NULL;
        }
    }
    if (!buffer) return NULL;

    mdxModel_t *mdx = R_ParseModelMDLX_CPU(buffer, fileSize);
    ri.FS_FreeFile(buffer);
    if (!mdx) return NULL;
    if (parent && !MDLX_FitClassic(parent, mdx, modelFilename + strlen(CLASSIC_ART_PREFIX))) {
        MDLX_FreeParsedCPU(mdx);
        ri.MemFree(mdx);
        return NULL;
    }

    decodedModel_t *dec = calloc(1, sizeof(*dec));
    if (!dec) {
        MDLX_FreeParsedCPU(mdx);
        ri.MemFree(mdx);
        return NULL;
    }
    dec->mdx = mdx;
    snprintf(dec->resolved_path, sizeof(dec->resolved_path), "%s", winner);
    dec->classic = W3_DecodeClassic(mdx, winner, scope);
    MDX_PackBuffersCPU(mdx, &dec->geom);

    if (mdx->num_textures > 0 && mdx->textures) {
        dec->num_textures = (uint32_t)mdx->num_textures;
        dec->textures = calloc(dec->num_textures, sizeof(*dec->textures));
        if (dec->textures) {
            FOR_LOOP(i, dec->num_textures) {
                cstring_t tpath = mdx->textures[i].path;
                bool dup = false;
                if (!tpath[0]) continue;
                FOR_LOOP(j, i) {
                    if (mdx->textures[j].path[0] && !strcasecmp(mdx->textures[j].path, tpath)) {
                        dup = true;
                        break;
                    }
                }
                if (dup) continue;
                R_AssetCandidatesFromScope(tpath, scope, &dec->textures[i].candidates);
                R_DecodeTextureCandidates(&dec->textures[i].candidates, tpath, &dec->textures[i].dec);
                dec->textures[i].active = true;
            }
        }
    }
    return dec;
}

void R_FreeDecodedModel(decodedModel_t *decoded) {
    if (!decoded) return;
    R_FreeDecodedModel(decoded->classic);
    if (decoded->textures) {
        FOR_LOOP(i, decoded->num_textures) R_FreeDecodedTexture(&decoded->textures[i].dec);
        free(decoded->textures);
    }
    MDX_FreeGeometryPack(&decoded->geom);
    if (decoded->mdx) {
        MDLX_FreeParsedCPU(decoded->mdx);
        ri.MemFree(decoded->mdx);
    }
    free(decoded);
}

/* A Reforged unit has some eight large textures: all of them in one frame were 14 ms of it on a fast PC. They go into the
 * cache one by one, and R_FinalizeDecodedModel finds them there. */
bool R_StepDecodedModel(decodedModel_t *decoded) {
    if (!decoded || !decoded->mdx) return false;
    FOR_LOOP(i, decoded->textures ? decoded->num_textures : 0) {
        if (!decoded->textures[i].active) continue;
        bool const streamed = R_StreamLoads(true);
        R_CommitDecodedTexture(decoded->mdx->textures[i].path, &decoded->textures[i].candidates, &decoded->textures[i].dec);
        R_StreamLoads(streamed);
        decoded->textures[i].active = false;
        return true;
    }
    return R_StepDecodedModel(decoded->classic);
}

/* Main-thread finalize: uploads decoded textures & VBOs/VAOs to GL, prepares instancing, returns model_t. */
model_t *R_FinalizeDecodedModel(decodedModel_t *decoded, string_t resolvedPath, uint32_t resolvedPathSize) {
    if (!decoded || !decoded->mdx) {
        R_FreeDecodedModel(decoded);
        return NULL;
    }
    mdxModel_t *mdx = decoded->mdx;
    if (resolvedPath && resolvedPathSize)
        snprintf(resolvedPath, resolvedPathSize, "%s", decoded->resolved_path);

    bool const streamed = R_StreamLoads(true); /* they go when no model holds them: R_TrimTextures */
    FOR_LOOP(i, (uint32_t)mdx->num_textures) {
        mdxTexture_t *tex = &mdx->textures[i];
        if (!tex->path[0]) {
            tex->texid = -1;
            continue;
        }
        texture_t *loaded = NULL;
        if (decoded->textures && i < decoded->num_textures && decoded->textures[i].active)
            loaded = R_CommitDecodedTexture(tex->path, &decoded->textures[i].candidates, &decoded->textures[i].dec);
        else
            loaded = R_LoadTexture(tex->path);
        tex->texid = R_RegisterTextureHandle(loaded);
        tex->resolved = loaded ? R_FindTextureByID((uint32_t)tex->texid) : NULL;
        R_SetTextureWrap(tex->resolved, tex->nWrapping & 0x1, tex->nWrapping & 0x2);
    }
    R_StreamLoads(streamed);
    MDX_UploadBuffersGPU(mdx, &decoded->geom);
    MDLX_PrepareInstancing(mdx);
    MDLX_SharePopcorn(mdx);
    mdx->classic = R_FinalizeDecodedModel(decoded->classic, NULL, 0);
    decoded->classic = NULL;

    model_t *model = ri.MemAlloc(sizeof(model_t));
    model->mdx = mdx;
    model->modeltype = ID_MDLX;
    decoded->mdx = NULL;
    R_FreeDecodedModel(decoded);
    return model;
}

void R_LoadClassicEffects(mdxModel_t *mdx, cstring_t path) {
    assetScopeSnapshot_t scope;
    R_SnapshotAssetScope(&scope);
    mdx->classic = R_FinalizeDecodedModel(W3_DecodeClassic(mdx, path, &scope), NULL, 0);
}

void R_KeepModelTextures(model_t const *model, uint32_t generation) {
    if (model->modeltype != ID_MDLX || !model->mdx) return;
    FOR_LOOP(i, (uint32_t)model->mdx->num_textures) {
        texture_t *texture = (texture_t *)model->mdx->textures[i].resolved;
        if (texture) texture->kept = generation;
    }
    if (model->mdx->classic) R_KeepModelTextures(model->mdx->classic, generation);
}
