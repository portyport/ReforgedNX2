#ifndef r_local_h
#define r_local_h

#include <SDL2/SDL.h>
#include "../common/mpq.h"

// TODO: M1 doesn't link without these includes

#ifdef BZ_VULKAN
#include "vk/vk_gl.h"
#elif __APPLE__
#include <TargetConditionals.h>
#if !TARGET_OS_IPHONE && !TARGET_IPHONE_SIMULATOR
#include <OpenGL/gl3.h>
#else
#include <OpenGLES/ES3/gl.h>
#endif
#elif defined(__EMSCRIPTEN__)
#include <GLES3/gl3.h>
#elif __linux__ && defined(BZ_GL_ES3)
#include <GLES3/gl3.h>
#elif __linux__ || defined(__OpenBSD__)
#define GL_GLEXT_PROTOTYPES 1
#include <GL/gl.h>
#include <GL/glext.h>
#elif defined(_WIN32)
/* Windows' OpenGL 1.1 import library does not expose the modern functions
 * used by the renderer.  Epoxy provides runtime dispatch without pulling in
 * windows.h, whose uint32_t/rect_t names collide with the engine's public types. */
#include <epoxy/gl.h>
#endif

#ifdef DIAG_OUTPUT
#define GetError()\
{\
    for (GLenum Error = glGetError(); (GL_NO_ERROR != Error); Error = glGetError())\
    {\
        switch (Error)\
        {\
            case GL_INVALID_ENUM:      printf("\n%s\n\n", "GL_INVALID_ENUM"    ); assert(0); break;\
            case GL_INVALID_VALUE:     printf("\n%s\n\n", "GL_INVALID_VALUE"   ); assert(0); break;\
            case GL_INVALID_OPERATION: printf("\n%s\n\n", "GL_INVALID_OPERATION"); assert(0); break;\
            case GL_OUT_OF_MEMORY:     printf("\n%s\n\n", "GL_OUT_OF_MEMORY"   ); assert(0); break;\
            default:                                                                              break;\
        }\
    }\
}
#else
#define GetError() do { } while (0)
#endif

#define R_Call(func, ...) func(__VA_ARGS__); GetError();
#define SHADOW_TEXSIZE 2048 // texels per side of the real-time shadow depth map at Medium; about 1.5 world units a texel over
                            // the default camera's ground area, fine enough for a footman's legs; 16 MB of 32-bit depth
#define MAX_TEAMS 28 // team colours; TeamColor00-27 as 1.29 ships them: 24 player colours, then the 4 neutral ones
/* A team colour index the table holds; one past it (a script's ConvertPlayerColor(30)) draws as the first. */
#define TEAM_INDEX(team) ((uint32_t)(team) < MAX_TEAMS ? (uint32_t)(team) : 0u)
#define PORTRAIT_SHADOW_SIZE 50
#define MAX_SKIN_BONES 4
#define BZ_BONE_PALETTE_MAX 128 // matrices; shared MDX/M2/M3 shader contract; bounds CPU-side palette storage
#define NUM_SELECTION_CIRCLES 3
#define NUM_RECT_VERTICES 6
#define SYSFONT_COLS 16
#define SYSFONT_ROWS 16
#define SYSFONT_DRAW_WIDTH 8
#define SYSFONT_DRAW_HEIGHT 8

/* r_unit_shadows: which shadows the world view draws. Values are the rows of the Options Shadows popup and
 * the archived cvar, so they never change meaning. Classic is the original game's look: per-entity shadow
 * textures plus the map's baked terrain shadows. Real-time replaces both with a depth map rendered from the
 * scene's directional light (see docs/architecture/model-shader.md#real-time-shadows). */
typedef enum {
    SHADOWS_OFF,
    SHADOWS_CLASSIC,
    SHADOWS_REALTIME,
    SHADOWS_COUNT,
    /* values of r_unit_shadows alone: real-time with a map of half and of twice the size */
    SHADOWS_COARSE = SHADOWS_COUNT,
    SHADOWS_FINE,
} shadowMode_t;

typedef enum render_phase_e {
    RENDER_PHASE_SOLID = 0,
    RENDER_PHASE_LIGHTS,
    RENDER_PHASE_ALPHA,
} render_phase_t;

#include "../common/common.h"
#include "../client/tr_public.h"
#include "r_alpha.h"
#include "r_profile.h"

extern refImport_t ri;

static inline bool R_ShouldRenderUberSplat(renderEntity_t const *entity) {
    return entity && entity->splat && (entity->flags & RF_BUILDING) &&
           !(entity->flags & RF_NO_UBERSPLAT);
}

static inline bool R_CvarEnabled(cstring_t name, cstring_t fallback) { return !ri.CvarString || atoi(ri.CvarString(name, fallback)); }
static inline uint64_t R_PrimitiveTriangles(GLenum mode, uint32_t count, uint32_t instances) {
    return mode == GL_TRIANGLES ? (uint64_t)(count / 3) * instances : 0;
}


KNOWN_AS(render_buffer, buffer_t);
KNOWN_AS(render_target, rendertarget_t);
KNOWN_AS(vertex, vertex_t);

typedef struct vertex {
    vec3_t position;
    vec2_t texcoord;
    vec3_t normal;
    color32_t color;
    uint8_t skin[MAX_SKIN_BONES];
    uint8_t boneWeight[MAX_SKIN_BONES];
} vertex_t;

#define KEPT_SIDE 32u // texels; the shadow pictures of buildings, which the ground reads as they come into view, have 4 to 20

