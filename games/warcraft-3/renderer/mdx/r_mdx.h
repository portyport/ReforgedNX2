#ifndef __r_mdx_h__
#define __r_mdx_h__

#include "renderer/r_local.h"
#include "renderer/r_game.h"
#include "renderer/r_shader.h"
#include "renderer/r_trail.h"

/* Keep MDX translucent layers out of the pre-water scene pass. Opaque
 * materials with per-instance alpha move to the alpha pass as well. */
static inline bool MDLX_RenderPhaseIncludesPass(render_phase_t phase,
                                                bool blended_pass,
                                                bool translucent_instance) {
    if (phase == RENDER_PHASE_LIGHTS) return true;
    if (phase == RENDER_PHASE_ALPHA) return blended_pass || translucent_instance;
    return !blended_pass && !translucent_instance;
}

#define MODEL_ATTACHMENT_PATH_LENGTH 0x100
#define MDX_TEXTURE_PATH_LENGTH 260
#define MDX_TEXTURE_RECORD_SIZE (sizeof(uint32_t) + MDX_TEXTURE_PATH_LENGTH + sizeof(uint32_t))
#define MDX_MAX_NODES 1024
#define MDX_MATRIX_PALETTE BZ_BONE_PALETTE_MAX

/* The versions of the format at which its records grew. 1.29.2 reads 800 alone; every model of 3.0.1 is 1800. The steps
 * between are what the community documents, for the models custom maps carry; those of 3.0 were read off its files. */
#define MDX_VERSION_CLASSIC 800
#define MDX_VERSION_REFORGED 900        // levels of detail, tangents, weights by vertex, a layer's emissive gain
#define MDX_VERSION_FRESNEL 1000
#define MDX_VERSION_LAYER_TEXTURES 1100 // a layer lists its textures, one for each of its shader's slots
#define MDX_VERSION_BYTE_SKIN 1200      // the last with bytes in SKIN; the files after it also have longer lights
#define MDX_VERSION_LAST 1800

#define MDX_SKIN_NUMBERS 8 // of a vertex in SKIN: MAX_SKIN_BONES bones, then their weights

/* What a layer's textures are for in the HD shader; the SD shader has the first alone. */
enum { MDX_SLOT_COLOR, MDX_SLOT_NORMAL, MDX_SLOT_ORM, MDX_SLOT_EMISSIVE, MDX_SLOT_TEAM, MDX_SLOT_ENVIRONMENT, MDX_LAYER_SLOTS };
/* A layer's shader, from version 1100 on. */
enum { MDX_SHADER_SD, MDX_SHADER_HD, MDX_SHADER_SD_ON_HD };

typedef char mdxObjectName_t[80];
typedef char mdxFileName_t[260];

//typedef enum {
//  TEXOP_LOAD = 0x0,
//  TEXOP_TRANSPARENT = 0x1,
//  TEXOP_BLEND = 0x2,
//  TEXOP_ADD = 0x3,
//  TEXOP_ADD_ALPHA = 0x4,
//  TEXOP_MODULATE = 0x5,
//  TEXOP_MODULATE2X = 0x6,
//  NUMTEXOPS = 0x7,
//} mdxTexOp_t;

typedef enum {
  MODEL_GEO_UNSHADED = 0x1,
  MODEL_GEO_SPHERE_ENV_MAP = 0x2,  // unused until v1500
  MODEL_GEO_WRAPWIDTH = 0x4,       // unused until v1500
  MODEL_GEO_WRAPHEIGHT = 0x8,      // unused until v1500
  MODEL_GEO_TWOSIDED = 0x10,
  MODEL_GEO_UNFOGGED = 0x20,
  MODEL_GEO_NO_DEPTH_TEST = 0x40,
  MODEL_GEO_NO_DEPTH_SET = 0x80,
  MODEL_GEO_NO_FALLBACK = 0x100,   // added in v1500. seen in ElwynnTallWaterfall01.mdx, FelwoodTallWaterfall01.mdx and LavaFallsBlackRock*.mdx
} mdxGeoFlags_t;

enum {
    BZ_MDX_PARTICLE_HEAD,
    BZ_MDX_PARTICLE_TAIL,
    BZ_MDX_PARTICLE_BOTH
};

enum { BZ_MDX_VERTEX_BUFFER, BZ_MDX_INDEX_BUFFER, BZ_MDX_UV_BUFFER, BZ_MDX_TANGENT_BUFFER, BZ_MDX_BUFFER_COUNT };

#define MDLXNODE_Helper 0
#define MDLXNODE_DontInheritTranslation 1
#define MDLXNODE_DontInheritRotation 2
#define MDLXNODE_DontInheritScaling 4
#define MDLXNODE_Billboarded 8
#define MDLXNODE_BillboardedLockX 16
#define MDLXNODE_BillboardedLockY 32
#define MDLXNODE_BillboardedLockZ 64
#define MDLXNODE_BillboardedLocked (MDLXNODE_BillboardedLockX | MDLXNODE_BillboardedLockY | MDLXNODE_BillboardedLockZ)
#define MDLXNODE_FacesCamera (MDLXNODE_Billboarded | MDLXNODE_BillboardedLocked)
#define MDLXNODE_CameraAnchored 128
#define MDLXNODE_Bone 256
#define MDLXNODE_Light 512
#define MDLXNODE_EventObject 1024
#define MDLXNODE_Attachment 2048
#define MDLXNODE_ParticleEmitter 4096
#define MDLXNODE_CollisionShape 8192
#define MDLXNODE_RibbonEmitter 16384
#define MDLXNODE_Unshaded_EmitterUsesMdl 32768
#define MDLXNODE_SortPrimitivesFarZ_EmitterUsesTga 65536
#define MDLXNODE_LineEmitter 131072
#define MDLXNODE_Unfogged 262144
#define MDLXNODE_ModelSpace 524288
#define MDLXNODE_XYQuad 1048576
#define MDLXNODE_ViewDependent 0x80000000u // engine-private, set at load: billboarded, or under a billboarded node
#define MDLXNODE_CachedTrs 0x40000000u // engine-private, set at load: animated TRS with no global-sequence track

/* MDX CLID shape enum as read by retail 1.29.2 (0x90c354 / 0x914140). */
typedef enum {
    SHAPETYPE_BOX = 0,      /* vec3 min, vec3 max (24 B) */
    SHAPETYPE_CYLINDER = 1, /* vec3 base, float height, float radius (20 B) */
    SHAPETYPE_SPHERE = 2,   /* vec3 center, float radius (16 B) */
    SHAPETYPE_PLANE = 3,    /* float width, float height (8 B); skipped by ray picking */
} MODELCOLLISIONSHAPETYPE;

typedef struct mdxBounds_s {
    float radius;
    box3_t box;
} mdxBounds_t;

typedef struct mdxVertexSkin_s {
    uint8_t skin[4];
    uint8_t boneWeight[4];
} mdxVertexSkin_t;

typedef uint32_t replaceableID_t;

