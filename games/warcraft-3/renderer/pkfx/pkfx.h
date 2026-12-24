#ifndef PKFX_H
#define PKFX_H

/*
 * pkfx.h -- Player of the Reforged art's particle programs (.pkb), written from the files alone. docs/nx/popcorn.md
 * holds what is known of the format, how it was found out and what is assumed.
 *
 *   pkfx_file.c     the container: objects with typed fields, strings
 *   pkfx_effect.c   an effect out of it: layers, fields, events, samplers, renderers
 *   pkfx_code.c     a layer's program: bytecode to operations on registers that are used again
 *   pkfx_vm.c       runs one over a page of particles
 *   pkfx_sample.c   random numbers, curves, shapes, turbulence
 *   pkfx_sim.c      instances: spawning, ageing, events between layers, all in fixed pools
 *
 * Nothing here draws or knows a model; mdx/r_mdx_popcorn.c does. An effect is read on any thread and never changes after;
 * instances belong to the main thread. Lengths are metres, as the effects have them.
 */
#include "common/shared.h"

#define PKFX_LANES 32 // particles a program runs over at once: a page holds no more
#define PKFX_PAGE_WORDS 512 // 4-byte words of particle fields in a page (2 KB): most layers need 8 to 32 a particle
#define PKFX_MAX_PAGES 4096 // pages of all instances (8 MB); a full pool spawns nothing more
#define PKFX_MAX_INSTANCES 512 // effects alive at once, the unseen ones that still play out among them
#define PKFX_MAX_LAYERS 64 // layers of an effect; the largest of 3.0.1 has 61
#define PKFX_MAX_PAYLOADS 12 // values an event hands to a layer; that is also the most in 3.0.1
#define PKFX_MAX_SENT 6 // values an event is given by its sender; as above
#define PKFX_MAX_ATTRIBUTES 16 // parameters of an effect; 3.0.1 has up to 8
#define PKFX_MAX_KEYS 8 // places an instance's layers may publish for others to find (spatial layers)
#define PKFX_MAX_REGISTERS 48 // registers of either width a program may need at once; 3.0.1 has up to 32
#define PKFX_NONE 0xffffu // an absent field, page or index

/* The container. */

typedef enum {
    PKFX_CLASS_UNKNOWN,
    PKFX_BLOB, PKFX_BLOB_ENTRY, PKFX_BLOB_EXTERNAL, PKFX_BLOB_ARGUMENT, PKFX_BLOB_FUNCTION,
    PKFX_LAYER, PKFX_ATTRIBUTE, PKFX_EVENT, PKFX_PAYLOAD, PKFX_LAYER_FIELD, PKFX_RENDERER, PKFX_RENDERER_INPUT,
    PKFX_RENDERER_PROPERTY, PKFX_SAMPLER, PKFX_SPATIAL, PKFX_SPATIAL_PAYLOAD,
    PKFX_GRAPH, PKFX_ENTRY_SLOT, PKFX_EVENT_SLOT, PKFX_LAYER_SLOT,
    PKFX_DECLARATION, PKFX_ATTRIBUTE_LIST, PKFX_EFFECT, PKFX_PIN_IN, PKFX_PIN_OUT,
    PKFX_CURVE, PKFX_EVENT_STREAM, PKFX_SHAPE, PKFX_TURBULENCE,
    PKFX_CLASS_COUNT
} pkfxClass_t;

/* An open file. It points into the caller's bytes, which must outlive it. */
typedef struct {
    uint8_t const *data;
    uint32_t size, num_objects, num_strings;
    uint32_t *objects; /* where the fields of each begin, by number; the first is 1 */
    uint32_t *strings; /* where the length byte of each is */
    uint8_t *classes;  /* pkfxClass_t of each object */
    char error[160];   /* why PKFX_OpenFile refused */
} pkfxFile_t;