struct texture {
    color32_t first_pixel; /* Decoded level-zero texel, for authored solid-color assets. */
    bool has_first_pixel;
    bool cube; /* a cube map: for R_BindCube only */
    bool no_alpha; /* a DDS whose format has none */
    uint8_t least_alpha; /* no texel of any level has less; 0 where nobody looked */
    uint32_t whole_cells; /* bit row * 8 + column of eight by four parts: a tile of ground there hides what is beneath it */
    bool solid; /* every level-zero texel equals first_pixel: drawing it equals a first_pixel-tinted white quad */
    uint8_t levels; /* mip levels uploaded without a gap from level 0 (R_SetMipChain); more than 1 samples them */
    uint32_t texid;
    uint32_t bytes; /* on the GPU, about */
    uint32_t kept; /* the streaming generation a resident model last held it in (R_MarkModelTextures) */
    uint32_t diffuse_cube; /* of an environment map: the light a surface facing a way gets from all around */
    uint32_t width;
    uint32_t height;
    color32_t *texels; /* the first level of a small DDS with alpha, for R_ReadTexture; or NULL */
    texture_t *next;
};

struct render_buffer {
    uint32_t vao;
    uint32_t vbo;
    uint32_t ibo;
};

typedef struct drawElements_s { uint32_t count, offset; } drawElements_t;

typedef struct drawRange_s { uint32_t first, count; } drawRange_t;

/* One range of a vertex buffer replaced by a range of another length (R_SpliceVertexArrayObject): the buffer holds
 * total vertices, removed of them from first on give way to count new ones. Used by a whole-map batch whose slice grew
 * or shrank, so the caller need not keep its vertices in memory. */
typedef struct {
    uint32_t total, first, removed, count;
    vertex_t const *vertices;
} vertexSplice_t;


/* The instanced model shader addresses its float texture as one long texel array folded into rows. 1024
 * is GL 3.1's minimum GL_MAX_TEXTURE_SIZE, so a row always fits; the shader masks and shifts the index. */
#define BZ_INSTANCE_ROW_SHIFT 10 // log2 texels per row; GLSL splits a texel index with >> and &
#define BZ_INSTANCE_ROW_TEXELS 1024 // texels; one row of the instance texture (1 << BZ_INSTANCE_ROW_SHIFT)
#define BZ_INSTANCE_ROW_MASK 1023 // texel index bits inside a row (BZ_INSTANCE_ROW_TEXELS - 1)
static inline void R_SwapRedBlue(uint8_t *pixels, uint32_t count, uint32_t stride) {
    FOR_LOOP(i, count) {
        uint8_t tmp = pixels[i * stride]; pixels[i * stride] = pixels[i * stride + 2]; pixels[i * stride + 2] = tmp;
    }
}

#include "shader_desc.h"
#define BZ_MODEL_LIGHT_MAX 8 // lights; shared model shader array capacity; bounds one lighting-state upload
#define BZ_TERRAIN_LIGHT_MAX 24 // lights; terrain shader capacity (1 sun + 23 omni/chunk); fits GLES3 without u_bones

/* Typed shader values are separate from the program-owned GL locations. */

/* r_lighting: the Options' Enhanced Lighting box. Classic is Warcraft III 1.29.2's per-vertex lighting clipped at 1 and
 * linear fog; Enhanced lights per pixel in linear space with a filmic tone curve and aerial fog
 * (docs/video-and-graphics-options.md#enhanced-lighting). Values are the archived cvar's, so they never change meaning. */
typedef enum {
    LIGHTING_CLASSIC,
    LIGHTING_ENHANCED,
    LIGHTING_COUNT, /* of the cvar's values */
    LIGHTING_HD = LIGHTING_COUNT, /* the Reforged and Definitive graphics, whatever r_lighting says */
} lightingMode_t;

/* Texture units of the HD programs, in the order of their samplers. */
typedef enum {
    HD_UNIT_NORMAL = 4, HD_UNIT_ORM, HD_UNIT_EMISSIVE, HD_UNIT_TEAM, HD_UNIT_ENVIRONMENT, HD_UNIT_ENVIRONMENT_NIGHT,
    HD_UNIT_AROUND, HD_UNIT_AROUND_NIGHT, HD_UNIT_POINT_SHADOWS, HD_UNIT_SCENE, HD_UNIT_CLOUDS,
} hdUnit_t;

/* r_water: the Options' Enhanced Water box, independent of Lighting. Classic water is the textured, depth-tinted surface
 * lit like the rest of the scene; Enhanced adds the stylised sky reflection, sparkle, depth shading and shore foam
 * (enh_water), under either lighting mode. Values are the archived cvar's. */
typedef enum {
    WATER_CLASSIC,
    WATER_ENHANCED,
    WATER_COUNT,
} waterMode_t;

/* r_water_quality: water in the Reforged graphics. Blended over the scene; drawn over a copy of it (R_CopyScene), which
 * its waves bend and its depth dims, the copy at half size or whole; and what stands around it mirrored too. */
typedef enum { HD_WATER_LIT, HD_WATER_SKY, HD_WATER_WAVES, HD_WATER_MIRROR, HD_WATER_COUNT } hdWater_t;

/* u_surface of the default program, set per layer. Splats stay plain. Relief uses a smoother mip for rock,
 * while atlas relief must stay within the colour sample's footprint. Classic lighting ignores both. */
typedef enum {
    SURFACE_PLAIN,
    SURFACE_RELIEF,
    SURFACE_WATER,
    SURFACE_ATLAS,
} surfaceKind_t;

/* How fog and never-explored ground draw, as u_fogMask in the world, model, particle and minimap fog programs. The
 * game authors the choice through the view's rdflags (R_FogMaskMode); levels measured in 1.29.2 (#513, #2794). */