#define TEXREPL_NONE 0
#define TEXREPL_TEAMCOLOR 1
#define TEXREPL_TEAMGLOW 2

typedef struct mdxSequence_s {
    mdxObjectName_t name;
    uint32_t interval[2];
    float movespeed;     // movement speed of the entity while playing this animation
    uint32_t flags;      // &1: non looping
    float rarity;
    int syncpoint;
    mdxBounds_t bounds;
} mdxSequence_t;

typedef struct mdxInfo_s {
    mdxObjectName_t name;
    mdxFileName_t animationFile;
    mdxBounds_t bounds;
    uint32_t blendTime;
} mdxInfo_t;

typedef struct {
    int time;
    char data[];
} mdxKeyFrame_t;

typedef struct {
    uint32_t keyframeCount;
    MODELKEYTRACKDATATYPE datatype;
    MODELKEYTRACKTYPE linetype;
    uint32_t globalSeqId;        // GLBS index or 0xFFFFFFFF if none
    mdxKeyFrame_t values[];
} mdxKeyTrack_t;

typedef struct mdxGeosetAnim_s {
    float staticAlpha;        // 0 is transparent, 1 is opaque
    uint32_t flags;           // &2: color
    vec3_t staticColor;
    uint32_t geosetId;        // GEOS index or 0xFFFFFFFF if none
    mdxKeyTrack_t *alphas; // float
    mdxKeyTrack_t *colors; // vec3
    struct mdxGeosetAnim_s *next;
} mdxGeosetAnim_t;

typedef struct mdxNode_s {
    mdxObjectName_t name;
    uint32_t node_id; // globally unique id, used as the index in the hierarchy. index into PIVT
    uint32_t parent_id; // parent MDLGENOBJECT's objectId or 0xFFFFFFFF if none
    uint32_t flags;
    mdxKeyTrack_t *translation; // vec3
    mdxKeyTrack_t *rotation; // quat
    mdxKeyTrack_t *scale; // vec3
} mdxNode_t;

typedef struct mdxBone_s {
    mdxNode_t node;
    uint32_t geoset_id;
    uint32_t geoset_animation_id;
    struct mdxBone_s *next;
} mdxBone_t;

typedef struct mdxHelper_s {
    mdxNode_t node;
    struct mdxHelper_s *next;
} mdxHelper_t;

typedef struct mdxAttachment_s {
    mdxNode_t node;
    char path[MODEL_ATTACHMENT_PATH_LENGTH];
    uint32_t attachmentID;
    uint32_t words; /* of the name, as bits (r_socket.c); 0 until the first search reads it */
    mdxKeyTrack_t *Visibility;
    struct mdxAttachment_s *next;
} mdxAttachment_t;

typedef struct mdxAttachmentPosition_s {
    cstring_t name;
    cstring_t path;
    uint32_t index; /* place in the list it came from */
    vec3_t origin;
    mat4_t transform;
} mdxAttachmentPosition_t;

/* The entity whose MDX_AIM_BONE the pose evaluated now turns (r_mdx_aim.c); without a state the node just follows its
 * animation. */
typedef struct {
    struct mdxAim_s *state;
    struct mdxModel_s const *model;
    vec2_t point; /* world XY of the target */
} mdxAimScope_t;

typedef struct {
    bool previous_valid;
    uint32_t previous_time;
    mdxAimScope_t previous_aim;
    struct mdxModel_s const *previous_speaker;
} mdxAnimationTimeScope_t;

typedef enum {
    MODELLIGHTTYPE_OMNI = 0x0,
    MODELLIGHTTYPE_DIRECT = 0x1,
    MODELLIGHTTYPE_AMBIENT = 0x2,
} MODELLIGHTTYPE;

#define MDLX_LIGHT_SHADE 0.4f // mdxLight_t.shade where a file has none

typedef struct mdxLight_s {
    mdxNode_t node;
    MODELLIGHTTYPE type;
    float AttenuationStart;
    float AttenuationEnd;
    vec3_t Color;
    float Intensity;
    vec3_t AmbColor;
    float AmbIntensity;
    float shade;      /* of 3.0's files: a sun's light in its shade over the full one */
    float falloff[5]; /* of 3.0's files: 0, 0, 0.0005, 0, 0.00001 in every lamp and fire, so the shader has them */
    struct {
        mdxKeyTrack_t *Visibility;
        mdxKeyTrack_t *Color;
        mdxKeyTrack_t *Intensity;
        mdxKeyTrack_t *AmbColor;
        mdxKeyTrack_t *AmbIntensity;
        mdxKeyTrack_t *AttenuationStart;
        mdxKeyTrack_t *AttenuationEnd;
    } keytracks;
    struct mdxLight_s *next;
} mdxLight_t;

typedef struct mdxCollisionShape_s {
    mdxNode_t node;
    MODELCOLLISIONSHAPETYPE type;
    vec3_t vertex[2];
    float radius;
    struct mdxCollisionShape_s *next;
} mdxCollisionShape_t;

typedef struct mdxGlobalSequence_s {
    uint32_t value;
} mdxGlobalSequence_t;

typedef struct mdxEvent_s {
    mdxNode_t node;
    uint32_t num_keys;
    uint32_t globalSeqId;
    uint32_t *keys;
    struct mdxEvent_s *next;
} mdxEvent_t;

typedef struct mdxTexture_s {
    replaceableID_t replaceableID;
    char path[MDX_TEXTURE_PATH_LENGTH];
    int nWrapping; //(1:WrapWidth; 2:WrapHeight; 3:Both)
    int texid;
    texture_t const *resolved; /* cached R_FindTextureByID(texid) from load time */
} mdxTexture_t;

typedef struct mdxMaterialLayer_s {
    BLEND_MODE blendMode;
    mdxGeoFlags_t flags;
    uint32_t textureId;        // TEXS index or 0xFFFFFFFF for none
    uint32_t transformId;      // TXAN index or 0xFFFFFFFF for none
    int coordId;           // UAVS index or -1 for none, defines vertex buffer format coordId == -1 ? GxVBF_PN : GxVBF_PNT0
    float staticAlpha;
    mdxKeyTrack_t *alpha; // float
    mdxKeyTrack_t *flipbook; // int
    uint32_t shader;                 // MDX_SHADER_*
    uint32_t slots[MDX_LAYER_SLOTS]; // TEXS index of each MDX_SLOT_*, 0xFFFFFFFF for none; [MDX_SLOT_COLOR] is textureId
    float emissive;
    vec3_t fresnelColor;
    float fresnelOpacity, fresnelTeamColor;
    mdxKeyTrack_t *emissiveTrack;         // float
    mdxKeyTrack_t *fresnelColorTrack;     // vec3
    mdxKeyTrack_t *fresnelOpacityTrack;   // float
    mdxKeyTrack_t *fresnelTeamColorTrack; // float
} mdxMaterialLayer_t;

typedef struct mdxMaterial_s {
    int priority;
    int flags;
    int num_layers;
    mdxMaterialLayer_t *layers;
    mdxKeyTrack_t *emission; // float
    mdxKeyTrack_t *alpha; // float
    mdxKeyTrack_t *flipbook; // int
    struct mdxMaterial_s *next;
} mdxMaterial_t;

