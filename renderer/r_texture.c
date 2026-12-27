#include "r_local.h"
#include "r_async.h"
#include "r_blp.h"
#include "common/sys_lock.h"
#include "stb/stb_image.h"
#include <ctype.h>

/* Asset references may retain a .tga source name after conversion to BLP; actual TGA files take precedence. */
int R_ReadTextureFile(cstring_t name, string_t path, void **buffer) {
    static cstring_t const exact[] = { ".blp", ".dds", ".pcx" };
    cstring_t ext = strrchr(name, '.');
    snprintf(path, sizeof(PATHSTR), "%s", name);
    int size = ri.FS_ReadFile(path, buffer);
    if (size >= 0 && *buffer) return size;
    /* What only the Reforged graphics have (the bridges) has no picture of its classic name, only the set beside it. */
    if (ext && !strcasecmp(ext, ".blp")) {
        snprintf(path, sizeof(PATHSTR), "%.*s_diffuse.dds", (int)(ext - name), name);
        int const set = ri.FS_ReadFile(path, buffer);
        if (set >= 0 && *buffer) return set;
        snprintf(path, sizeof(PATHSTR), "%s", name);
    }
    FOR_LOOP(i, sizeof(exact) / sizeof(exact[0]))
        if (ext && !strcasecmp(ext, exact[i])) return size;
    /* Previously only extensionless names found BLPs, leaving authored .tga references unresolved. */
    int len = ext && !strcasecmp(ext, ".tga") ? (int)(ext - name) : (int)strlen(name);
    snprintf(path, sizeof(PATHSTR), "%.*s.blp", len, name);
    return ri.FS_ReadFile(path, buffer);
}

/* Registered GL texture IDs resolve MDX materials on the hot render path. The
   existing texture_t::next pointer chains buckets rather than one global list;
   path-cache entries below still own allocations and their lifetimes. */
#define R_TEXTURE_ID_BUCKETS 2048u
static texture_t *g_textures[R_TEXTURE_ID_BUCKETS];

/* Texture bindings are stable across most adjacent draw submissions. Keep a
   small context-local cache so redundant GLES driver calls can be skipped. */
#define R_TEXTURE_UNITS 14u
#define R_TEXTURE_TARGETS 4u
static GLenum r_active_texture = 0;
static GLuint r_bound_textures[R_TEXTURE_UNITS][R_TEXTURE_TARGETS];
static bool r_binding_known[R_TEXTURE_UNITS][R_TEXTURE_TARGETS];
static bool r_binding_cache_enabled = true;
static uint32_t r_binding_requests, r_binding_skipped, r_binding_calls, r_active_calls;

static int R_TextureTargetIndex(GLenum target) {
    switch (target) {
    case GL_TEXTURE_2D: return 0;
#ifdef GL_TEXTURE_CUBE_MAP
    case GL_TEXTURE_CUBE_MAP: return 1;
#endif
#ifdef GL_TEXTURE_3D
    case GL_TEXTURE_3D: return 2;
#endif
#ifdef GL_TEXTURE_2D_ARRAY
    case GL_TEXTURE_2D_ARRAY: return 3;
#endif
    default: return -1;
    }
}

void R_InvalidateTextureBindingCache(void) {
    r_active_texture = 0;
    memset(r_binding_known, 0, sizeof(r_binding_known));
}

void R_SetTextureBindingCacheEnabled(bool enabled) {
    r_binding_cache_enabled = enabled;
}

void R_GetTextureBindingCacheStats(uint32_t *requests, uint32_t *skipped, uint32_t *bind_calls, uint32_t *unit_calls) {
    if (requests) *requests = r_binding_requests;
    if (skipped) *skipped = r_binding_skipped;
    if (bind_calls) *bind_calls = r_binding_calls;
    if (unit_calls) *unit_calls = r_active_calls;
    r_binding_requests = r_binding_skipped = r_binding_calls = r_active_calls = 0;
}

void R_ActiveTexture(GLenum texture) {
    if (r_binding_cache_enabled && r_active_texture == texture) return;
    R_Call(glActiveTexture, texture);
    r_active_calls++;
    r_active_texture = texture;
}

void R_BindGLTexture(GLenum target, GLuint texture) {
    int target_index = R_TextureTargetIndex(target);
    unsigned unit = r_active_texture >= GL_TEXTURE0 ? r_active_texture - GL_TEXTURE0 : R_TEXTURE_UNITS;
    r_binding_requests++;
    if (r_binding_cache_enabled && target_index >= 0 && unit < R_TEXTURE_UNITS && r_binding_known[unit][target_index] &&
        r_bound_textures[unit][target_index] == texture)
    {
        r_binding_skipped++;
        return;
    }
    R_Call(glBindTexture, target, texture);
    r_binding_calls++;
    if (target_index >= 0 && unit < R_TEXTURE_UNITS) {
        r_binding_known[unit][target_index] = true;
        r_bound_textures[unit][target_index] = texture;
    }
}