/* A field's bytes in the file, not aligned: one value, or `count` of them. An absent field has none. */
typedef struct {
    uint8_t const *at;
    uint32_t count;
} pkfxValue_t;

bool PKFX_OpenFile(pkfxFile_t *file, void const *data, uint32_t size);
void PKFX_CloseFile(pkfxFile_t *file);
pkfxValue_t PKFX_Field(pkfxFile_t const *file, uint32_t object, uint32_t field);
uint32_t PKFX_FieldU32(pkfxFile_t const *file, uint32_t object, uint32_t field, uint32_t absent);
float PKFX_FieldFloat(pkfxFile_t const *file, uint32_t object, uint32_t field, float absent);
void PKFX_FieldFloats(pkfxFile_t const *file, uint32_t object, uint32_t field, float *out, uint32_t count);
uint32_t PKFX_ItemU32(pkfxValue_t value, uint32_t index); /* 0 past the end */
void PKFX_FieldString(pkfxFile_t const *file, uint32_t object, uint32_t field, char *out, uint32_t size);
void PKFX_String(pkfxFile_t const *file, uint32_t index, char *out, uint32_t size);
bool PKFX_StringIs(pkfxFile_t const *file, uint32_t index, cstring_t text);
bool PKFX_IsA(pkfxFile_t const *file, uint32_t object, pkfxClass_t type);

/* Programs. */

typedef union {
    float f;
    int32_t i;
    uint32_t u;
} pkfxWord_t;

/* A register with a value for each particle, four parts of it. */
typedef struct {
    pkfxWord_t part[4][PKFX_LANES];
} pkfxLanes_t;

typedef enum { PKFX_ARG_NONE, PKFX_ARG_CONST, PKFX_ARG_UNIFORM, PKFX_ARG_LANES } pkfxArgKind_t;

typedef struct {
    uint16_t at;     /* constant, or register of its kind */
    uint8_t kind, n; /* pkfxArgKind_t; parts, of which one counts for all */
} pkfxArg_t;

typedef enum {
    PKFX_OP_MOVE, PKFX_OP_LOAD, PKFX_OP_STORE, PKFX_OP_ATTRIBUTE, PKFX_OP_BUILTIN,
    PKFX_OP_TO_INT, PKFX_OP_TO_FLOAT, PKFX_OP_BOOL_TO_INT, PKFX_OP_BOOL_TO_FLOAT, PKFX_OP_VECTOR, PKFX_OP_SWIZZLE,
    PKFX_OP_ADD, PKFX_OP_SUB, PKFX_OP_MUL, PKFX_OP_DIV, PKFX_OP_MOD, PKFX_OP_NEG, PKFX_OP_MIN, PKFX_OP_MAX,
    PKFX_OP_LT, PKFX_OP_LE, PKFX_OP_GT, PKFX_OP_GE, PKFX_OP_EQ, PKFX_OP_NE,
    PKFX_OP_IADD, PKFX_OP_ISUB, PKFX_OP_IMUL, PKFX_OP_IDIV, PKFX_OP_IMOD, PKFX_OP_INEG, PKFX_OP_IMIN, PKFX_OP_IMAX,
    PKFX_OP_ILT, PKFX_OP_ILE, PKFX_OP_IGT, PKFX_OP_IGE, PKFX_OP_IEQ, PKFX_OP_INE,
    PKFX_OP_AND, PKFX_OP_OR, PKFX_OP_NOT, PKFX_OP_ALL, PKFX_OP_FINITE,
    PKFX_OP_SQRT, PKFX_OP_RSQRT, PKFX_OP_SINCOS, PKFX_OP_EXP, PKFX_OP_RCP, PKFX_OP_ABS, PKFX_OP_SIGN, PKFX_OP_FRACT,
    PKFX_OP_SATURATE, PKFX_OP_LERP, PKFX_OP_SELECT, PKFX_OP_DOT, PKFX_OP_CROSS,
    PKFX_OP_RAND, PKFX_OP_RAND_VECTOR, PKFX_OP_CURVE, PKFX_OP_SHAPE, PKFX_OP_TURBULENCE,
    PKFX_OP_TO_HSV, PKFX_OP_FROM_HSV, PKFX_OP_TURN, PKFX_OP_ROTATE, PKFX_OP_AXIS_SIDE, PKFX_OP_AXIS_UP, PKFX_OP_FACE,
    PKFX_OP_AXIS_FORWARD, PKFX_OP_TURN_TWICE, PKFX_OP_TO_WORLD, PKFX_OP_TO_LOCAL, PKFX_OP_FOLLOW, PKFX_OP_TRACE, PKFX_OP_VIEW_DISTANCE,
    PKFX_OP_RECEIVE, PKFX_OP_EMIT, PKFX_OP_TRIGGER, PKFX_OP_STREAM, PKFX_OP_KICK, PKFX_OP_KILL,
    PKFX_OP_PUBLISH, PKFX_OP_FIND,
    PKFX_OP_COUNT
} pkfxOpcode_t;