typedef enum {
    R_FOG_MASK_FOGGED,      /* FogMaskEnable(false), FogEnable(true): never-explored ground draws as fogged */
    R_FOG_MASK_BLACK,       /* both on, black mask: never-explored ground and its models are not drawn */
    R_FOG_MASK_DARK,        /* both on, w3i 0x0010 dark mask: never-explored ground and its models draw dimmed */
    R_FOG_MASK_BLACK_NOFOG, /* FogEnable(false), FogMaskEnable(true), black mask: explored lit, unexplored black */
    R_FOG_MASK_DARK_NOFOG,  /* FogEnable(false), FogMaskEnable(true), dark mask: explored lit, unexplored dimmed */
} fogMaskMode_t;

/* FogMaskEnable(false) outranks the map's dark mask (#513). FogEnable(false) alone clears fog on explored ground
 * while keeping never-explored ground masked (1.29.2 probe fog-vis-combos.j / fog-blackmask-probe.j, #2794). */
static inline int R_FogMaskMode(uint32_t rdflags) {
    if (rdflags & RDF_NOFOGMASK) return R_FOG_MASK_FOGGED;
    if (rdflags & RDF_NOFOG) return (rdflags & RDF_DARKMASK) ? R_FOG_MASK_DARK_NOFOG : R_FOG_MASK_BLACK_NOFOG;
    return (rdflags & RDF_DARKMASK) ? R_FOG_MASK_DARK : R_FOG_MASK_BLACK;
}

/* The fog shaders' u_fogParams, one uniform for every fog curve (BZ_SCENE_FOG_GLSL). */
static inline vec4_t R_SceneFogParams(viewDef_t const *view) {
    float const amount = view->fogEquation == FOG_HEIGHT ? 1.0f - view->fogThin : view->fogDensity;
    return (vec4_t){ view->fogStart, view->fogEnd, amount, (float)view->fogEquation };
}

/* u_fogShape: FOG_HEIGHT's heights and distances; for the other curves, the part of the fog that never hides anything. */
static inline vec4_t R_SceneFogShape(viewDef_t const *view) {
    float const most = 1.0f - view->fogThin;
    return view->fogEquation == FOG_HEIGHT ? view->fogHeight : (vec4_t){ 1.0f - most * most };
}

/* What the lit and fogged programs need from the view besides its lights, set once per view (R_SetSceneLight) and
 * copied into each program's state as one value. Read by sd_default, sd_model, sd_particle and the splats; the boundary tint
 * (fogBounds, fogTexels) by the ground's program, sd_default, only (BZ_FOW_BOUNDARY_GLSL). */
typedef struct {
    int mode;        /* lightingMode_t */
    int hdr;         /* a world view with room above diffuse white */
    int look;        /* quenchingLook_t of a world view in the Reforged graphics: which of the HD programs draw it */
    float clouds;    /* seconds that the shadows of clouds have drifted for; read by those programs only */
    vec2_t groundGain; /* what they brighten the ground by: a factor, and a share of white */
    int water;       /* waterMode_t; read by the default program only */
    vec4_t waterArea; /* the view's rectangle in the offscreen picture, whose copy the water is drawn over */
    waterSurface_t surface; /* of the water; read by the Reforged ground program only */
    vec2_t waterLook; /* hdWater_t, and seconds for its waves; read by the Reforged ground program only */
    int fogMask;     /* fogMaskMode_t: how never-explored ground draws (R_FogMaskMode of the view's rdflags) */
    vec4_t fogBounds; /* the playable edge in fog-texture coordinates (min xy, max xy): R_FogBoundary; zero, no tint */
    vec2_t fogTexels; /* the fog texture's size in texels: the boundary tint's edge ramps over one */
    vec3_t eye;      /* world camera position: the fog's view direction */
    float texelBias; /* levels finer that textures are read in a view drawn small and scaled up; 0 or less */
    vec3_t toSun;    /* unit vector toward the scene's directional light; zero without one */
    vec3_t sunColor; /* its colour times intensity; zero without one */
    vec3_t ambient;  /* the terrain light's ambient times its intensity: what lit particles get in shade */
} sceneLight_t;

/* Simple sprite/UI shaders: position+texcoord+color vertex, unlit fragment. */
typedef struct spritestate_s {
    mat4_t viewProjection;
    mat4_t model;
    int texture;
    float radialShade;
    bool fogEnable;
    vec3_t fogColor;
    vec4_t fogParams; /* start, end, density, fogEquation_t: R_SceneFogParams */
    vec4_t fogShape; /* R_SceneFogShape */
    sceneLight_t scene; /* splats only: their fog must match the terrain's */
} spriteState_t;


typedef struct spriteprog_s {
    shaderProg_t prog;
    spriteState_t state;
} spriteProg_t;



/* Ground/world shader with per-vertex lighting + texture/fog-of-war matrices.
   progid/viewProjection/model share the SPRITEPROG prefix layout so the
   splat path can address either type through splat_shader_t. */
typedef struct defaultState_s {
    mat4_t viewProjection;
    mat4_t model;
    mat4_t textureMatrix;
    mat4_t lightMatrix;
    mat3_t normalMatrix;
    int lightCount;
    mat4_t lights[BZ_TERRAIN_LIGHT_MAX];
    int texture;
    int shadowmap;
    int fogOfWar;
    bool fogEnable;
    vec3_t fogColor;
    vec4_t fogParams; /* start, end, density, fogEquation_t: R_SceneFogParams */
    vec4_t fogShape; /* R_SceneFogShape */
    vec4_t baseColor;
    int shadowMode; /* BZ_SHADOW_NONE/RECEIVE/BAKED (r_shader.h); terrain casts through the model-less cliff pass */
    vec4_t shadeColor; /* BZ_SHADOW_BAKED's colour and opacity */
    vec3_t shadeGrid;  /* BZ_SHADOW_BAKED's width and height in texels, and the side of its pieces */
    int surface;    /* surfaceKind_t; plain unless the layer being drawn says otherwise */
    /* Read by sd_ground_hd only: the units (hdUnit_t) and BZ_HD_HAS_* of the layer being drawn. */
    int normalMap, ormMap, environment, environmentNight, around, aroundNight, material, sceneMap, pointShadows, cloudMap;
    float night, environmentLevels;
    sceneLight_t scene;
} defaultState_t;