typedef struct mdxTextureAnim_s {
    mdxKeyTrack_t *translation; // vec3
    mdxKeyTrack_t *rotation; // quat
    mdxKeyTrack_t *scale; // vec3
    struct mdxTextureAnim_s *next;
} mdxTextureAnim_t;

typedef struct mdxCamera_s {
    mdxObjectName_t name;
    vec3_t pivot;
    float fieldOfView;      // default is 0.9500215
    float farClip;          // default is 27.7777786
    float nearClip;         // default is 0.222222224
    vec3_t targetPivot;
    mdxKeyTrack_t *translation; // vec3
    mdxKeyTrack_t *roll; // float
    mdxKeyTrack_t *targetTranslation; // vec3
    struct mdxCamera_s *next;
} mdxCamera_t;

typedef struct {
    uint32_t start, end, repeat;
} mdxParticleAnimation_t;

enum {
    MDX_PRE2_FILTER_BLEND = 0,
    MDX_PRE2_FILTER_ADDITIVE,
    MDX_PRE2_FILTER_MODULATE,
    MDX_PRE2_FILTER_MODULATE_2X,
    MDX_PRE2_FILTER_ALPHAKEY,
    MDX_PRE2_FILTER_COUNT,
};

static inline BLEND_MODE MDLX_ParticleBlendMode(uint32_t filter_mode) {
    switch (filter_mode) {
        case MDX_PRE2_FILTER_BLEND:       return BLEND_MODE_BLEND;
        case MDX_PRE2_FILTER_ADDITIVE:    return BLEND_MODE_ADD;
        case MDX_PRE2_FILTER_MODULATE:    return BLEND_MODE_MODULATE;
        case MDX_PRE2_FILTER_MODULATE_2X: return BLEND_MODE_MODULATE_2X;
        case MDX_PRE2_FILTER_ALPHAKEY:    return BLEND_MODE_ALPHAKEY;
        default:                          return BLEND_MODE_BLEND; /* loader normalizes malformed values */
    }
}

/* The blends 1.29.2 fades into the distance fog, unless the model marks the layer or emitter Unfogged. Additive and
 * modulated art keeps its strength: mixed toward the fog's colour, it would draw its whole quad in it (#3131). */
static inline bool MDLX_BlendTakesFog(BLEND_MODE mode) {
    return mode == BLEND_MODE_NONE || mode == BLEND_MODE_ALPHAKEY || mode == BLEND_MODE_BLEND;
}

typedef struct mdxParticleEmitter1_s {
    mdxNode_t node;
    float EmissionRate;
    float Gravity;
    float Longitude;
    float Latitude;
    mdxFileName_t path;
    float LifeSpan;
    float Speed;
    struct {
        mdxKeyTrack_t *EmissionRate;
        mdxKeyTrack_t *Gravity;
        mdxKeyTrack_t *Longitude;
        mdxKeyTrack_t *Latitude;
        mdxKeyTrack_t *LifeSpan;
        mdxKeyTrack_t *Speed;
        mdxKeyTrack_t *Visibility;
    } keytracks;
    model_t *particle; /* the emitted model, resolved from path on first emission (r_mdx_prem.c); one reference */
    float accumulator; /* fractional emissions carried between frames, as PRE2's */
    bool resolved; /* path was looked up once, so a missing model logs once and is not retried every frame */
    struct mdxParticleEmitter1_s *next;
} mdxParticleEmitter1_t;

typedef struct mdxParticleEmitter_s {
    mdxNode_t node;
    float Speed;
    float Variation;
    float Latitude;
    float Gravity;
    float LifeSpan;
    float EmissionRate;
    float Length;
    float Width;
    uint32_t FilterMode;
    uint32_t Rows;
    uint32_t Columns;
    uint32_t FrameFlags; /* PRE2 enum: 0 head, 1 tail, 2 both. */
    float TailLength;
    float Time;
    float SegmentColor[9];
    uint8_t Alpha[3];
    float ParticleScaling[3];
    mdxParticleAnimation_t LifeSpanUVAnim;
    mdxParticleAnimation_t DecayUVAnim;
    mdxParticleAnimation_t TailUVAnim;
    mdxParticleAnimation_t TailDecayUVAnim;
    uint32_t TextureID;
    uint32_t Squirt;
    int32_t PriorityPlane; // signed draw order, lower behind: the Wisp's black backdrop is -100 (#940)
    uint32_t ReplaceableId;

    struct {
        mdxKeyTrack_t *Visibility;
        mdxKeyTrack_t *EmissionRate;
        mdxKeyTrack_t *Width;
        mdxKeyTrack_t *Length;
        mdxKeyTrack_t *Speed;
        mdxKeyTrack_t *Latitude;
        mdxKeyTrack_t *Gravity;
        mdxKeyTrack_t *Variation;
    } keytracks;
    
    struct mdxParticleEmitter_s *next;

    /* Frame-persistent state — zeroed at load time, survives across frames */
    float accumulator;          /* emission rate accumulator for R_EmitParticles */
} mdxParticleEmitter_t;

#define BZ_MDX_RIBBON_INSTANCES 32 // concurrent instances of one ribboned model; missiles share one MDX

typedef struct mdxRibbonEmitter_s {
    mdxNode_t node;
    float heightAbove, heightBelow, alpha;
    vec3_t color;
    float lifespan;
    uint32_t textureSlot, emissionRate, rows, columns, materialId;
    float gravity;
    struct {
        mdxKeyTrack_t *Visibility;
        mdxKeyTrack_t *HeightAbove;
        mdxKeyTrack_t *HeightBelow;
        mdxKeyTrack_t *Alpha;
        mdxKeyTrack_t *Color;
        mdxKeyTrack_t *TextureSlot;
    } keytracks;
    struct mdxRibbonEmitter_s *next;
} mdxRibbonEmitter_t;

typedef struct mdxRibbonInstance_s {
    uint32_t number, stamp, team;
    trail_t *trails; /* engine trails, one per emitter; game owns the per-model store */
    uint32_t ntrails;
    struct mdxRibbonInstance_s *next;
} mdxRibbonInstance_t;

/* Entity-less trail copy: the entity stopped being drawn (freed, culled, out
 * of PVS) while edges were still live. Advances with no new emission and draws
 * through the same material path until empty, so missile trails fade over
 * their lifespan instead of popping with the edict. */
typedef struct mdxDetachedRibbon_s {
    struct mdxModel_s *model;
    uint32_t number; /* origin entity; dropped if that entity draws again */
    uint32_t emitter, materialId, columns, rows, slot, team;
    float lifespan, gravity;
    trail_t trail;
    struct mdxDetachedRibbon_s *next;
} mdxDetachedRibbon_t;

/* One matrix a geoset's skin refers to: a node's, or the mean of a whole matrix group's, for a group of more bones than
 * a vertex has slots. Built by mdx_pack_vertices, turned into matrices by MDLX_PaletteMatrix. */