/* What PKFX_OP_BUILTIN loads. */
typedef enum {
    PKFX_DT, PKFX_TIME, PKFX_AGE, PKFX_RUNNING, PKFX_POSITION, PKFX_TELEPORTED, PKFX_VIEW_POSITION, PKFX_VIEW_SIZE,
    PKFX_SIDE, PKFX_FORWARD, PKFX_UP
} pkfxBuiltin_t;

/* How PKFX_OP_RECEIVE takes a value: a mean of the two its sender gave, the later one, or as an orientation. */
enum { PKFX_RECEIVE_BETWEEN, PKFX_RECEIVE_WHOLE, PKFX_RECEIVE_TURN };

typedef struct {
    uint8_t op, n;     /* pkfxOpcode_t; parts of the result */
    bool uniform;      /* one result for all particles, into a uniform register */
    uint8_t extra;     /* transform: 1 moves, 2 turns and scales; receive: see above */
    uint16_t dst, ref; /* the result's register; field, sampler, attribute, builtin, payload, swizzle or kick */
    pkfxArg_t arg[4];
} pkfxOp_t;

/* One event a program sends: how many particles, and the values each of them gets. */
typedef struct {
    pkfxArg_t count, before; /* what emit gave, and the accumulator it was given: where in the frame each spawn is */
    uint16_t event;          /* pkfxLayer_t.events */
    uint8_t num_values;
    struct {
        uint8_t slot;  /* the place in the event's list of values */
        bool counted;  /* the running number of the spawn instead of the arguments */
        pkfxArg_t from, to; /* over the frame */
    } values[PKFX_MAX_SENT];
} pkfxKick_t;

typedef struct {
    pkfxOp_t *ops;
    pkfxWord_t (*consts)[4];
    pkfxKick_t *kicks;
    uint32_t num_ops, num_consts, num_kicks;
    uint16_t num_lanes, num_uniforms; /* registers of each width it needs */
} pkfxCode_t;

/* Effects. */

typedef struct {
    float const *times, *values, *tangents; /* tangents NULL: straight between the keys */
    uint32_t num_keys, n; /* parts of a value */
} pkfxCurve_t;

typedef enum { PKFX_BOX, PKFX_SPHERE, PKFX_DOME, PKFX_CYLINDER, PKFX_CAPSULE, PKFX_CONE } pkfxShapeType_t;

typedef struct {
    pkfxShapeType_t type;
    bool surface, cut;
    float half[3], radius, inner, height; /* z is up */
    float turn[3][3], offset[3];
} pkfxShape_t;

typedef struct { float strength, wavelength; } pkfxTurbulence_t;

typedef struct {
    pkfxClass_t type;
    union {
        pkfxCurve_t curve; /* also an event stream's times */
        pkfxShape_t shape;
        pkfxTurbulence_t turbulence;
    };
} pkfxSampler_t;