typedef struct defaultProg_s {
    shaderProg_t prog;
    defaultState_t state;
} defaultProg_t;



/* Minimal common view for the splat/decals path: the three uniforms it uploads. */
typedef struct {
    shaderProg_t prog;
    struct { mat4_t viewProjection, model; } state;
} splat_shader_t;

/* SPRITEPROG and DEFAULTPROG share a progid/viewProjection/model prefix,
   so the splat path can address either through splat_shader_t. */
#define R_SPLAT_SHADER(P) ((splat_shader_t *)(P))

/* Shared skinned-model shader (MDX/M2/M3): bone palette + 8 packed lights. */
typedef struct modelState_s {
    mat4_t bones[BZ_BONE_PALETTE_MAX];
    uint32_t boneCount;
    mat4_t viewProjection;
    mat4_t lightMatrix;
    mat4_t textureMatrix;
    int lightCount;
    float firstBoneLookupIndex;
    bool manyGroups; /* the mesh hangs on several matrix groups: its bones turn and scale the normals as they are */
    mat4_t lights[BZ_MODEL_LIGHT_MAX];
    mat4_t model;
    mat3_t normalMatrix;
    int texture;
    int shadowmap;
    int fogOfWar;
    vec4_t geosetColor;
    float boundary; /* BoundaryObject's weight, R_W3BoundaryObject: 1 draws this entity black where visible */
    mat3_t uvMatrix;
    bool alphaKey;
    float alphaCutoff;
    bool unshaded;
    bool fogEnable;
    vec3_t fogColor;
    vec4_t fogParams; /* start, end, density, fogEquation_t: R_SceneFogParams */
    vec4_t fogShape; /* R_SceneFogShape */
    int shadowMode; /* BZ_SHADOW_* (r_shader.h): this pass's role in the real-time shadow map */
    int instances; /* sampler unit of the instance texture (instanced variant) */
    int instanceBase; /* texel index of the first draw record of an instanced draw */
    /* The rest is read by sd_model_hd only. */
    int normalMap, ormMap, emissiveMap, teamColor, environment, environmentNight, around, aroundNight, pointShadows, cloudMap; /* units: hdUnit_t */
    int material;       /* BZ_HD_HAS_*; 0: a classic layer */
    float emissiveGain, fresnelTeam;
    vec4_t fresnel;     /* the layer's rim light: colour, strength */
    float night, environmentLevels;
    sceneLight_t scene;
} modelState_t;


typedef struct modelProg_s {
    shaderProg_t prog;
    modelState_t state;
} modelProg_t;



struct render_target {
    uint32_t buffer;
    uint32_t texture;
};

typedef enum {
    TRACK_NO_INTERP = 0x0,
    TRACK_LINEAR = 0x1,
    TRACK_HERMITE = 0x2,
    TRACK_BEZIER = 0x3,
    NUM_TRACK_TYPES = 0x4,
} MODELKEYTRACKTYPE;

typedef enum {
    TDATA_INT1,
    TDATA_FLOAT1,
    TDATA_FLOAT3,
    TDATA_FLOAT4,
} MODELKEYTRACKDATATYPE;

enum {
    TEX_FONT,
    TEX_WHITE,
    TEX_BLACK,
    TEX_PLACEHOLDER,
    TEX_BLOB_SHADOW,
    TEX_LOADING_INDICATOR,
    TEX_TERRAIN_SHADOW,
    TEX_TEAM_GLOW,
    TEX_TEAM_COLOR = TEX_TEAM_GLOW + MAX_TEAMS,
    TEX_SELECTION_CIRCLE = TEX_TEAM_COLOR + MAX_TEAMS,
    TEX_COUNT = TEX_SELECTION_CIRCLE + NUM_SELECTION_CIRCLES,
};

enum {
    RT_DEPTHMAP, /* real-time shadow depth map, allocated on the first frame that uses it */
    RT_COUNT,
};

enum {
    RBUF_TEMP1,
    RBUF_COUNT
};

enum {
    MODEL_SELECTION,
    MODEL_COUNT,
};

/* Selection rings (r_ents.c): the ring of a selected entity and the fainter one under the pointer, each coloured by
 * the relation the game authored for this viewer: neither flag, RF_NEUTRAL or RF_HOSTILE. */
enum { RING_SELECTED, RING_HOVER, RING_KINDS };
enum { RING_FRIEND, RING_NEUTRAL, RING_HOSTILE, RING_RELATIONS };