typedef struct {
    int first;      /* the node's id; with more than one node, where they begin in the geoset's matrices */
    uint32_t count; /* nodes; 1, or more than MAX_SKIN_BONES */
} mdxPaletteEntry_t;

typedef struct mdxGeoset_s {
    vec3_t *vertices;
    vec3_t *normals;
    vec2_t *texcoord; /* UVAS channels, each num_texcoord elements; channel zero remains the packed vertex UV. */
    mdxBounds_t *bounds;
    mdxBounds_t default_bounds;
    mdxGeosetAnim_t *geosetAnim;
    uint16_t *skin;   /* MDX_SKIN_NUMBERS a vertex: places in matrices, then weights; NULL where vertexGroups say it */
    vec4_t *tangents; /* one a vertex, or NULL */
    int *matrices;
    mdxPaletteEntry_t *matrixPalette;
    int *primitiveTypes;
    int *primitiveCounts;
    short *triangles;
    char *vertexGroups;
    int *matrixGroupSizes;
    mdxMaterial_t *material; /* resolved once after MTLS/GEOS parsing */
    int materialID;
    int group;
    int selectable;// (0:none;4:Unselectable)
    uint32_t lod; /* level of detail, 0 the finest */
    uint32_t name_hash; /* MDLX_MeshNameHash */
    struct mdxGeoset_s *coarse; /* the same mesh with fewer triangles, on this one's matrixPalette; or NULL */
    int num_vertices;
    int num_normals;
    int num_tangents;
    int num_texcoord;
    int num_matrices;
    int num_matrixPalette;
    int num_primitiveTypes;
    int num_primitiveCounts;
    int num_triangles;
    int num_vertexGroups;
    int num_matrixGroupSizes;
    int num_bounds;
    int num_texcoordChannels;    
    ARRAY(uint32_t, vaos); /* One binding per authored UV channel, sharing positions, skinning and indices. */
    uint32_t indexofs; // bytes into the model-owned index buffer; indices remain geoset-local
    uint32_t index; /* file order; instanced solid draws and the alpha pass's ties sort by it (MDLX_LayerPlace) */
    uint32_t palette_ofs; /* first entry of this geoset's bones in an instance's palette (MDLX_PrepareInstancing) */
    struct mdxGeoset_s *next;
} mdxGeoset_t;

/* The ids of the nodes whose mean a palette entry is. */
static inline int const *MDX_PaletteNodes(mdxGeoset_t const *geo, mdxPaletteEntry_t const *entry) {
    return entry->count > 1 ? geo->matrices + entry->first : &entry->first;
}