typedef enum { PKFX_FACE_SCREEN, PKFX_FACE_EYE, PKFX_ALONG_AXIS, PKFX_ALONG_AXIS_ROUND, PKFX_ALONG_AXIS_CAPSULE,
               PKFX_IN_PLANE } pkfxFacing_t; /* the file's numbers */

typedef enum { PKFX_IN_POSITION, PKFX_IN_SIZE, PKFX_IN_ENABLED, PKFX_IN_SIZE2, PKFX_IN_ROTATION, PKFX_IN_AXIS,
               PKFX_IN_NORMAL, PKFX_IN_COLOR, PKFX_IN_FRAME, PKFX_IN_CURSOR, PKFX_IN_UV_OFFSET, PKFX_IN_UV_SCALE,
               PKFX_IN_SELF, PKFX_IN_PARENT, PKFX_IN_TEXTURE_U, PKFX_IN_COUNT } pkfxInput_t;

typedef struct {
    bool ribbon, distortion, flipbook_blend, flip_u, flip_v;
    pkfxFacing_t facing;
    BLEND_MODE blend;
    uint8_t columns, rows;
    float soft;          /* metres from a surface in which it fades; 0: cut off */
    int16_t order;       /* a lower one draws first */
    uint16_t inputs[PKFX_IN_COUNT]; /* fields of the layer */
    PATHSTR texture, alpha_map;
} pkfxRenderer_t;

typedef struct {
    uint16_t at;       /* first word in a particle, or PKFX_NONE: the same for all */
    uint8_t n;
    pkfxWord_t value[4]; /* that one value */
} pkfxField_t;

typedef struct {
    uint8_t num_targets, num_values;
    struct {
        uint8_t layer;
        uint8_t slots[PKFX_MAX_PAYLOADS]; /* which sent value each one the layer receives is; 0xff: none */
    } *targets;
} pkfxEvent_t;

typedef struct {
    pkfxField_t *fields;
    pkfxEvent_t *events;
    pkfxSampler_t *samplers;
    pkfxRenderer_t *renderers;
    uint32_t *spatial;   /* hashes of the names of its spatial layers */
    uint16_t num_fields, num_events, num_samplers, num_renderers, num_spatial;
    uint16_t words, capacity;  /* of a particle; particles in a page */
    uint16_t life, inv_life;   /* fields */
    pkfxCode_t init, evolve;
} pkfxLayer_t;

/* The parameters a model or the game gives, wherever an effect declares them. */
typedef enum { PKFX_CUSTOM, PKFX_SPEED, PKFX_COLOR, PKFX_TEAM_COLOR, PKFX_TARGET, PKFX_RATE, PKFX_LIFESPAN, PKFX_SCALE,
               PKFX_WEATHER_SIZE, PKFX_WEATHER_RATE, PKFX_WEATHER_CENTER, PKFX_PARAMETER_COUNT } pkfxParameter_t;

typedef struct {
    pkfxParameter_t type;
    uint32_t name;  /* PKFX_Hash */
    float value[4]; /* without one from outside */
} pkfxAttribute_t;

typedef struct pkfxEffect_s {
    pkfxLayer_t *layers;
    uint32_t num_layers, num_attributes, num_renderers;
    pkfxAttribute_t attributes[PKFX_MAX_ATTRIBUTES];
    struct pkfxChunk_s *memory; /* everything above */
    uint32_t bytes;
    char error[160]; /* why it does not play */
} pkfxEffect_t;

/* Never NULL while there is memory; one with an `error` has no layers. */
pkfxEffect_t *PKFX_LoadEffect(void const *data, uint32_t size);
void PKFX_FreeEffect(pkfxEffect_t *effect);
uint32_t PKFX_Hash(cstring_t text);
void *PKFX_Alloc(pkfxEffect_t *effect, size_t size); /* zeroed, freed with the effect */
/* Translates one program; false with effect->error set. */
typedef struct {
    pkfxFile_t const *file;
    pkfxEffect_t *effect;
    pkfxLayer_t const *layer;
    uint32_t object, blob; /* of the layer and its program */
} pkfxSource_t;
bool PKFX_LoadCode(pkfxSource_t const *source, pkfxCode_t *out);