#define R_TEX_PARAM_SLOTS 2048u // slots; caches GL wrap/filter state per texid so hot draws skip glTexParameteri
enum {
    R_TP_WRAP_VALID = 1u << 0,
    R_TP_WRAP_S = 1u << 1,
    R_TP_WRAP_T = 1u << 2,
    R_TP_FILTER_VALID = 1u << 3, /* MIN/MAG filters are the ones R_SetTextureSampling sets */
    R_TP_MIPS = 1u << 4, /* ...with MIN sampling the mip chain */
};
static struct { GLuint texid; uint8_t flags; } r_tex_params[R_TEX_PARAM_SLOTS];

static uint32_t R_TexParamSlot(GLuint texid) { return (texid * 2654435761u) & (R_TEX_PARAM_SLOTS - 1u); }

static void R_ForgetTexParams(GLuint texid) {
    uint32_t const slot = R_TexParamSlot(texid);
    if (r_tex_params[slot].texid == texid) r_tex_params[slot].flags = 0;
}

static void R_DeleteTextureNames(texture_t const *texture) {
    R_DeleteGLTextures(1, &texture->texid);
    if (texture->diffuse_cube) R_DeleteGLTextures(1, &texture->diffuse_cube);
    if (texture->texels) ri.MemFree(texture->texels);
}

void R_DeleteGLTextures(GLsizei count, GLuint const *textures) {
    R_Call(glDeleteTextures, count, textures);
    for (GLsizei i = 0; i < count; ++i) R_ForgetTexParams(textures[i]);
    for (unsigned unit = 0; unit < R_TEXTURE_UNITS; ++unit)
        for (unsigned target = 0; target < R_TEXTURE_TARGETS; ++target)
            if (r_binding_known[unit][target])
                for (GLsizei i = 0; i < count; ++i)
                    if (r_bound_textures[unit][target] == textures[i])
                        r_binding_known[unit][target] = false;
}

static uint32_t R_TextureIdBucket(uint32_t textureID) {
    /* Multiplicative integer hashing; bucket count is a power of two. */
    return (textureID * 2654435761u) & (R_TEXTURE_ID_BUCKETS - 1u);
}
static GLenum r_bgra_internal;

#define BZ_GL_TEXTURE_MAX_ANISOTROPY 0x84FE // GLenum; GL_EXT/ARB_texture_filter_anisotropic's texture parameter
#define BZ_GL_MAX_TEXTURE_MAX_ANISOTROPY 0x84FF // GLenum; the largest value the driver accepts for it

static float r_aniso_max, r_aniso = 1.0f; /* the driver's largest anisotropy (0: no extension); the one textures carry */

/* Source bytes determine channel order; context capabilities only determine whether conversion is necessary. */
void R_InitTextureFormats(void) {
    r_aniso_max = 0.0f, r_aniso = 1.0f;
    if (SDL_GL_ExtensionSupported("GL_EXT_texture_filter_anisotropic") ||
        SDL_GL_ExtensionSupported("GL_ARB_texture_filter_anisotropic"))
        R_Call(glGetFloatv, BZ_GL_MAX_TEXTURE_MAX_ANISOTROPY, &r_aniso_max);
    fprintf(stderr, "OpenGL: anisotropic filtering up to %gx\n", r_aniso_max ? r_aniso_max : 1.0f);
    if (strncmp((cstring_t)glGetString(GL_VERSION), "OpenGL ES", 9))
        r_bgra_internal = GL_RGBA;
    else if (SDL_GL_ExtensionSupported("GL_EXT_texture_format_BGRA8888"))
        r_bgra_internal = BZ_GL_BGRA;
    else if (SDL_GL_ExtensionSupported("GL_APPLE_texture_format_BGRA8888"))
        r_bgra_internal = GL_RGBA;
    else
        r_bgra_internal = 0;
    fprintf(stderr, "OpenGL: texture uploads RGBA=direct BGRA=%s (internal=0x%x)\n", r_bgra_internal ? "direct" : "CPU conversion to RGBA", r_bgra_internal);
}

/* The bound mipmapped texture takes the current r_anisotropy; every mipmap upload ends with this. */
void R_SetBoundAnisotropy(void) {
    if (r_aniso > 1.0f) R_Call(glTexParameterf, GL_TEXTURE_2D, BZ_GL_TEXTURE_MAX_ANISOTROPY, r_aniso);
}

#define BZ_IMAGE_CACHE_BUCKETS 2048u // buckets; keeps thousands of resident world textures near O(1) lookup
#define BZ_IMAGE_HASH_INIT 2166136261u // FNV-1a seed; stable case-insensitive texture-path hashing
#define BZ_IMAGE_HASH_PRIME 16777619u // FNV-1a multiplier; distributes archive paths across cache buckets