struct render_globals {
    bool hdr;                       /* the current frame uses floating-point colour */
    viewDef_t viewDef;
    render_phase_t render_phase;    /* current whole-scene pass (solid / shadow-map / alpha); read by game renderers */
    bool early_depth;               /* RENDER_PHASE_LIGHTS draws the view's own depth, not a light's (R_DrawEarlyDepth) */
    bool view_open;                 /* this view's pose, instance and matrix caches are open, its lights collected */
    bool shadow_ready;              /* RT_DEPTHMAP holds this world view's casters: receivers sample it until the
                                     * view ends (R_RenderFrameNative clears it; portraits and UI never see it) */
    sceneLight_t scene;             /* this view's lighting mode, eye and sun (R_SetSceneLight); game renderers copy
                                     * it into the programs they own */
    rect_t view_image;              /* the last world view's camera image (its viewport before RDF_FILL_SCISSOR
                                     * widened it): the minimap outlines this, not the whole drawn rect */
    war3map_t const *world;
    texture_t *texture[TEX_COUNT];
    color32_t ring_color[RING_KINDS][RING_RELATIONS]; /* the game renderer's data, loaded with TEX_SELECTION_CIRCLE */
    spriteProg_t  shader_ui;
    spriteProg_t  shader_splat;
    spriteProg_t  shader_shadowSplat;
    spriteProg_t  shader_commandButton;
    spriteProg_t  shader_minimap;
    spriteProg_t  shader_minimapFog;
    spriteProg_t  shader_unlit;
    defaultProg_t shader_default;
    buffer_t *buffer[RBUF_COUNT];
    model_t *model[MODEL_COUNT];
    rendertarget_t *rt[RT_COUNT];
    size2_t drawableSize;
    rect_t uiScene;       /* client-resolved UI scene (re.SetUIScene); R_UISceneRect projects it onto the drawable */
    int msaa_samples;
    float particle_cut;   /* share of rate emissions r_particles drops this frame (R_BeginFrame): 0 high, 1/2 medium,
                           * 3/4 low; zero-initialized it keeps every emission, as renderer-less tests expect */
    texture_t *minimap;
    rect_t minimapRect;   /* UI-space world-content rect used for minimap projection */
    bool hasMinimap;
    texture_t *cinematic;
    GLuint cinematic_pbo;
    uint32_t cinematic_pbo_size;
    bool cinematic_pbo_warned;
    bool cinematic_pbo_disabled;
};

void R_RegisterMap(cstring_t mapFileName);
int R_RegisterTextureFile(cstring_t textureFileName);
texture_t *R_LoadTexture(cstring_t textureFileName);
texture_t *R_LoadTextureIfAny(cstring_t textureFileName);
cstring_t R_TextureName(texture_t const *texture); /* the name it was first loaded by, or NULL */
texture_t *R_LoadTextureStreamed(cstring_t textureFileName);
void R_AdvanceTextureGeneration(void);
bool R_StreamLoads(bool on);
void R_ForgetAllTextures(void);
void R_ForgetAllModels(void);
void R_TrimTextures(uint64_t budget);
void R_MarkModelTextures(uint32_t generation);
void R_ReclaimStreamedTextures(uint32_t keep_recent);
int R_ReadTextureFile(cstring_t name, string_t path, void **buffer);
texture_t *R_FindLoadedTexture(cstring_t name);
void R_CacheLoadedTexture(cstring_t name, texture_t *texture);
void R_ForgetTexture(cstring_t name);
void R_ReleaseTexture(texture_t *texture);
void R_ShutdownTextureCache(void);
void R_ShutdownDrawBuffers(void);
void R_DrawWorld(void);
void R_DrawSky(void);
void R_DrawDecals(void);
void R_DrawAlphaSurfaces(void);
void R_RenderFrame(viewDef_t const *viewDef);
texture_t *R_AllocateTexture(uint32_t width, uint32_t height);
void R_DrawCinematicFrame(drawCinematicFrame_t const *frame);
texture_t *R_MakeSysFontTexture(void);
texture_t *R_MakeSelectionCircleTexture(void);
bool R_IsTexturePCX(handle_t data, uint32_t filesize);
texture_t *R_LoadTexturePCX(handle_t data, uint32_t filesize);
texture_t *R_LoadTextureBLP2(handle_t data, uint32_t filesize);
texture_t *R_LoadTextureDDS(handle_t data, uint32_t filesize);
void R_BindCube(texture_t const *texture, bool diffuse, uint32_t unit);
#define BZ_GL_BGRA 0x80e1 // GL enum; shared desktop/EXT/APPLE token absent from core GLES headers; BGRA byte uploads
typedef enum { PIXEL_RGBA, PIXEL_BGRA } PIXELFORMAT;
typedef struct {
    void const *pixels;
    uint32_t width, height, level;
    PIXELFORMAT format;
} texMip_t;


void R_InitTextureFormats(void);
void R_SetBoundAnisotropy(void);
void R_UpdateAnisotropy(void);
void R_LoadTextureMipLevel(texture_t *texture, texMip_t const *mip);
void R_UpdateTextureRect(texture_t const *texture, uint32_t x, uint32_t y, texMip_t const *part);
bool R_ReadTexture(texture_t const *texture, color32_t *pixels);
void R_SetMipChain(texture_t *texture, uint32_t levels);
texture_t *R_LoadTextureSTB(handle_t data, uint32_t filesize);
void R_BindTexture(texture_t const *texture, uint32_t unit);
void R_ActiveTexture(GLenum texture);
void R_BindGLTexture(GLenum target, GLuint texture);
void R_DeleteGLTextures(GLsizei count, GLuint const *textures);
void R_InvalidateTextureBindingCache(void);
void R_SetTextureBindingCacheEnabled(bool enabled);
void R_GetTextureBindingCacheStats(uint32_t *requests, uint32_t *skipped, uint32_t *bind_calls, uint32_t *unit_calls);
void R_SetTextureWrap(texture_t const *texture, bool wrapS, bool wrapT);
void R_SetTextureSampling(texture_t const *texture, bool wrapS, bool wrapT, bool mips);
void R_DrawEntity(renderEntity_t const *edict, bool shad);
void R_DrawEntityOverlays(void);
void R_DrawSplatRects(void);
void R_ReleaseVertexArrayObject(buffer_t *buffer);
texture_t const *R_FindTextureByID(uint32_t textureID);
void R_DrawSprite(drawSprite_t const *sprite);
bool R_SetEntityAnimFrame(model_t const *model, cstring_t anim, renderEntity_t *entity);
bool R_GetModelAnimationDuration(model_t const *model, cstring_t anim, uint32_t *duration);
void R_RenderSplat(vec2_t const *position, float radius, texture_t const *texture, splat_shader_t *shader, color32_t color);
void R_DrawBackdrop(drawBackdrop_t const *drawBackdrop);
typedef struct {
    vec2_t const *mins, *maxs, *uv_mins, *uv_maxs;
    texture_t const *texture;
    splat_shader_t *shader;
    color32_t color;
    bool additive; /* a glow: adds to the ground instead of covering it */
    bool level; /* a flat square at `z` instead of one laid over the ground */
    bool transient; /* moves with the cursor: skip the persistent splat geometry cache */
    float z, angle; /* of a level one: world units, and radians it is turned by about its middle, counterclockwise */
} rectSplatParams_t;
void R_RenderRectSplat(vec2_t const *mins, vec2_t const *maxs, texture_t const *texture, splat_shader_t *shader, color32_t color);
void R_RenderRectSplatUV(rectSplatParams_t const *params);
void R_RenderSplatVertices(vertex_t const *vertices, uint32_t count, texture_t const *texture, splat_shader_t *shader);
void R_RenderFlatRectSplat(vec2_t const *mins, vec2_t const *maxs, float z, texture_t const *texture, splat_shader_t *shader, color32_t color);
/* Batched splat rendering: accumulate many ground decals (unit shadows) into one
 * vertex-buffer upload + draw per contiguous texture run (plus capacity flushes),
 * instead of one upload + draw per splat. */