/* Samplers. */

uint32_t PKFX_Random(uint32_t *state);
static inline float PKFX_Random01(uint32_t *state) { return (float)(PKFX_Random(state) >> 8) * (1.0f / 16777216.0f); }
void PKFX_SampleCurve(pkfxCurve_t const *curve, float time, float *out);
void PKFX_SampleShape(pkfxShape_t const *shape, uint32_t *random, float *out);
void PKFX_SampleTurbulence(pkfxTurbulence_t const *turbulence, float const *at, float *out);

/* Instances. */

/* The particles of one layer lie in a chain of these, oldest first; field f of particle i is words[at * capacity + i]. */
typedef struct {
    pkfxWord_t words[PKFX_PAGE_WORDS];
    uint16_t next, count;
    uint16_t fresh; /* of `count`, the last ones: they came in this step */
} pkfxPage_t;

typedef struct {
    pkfxEffect_t const *effect; /* NULL: free */
    float turn[3][3], inverse[3][3], at[3]; /* its place; `turn` holds the scale as well */
    float was_inverse[3][3], was_at[3];     /* that of the step before */
    float attributes[PKFX_MAX_ATTRIBUTES][4];
    float age;
    uint32_t random, num_particles;
    bool begun;      /* it has its first particle, which the first step brings: attributes are set before */
    bool running;    /* false: spawners end, and what lives plays out */
    bool teleported;
    uint16_t first[PKFX_MAX_LAYERS], last[PKFX_MAX_LAYERS]; /* pages */
    struct { uint32_t layer; float key, at[3]; } published[PKFX_MAX_KEYS];
    uint32_t num_published;
} pkfxInstance_t;

/* What the effects of a frame share. */
typedef struct {
    float time;
    float eye[3];
    float view_size[2];
    float (*ground)(float x, float y); /* height, or NULL */
} pkfxScene_t;
extern pkfxScene_t pkfx_scene;

pkfxInstance_t *PKFX_Start(pkfxEffect_t const *effect, mat4_t const *place, uint32_t seed); /* NULL: too many */
void PKFX_Place(pkfxInstance_t *instance, mat4_t const *place);
void PKFX_Step(pkfxInstance_t *instance, float seconds);
void PKFX_Stop(pkfxInstance_t *instance); /* at once, with its particles */
pkfxPage_t *PKFX_Page(uint32_t index);
uint32_t PKFX_PagesUsed(void);
void PKFX_Shutdown(void);

/* pkfx_vm.c, for pkfx_sim.c */
typedef struct {
    pkfxLayer_t const *layer;
    uint8_t const *slots; /* pkfxEvent_t's of the target */
    uint8_t layer_index;
    uint8_t counted; /* a bit for each value that is the running number of the spawn */
    uint32_t count, number; /* spawns, and the running number of the first */
    float phase, rate; /* spawn i of n is at 1 - (phase + n - 1 - i) / rate of the frame */
    float values[PKFX_MAX_SENT][2][4];
} pkfxSpawn_t;

typedef struct {
    pkfxInstance_t *instance;
    pkfxLayer_t const *layer;
    pkfxPage_t *page;
    uint32_t first, count; /* particles of the page */
    float seconds;
    pkfxSpawn_t const *spawn; /* for init */
    uint32_t spawned; /* those of the spawn that came before */
    uint32_t killed;  /* out: a bit each */
} pkfxRun_t;
void PKFX_Run(pkfxRun_t *run, pkfxCode_t const *code);
pkfxSpawn_t *PKFX_QueueSpawn(void); /* pkfx_sim.c; NULL: too many in one step */

#endif