typedef struct rImageCacheEntry_s {
    char *name;
    texture_t *texture;
    bool owns_texture;
    bool streamed;              /* eligible for generation reclaim (streaming world texture) */
    bool pinned;               /* a non-streaming consumer depends on it; never reclaim */
    uint32_t generation;          /* last streaming generation that referenced this texture */
    struct rImageCacheEntry_s *next;
    struct rImageCacheEntry_s *hash_next;
} rImageCacheEntry_t;

static rImageCacheEntry_t *r_image_cache;
static rImageCacheEntry_t *r_image_hash[BZ_IMAGE_CACHE_BUCKETS];
/* Leaf lock protecting r_image_hash/r_image_cache against worker-thread R_TextureIsCached probes. */
static sysMutex_t r_image_cache_lock = SYS_MUTEX_INIT;

/* Quake 2 registration-sequence lifetime: streaming callers bump the generation
   when their working set changes, every touched texture is re-stamped, and
   textures left stale are reclaimed.  r_load_streamed gates whether a load marks
   its entry streamable; a texture also used by any non-streaming consumer is
   pinned so it is never reclaimed out from under that consumer. */
static bool r_load_streamed;
static uint32_t r_stream_generation;
static GLuint r_grey_cube; /* R_BindCube */

/* Aliases share one texture allocation, so lifetime state belongs to the cache entry that owns it. */
static rImageCacheEntry_t *R_TextureOwner(rImageCacheEntry_t *entry) {
    if (!entry || entry->owns_texture) return entry;
    for (rImageCacheEntry_t *owner = r_image_cache; owner; owner = owner->next)
        if (owner->owns_texture && owner->texture == entry->texture) return owner;
    return entry;
}

static void R_MarkEntryUse(rImageCacheEntry_t *entry) {
    entry = R_TextureOwner(entry);
    if (!entry || !entry->owns_texture) return;
    if (r_load_streamed) {
        if (!entry->pinned) { entry->streamed = true; entry->generation = r_stream_generation; }
    } else {
        /* A persistent consumer may outlive every streaming generation; the old code pinned only streamed-first entries. */
        entry->streamed = false; entry->pinned = true;
    }
}

/* Texture paths are case-insensitive inside MPQs, so the registry hash must use the same contract as lookup. */
static uint32_t R_TextureNameHash(cstring_t name) {
    uint32_t hash = BZ_IMAGE_HASH_INIT;
    for (; name && *name; name++) hash = (hash ^ (uint8_t)tolower((unsigned char)*name)) * BZ_IMAGE_HASH_PRIME;
    return hash;
}

/* Read-only worker-safe check so background decoders skip textures already resident in r_image_cache. */
bool R_TextureIsCached(cstring_t name) {
    rImageCacheEntry_t *entry;
    uint32_t hash;
    bool hit = false;

    if (!name || !*name) return false;
    hash = R_TextureNameHash(name) % BZ_IMAGE_CACHE_BUCKETS;
    Sys_MutexLock(&r_image_cache_lock);
    for (entry = r_image_hash[hash]; entry; entry = entry->hash_next)
        if (!strcasecmp(entry->name, name)) { hit = true; break; }
    Sys_MutexUnlock(&r_image_cache_lock);
    return hit;
}

texture_t *R_FindLoadedTexture(cstring_t name) {
    rImageCacheEntry_t *entry;
    uint32_t hash;

    if (!name || !*name) return NULL;
    hash = R_TextureNameHash(name) % BZ_IMAGE_CACHE_BUCKETS;
    for (entry = r_image_hash[hash]; entry; entry = entry->hash_next)
        if (!strcasecmp(entry->name, name)) { R_MarkEntryUse(entry); return entry->texture; }
    return NULL;
}

/* Main-thread cache-only lookup across active asset scope candidates; no archive I/O or decode. */
texture_t *R_FindCachedTexture(cstring_t textureFilename) {
    assetCandidates_t candidates;
    if (!textureFilename || !*textureFilename) return tr.texture[TEX_PLACEHOLDER];
    R_AssetCandidates(textureFilename, &candidates);
    FOR_LOOP(i, candidates.count) {
        texture_t *tex = R_FindLoadedTexture(candidates.path[i]);
        if (tex) return tex;
    }
    return NULL;
}

cstring_t R_TextureName(texture_t const *texture) {
    for (rImageCacheEntry_t const *entry = r_image_cache; entry; entry = entry->next)
        if (entry->texture == texture && entry->owns_texture && entry->name[0]) return entry->name;
    return NULL;
}