void R_BeginSplatBatch(splat_shader_t *shader);
void R_AddRectSplat(vec2_t const *mins, vec2_t const *maxs, texture_t const *texture, color32_t color);
void R_AddRectSplatUV(rectSplatParams_t const *params);
color32_t R_ShadowColor(renderEntity_t const *entity);
void R_EndSplatBatch(void);

// r_shader.c
modelProg_t *R_ModelShader(void);
modelProg_t *R_ModelShaderInstanced(void);
void R_ShutdownModelShader(void);
void R_LoadBuiltinShaders(void);
void R_ShutdownBuiltinShaders(void);
spriteProg_t *R_SpriteShader(SHADERTYPE type);

// r_main.c
void R_BindDefaultFramebuffer(void);
GLuint R_DefaultFramebuffer(void);
void R_SetDefaultFramebuffer(GLuint fbo);
// r_cursor.c
typedef struct {
    uint8_t const *black_gl; /* bottom-to-top GL_RGBA readback rendered over opaque black */
    uint8_t const *white_gl; /* bottom-to-top GL_RGBA readback rendered over opaque white */
    uint32_t dim;            /* square capture canvas side in pixels */
    int32_t hot_x, hot_y;    /* cursor hotspot in top-down canvas pixels */
} cursorMatte_t;
bool R_CursorMatteCrop(cursorMatte_t const *matte, cursorImage_t *out);
bool R_CaptureCursor(cursorImage_t *out);
bool R_BeginScaledView(viewDef_t const *view);
void R_EndScaledView(viewDef_t const *view);
void R_ShutdownRenderScale(void);
shadowMode_t R_ShadowMode(void);
uint32_t R_ShadowSize(void); /* texels per side of the depth map: SHADOW_TEXSIZE, half of it or twice */
void R_RenderShadowMap(void);
GLuint R_ShadowTexture(void); /* what receivers sample: this view's depth map, or white without one */
void R_BeginPortraitShadow(void); /* a face's shadows on itself, once its camera is known; until R_EndPortraitShadow */
void R_EndPortraitShadow(void);
bool R_BeginPortrait(viewDef_t *view); /* r_portrait.c: draws a face of the HUD finer than the frame; else false */
void R_EndPortrait(void);
void R_ShutdownPortraits(void);
void R_DrawEarlyDepth(void); /* a game renderer calls it when the caches of its solid pass are open */
/* The matrix of the pass being drawn: the light's while a shadow map is, else the view's. */
#define R_PassMatrix() (tr.render_phase == RENDER_PHASE_LIGHTS && !tr.early_depth ? &tr.viewDef.lightMatrix : &tr.viewDef.viewProjectionMatrix)
/* Which casters count in the depth map being drawn: those whose shadow the camera can see, by the sun, and those within a
 * lamp's light. The map's own box holds far more: it lies square around a view that is a slanted trapezoid. */
typedef struct {
    frustum3_t camera;
    vec3_t way;  /* the sun's light, as far as it goes while it comes down by one unit */
    float floor; /* the lowest ground that may show a shadow */
    vec3_t lamp;
    float reach; /* of the lamp; 0, the sun */
} shownCasters_t;
bool R_CasterCounts(shownCasters_t const *shown, sphere3_t const *caster);
/* The same for the eight corners of a model's box, by the sun: exact where the sphere around it is loose. */
bool R_CasterBoxCounts(shownCasters_t const *shown, vec3_t const corners[8]);
/* Whether a model counts in the depth map being drawn, down to the ground there is and not under the black mask. */
bool R_CasterShows(sphere3_t const *caster, box3_t const *bounds, mat4_t const *transform);
void R_BindClouds(void); /* on HD_UNIT_CLOUDS */
void R_ShutdownClouds(void);
uint8_t R_CloudCover(uint32_t x, uint32_t y);
void R_RenderPointShadows(void); /* r_point_shadows; binds HD_UNIT_POINT_SHADOWS either way */
void R_BeginShadowTarget(void); /* R_SetupGL(true): the depth map being drawn, bound and cleared */
void R_ShutdownShadows(void);
void R_RenderView(void);
void R_SetupGL(bool drawLight);
void R_SetupViewport(rect_t const *r);
void R_SetupScissor(rect_t const *r);
void R_RevertSettings(void);
void R_SetAlphaKeyState(bool enabled);
void R_StatsDraw(GLenum mode, uint32_t count, uint32_t instances);