/* Every mesh of a model: each geoset, then its coarse one. */
#define FOR_EACH_MESH(mesh, model) \
    for (mdxGeoset_t *mesh##_of = (model)->geosets, *mesh = mesh##_of; mesh##_of; \
         mesh = mesh == mesh##_of && mesh##_of->coarse ? mesh##_of->coarse : (mesh##_of = mesh##_of->next))

/* The mesh to draw of a geoset (MDLX_DrawsCoarse). */
static inline mdxGeoset_t const *MDX_DetailMesh(mdxGeoset_t const *geo, bool coarse) {
    return coarse && geo->coarse && geo->coarse->num_triangles ? geo->coarse : geo;
}

/* coordId=-1 is the untextured/native default; invalid positive channels must not silently use UV0. */
static inline uint32_t MDX_GeosetArray(mdxGeoset_t const *geo, int coord) {
    uint32_t index = coord == -1 ? 0 : (uint32_t)coord;
    return index < ARRAY_COUNT(geo->vaos) ? geo->vaos[index] : 0;
}

typedef struct mdxSprite_s {
    void const *id, *scope;
    uint32_t time;
    mdxParticleEmitter_t *emitters;
    particleScene_t particles;
    struct mdxSprite_s *next;
} mdxSprite_t;

typedef struct mdxProgram_s mdxProgram_t; /* r_mdx_popcorn.c */

/* A PopcornFX emitter (CORN). */
typedef struct mdxPopcorn_s {
    mdxNode_t node;
    mdxFileName_t path;   /* of the program, "SharedFX/Hero_Glow/Hero_Glow.pkfx" */
    mdxFileName_t states; /* the sequences it plays in, "Always=On, Death=Off" */
    float lifespan, rate, speed, color[4]; /* factors for the program */
    mdxKeyTrack_t *rates, *alphas, *visibility;
    struct mdxPopcorn_s *next;
    mdxProgram_t *program; /* NULL: there is no such file */
    uint16_t *textures;    /* of the model, for each renderer of the program */
    bool *plays;           /* in each sequence, at least one */
    bool by_name;          /* it plays in the sequences that `states` names alone */
} mdxPopcorn_t;

typedef struct mdxModel_s {
    uint32_t buffers[BZ_MDX_BUFFER_COUNT];
    uint32_t version;
    mdxInfo_t info;
    mdxBounds_t bounds;
    mdxGeoset_t *geosets;
    mdxTexture_t *textures;
    mdxSequence_t *sequences;
    mdxEvent_t *events;
    mdxMaterial_t *materials;
    mdxTextureAnim_t *textureAnims;
    mdxBone_t *bones;
    mdxGeosetAnim_t *geosetAnims;
    mdxCollisionShape_t *collisionShapes;
    mdxHelper_t *helpers;
    mdxCamera_t *cameras;
    mdxGlobalSequence_t *globalSequences;
    mdxParticleEmitter1_t *emitters1;
    mdxParticleEmitter_t *emitters;
    mdxRibbonEmitter_t *ribbons;
    mdxRibbonInstance_t *ribbon_states;
    mdxPopcorn_t *popcorn; /* PopcornFX emitters */
    bool plays_popcorn; /* their programs run (r_mdx_popcorn.c); else r_mdx_classic.c stands in for them */
    mdxPopcorn_t *hero_glow; /* the one of a hero's glow (r_mdx_glow.c) */
    struct model *classic; /* the Classic version of this model, or NULL */
    uint16_t *classic_sequences; /* for each sequence the companion's, CLASSIC_NO_SEQUENCE for none */
    uint8_t muted; /* MUTE_*: what a companion does not emit, as its model does itself */
    uint32_t ribbon_tick; /* last frame the orphan sweep ran for this model */
    mdxSprite_t *sprites;
    mdxAttachment_t *attachments;
    mdxLight_t *lights;
    mdxNode_t *nodes[MDX_MAX_NODES];
    mdxNode_t *node_list[MDX_MAX_NODES]; /* compact list of present nodes; avoids scanning 1024 slots per frame */
    uint16_t view_node_list[MDX_MAX_NODES]; /* indices into node_list for MDLXNODE_ViewDependent nodes */
    uint16_t trs_node_list[MDX_MAX_NODES]; /* indices into node_list for MDLXNODE_CachedTrs nodes */
    int num_nodes;
    struct mdxFace_s *face; /* of a model that names one (r_mdx_face.c), or NULL */
    mdxNode_t const *aim_node; /* the node named MDX_AIM_BONE, or NULL; set by MDLX_PrepareInstancing */
    vec3_t *pivots;
    int num_textures;
    int num_sequences;
    int num_globalSequences;
    int num_pivots;
    uint32_t palette_size; /* bone matrices per instance: every geoset's palette, one entry minimum each */
    uint32_t instance_worst_texels; /* worst-case instance staging texels (model + palette + all layer records) */
    uint32_t num_view_nodes; /* nodes flagged MDLXNODE_ViewDependent */
    uint32_t num_trs_nodes; /* nodes flagged MDLXNODE_CachedTrs */
    bool instanced; /* layers can share instanced draws: no light nodes, ribbons, texture animation or flipbooks */
    bool view_palette; /* a bone palette uses a view-dependent node, so instances of one sample differ */
    bool flags_baked; /* static capability flags below were computed by MDLX_PrepareInstancing */
    bool has_render_attachments; /* at least one attachment carries a non-empty child-model path */
    bool has_global_events; /* at least one event tracks a global sequence */
    bool has_replaceable_11; /* at least one texture has replaceableID 11 (terrain-fitted cliff) */
    float pick_motion_pad; /* model units; conservative sum of bone translation amplitudes for trace broadphase */
    float pick_scale; /* max bone scale component >= 1.0f for trace broadphase */
    bool has_bone_rotation; /* at least one bone/helper node animates rotation */
    bool has_hd_material; /* at least one layer is of the Reforged art, and so are its lights' intensities */
    uint32_t coarse_triangles; /* of all coarse meshes; 0 without */
    float detail_size; /* the longest side of the bounds, model units */
    bool has_alpha_material; /* at least one material draws in the alpha pass (MDLX_IsBlendedMaterial) */
} mdxModel_t;

/* Model camera inputs and output matrices travel together through cinematic extraction. */
typedef struct mdxCameraView_s {
    mdxModel_t const *model;
    uint32_t frame;
    uint32_t camera_index;
    float aspect;
    mat4_t *output;
    mat4_t *light;
    bool portrait; /* `light` is that of a portrait of the Reforged graphics, for its shadows */
} mdxCameraView_t;

typedef struct {
    modelProg_t *shader;
} mdlx_state_t;

extern mdlx_state_t mdlx;
extern mat4_t node_matrices[MDX_MAX_NODES];

/* One pose sample of a model: the inputs of MDLX_BindBoneMatrices. */
typedef struct mdxPose_s {
    mdxModel_t const *model;
    mat4_t const *transform;
    uint32_t frame, oldframe;
} mdxPose_t;

/* The animation interval an event dispatch tests keys against, with both ends' sequences resolved. */
typedef struct mdxEventSpan_s {
    mdxModel_t const *model;
    uint32_t previous_frame, current_frame, previous_time, current_time;
    mdxSequence_t const *previous_seq, *current_seq;
} mdxEventSpan_t;

bool MDLX_MotionBox(mdxModel_t const *model, uint32_t frame, box3_t *out); /* wider than bounds.box: with what the animation moves */
mdxSequence_t const *R_FindSequenceAtTime(mdxModel_t const *model, uint32_t time);
/* The game holds this entity's animation: both samples are one frame. R_AdvanceFrameClocks writes one frame to both
 * of an RF_FRAME_CLOCK entity, which the game marks only while its animation runs, so that one is never held. */
static inline bool MDLX_FrameHeld(renderEntity_t const *ent) {
    return ent->oldframe == ent->frame && !(ent->flags & RF_FRAME_CLOCK);
}
mdxEventSpan_t MDLX_EventSpan(mdxModel_t const *model, uint32_t const frames[2], uint32_t const times[2]);
bool MDLX_EventKeyCrossedSpan(mdxEventSpan_t const *span, mdxEvent_t const *event, uint32_t key);
void MDLX_BindNodeChains(mdxPose_t const *pose, mdxNode_t const *const *nodes, uint32_t count);
typedef enum { MDLX_SAMPLE_BOUND, MDLX_SAMPLE_SHARED } mdxSampleBind_t;
mdxSampleBind_t MDLX_BindPoseSample(mdxPose_t const *pose, uint32_t *palette);
void MDLX_EnsurePoseSampleRestored(void);
/* Its particles come from nodes, so node_matrices has to be its own in the solid pass. */
static inline bool MDLX_ParticlesNeedPose(mdxModel_t const *model) {
    return model->emitters || model->emitters1 || model->plays_popcorn;
}
void MDLX_ReleaseModelNode(mdxNode_t *node); /* its tracks */
void MDLX_SetPoseSamplePalette(uint32_t palette);
uint32_t MDLX_PoseSampleHits(void);
void MDLX_ReleasePoseSamples(void);
void MDLX_ForgetTrsModel(mdxModel_t const *model);
bool MDLX_EventKeyCrossed(mdxModel_t const *model, mdxEvent_t const *event, uint32_t key, uint32_t previous_frame, uint32_t current_frame, uint32_t previous_time, uint32_t current_time);
void MDLX_GetModelKeytrackValue(mdxModel_t const *model, mdxKeyTrack_t const *keytrack, uint32_t time, handle_t output);
/* Declare NAME as an emitter's static value, replaced by its animated track at `frame` when it has one (PRE2, PREM). */
#define GET_PARTICLE_ANIM_PARAM(model_t, EMITTER, NAME) \
float NAME = EMITTER->NAME; \
if (EMITTER->keytracks.NAME) { \
    MDLX_GetModelKeytrackValue(model_t, EMITTER->keytracks.NAME, frame, &NAME); \
}
void MDLX_GetViewKeytrackValue(mdxModel_t const *model, mdxKeyTrack_t const *keytrack, uint32_t time, handle_t output);
void MDLX_PushEntityAnimationTime(renderEntity_t const *entity, mdxAnimationTimeScope_t *scope);
void MDLX_PopEntityAnimationTime(mdxAnimationTimeScope_t const *scope);
void MDLX_UpdateEntityAnimationPause(renderEntity_t const *entity);
/* r_mdx_aim.c: the head of a tower turns to its target. MDLX_PushEntityAnimationTime begins and Pop ends it. */
#define MDX_AIM_BONE "bone_turret" // node name; the whole name 1.29.2 looks up, in any case (0x967570)
mdxAimScope_t MDLX_AimBegin(renderEntity_t const *entity, uint32_t now);
void MDLX_AimEnd(mdxAimScope_t const *previous);
bool MDLX_AimActive(mdxModel_t const *model);
void MDLX_AimNode(mdxModel_t const *model, mat4_t const *model_matrix, mdxNode_t const *node, mat4_t *global);
typedef enum { BLOCKREAD_OK, BLOCKREAD_ERROR } blockReadCode_t; /* of a chunk's reader (r_mdx_load.c) */
/* r_mdx_face.c: the face of a model that speaks. Begun and ended with the aim. */
typedef struct mdxFace_s mdxFace_t;
extern mdxModel_t const *mdx_speaker;
mdxModel_t const *MDLX_FaceBegin(renderEntity_t const *entity);
void MDLX_FaceEnd(mdxModel_t const *previous);
/* As MDLX_AimActive: the pose evaluated now is one entity's alone. */
static inline bool MDLX_FaceActive(mdxModel_t const *model) { return mdx_speaker == model; }
void MDLX_PoseFace(mdxModel_t const *model, mat4_t *locals);
blockReadCode_t MDLX_ReadFAFX(sizeBuf_t *sb, mdxModel_t *model);
blockReadCode_t MDLX_ReadBPOS(sizeBuf_t *sb, mdxModel_t *model);
void MDLX_FreeFace(mdxFace_t *own);
void MDLX_ForgetFaceSets(void);
void MDLX_GetAnimatedColorTrackValue(mdxModel_t const *model, mdxKeyTrack_t const *keytrack, uint32_t time, vec3_t *output);
void MDLX_GetGeosetAnimationStaticColor(mdxGeosetAnim_t const *geosetAnim, vec3_t *output);
void MDLX_BindBoneMatrices(mdxModel_t const *model, mat4_t const *model_matrix, uint32_t frame1, uint32_t frame0);
bool MDLX_EvaluateLight(mdxModel_t const *model, mdxLight_t const *light,
                        mat4_t const *model_matrix, uint32_t frame, bool use_visibility,
                        rModelLight_t *output);
bool MDLX_SampleFirstLight(model_t const *model, float ratio, rModelLight_t *output);
#define MDLX_SCENE_LIGHTS_MAX 256 // lights; omni model lights kept for one world view's terrain and nearby models
#define MDLX_MODEL_LIGHT_SHARE 0.02f // ratio; a scene light lighting a model by less (5 of 255) is left out of it
#define MDLX_TERRAIN_LIGHT_SHARE 0.005f // ratio; omni share below ~1.3/255 on a terrain chunk is invisible and skipped
void MDLX_SceneLightsBegin(void);
void MDLX_SceneLightsBeginView(void);
void MDLX_SceneLightsAdd(rModelLight_t const *lights, int count);
uint32_t MDLX_SceneLightsShadow(vec3_t const *centre, rModelLight_t *out, uint32_t max);
int MDLX_SceneLightsCount(void);
int MDLX_SceneLightsNear(vec3_t const *centre, float share, rModelLight_t *out, int max);
int MDLX_SceneLightsForBox(box3_t const *box, float min_share, rModelLight_t *out, int max);
#define MDLX_LIGHT_SETS 128 // groups of lights in a view; one holds the lights that reach the same place
#define MDLX_LIGHT_NO_SET UINT32_MAX
void MDLX_LightSetsBegin(void);
uint32_t MDLX_LightSet(mat4_t const *transform);
color32_t R_W3LitColor(environLight_t const *light, color32_t color);
mdxSequence_t const *MDLX_FindSequenceByName(mdxModel_t const *model, cstring_t name);
uint32_t MDLX_CollectAttachmentPositions(mdxModel_t const *model, mat4_t const *model_matrix,
                                      uint32_t frame, uint32_t oldframe, cstring_t prefix,
                                      mdxAttachmentPosition_t *positions, uint32_t max_positions);
/* Pose generation belongs to the shared scratch matrices; only a caller that
 * just rendered/bound this pose should pass it to the reuse variant. */
uint64_t MDLX_BoundBonePoseGeneration(void);
/* Bounded, per-view alpha reuse; end invalidates every saved pose. */
void MDLX_ViewPoseBegin(void);
void MDLX_ViewPoseEnd(void);
bool MDLX_ViewPoseCachedDraw(renderEntity_t const *entity, mdxModel_t const **model,
                             mat4_t *transform);
void MDLX_ViewPoseStore(renderEntity_t const *entity, mdxModel_t const *model,
                        mat4_t const *transform, uint32_t frame, uint32_t oldframe);
bool MDLX_ViewPoseRestore(renderEntity_t const *entity, mdxModel_t const *model,
                          mat4_t const *transform, uint32_t frame, uint32_t oldframe);

uint32_t MDLX_CollectAttachmentPositionsWithPose(mdxModel_t const *model, mat4_t const *model_matrix,
                                      uint32_t frame, uint32_t oldframe, cstring_t prefix,
                                      mdxAttachmentPosition_t *positions, uint32_t max_positions,
                                      uint64_t pose_generation);
/* The points that carry a model, once for all passes of a view (r_mdx_children.c). */
#define MDLX_CHILD_MODELS 32u // of one model
uint32_t MDLX_CollectChildModels(mdxPose_t const *pose, mdxAttachmentPosition_t *points, uint32_t max);
void MDLX_ChildModelsBegin(void);
void MDLX_ChildModelsEnd(void);
uint32_t MDLX_ChildModelsEvaluated(void); /* times so far, for tests */
uint32_t MDLX_EntityClock(void); /* the time global sequences run on, of the entity being drawn */
bool MDLX_EventObjectId(mdxEvent_t const *event, cstring_t type, char *out, uint32_t out_size);
bool MDLX_EventWorldTransform(mdxModel_t const *model, mdxEvent_t const *event,
                              renderEntity_t const *entity, mat4_t const *model_transform,
                              mat4_t *out);

/* CPU-packed MDX geometry built on a worker thread and uploaded to GL on the main thread. */
typedef struct {
    vertex_t *vertices;
    uint16_t *indices;
    vec2_t *uvs;
    uint32_t verts, elems, uvcount;
    int8_t (*tangents)[4]; /* one a vertex when the Reforged graphics are on and a geoset has them, else NULL */
} mdxGeometryPack_t;

mdxModel_t *R_ParseModelMDLX_CPU(void *buffer, uint32_t size);
mdxModel_t *R_LoadModelMDLX(void *buffer, uint32_t size);
void MDLX_FreeParsedCPU(mdxModel_t *model);
void MDLX_Release(mdxModel_t *model);
void MDLX_ReleaseModelGeoset(mdxGeoset_t *geoset);
void MDX_PackBuffersCPU(mdxModel_t *model, mdxGeometryPack_t *out);
void MDX_UploadBuffersGPU(mdxModel_t *model, mdxGeometryPack_t *pack);
void MDX_FreeGeometryPack(mdxGeometryPack_t *pack);
void MDX_BuildBuffers(mdxModel_t *model);
void MDX_SplitGeosets(mdxModel_t *model);
uint32_t MDLX_MeshNameHash(char const *name, size_t size);
void MDLX_PairLevels(mdxModel_t *model);
void MDLX_MeasureDetail(mdxModel_t *model);
void MDLX_DetailBegin(void);
bool MDLX_DrawsCoarse(mdxModel_t const *model, mat4_t const *transform);
void MDX_ReleaseBuffers(mdxModel_t *model);
void MDX_PackModelGeometry(mdxModel_t *model, vertex_t *vertices, uint16_t *indices);
void MDLX_Init(void);
void MDLX_Shutdown(void);
/* Classify parent-model alpha work before evaluating its bone pose. Child
 * attachments are handled separately by R_RenderModel after this call. */
bool MDLX_ModelHasAlphaWork(renderEntity_t const *entity, mdxModel_t const *model);
void MDX_RenderModel(renderEntity_t const *entity, mdxModel_t const *model, mat4_t const *model_matrix);
bool MDLX_TraceModel(renderEntity_t const *ent, line3_t const *line, vec3_t *intersection, traceHitTier_t *tier);
bool MDLX_TraceWalkableSurface(renderEntity_t const *ent, line3_t const *line, vec3_t *intersection);
bool MDLX_ExtractCamera(mdxCameraView_t const *view);
void MDLX_FitPortraitLight(vec3_t const *at, float reach, mat4_t *out);
bool MDLX_SetEntityAnimationFrame(model_t const *model, cstring_t anim, renderEntity_t *entity);
void MDLX_DrawSpriteInstance(drawSprite_t const *sprite, color32_t tint);
void MDLX_ReleaseSprites(mdxModel_t *model);
void MDLX_ReleaseRibbonStates(mdxRibbonInstance_t *state);
void MDLX_DrawSprite(model_t const *model, cstring_t anim, float x, float y);
void MDLX_DrawSpriteTinted(model_t const *model, cstring_t anim, float x, float y, color32_t tint);

texture_t const *MDLX_GetTexture(mdxModel_t const *, uint32_t, uint32_t, uint32_t, texture_t const *, uint32_t);
void MDLX_RenderParticleEmitters(renderEntity_t const *, mdxModel_t const *, mat4_t const *);
float MDLX_InterpolatedFrame(mdxModel_t const *model, renderEntity_t const *entity);
float *MDLX_EmitterAccum(void const *emitter, renderEntity_t const *entity, float *fallback);
void MDLX_ForgetEmitterAccumulators(void const *emitter);
void MDLX_ResetEmitterAccumulators(void);
void MDLX_ResetSquirtCache(void);
/* A model that another one brings, by its path; read by a worker, NULL while `waits` (r_game.c). */
model_t *R_W3PartModel(cstring_t path, bool *waits);
void R_W3ForgetPartModels(void);

/* PREM (ParticleEmitter1) model particles, r_mdx_prem.c: emitted from the solid pass beside PRE2, drawn with the
 * world's event children, cleared with them at map changes. */
void MDLX_EmitModelParticles(renderEntity_t const *entity, mdxModel_t const *model, mat4_t const *model_matrix);
void MDLX_DrawModelParticles(void);
void MDLX_ClearModelParticles(void);
bool MDLX_ModelParticleTransform(uint32_t slot, uint32_t now, mat4_t *out);
bool MDLX_ModelParticlePath(cstring_t authored, char *out, uint32_t size);
#ifdef BZ_TESTS
float MDLX_TestSquirtCount(renderEntity_t const *, mdxModel_t const *, mdxParticleEmitter_t const *, float);
#endif
void MDLX_RenderRibbonEmitters(renderEntity_t const *, mdxModel_t const *, mat4_t const *);
void MDLX_DrawRibbonVerts(mdxModel_t const *model, vertex_t *verts, uint32_t nverts,
                          mdxMaterial_t const *material, uint32_t team);
mdxMaterial_t *MDLX_MaterialAt(mdxModel_t const *model, uint32_t id);
uint32_t MDLX_EmitRibbonVertices(mdxModel_t *model, renderEntity_t const *entity, mat4_t const *model_matrix,
                               mdxRibbonEmitter_t *ribbon, vertex_t *out, uint32_t max);
void MDLX_TickDetachedRibbons(void); /* once after the world's alpha draws: fade entity-less trails */
void MDLX_ForgetRibbonModel(mdxModel_t *model); /* model release: drop registry entry and its orphans */
uint32_t MDLX_DetachedRibbonCount(void); /* headless lifecycle diagnostic; no material or GL state */
bool MDLX_SetLayerBlend(mdxMaterialLayer_t const *layer, uint32_t layerID);
void MDLX_ApplyLayerFlags(mdxMaterialLayer_t const *layer);

/* Shared by single and instanced geoset draws (r_mdx_geoset.c). */
typedef struct mdxLayerState_s {
    modelProg_t *shader;
    mdxModel_t const *model;
    mdxMaterialLayer_t const *layer;
    uint32_t layerID;
    bool translucent; /* instance tint alpha below one: opaque layers blend */
    bool additive; /* RF_ADDITIVE: every layer adds onto the scene, weighted by its alpha */
    bool unshaded;
} mdxLayerState_t;
/* One entity's draw: the scene-array entry (cache identity), the entity actually drawn (an animation
 * remap may substitute a stack copy) and its resolved model and world transform. */
typedef struct mdxEntityDraw_s {
    renderEntity_t const *scene, *entity;
    mdxModel_t const *model;
    mat4_t const *transform;
} mdxEntityDraw_t;
/* BlzShowUnitTeamGlow(false): a Hero without the glow under its feet. */
static inline bool MDLX_GlowOff(uint16_t effect_flags, mdxTexture_t const *texture) {
    return effect_flags & EFX_NO_TEAM_GLOW && texture->replaceableID == TEXREPL_TEAMGLOW;
}
/* One geoset layer with everything its tracks say this frame, ready to draw now or later in the pass: the alpha pass
 * sorts its layers first. The model's own state (matrix, bones, lights) is the shader's, or mdxSceneModel_t's. */
/* What the Reforged graphics draw a layer with besides its colour texture (r_mdx_hd.c); NULL for what it lacks. */
typedef struct {
    texture_t const *normal, *orm, *emissive, *team;
    vec4_t rim; /* colour and strength of the layer's rim light, */
    float rim_team, gain; /* the team colour's share of it; the glow's brightness */
    bool glossy, unit; /* unit: BZ_HD_UNIT */
} mdxHdLayer_t;
typedef struct {
    mdxModel_t const *model;
    mdxMaterialLayer_t const *layer;
    uint32_t frame, team;
    texture_t const *skin;
    uint32_t skin_slot;
    bool unit;
} mdxHdSource_t;
/* `color` is the layer's colour texture as MDLX_GetTexture found it; a skin's Reforged picture takes its place. */
void MDLX_HdLayer(mdxHdSource_t const *from, texture_t const **color, mdxHdLayer_t *out);
bool MDLX_HdLayerMoves(mdxMaterialLayer_t const *layer);
void MDLX_BindHdLayer(modelProg_t *shader, mdxHdLayer_t const *hd);
void MDLX_SetHdView(modelProg_t *shader); /* once a view and program */
typedef struct mdxLayerDraw_s {
    mdxLayerState_t state;
    mdxHdLayer_t hd;
    mdxGeoset_t const *geoset, *boned; /* the mesh, and the geoset with its bones' palette: a coarse mesh has none */
    texture_t const *texture;
    vec4_t color; /* u_geosetColor */
    mat3_t uv;
    uint32_t vao;
} mdxLayerDraw_t;
void MDLX_DrawLayer(mdxLayerDraw_t const *draw);
uint32_t MDLX_GeosetPalette(mdxModel_t const *model, mdxGeoset_t const *geoset, mat4_t *bones);
void MDLX_MeanMatrix(mdxModel_t const *model, int const *nodes, uint32_t count, mat4_t *out);
void MDLX_PaletteMatrix(mdxModel_t const *model, mdxGeoset_t const *geoset, uint32_t index, mat4_t *out);
void MDLX_UseView(modelProg_t *shader);
/* Where an emitter or a ribbon counts in the draw order: its pivot in the file, as a geoset counts by the extents in the
 * file. 1.29.2 places both with the model's matrix alone: neither the node's own tracks nor its parent's move them in the
 * order (world-layers.py, #2942). We took the posed pivot, so a Banshee's glow rose past her robe and covered it. */
static inline vec3_t MDLX_OrderPivot(mdxModel_t const *model, uint32_t node) {
    return node < (uint32_t)model->num_pivots ? model->pivots[node] : (vec3_t){ 0 };
}
bool MDLX_ApplyLayerState(mdxLayerState_t const *state);
void MDLX_ResetGeosetState(modelProg_t *shader, bool forceUnshaded);
int MDLX_ShadowMode(void);
void MDLX_SetViewState(modelProg_t *shader);
void MDLX_SetLighting(modelProg_t *shader, mdxEntityDraw_t const *draw);
void MDLX_SetBatchLighting(modelProg_t *shader, uint32_t set); /* of MDLX_LightSet */
mat3_t MDLX_LayerUVMatrix(mdxModel_t const *model, mdxMaterialLayer_t const *layer, uint32_t frame);
mdxMaterial_t *MDLX_GetMaterialAtIndex(mdxGeoset_t const *geoset, mdxModel_t const *model);
bool MDLX_IsBlendedLayer(mdxMaterialLayer_t const *layer);
/* Whether a material's layers belong to the alpha pass. Its first layer decides for all of them, as in 1.29.2 (#2942,
 * world-layers.py): most units' skin is a texture blended over a solid team colour, and it draws with the solids. We
 * left that texture for the alpha pass, so water and smoke before a unit went under its skin. */
static inline bool MDLX_IsBlendedMaterial(mdxMaterial_t const *material) {
    return material && material->num_layers > 0 && material->layers[0].blendMode >= BLEND_MODE_BLEND;
}
vec4_t MDLX_EvaluateGeosetColor(mdxModel_t const *model, mdxGeoset_t const *geoset, uint32_t frame);
bool MDLX_IsGeosetVisible(mdxModel_t const *model, mdxGeoset_t const *geoset, uint32_t frame);
uint32_t MDLX_RemapAnimation(mdxModel_t const *model, uint32_t frame, cstring_t str);
float MDLX_EvaluateLayerAlpha(mdxModel_t const *model, mdxMaterial_t const *material,
                              mdxMaterialLayer_t const *layer, uint32_t frame);
texture_t const *MDLX_EntitySkin(renderEntity_t const *entity, mdxModel_t const *model, uint32_t *slot);

/* Crowd rendering (r_mdx_instance.c). Every visible scene entity of an eligible model gets its pose
 * evaluated once per view, in the solid pass, and its model matrix and bone palette written to a float
 * texture. Geoset layers of all such entities then draw as one glDrawElementsInstanced per (model, geoset,
 * layer, texture) at the end of the entity pass. The alpha pass reads the poses the solid pass stored instead of
 * evaluating them again and draws its layers in the scene's order (r_mdx_scene.c), neighbours of one batch together.
 * See docs/architecture/model-shader.md#instanced-models. */
#define MDX_INSTANCE_MATRIX_TEXELS 3 // texels; an affine 3x4 matrix as three RGBA32F rows
#define MDX_INSTANCE_RECORD_TEXELS 2 // texels; one draw record: colour multiplier, then its instance and palette texels

typedef struct mdxInstanceStats_s {
    uint32_t instances; /* instances (model matrices) written to the instance texture this view */
    uint32_t shared; /* of those, instances that share another instance's palette (same pose sample) */
    uint32_t reused; /* alpha-pass entities that drew from a pose the solid pass wrote */
    uint32_t records; /* geoset layers queued, one per entity per layer */
    uint32_t batches; /* glDrawElementsInstanced calls */
    uint32_t refused; /* eligible entities drawn the single way because the instance texture was full */
} mdxInstanceStats_t;

void MDLX_PrepareInstancing(mdxModel_t *model); /* r_mdx_load.c: palette layout and eligibility at load */
void MDLX_InstanceBegin(void);
bool MDLX_InstanceSubmit(mdxEntityDraw_t const *draw);
void MDLX_InstanceFlush(void);
void MDLX_InstanceEnd(void);
void MDLX_InstanceShutdown(void);
mdxInstanceStats_t MDLX_InstanceStats(void);
/* The alpha pass's queued draws, which the scene draws by their index in the order it records them. */
void MDLX_InstanceRecord(uint32_t draw);
void MDLX_InstanceUploadRecords(void);
bool MDLX_InstanceSameBatch(uint32_t a, uint32_t b);
void MDLX_InstanceDraw(uint32_t draw, uint32_t record, uint32_t count);
void MDLX_InstanceDrop(void);
uint32_t MDLX_SceneIndex(renderEntity_t const *entity);

/* The alpha pass's draw list (r_mdx_scene.c). 1.29.2 draws the blended layers, the faded solids, the ribbons and the
 * particles of every model in a view as one list: plane after plane, far to near (#2942, #2034). Models add their layers
 * while the pass walks the entities; MDLX_SceneFlush sorts and draws them with the particles in between. */
typedef struct mdxScenePlace_s {
    int32_t priority; /* the material's priority plane, lower behind */
    float distance; /* world units from the eye; MDLX_SceneDistance */
    uint32_t rank; /* among the layers of one model that are as far: the lowest draws first */
} mdxScenePlace_t;
/* A trail's strip; the vertices are copied. */
typedef struct mdxSceneRibbon_s {
    mdxModel_t const *model;
    mdxMaterial_t const *material;
    vertex_t *verts;
    uint32_t nverts, team;
} mdxSceneRibbon_t;
void MDLX_SceneNextModel(bool no_fogofwar);
float MDLX_SceneDistance(mat4_t const *matrix, vec3_t const *point);
mdxScenePlace_t MDLX_LayerPlace(mdxGeoset_t const *geoset, mdxMaterial_t const *material, uint32_t layer,
                                mat4_t const *matrix);
void MDLX_SceneAddLayer(mdxLayerDraw_t const *draw, mdxScenePlace_t const *place);
void MDLX_SceneAddInstance(uint32_t draw, mdxScenePlace_t const *place);
void MDLX_SceneAddRibbon(mdxSceneRibbon_t const *ribbon, float distance, bool owned);
void MDLX_SceneFlush(void);
void MDLX_SceneShutdown(void);

#endif