void R_CacheLoadedTexture(cstring_t name, texture_t *texture) {
    rImageCacheEntry_t *entry, *known;
    uint32_t hash;

    if (!name || !*name || !texture || R_FindLoadedTexture(name)) return;
    hash = R_TextureNameHash(name) % BZ_IMAGE_CACHE_BUCKETS;
    entry = ri.MemAlloc(sizeof(*entry));
    entry->name = ri.MemAlloc(strlen(name) + 1);
    strcpy(entry->name, name);
    entry->texture = texture;
    entry->owns_texture = texture != tr.texture[TEX_PLACEHOLDER];
    entry->streamed = false;
    entry->pinned = false;
    entry->generation = 0;
    for (known = r_image_cache; known; known = known->next)
        if (known->texture == texture) { entry->owns_texture = false; break; }
    Sys_MutexLock(&r_image_cache_lock);
    entry->next = r_image_cache;
    entry->hash_next = r_image_hash[hash];
    r_image_cache = entry;
    r_image_hash[hash] = entry;
    Sys_MutexUnlock(&r_image_cache_lock);
    R_MarkEntryUse(entry);
}

/* r_anisotropy (1 = off, up to the driver's maximum) on the cached textures: an upload takes the current value
 * (R_LoadTextureMipLevel) and a change re-applies it to every cached texture, so the setting needs no reload.
 * Textures without mipmaps carry it too; it only changes minified, mipmapped sampling. */
void R_UpdateAnisotropy(void) {
    float want = r_aniso_max && ri.CvarString ? (float)atof(ri.CvarString("r_anisotropy", "1")) : 1.0f;
    want = MAX(1.0f, MIN(MAX(r_aniso_max, 1.0f), want));
    if (want == r_aniso) return;
    r_aniso = want;
    for (rImageCacheEntry_t *entry = r_image_cache; entry; entry = entry->next) {
        if (!entry->owns_texture || entry->texture->cube) continue;
        R_BindGLTexture(GL_TEXTURE_2D, entry->texture->texid);
        R_Call(glTexParameterf, GL_TEXTURE_2D, BZ_GL_TEXTURE_MAX_ANISOTROPY, r_aniso);
    }
    fprintf(stderr, "OpenGL: anisotropic filtering %gx\n", r_aniso);
}

void R_ShutdownTextureCache(void) {
    rImageCacheEntry_t *entry, *list;

    Sys_MutexLock(&r_image_cache_lock);
    list = r_image_cache;
    r_image_cache = NULL;
    memset(r_image_hash, 0, sizeof(r_image_hash));
    Sys_MutexUnlock(&r_image_cache_lock);

    while ((entry = list) != NULL) {
        list = entry->next;
        if (entry->owns_texture) {
            R_DeleteTextureNames(entry->texture);
            ri.MemFree(entry->texture);
        }
        ri.MemFree(entry->name);
        ri.MemFree(entry);
    }
    /* The cache owns every cached texture; g_textures only indexes them by texid, so it must not outlive the free. */
    memset(g_textures, 0, sizeof(g_textures));
    memset(r_tex_params, 0, sizeof(r_tex_params));
    if (r_grey_cube) R_DeleteGLTextures(1, &r_grey_cube);
    r_grey_cube = 0;
}

/* Streaming world loads route through here so their cache entries are stamped
   with the current generation and become eligible for reclaim. */
texture_t *R_LoadTextureStreamed(cstring_t name) {
    bool const before = R_StreamLoads(true);
    texture_t *texture = R_LoadTexture(name);
    R_StreamLoads(before);
    return texture;
}

/* Textures loaded from here on may be reclaimed (true), or are kept for good; returns what it was. */
bool R_StreamLoads(bool on) {
    bool const before = r_load_streamed;
    r_load_streamed = on;
    return before;
}

/* Called when a streaming caller's working set changes (e.g. a map load);
   every texture still needed is re-stamped during the reload that follows. */
void R_AdvanceTextureGeneration(void) {
    r_stream_generation++;
}

/* Remove a texture from the texid index list before its memory is freed. */
static void R_UnlinkTextureFromIndex(texture_t *texture) {
    texture_t **link = &g_textures[R_TextureIdBucket(texture->texid)];
    while (*link) {
        if (*link == texture) {
            *link = texture->next;
            texture->next = NULL;
            return;
        }
        link = &(*link)->next;
    }
}

/* Remove one path entry from both cache indexes without touching its shared texture allocation. */
static void R_FreeCacheEntry(rImageCacheEntry_t **link) {
    rImageCacheEntry_t *entry = *link;
    uint32_t hash = R_TextureNameHash(entry->name) % BZ_IMAGE_CACHE_BUCKETS;
    Sys_MutexLock(&r_image_cache_lock);
    rImageCacheEntry_t **hp = &r_image_hash[hash];
    while (*hp && *hp != entry) hp = &(*hp)->hash_next;
    if (*hp) *hp = entry->hash_next;
    *link = entry->next;
    Sys_MutexUnlock(&r_image_cache_lock);
    ri.MemFree(entry->name);
    ri.MemFree(entry);
}