// r_ents.c
bool R_TraceEntity(viewDef_t const *viewdef, float x, float y, uint32_t *number);
bool R_TraceLocation(viewDef_t const *viewdef, float x, float y, vec3_t *point);
bool R_TraceCameraPlane(viewDef_t const *viewdef, float x, float y, vec3_t *point);
void R_GetEntityMatrix(renderEntity_t const *entity, mat4_t *matrix);
void R_GetAttachmentMatrix(renderEntity_t const *entity, mat4_t const *socket, mat4_t *matrix);
line3_t R_LineForScreenPoint(viewDef_t const *viewdef, float x, float y);
uint32_t R_EntitiesInRect(viewDef_t const *viewdef, rect_t const *rect, uint32_t max, uint32_t *array);
void R_DrawEntities(void);
float R_GetHeightAtPoint(float x, float y);
typedef struct {
    float radius; /* world units; half the side of the square the ring is drawn in */
    texture_t const *texture;
    splat_shader_t *shader;
    color32_t color;
} ringDraw_t;
void R_RenderRing(renderEntity_t const *entity, ringDraw_t const *ring);

// r_marks.c
void R_DrawMarks(void);
splat_shader_t *R_DecalShader(renderDecal_t const *decal);
void R_ShutdownMarks(void);
void R_DrawAirMarks(void); // r_air_marks.c

// r_model.c
/* Canonical game renderer hooks are declared here so unity-ordered game sources can call them directly. */
model_t *R_LoadModel(cstring_t modelFilename);
void R_ReleaseModel(model_t *model);
model_t *R_LoadRegisteredModel(cstring_t modelFilename);
void R_ReleaseRegisteredModel(model_t *model);
void R_ForgetModel(cstring_t name);
void R_ForgetFile(cstring_t name);
bool R_FollowGraphics(void); /* whether they changed since it was last asked */
void R_RegisterMapAssets(cstring_t mapFileName);
bool R_MapAssetCandidate(cstring_t asset, string_t candidate, uint32_t candidate_size);
typedef struct {
    PATHSTR path[3]; /* ordered: map import (if scoped), game archive layer (if present), base path */
    uint32_t count;
    bool scoped;
} assetCandidates_t;
void R_AssetCandidates(cstring_t asset, assetCandidates_t *out);
void R_SetMapAssetScope(cstring_t scope);
void R_ShutdownModels(void);

size2_t R_GetWindowSize(void);
void R_SetWindowSize(uint32_t width, uint32_t height, uint32_t flags);
size2_t R_GetTextureSize(texture_t const *texture);

// r_buffer.c
vertex_t *R_AddQuad(vertex_t *buffer, rect_t const *screen, rect_t const *uv, color32_t color, float z);
vertex_t *R_AddStrip(vertex_t *buffer, rect_t const *screen, color32_t color);
vertex_t *R_AddWireBox(vertex_t *buffer, box3_t const *box, color32_t color);
buffer_t *R_MakeVertexArrayObject(vertex_t const *vertices, uint32_t size);
void R_UpdateVertexArrayObject(buffer_t const *buffer, uint32_t first, vertex_t const *vertices, uint32_t count);
buffer_t *R_SpliceVertexArrayObject(buffer_t *buffer, vertexSplice_t const *splice);
buffer_t *R_MakeIndexedVertexArrayObject(vertex_t const *vertices, uint32_t num_vertices, uint32_t const *indices, uint32_t num_indices);
void R_DrawBuffer(buffer_t const *buffer, uint32_t num_vertices);
void R_DrawBufferRange(buffer_t const *buffer, drawRange_t const *draw);
void R_DrawBufferRanges(buffer_t const *buffer, GLint const *firsts, GLsizei const *counts, GLsizei draw_count);
void R_DrawIndexedBuffer16(buffer_t const *buffer, drawElements_t const *draw);
void R_DrawIndexedBuffer32(buffer_t const *buffer, drawElements_t const *draw);
void R_DrawBufferCopies(buffer_t const *buffer, uint32_t num_vertices, uint32_t num_instances);
void R_DrawIndexedBuffer(buffer_t const *buffer, uint32_t num_indices);