/* A file of that name has new bytes (the map editor's import, R_ForgetFile): the name no longer finds what was cached
 * under it, so the next load reads the file again. An alias or the placeholder only leaves the cache; a texture the
 * entry owns stays allocated under no name for whoever still draws with it (a model loaded before), and the cache
 * frees it at shutdown as every other. */
void R_ForgetTexture(cstring_t name) {
    for (rImageCacheEntry_t **pp = &r_image_cache; *pp;) {
        rImageCacheEntry_t *entry = *pp;
        if (!entry->name[0] || strcasecmp(entry->name, name)) {
            pp = &entry->next;
            continue;
        }
        if (!entry->owns_texture) {
            R_FreeCacheEntry(pp);
            continue;
        }
        Sys_MutexLock(&r_image_cache_lock);
        rImageCacheEntry_t **hp = &r_image_hash[R_TextureNameHash(entry->name) % BZ_IMAGE_CACHE_BUCKETS];
        while (*hp && *hp != entry) hp = &(*hp)->hash_next;
        if (*hp) *hp = entry->hash_next;
        entry->name[0] = '\0', entry->hash_next = NULL;
        Sys_MutexUnlock(&r_image_cache_lock);
        pp = &entry->next;
    }
}

/* The files under every name may be others now (another graphics mode). */
void R_ForgetAllTextures(void) {
    Sys_MutexLock(&r_image_cache_lock);
    memset(r_image_hash, 0, sizeof(r_image_hash));
    for (rImageCacheEntry_t *entry = r_image_cache; entry; entry = entry->next)
        entry->name[0] = '\0', entry->hash_next = NULL;
    Sys_MutexUnlock(&r_image_cache_lock);
}

/* The owner and every path alias become invalid together when the allocation is reclaimed. */
static void R_FreeCachedTexture(texture_t *texture) {
    for (rImageCacheEntry_t **alias = &r_image_cache; *alias;)
        if ((*alias)->texture == texture) R_FreeCacheEntry(alias);
        else alias = &(*alias)->next;
    R_UnlinkTextureFromIndex(texture);
    R_DeleteTextureNames(texture);
    ri.MemFree(texture);
}

/* What a map leaves behind serves the next one, which often shows the same units, as long as it all fits: over the
 * budget (bytes) the textures no model holds go, the longest unused first. Models' textures are kept by
 * texture_t.kept (R_MarkModelTextures); pinned ones are not touched. */
void R_TrimTextures(uint64_t budget) {
    uint64_t total = 0, before;
    uint32_t freed = 0;
    R_MarkModelTextures(r_stream_generation);
    for (rImageCacheEntry_t *entry = r_image_cache; entry; entry = entry->next)
        if (entry->owns_texture) total += entry->texture->bytes;
    before = total;
    while (total > budget) {
        rImageCacheEntry_t *oldest = NULL;
        for (rImageCacheEntry_t *entry = r_image_cache; entry; entry = entry->next)
            if (entry->owns_texture && entry->streamed && !entry->pinned && entry->texture->kept != r_stream_generation &&
                entry->generation != r_stream_generation && (!oldest || entry->generation < oldest->generation)) oldest = entry;
        if (!oldest) break;
        total -= oldest->texture->bytes;
        R_FreeCachedTexture(oldest->texture);
        freed++;
    }
    if (freed) fprintf(stderr, "R_TrimTextures: freed %u textures, %u MB, %u MB stay\n", freed,
                       (uint32_t)((before - total) >> 20), (uint32_t)(total >> 20));
}

/* Free streamable textures not referenced within the last keep_recent generations.
   Non-streamed / pinned / built-in textures are never touched.  World geometry is
   rebuilt on every window slide, so any live reference re-stamps its texture the
   same generation — a stale stamp means nothing resident still uses it. */
void R_ReclaimStreamedTextures(uint32_t keep_recent) {
    rImageCacheEntry_t **pp = &r_image_cache;
    uint32_t freed = 0;
    while (*pp) {
        rImageCacheEntry_t *entry = *pp;
        if (entry->streamed && !entry->pinned && entry->owns_texture && entry->texture->kept != r_stream_generation &&
            (r_stream_generation - entry->generation) > keep_recent) {
            R_FreeCachedTexture(entry->texture);
            freed++;
            pp = &r_image_cache;
        } else {
            pp = &(*pp)->next;
        }
    }
    if (freed) fprintf(stderr, "R_ReclaimStreamedTextures: freed %u stale streaming textures (gen %u)\n", freed, r_stream_generation);
}

int R_RegisterTextureHandle(texture_t *tex) {
    if (!tex) return -1;
    /* The cache can return an existing node; the old unbraced macro call always reassigned the head. */
    if (!R_FindTextureByID(tex->texid)) {
        uint32_t bucket = R_TextureIdBucket(tex->texid);
        tex->next = g_textures[bucket];
        g_textures[bucket] = tex;
    }
    return tex->texid;
}

int R_RegisterTextureFile(char const *textureFileName) {
    return R_RegisterTextureHandle((texture_t *)R_LoadTexture(textureFileName));
}

struct texture const* R_FindTextureByID(uint32_t textureID) {
    for (texture_t const *tex = g_textures[R_TextureIdBucket(textureID)]; tex; tex = tex->next) {
        if (tex->texid == textureID)
            return tex;
    }
    return NULL;
}

void R_BindTexture(texture_t const *texture, uint32_t unit) {
    R_ActiveTexture(GL_TEXTURE0 + unit);
    R_BindGLTexture(GL_TEXTURE_2D, texture ? texture->texid : tr.texture[TEX_WHITE]->texid);
}

/* A cube map, or the plain grey one in the place of a missing one: a sampler of cubes never sees a flat texture. */
void R_BindCube(texture_t const *texture, bool diffuse, uint32_t unit) {
    static uint8_t const grey[8] = { 0x10, 0x84, 0x10, 0x84 }; /* BC1: 5:6:5 mid grey twice */
    R_ActiveTexture(GL_TEXTURE0 + unit);
    if (!texture || !texture->cube) {
        if (!r_grey_cube) {
            R_Call(glGenTextures, 1, &r_grey_cube);
            R_BindGLTexture(GL_TEXTURE_CUBE_MAP, r_grey_cube);
            FOR_LOOP(face, 6) R_Call(glCompressedTexImage2D, GL_TEXTURE_CUBE_MAP_POSITIVE_X + face, 0, 0x83F0, 4, 4, 0, 8, grey);
            R_Call(glTexParameteri, GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MAX_LEVEL, 0);
            R_Call(glTexParameteri, GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            R_Call(glTexParameteri, GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        }
        R_BindGLTexture(GL_TEXTURE_CUBE_MAP, r_grey_cube);
        return;
    }
    R_BindGLTexture(GL_TEXTURE_CUBE_MAP, diffuse && texture->diffuse_cube ? texture->diffuse_cube : texture->texid);
}

/* Wrap and filters of a texture, through the r_tex_params cache. A texture with a mip chain samples it when drawn
   below its size (GL_LINEAR_MIPMAP_LINEAR), unless `mips` is false: an atlas whose images sit side by side would bleed
   into its neighbours in the smaller levels. Magnified and 1:1 texels are GL_LINEAR either way. UI draws used to set
   plain GL_LINEAR on everything (001b4360a), which turned every UI image's mips off but also let a BLP with a gap in
   its chain draw; R_SetMipChain counts only a chain without gaps, so a texture keeps a filter it can sample. */
void R_SetTextureSampling(texture_t const *texture, bool wrapS, bool wrapT, bool mips) {
    if (!texture || texture->cube) return;
    uint32_t const slot = R_TexParamSlot(texture->texid);
    uint8_t const want = R_TP_WRAP_VALID | R_TP_FILTER_VALID | (wrapS ? R_TP_WRAP_S : 0) | (wrapT ? R_TP_WRAP_T : 0) |
                         (mips && texture->levels > 1 ? R_TP_MIPS : 0);
    uint8_t const have = r_tex_params[slot].texid == texture->texid ? r_tex_params[slot].flags : 0, diff = have ^ want;
    if (!diff) return;
    R_BindGLTexture(GL_TEXTURE_2D, texture->texid);
    if (diff & (R_TP_WRAP_VALID | R_TP_WRAP_S | R_TP_WRAP_T)) {
        R_Call(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrapS ? GL_REPEAT : GL_CLAMP_TO_EDGE);
        R_Call(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrapT ? GL_REPEAT : GL_CLAMP_TO_EDGE);
    }
    if (diff & (R_TP_FILTER_VALID | R_TP_MIPS)) {
        R_Call(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, want & R_TP_MIPS ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR);
        R_Call(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    }
    r_tex_params[slot].texid = texture->texid;
    r_tex_params[slot].flags = want;
}

/* New pixels, four bytes each from red to alpha, for a part of a texture's first level. */
void R_UpdateTextureRect(texture_t const *texture, uint32_t x, uint32_t y, texMip_t const *part) {
    R_BindGLTexture(GL_TEXTURE_2D, texture->texid);
    R_Call(glTexSubImage2D, GL_TEXTURE_2D, 0, (GLint)x, (GLint)y, (GLsizei)part->width, (GLsizei)part->height,
           GL_RGBA, GL_UNSIGNED_BYTE, part->pixels);
}

/* A texture's first level as it was decoded, whatever its file format, for pictures a game reads as data. All but a
 * small one (texture_t.texels) make it wait for the GPU, so a caller keeps what it needs. */
bool R_ReadTexture(texture_t const *texture, color32_t *pixels) {
    GLint bound = 0;
    GLuint buffer = 0;
    if (texture->texels) return memcpy(pixels, texture->texels, (size_t)texture->width * texture->height * sizeof(*pixels)), true;
    R_Call(glGetIntegerv, GL_FRAMEBUFFER_BINDING, &bound);
    R_Call(glGenFramebuffers, 1, &buffer);
    R_Call(glBindFramebuffer, GL_FRAMEBUFFER, buffer);
    R_Call(glFramebufferTexture2D, GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture->texid, 0);
    bool complete = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    if (complete) {
        R_Call(glReadPixels, 0, 0, (GLsizei)texture->width, (GLsizei)texture->height, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
#if !defined(BZ_VULKAN) && !defined(BZ_GL_ES3) && !defined(__EMSCRIPTEN__) && !(defined(TARGET_OS_IPHONE) && TARGET_OS_IPHONE)
    } else if (texture->width && texture->height) {
        /* A block-compressed picture, as Reforged's are, cannot be drawn into and so has no framebuffer. Only OpenGL ES
         * has no other way to its texels. */
        R_BindGLTexture(GL_TEXTURE_2D, texture->texid);
        R_Call(glGetTexImage, GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        complete = true;
#endif
    } else {
        fprintf(stderr, "R_ReadTexture: this driver cannot read texture %u (%ux%u) back\n", texture->texid,
                texture->width, texture->height);
    }
    R_Call(glBindFramebuffer, GL_FRAMEBUFFER, (GLuint)bound);
    R_Call(glDeleteFramebuffers, 1, &buffer);
    return complete;
}

/* Models and terrain set only the wrap and always sample a texture's mips, restoring them after an atlas draw. */
void R_SetTextureWrap(texture_t const *texture, bool wrapS, bool wrapT) { R_SetTextureSampling(texture, wrapS, wrapT, true); }

texture_t *R_AllocateTexture(uint32_t width, uint32_t height) {
    texture_t *texture = ri.MemAlloc(sizeof(texture_t));
    texture->has_first_pixel = texture->solid = false;
    R_Call(glGenTextures, 1, &texture->texid);
    R_ForgetTexParams(texture->texid);
    R_BindGLTexture(GL_TEXTURE_2D, texture->texid);
    texture->width = width;
    texture->height = height;
    return texture;
}

void R_ReleaseTexture(texture_t *texture) {
    rImageCacheEntry_t *entry;

    if (!texture) {
        return;
    }
    for (entry = r_image_cache; entry; entry = entry->next)
        if (entry->texture == texture) return;
    FOR_LOOP(i, TEX_COUNT) {
        /* Missing assets share renderer-owned placeholders; cache eviction must not free a built-in
           used by other slots. */
        if (texture == tr.texture[i])
            return;
    }
    /* A non-cached texture may still have been registered by GL ID. */
    R_UnlinkTextureFromIndex(texture);
    R_DeleteTextureNames(texture);
    texture->texid = 0;
    ri.MemFree(texture);
}

/* The format describes the supplied bytes, never the host OS; unsupported BGRA preserves the caller's buffer. */
void R_LoadTextureMipLevel(texture_t *texture, texMip_t const *mip) {
    GLenum format = GL_RGBA, internal = GL_RGBA;
    uint8_t *rgba = NULL;
    if (!mip->width || !mip->height)
        return;
    texture->bytes = (mip->level ? texture->bytes : 0) + mip->width * mip->height * 4;
    if (!mip->level) {
        texture->has_first_pixel = mip->pixels != NULL;
        texture->solid = false;
        if (mip->pixels) {
            color32_t const *texels = mip->pixels;
            color32_t const pixel = texels[0];
            size_t const count = (size_t)mip->width * mip->height;
            size_t i = 1;
            texture->first_pixel = mip->format == PIXEL_BGRA ?
                (color32_t){pixel.b, pixel.g, pixel.r, pixel.a} : pixel;
            /* Team-colour images are solid; most others differ within a few texels. */
            while (i < count && !memcmp(&texels[i], &pixel, sizeof(pixel))) i++;
            texture->solid = i == count;
        }
    }
    if (mip->format == PIXEL_BGRA) {
        if (r_bgra_internal) {
            format = BZ_GL_BGRA; internal = r_bgra_internal;
        } else if (mip->pixels) {
            /* Core GLES has no BGRA upload; this explicit, init-logged conversion keeps colors unchanged. */
            size_t bytes = (size_t)mip->width * mip->height * sizeof(color32_t);
            rgba = ri.MemAlloc(bytes);
            memcpy(rgba, mip->pixels, bytes);
            R_SwapRedBlue(rgba, mip->width * mip->height, sizeof(color32_t));
        }
    }
    R_BindGLTexture(GL_TEXTURE_2D, texture->texid);
    R_Call(glTexImage2D, GL_TEXTURE_2D, mip->level, internal, mip->width, mip->height, 0, format, GL_UNSIGNED_BYTE, rgba ? rgba : mip->pixels);
    if (rgba) ri.MemFree(rgba);
    if (mip->level == texture->levels && mip->level > 0) {
        R_SetMipChain(texture, mip->level + 1);
    } else if (mip->level > 0) {
        /* A level after a gap would make the chain incomplete, which GL samples as black: keep the levels before it. */
        fprintf(stderr, "R_LoadTextureMipLevel: texture %u level %u follows a gap at %u; sampling stops there\n", texture->texid, mip->level, texture->levels);
    } else {
        texture->levels = 1;
        R_Call(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
        R_Call(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
        R_Call(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        R_Call(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        uint32_t const slot = R_TexParamSlot(texture->texid);
        r_tex_params[slot].texid = texture->texid;
        r_tex_params[slot].flags = R_TP_WRAP_VALID | R_TP_WRAP_S | R_TP_WRAP_T | R_TP_FILTER_VALID;
    }
}

/* The bound texture has `levels` levels from 0 without a gap: sample them (trilinear, anisotropic) when there are more
   than one. Every mip chain goes through here, so texture_t.levels is what the filter of R_SetTextureSampling reads. */
void R_SetMipChain(texture_t *texture, uint32_t levels) {
    texture->levels = (uint8_t)levels;
    R_Call(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, (GLint)levels - 1);
    R_Call(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, levels > 1 ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR);
    if (levels > 1) R_SetBoundAnisotropy();
    R_ForgetTexParams(texture->texid);
}

/* Release any CPU-side decoded pixel or raw archive buffers owned by dec. Safe on any thread. */
void R_FreeDecodedTexture(decodedTexture_t *dec) {
    if (!dec) return;
    FOR_LOOP(i, dec->mip_count) {
        if (!dec->mips[i].pixels) continue;
        if (dec->mips[i].stb_owned) stbi_image_free(dec->mips[i].pixels);
        else ri.MemFree(dec->mips[i].pixels);
        dec->mips[i].pixels = NULL;
    }
    dec->mip_count = 0;
    if (dec->raw_data) {
        ri.FS_FreeFile(dec->raw_data);
        dec->raw_data = NULL;
    }
    dec->raw_size = 0;
}

/* Upload a worker-decoded texture on the main thread (GL context owner) and free its CPU buffers. */
texture_t *R_UploadDecodedTexture(decodedTexture_t *dec) {
    texture_t *texture = NULL;
    if (!dec) return NULL;
    if (dec->raw_data) {
        if (dec->raw_magic == ID_BLP2) texture = R_LoadTextureBLP2(dec->raw_data, dec->raw_size);
        else if (dec->raw_magic == ID_DDS) texture = R_LoadTextureDDS(dec->raw_data, dec->raw_size);
        R_FreeDecodedTexture(dec);
        return texture;
    }
    texture = R_AllocateTexture(dec->width, dec->height);
    FOR_LOOP(i, dec->mip_count) {
        decodedMip_t const *m = &dec->mips[i];
        R_LoadTextureMipLevel(texture, &(texMip_t){ m->pixels, m->width, m->height, m->level, m->format });
    }
    if (dec->generate_mips && dec->width && dec->height) {
        uint32_t levels = 1;
        while (MAX(dec->width, dec->height) >> levels) levels++;
        R_Call(glGenerateMipmap, GL_TEXTURE_2D);
        R_SetMipChain(texture, levels);
    }
    R_FreeDecodedTexture(dec);
    return texture;
}

/* Pure-CPU STB decode (PNG/TGA/JPG, zero GL calls); safe on worker threads. */
bool R_DecodeTextureSTB(handle_t data, uint32_t filesize, decodedTexture_t *out) {
    int width, height;
    if (!data || !out || filesize > INT32_MAX) return false;
    uint8_t *image = stbi_load_from_memory((stbi_uc const *)data, (int)filesize, &width, &height, NULL, STBI_rgb_alpha);
    if (!image || width <= 0 || height <= 0) {
        if (image) stbi_image_free(image);
        return false;
    }
    out->width = (uint32_t)width, out->height = (uint32_t)height, out->mip_count = 1;
    out->generate_mips = true;
    /* STB already returns RGBA; the old BGRA copy made colors depend on the uploader's OS branch. */
    out->mips[0] = (decodedMip_t){
        .pixels = image, .width = (uint32_t)width, .height = (uint32_t)height,
        .level = 0, .format = PIXEL_RGBA, .stb_owned = true,
    };
    return true;
}

/* JPEG, PNG and TGA images (launcher art, the app emblem, map imports) carry no mip chain, unlike BLP: GL builds one
   (glGenerateMipmap is core in GL 3 and GLES 3, every context here) so an image drawn below its size samples it. */
texture_t *R_LoadTextureSTB(handle_t data, uint32_t filesize) {
    decodedTexture_t dec = { 0 };
    if (!R_DecodeTextureSTB(data, filesize, &dec)) return NULL;
    return R_UploadDecodedTexture(&dec);
}