// r_draw.c
void R_DrawChar(int x, int y, int c);
void R_DrawCharScaled(float x, float y, int c, float scale);
void R_DrawFill(rect_t const *rect, color32_t color);
void R_DrawImage(texture_t const *texture, rect_t const *screen, rect_t const *uv, color32_t color);
void R_DrawImageEx(drawImage_t const *drawImage);
typedef struct {
    texture_t const *texture;
    SHADERTYPE shader;
    BLEND_MODE alphamode;
    float radialShade;
    bool hasClip;
    rect_t const *clip;
    vertex_t const *vertices;
    uint32_t vertexCount;
    bool repeat;
    TEXMAP_FLAGS wrap; /* per-axis repeat on top of `repeat` */
    bool opaque; /* GL_BLEND off: texture alpha ignored */
    bool atlas; /* images packed side by side: sample level 0 only, the smaller mips would bleed them together */
} drawImageBatchParams_t;
void R_DrawImageBatch(texture_t const *texture, SHADERTYPE shaderType, BLEND_MODE alphamode, float uRadialShade, bool hasClip, rect_t const *clip, vertex_t const *vertices, uint32_t num_vertices, bool repeat);
void R_DrawImageBatchEx(drawImageBatchParams_t const *params);
void R_DrawMinimapScene(rect_t const *screen, cstring_t map, texture_t const *terrain);
bool R_TraceMinimap(float x, float y, vec2_t *outWorld);
bool R_WorldToMinimap(vec2_t const *world, vec2_t *outScreen);
bool R_MinimapCameraBounds(rect_t const *screen, line3_t const rays[4], rect_t *box);
uint32_t R_MinimapOutlineEdges(rect_t const *screen, rect_t const *box, vec2_t ends[8]);
void R_DrawUILineStrip(vertex_t const *vertices, uint32_t count); /* one-pixel lines in UI units: minimap outlines */
void R_DrawMinimapCameraRect(rect_t const *screen);
void R_DrawLoadingIndicator(rect_t const *rect, uint32_t time, color32_t color);
void R_DrawPic(texture_t const *texture, float x, float y);
void R_DrawSelectionRect(rect_t const *rect, color32_t color);
void R_DrawSelectionCircle(vec2_t center, float radius, color32_t color);
void R_DrawRadialSpokes(vec2_t center, float radius, color32_t color);
void R_DrawRadialSector(vec2_t center, float radius, int sector, color32_t color);
void R_DrawBoundingBox(box3_t const *box, mat4_t const *modelMatrix, mat4_t const *vpMatrix, color32_t color);
void R_DrawWireRect(rect_t const *rect, color32_t color);
bool R_GetModelInfo(model_t *model, modelInfo_t *info);
bool R_GetEntityOverheadPosition(renderEntity_t const *entity, vec3_t *out);
bool R_GetEntityAttachmentPosition(renderEntity_t const *entity, cstring_t prefix, vec3_t *out);
rect_t R_UISceneRect(void);
void R_DrawViewBlend(void);
void R_SetUIScene(rect_t const *scene);

// r_font.c
font_t *R_LoadFont(cstring_t filename, uint32_t size);
void R_SetFontFallbacks(cstring_t const *files, uint32_t count);
void R_SetKernPairs(kernPair_t const *pairs, uint32_t count);
void R_SetTextStepReference(uint32_t size);
void R_ShutdownFonts(void);
vec2_t R_GetTextSize(drawText_t const *drawText);
void R_DrawText(drawText_t const *drawText);
void R_DrawString(int x, int y, cstring_t text, int scale);
/* One thousandth of a pixel in normalized UI space is exact enough for glyph-fit decisions. */
static inline bool R_TextFitsWidth(float remaining) { return remaining >= -0.000001f; }

// r_image.c
rendertarget_t *R_AllocateRenderTexture(GLsizei width, GLsizei height, GLenum format, GLenum type, GLenum attachment);
void R_ReleaseRenderTexture(rendertarget_t *rt);

// r_fogofwar.c
void R_InitFogOfWar(uint32_t width, uint32_t height);
void R_ShutdownFogOfWar(void);
void R_RenderFogOfWar(void);
void R_UpdateFogOfWarData(void);
uint32_t R_GetFogOfWarTexture(void);
uint32_t R_GetMinimapFogOfWarTexture(void);
uint32_t R_SelectMinimapFogTexture(uint32_t rdflags, uint32_t active_tex, uint32_t white_tex);
bool R_PointSeen(float x, float y);
bool R_AreaExplored(vec3_t const *center, float radius); /* nothing in this square is left out as never explored */
bool R_AreaMasked(box2_t const *area); /* all of it is */
bool R_FogFadeStep(uint8_t *current, uint8_t const *target, size_t count, uint8_t max_step);
void R_FogBlurTent(uint8_t const *src, uint8_t *tmp, uint8_t *dst, uint32_t width, uint32_t height);

// r_particles.c
typedef struct {
    cparticle_t *active;
    uint32_t generation;
} particleScene_t;

cparticle_t *R_BeginParticleScene(particleScene_t *scene);
void R_EndParticleScene(particleScene_t *scene, cparticle_t *previous);
void R_ClearParticleScene(particleScene_t *scene);
void R_ReleaseEntityCameraEvents(uintptr_t instance_id);
void R_ReleaseGameEntityCameraEvents(uintptr_t instance_id);
void R_ClearEntityCameraParticleScenes(void);
void R_InitParticles(void);
void R_ShutdownParticles(void);
bool R_SoftParticlesWanted(void);
void R_SetSoftDistances(GLuint texture, size2_t size); /* of this view, 0: none (R_CopyDistanceFrom) */
void R_OpenParticlePass(void);
bool R_ParticlesUnder(int32_t priority, float distance);
void R_DrawParticlesUnder(int32_t priority, float distance);
void R_DrawParticles(void);
cparticle_t *R_SpawnParticle(void);
void R_DiscardParticle(cparticle_t *particle);
uint32_t R_CountParticlesForEmitter(uint32_t emitter_id);
void R_PlaceParticles(uint32_t emitter_id, vec3_t const *pivot);
void R_DrawBillboardSprite(texture_t const *texture, vec3_t const *origin, float size, color32_t color);
/* A textured strip along a line of points that turns to the eye at each of them (R_DrawRibbon). It starts and ends in a
 * point, and its texture lies on it once. */
typedef struct {
    texture_t const *texture;
    vec3_t const *points;
    uint32_t point_count;
    float half_width; /* world units from the line to each edge */
    float texcoord; /* U at the first point; one more at the last */
    color32_t color;
    BLEND_MODE blend_mode;
    bool depth_test;
} ribbonDraw_t;
void R_DrawRibbon(ribbonDraw_t const *draw);

extern struct render_globals tr;

/* Now for what belongs to the HUD, which a pause does not hold (viewDef_t.hud_ahead). */
static inline uint32_t R_HudTime(void) { return tr.viewDef.time + tr.viewDef.hud_ahead; }

#endif
