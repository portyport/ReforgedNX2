/*
 * pkfx_vm.c -- Runs a translated program over the particles of a page, one operation at a time for all of them.
 *
 * A loop over a register is a loop over an array of 32 floats, which compilers turn into vector instructions; blocks of
 * eight make that easy for them. The lanes past the last particle hold what they held.
 */
#include "pkfx.h"
#include <math.h>

#define PKFX_BLOCK 8u // lanes worked on at once; PKFX_LANES is a multiple

/* One run at a time, on the main thread; 24 KB, of which a program touches 5 to 16. */
static pkfxLanes_t pkfx_lanes[PKFX_MAX_REGISTERS];
static pkfxWord_t pkfx_uniforms[PKFX_MAX_REGISTERS][4];

typedef struct {
    pkfxRun_t *run;
    pkfxCode_t const *code;
    pkfxOp_t const *op;
    uint32_t n; /* lanes: 1 for a uniform result */
    pkfxWord_t scratch[4][PKFX_LANES]; /* arguments that are the same for all, spread out */
} pkfxStep_t;

static pkfxWord_t const *PKFX_Single(pkfxStep_t const *step, pkfxArg_t arg) {
    return arg.kind == PKFX_ARG_CONST ? step->code->consts[arg.at] : pkfx_uniforms[arg.at];
}

/* One part of an argument, a value for each lane. */
static pkfxWord_t const *PKFX_Get(pkfxStep_t *step, uint32_t index, uint32_t part) {
    pkfxArg_t const arg = step->op->arg[index];
    pkfxWord_t *out = step->scratch[index];
    if (arg.n == 1) part = 0;
    if (arg.kind == PKFX_ARG_LANES) return pkfx_lanes[arg.at].part[part];
    pkfxWord_t const value = arg.kind ? PKFX_Single(step, arg)[part] : (pkfxWord_t){ 0 };
    FOR_LOOP(i, step->n) out[i] = value;
    return out;
}

/* All parts of an argument for one lane. */
static void PKFX_GetLane(pkfxStep_t const *step, pkfxArg_t arg, uint32_t lane, float *out) {
    pkfxWord_t const *single = arg.kind == PKFX_ARG_CONST || arg.kind == PKFX_ARG_UNIFORM ? PKFX_Single(step, arg) : NULL;
    FOR_LOOP(i, 4) {
        uint32_t const part = arg.n == 1 ? 0 : i;
        out[i] = single ? single[part].f : arg.kind == PKFX_ARG_LANES && part < arg.n ? pkfx_lanes[arg.at].part[part][lane].f : 0;
    }
}

static pkfxWord_t *PKFX_Out(pkfxStep_t const *step, uint32_t part) {
    pkfxOp_t const *op = step->op;
    return op->uniform ? pkfx_uniforms[op->dst] + part : pkfx_lanes[op->dst].part[part];
}

/* A uniform register has its parts side by side, a register of lanes far apart. */
static void PKFX_SetLane(pkfxStep_t const *step, uint32_t lane, float const *value) {
    pkfxOp_t const *op = step->op;
    FOR_LOOP(i, op->n) (op->uniform ? &pkfx_uniforms[op->dst][i] : &pkfx_lanes[op->dst].part[i][lane])->f = value[i];
}

/* Every part and lane of the result from the same ones of the arguments a, b and c. */
#define PKFX_EACH(NUM_ARGS, STATEMENT) do { \
        FOR_LOOP(part, step->op->n) { \
            pkfxWord_t *restrict out = PKFX_Out(step, part); \
            pkfxWord_t const *restrict a = PKFX_Get(step, 0, part); \
            pkfxWord_t const *restrict b = (NUM_ARGS) > 1 ? PKFX_Get(step, 1, part) : a; \
            pkfxWord_t const *restrict c = (NUM_ARGS) > 2 ? PKFX_Get(step, 2, part) : a; \
            (void)b; (void)c; \
            if (step->n == 1) { uint32_t const i = 0; STATEMENT; } \
            else for (uint32_t from = 0; from < step->n; from += PKFX_BLOCK) \
                for (uint32_t i = from; i < from + PKFX_BLOCK; i++) { STATEMENT; } \
        } \
    } while (0)

#define PKFX_TRUTH(VALUE) ((VALUE) ? -1 : 0)

static float PKFX_Frac(float x) { return x - floorf(x); }
static float PKFX_Mod(float a, float b) { return b ? a - b * truncf(a / b) : 0; }

/* Division of whole numbers must not reach a 0, nor the one quotient that does not fit. */
static int32_t PKFX_IntDiv(int32_t a, int32_t b, bool rest) {
    if (!b || (b == -1 && a == INT32_MIN)) return 0;
    return rest ? a % b : a / b;
}

static bool PKFX_RunFloat(pkfxStep_t *step) {
    switch (step->op->op) {
    case PKFX_OP_MOVE: PKFX_EACH(1, out[i] = a[i]); return true;
    case PKFX_OP_TO_INT: PKFX_EACH(1, out[i].i = fabsf(a[i].f) < 2e9f ? (int32_t)a[i].f : 0); return true;
    case PKFX_OP_TO_FLOAT: PKFX_EACH(1, out[i].f = (float)a[i].i); return true;
    case PKFX_OP_ADD: PKFX_EACH(2, out[i].f = a[i].f + b[i].f); return true;
    case PKFX_OP_SUB: PKFX_EACH(2, out[i].f = a[i].f - b[i].f); return true;
    case PKFX_OP_MUL: PKFX_EACH(2, out[i].f = a[i].f * b[i].f); return true;
    case PKFX_OP_DIV: PKFX_EACH(2, out[i].f = a[i].f / b[i].f); return true;
    case PKFX_OP_MOD: PKFX_EACH(2, out[i].f = PKFX_Mod(a[i].f, b[i].f)); return true;
    case PKFX_OP_NEG: PKFX_EACH(1, out[i].f = -a[i].f); return true;
    case PKFX_OP_MIN: PKFX_EACH(2, out[i].f = a[i].f < b[i].f ? a[i].f : b[i].f); return true;
    case PKFX_OP_MAX: PKFX_EACH(2, out[i].f = a[i].f > b[i].f ? a[i].f : b[i].f); return true;
    case PKFX_OP_LT: PKFX_EACH(2, out[i].i = PKFX_TRUTH(a[i].f < b[i].f)); return true;
    case PKFX_OP_LE: PKFX_EACH(2, out[i].i = PKFX_TRUTH(a[i].f <= b[i].f)); return true;
    case PKFX_OP_GT: PKFX_EACH(2, out[i].i = PKFX_TRUTH(a[i].f > b[i].f)); return true;
    case PKFX_OP_GE: PKFX_EACH(2, out[i].i = PKFX_TRUTH(a[i].f >= b[i].f)); return true;
    case PKFX_OP_EQ: PKFX_EACH(2, out[i].i = PKFX_TRUTH(a[i].f == b[i].f)); return true;
    case PKFX_OP_NE: PKFX_EACH(2, out[i].i = PKFX_TRUTH(a[i].f != b[i].f)); return true;
    case PKFX_OP_FINITE: PKFX_EACH(1, out[i].i = PKFX_TRUTH(isfinite(a[i].f))); return true;
    case PKFX_OP_SQRT: PKFX_EACH(1, out[i].f = sqrtf(a[i].f)); return true;
    case PKFX_OP_RSQRT: PKFX_EACH(1, out[i].f = 1 / sqrtf(a[i].f)); return true;
    case PKFX_OP_EXP: PKFX_EACH(1, out[i].f = expf(a[i].f)); return true;
    case PKFX_OP_RCP: PKFX_EACH(1, out[i].f = 1 / a[i].f); return true;
    case PKFX_OP_ABS: PKFX_EACH(1, out[i].f = fabsf(a[i].f)); return true;
    case PKFX_OP_SIGN: PKFX_EACH(1, out[i].f = (float)((a[i].f > 0) - (a[i].f < 0))); return true;
    case PKFX_OP_FRACT: PKFX_EACH(1, out[i].f = PKFX_Frac(a[i].f)); return true;
    case PKFX_OP_SATURATE: PKFX_EACH(1, out[i].f = a[i].f > 0 ? a[i].f < 1 ? a[i].f : 1 : 0); return true;
    case PKFX_OP_LERP: PKFX_EACH(3, out[i].f = a[i].f + (b[i].f - a[i].f) * c[i].f); return true;
    default: return false;
    }
}

static bool PKFX_RunInt(pkfxStep_t *step) {
    switch (step->op->op) {
    case PKFX_OP_BOOL_TO_INT: PKFX_EACH(1, out[i].i = a[i].i & 1); return true;
    case PKFX_OP_BOOL_TO_FLOAT: PKFX_EACH(1, out[i].f = (float)(a[i].i & 1)); return true;
    case PKFX_OP_IADD: PKFX_EACH(2, out[i].u = a[i].u + b[i].u); return true;
    case PKFX_OP_ISUB: PKFX_EACH(2, out[i].u = a[i].u - b[i].u); return true;
    case PKFX_OP_IMUL: PKFX_EACH(2, out[i].u = a[i].u * b[i].u); return true;
    case PKFX_OP_IDIV: PKFX_EACH(2, out[i].i = PKFX_IntDiv(a[i].i, b[i].i, false)); return true;
    case PKFX_OP_IMOD: PKFX_EACH(2, out[i].i = PKFX_IntDiv(a[i].i, b[i].i, true)); return true;
    case PKFX_OP_INEG: PKFX_EACH(1, out[i].u = 0u - a[i].u); return true;
    case PKFX_OP_IMIN: PKFX_EACH(2, out[i].i = MIN(a[i].i, b[i].i)); return true;
    case PKFX_OP_IMAX: PKFX_EACH(2, out[i].i = a[i].i > b[i].i ? a[i].i : b[i].i); return true;
    case PKFX_OP_ILT: PKFX_EACH(2, out[i].i = PKFX_TRUTH(a[i].i < b[i].i)); return true;
    case PKFX_OP_ILE: PKFX_EACH(2, out[i].i = PKFX_TRUTH(a[i].i <= b[i].i)); return true;
    case PKFX_OP_IGT: PKFX_EACH(2, out[i].i = PKFX_TRUTH(a[i].i > b[i].i)); return true;
    case PKFX_OP_IGE: PKFX_EACH(2, out[i].i = PKFX_TRUTH(a[i].i >= b[i].i)); return true;
    case PKFX_OP_IEQ: PKFX_EACH(2, out[i].i = PKFX_TRUTH(a[i].i == b[i].i)); return true;
    case PKFX_OP_INE: PKFX_EACH(2, out[i].i = PKFX_TRUTH(a[i].i != b[i].i)); return true;
    case PKFX_OP_AND: PKFX_EACH(2, out[i].i = a[i].i & b[i].i); return true;
    case PKFX_OP_OR: PKFX_EACH(2, out[i].i = a[i].i | b[i].i); return true;
    case PKFX_OP_NOT: PKFX_EACH(1, out[i].i = ~a[i].i); return true;
    case PKFX_OP_SELECT: PKFX_EACH(3, out[i] = c[i].i ? b[i] : a[i]); return true;
    default: return false;
    }
}

/* Moves between a register and the page. */
static void PKFX_RunMemory(pkfxStep_t *step) {
    pkfxOp_t const *op = step->op;
    pkfxRun_t *run = step->run;
    pkfxField_t const *field = run->layer->fields + op->ref;
    FOR_LOOP(part, MIN(op->n, field->n)) {
        pkfxWord_t *words = run->page->words + (field->at + part) * run->layer->capacity + run->first;
        if (op->op == PKFX_OP_LOAD) memcpy(pkfx_lanes[op->dst].part[part], words, run->count * sizeof(*words));
        else memcpy(words, PKFX_Get(step, 0, part), run->count * sizeof(*words));
    }
}

static void PKFX_RunVector(pkfxStep_t *step) {
    pkfxOp_t const *op = step->op;
    FOR_LOOP(part, op->n) {
        uint32_t const from = op->op == PKFX_OP_SWIZZLE ? op->ref >> (3 * part) & 7 : 0;
        pkfxWord_t *out = PKFX_Out(step, part);
        pkfxWord_t const *in = op->op == PKFX_OP_VECTOR ? PKFX_Get(step, part, 0) : from < 4 ? PKFX_Get(step, 0, from) : NULL;
        FOR_LOOP(i, step->n) if (in) out[i] = in[i]; else out[i].f = from == 5 ? 1 : 0;
    }
}

/* Which way the effect's own x, y or z points. */
static void PKFX_EffectAxis(pkfxInstance_t const *instance, uint32_t axis, pkfxWord_t *out) {
    float const x = instance->turn[0][axis], y = instance->turn[1][axis], z = instance->turn[2][axis];
    float const length = sqrtf(x * x + y * y + z * z), by = length > 1e-12f ? 1 / length : 0;
    out[0].f = x * by, out[1].f = y * by, out[2].f = z * by;
}

static void PKFX_Builtin(pkfxStep_t *step) {
    pkfxInstance_t const *instance = step->run->instance;
    pkfxWord_t *out = pkfx_uniforms[step->op->dst];
    if (step->op->op == PKFX_OP_ATTRIBUTE) {
        memcpy(out, instance->attributes[step->op->ref], sizeof(*pkfx_uniforms));
        return;
    }
    switch ((pkfxBuiltin_t)step->op->ref) {
    case PKFX_DT: out->f = step->run->seconds; break;
    case PKFX_TIME: out->f = pkfx_scene.time; break;
    case PKFX_AGE: out->f = instance->age; break;
    case PKFX_RUNNING: out->i = PKFX_TRUTH(instance->running); break;
    case PKFX_TELEPORTED: out->i = PKFX_TRUTH(instance->teleported); break;
    case PKFX_POSITION: memcpy(out, instance->at, sizeof(instance->at)); break;
    case PKFX_VIEW_POSITION: memcpy(out, pkfx_scene.eye, sizeof(pkfx_scene.eye)); break;
    case PKFX_VIEW_SIZE: out[0].i = (int32_t)pkfx_scene.view_size[0], out[1].i = (int32_t)pkfx_scene.view_size[1]; break;
    case PKFX_SIDE: case PKFX_FORWARD: case PKFX_UP: PKFX_EffectAxis(instance, step->op->ref - PKFX_SIDE, out); break;
    }
}

static float PKFX_Dot3(float const *a, float const *b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

static void PKFX_Cross(float const *a, float const *b, float *out) {
    out[0] = a[1] * b[2] - a[2] * b[1];
    out[1] = a[2] * b[0] - a[0] * b[2];
    out[2] = a[0] * b[1] - a[1] * b[0];
}

/* Hue, saturation and value, the hue from 0 to 1; the fourth part stays. */
static void PKFX_ToHsv(float const *in, float *out) {
    float const most = fmaxf(in[0], fmaxf(in[1], in[2])), range = most - fminf(in[0], fminf(in[1], in[2]));
    float hue = 0;
    if (range > 0) {
        if (most == in[0]) hue = (in[1] - in[2]) / range;
        else if (most == in[1]) hue = 2 + (in[2] - in[0]) / range;
        else hue = 4 + (in[0] - in[1]) / range;
    }
    out[0] = PKFX_Frac(hue / 6), out[1] = most > 0 ? range / most : 0, out[2] = most, out[3] = in[3];
}

static void PKFX_FromHsv(float const *in, float *out) {
    static float const shift[3] = { 1, 2.0f / 3, 1.0f / 3 };
    float const alpha = in[3], value = in[2], depth = in[1];
    float const hue = in[0];
    FOR_LOOP(i, 3) {
        float const at = fabsf(PKFX_Frac(hue + shift[i]) * 6 - 3) - 1;
        out[i] = value * (1 + (fminf(1, fmaxf(0, at)) - 1) * depth);
    }
    out[3] = alpha;
}

/* Turns `v` by the orientation `q`, whose last part is the cosine. */
static void PKFX_Rotate(float const *v, float const *q, float *out) {
    float once[3], twice[3];
    PKFX_Cross(q, v, once);
    PKFX_Cross(q, once, twice);
    FOR_LOOP(i, 3) out[i] = v[i] + 2 * (q[3] * once[i] + twice[i]);
}

/* About `axis`, by an angle in radians. */
static void PKFX_Turn(float const *v, float const *axis, float angle, float *out) {
    float const c = cosf(angle), s = sinf(angle), along = PKFX_Dot3(axis, v) * (1 - c);
    float side[3];
    PKFX_Cross(axis, v, side);
    FOR_LOOP(i, 3) out[i] = v[i] * c + side[i] * s + axis[i] * along;
}

/* The orientation that brings forward, which is y, to `to`, with up as near z as it can be. */
static void PKFX_Face(float const *to, float *out) {
    float const length = sqrtf(PKFX_Dot3(to, to)), flat = sqrtf(to[0] * to[0] + to[1] * to[1]);
    out[0] = out[1] = out[2] = 0, out[3] = 1;
    if (!(length > 1e-6f) || !isfinite(length)) return;
    float const yaw = flat > 1e-6f ? atan2f(-to[0], to[1]) / 2 : 0, pitch = atan2f(to[2], flat) / 2;
    out[0] = cosf(yaw) * sinf(pitch), out[1] = sinf(yaw) * sinf(pitch), out[2] = sinf(yaw) * cosf(pitch), out[3] = cosf(yaw) * cosf(pitch);
}

/* Into the world or out of it; bit 0 of `mask` moves, bit 1 turns and scales. */
static void PKFX_Transform(pkfxInstance_t const *instance, float const *v, uint32_t mask, bool out_of, float *out) {
    float in[3] = { v[0], v[1], v[2] };
    if (out_of && (mask & 1)) FOR_LOOP(i, 3) in[i] -= instance->at[i];
    FOR_LOOP(i, 3) out[i] = mask & 2 ? PKFX_Dot3((out_of ? instance->inverse : instance->turn)[i], in) : in[i];
    if (!out_of && (mask & 1)) FOR_LOOP(i, 3) out[i] += instance->at[i];
}

/* Takes a place in the world along with an effect that moves. A new particle, to which no time passes, is where it is. */
static void PKFX_Follow(pkfxRun_t const *run, float const *v, uint32_t mask, float *out) {
    pkfxInstance_t const *instance = run->instance;
    float in[3], own[3];
    FOR_LOOP(i, 3) in[i] = v[i] - (mask & 1 ? instance->was_at[i] : 0);
    FOR_LOOP(i, 3) own[i] = mask & 2 ? PKFX_Dot3(instance->was_inverse[i], in) : in[i];
    if (run->seconds > 0) PKFX_Transform(instance, own, mask, false, out);
    else memcpy(out, v, 3 * sizeof(*out));
}

/* First turned by `b`, then by `a`. */
static void PKFX_TurnTwice(float const *a, float const *b, float *out) {
    PKFX_Cross(a, b, out);
    FOR_LOOP(i, 3) out[i] += a[3] * b[i] + b[3] * a[i];
    out[3] = a[3] * b[3] - PKFX_Dot3(a, b);
}

/* A line of `length` against the ground: the normal there and the distance, which is infinite without a hit. */
static void PKFX_Trace(float const *from, float const *way, float length, float *out) {
    float near = 0, far = length;
    out[0] = out[1] = out[2] = 0, out[3] = INFINITY;
    if (!pkfx_scene.ground || !isfinite(length) || !(from[2] + way[2] * length < pkfx_scene.ground(from[0] + way[0] * length, from[1] + way[1] * length))) return;
    if (from[2] < pkfx_scene.ground(from[0], from[1])) far = 0;
    for (uint32_t i = 0; i < 6 && far > 0; i++) { /* 1/64 of the length is finer than a step of a fast particle */
        float const middle = (near + far) / 2;
        if (from[2] + way[2] * middle < pkfx_scene.ground(from[0] + way[0] * middle, from[1] + way[1] * middle)) far = middle;
        else near = middle;
    }
    float const x = from[0] + way[0] * far, y = from[1] + way[1] * far, side = 0.25f;
    out[0] = (pkfx_scene.ground(x - side, y) - pkfx_scene.ground(x + side, y)) / (2 * side);
    out[1] = (pkfx_scene.ground(x, y - side) - pkfx_scene.ground(x, y + side)) / (2 * side);
    out[2] = 1 / sqrtf(1 + out[0] * out[0] + out[1] * out[1]);
    out[0] *= out[2], out[1] *= out[2];
    out[3] = far;
}

/* Finds what a layer of this instance last published under a key; where the instance is when there is nothing. */
static void PKFX_Find(pkfxStep_t const *step, float key, float *out) {
    pkfxInstance_t const *instance = step->run->instance;
    uint32_t const layer = step->run->layer->spatial[step->op->ref];
    memcpy(out, instance->at, sizeof(instance->at));
    FOR_LOOP(i, instance->num_published)
        if (instance->published[i].layer == layer && instance->published[i].key == key) memcpy(out, instance->published[i].at, 3 * sizeof(*out));
}

static void PKFX_Publish(pkfxStep_t const *step, float key, float const *at) {
    pkfxInstance_t *instance = step->run->instance;
    uint32_t const layer = step->run->layer->spatial[step->op->ref];
    uint32_t slot = 0;
    while (slot < instance->num_published && (instance->published[slot].layer != layer || instance->published[slot].key != key)) slot++;
    if (slot == PKFX_MAX_KEYS) return;
    instance->num_published = MAX(instance->num_published, slot + 1);
    instance->published[slot].layer = layer;
    instance->published[slot].key = key;
    memcpy(instance->published[slot].at, at, sizeof(instance->published[slot].at));
}

/* The operations that need a lane's whole vectors. */
static void PKFX_RunLane(pkfxStep_t *step, uint32_t lane) {
    pkfxOp_t const *op = step->op;
    pkfxInstance_t *instance = step->run->instance;
    uint32_t *random = &instance->random;
    float a[4], b[4], c[4], out[4] = { 0 };
    PKFX_GetLane(step, op->arg[0], lane, a);
    PKFX_GetLane(step, op->arg[1], lane, b);
    PKFX_GetLane(step, op->arg[2], lane, c);
    switch (op->op) {
    case PKFX_OP_RAND: FOR_LOOP(i, op->n) out[i] = a[i] + (b[i] - a[i]) * PKFX_Random01(random); break;
    case PKFX_OP_RAND_VECTOR: { /* a direction, or one of a length between two */
        float const angle = 2 * (float)M_PI * PKFX_Random01(random), z = 2 * PKFX_Random01(random) - 1, flat = sqrtf(1 - z * z);
        float const length = op->arg[1].kind ? a[0] + (b[0] - a[0]) * PKFX_Random01(random) : 1;
        out[0] = cosf(angle) * flat * length, out[1] = sinf(angle) * flat * length, out[2] = z * length;
        break;
    }
    case PKFX_OP_CURVE: PKFX_SampleCurve(&step->run->layer->samplers[op->ref].curve, a[0], out); break;
    case PKFX_OP_SHAPE: PKFX_SampleShape(&step->run->layer->samplers[op->ref].shape, random, out); break;
    case PKFX_OP_TURBULENCE: PKFX_SampleTurbulence(&step->run->layer->samplers[op->ref].turbulence, a, out); break;
    case PKFX_OP_TO_HSV: PKFX_ToHsv(a, out); break;
    case PKFX_OP_FROM_HSV: PKFX_FromHsv(a, out); break;
    case PKFX_OP_TURN: PKFX_Turn(a, b, c[0], out); break;
    case PKFX_OP_ROTATE: PKFX_Rotate(a, b, out); break;
    case PKFX_OP_AXIS_SIDE: PKFX_Rotate((float const[3]){ 1, 0, 0 }, a, out); break;
    case PKFX_OP_AXIS_UP: PKFX_Rotate((float const[3]){ 0, 0, 1 }, a, out); break;
    case PKFX_OP_AXIS_FORWARD: PKFX_Rotate((float const[3]){ 0, 1, 0 }, a, out); break;
    case PKFX_OP_TURN_TWICE: PKFX_TurnTwice(a, b, out); break;
    case PKFX_OP_CROSS: PKFX_Cross(a, b, out); break;
    case PKFX_OP_FOLLOW: PKFX_Follow(step->run, a, op->extra, out); break;
    case PKFX_OP_FACE: PKFX_Face(a, out); break;
    case PKFX_OP_TO_WORLD: PKFX_Transform(instance, a, op->extra, false, out); break;
    case PKFX_OP_TO_LOCAL: PKFX_Transform(instance, a, op->extra, true, out); break;
    case PKFX_OP_TRACE: PKFX_Trace(a, b, c[0], out); break;
    case PKFX_OP_VIEW_DISTANCE: FOR_LOOP(i, 3) b[i] = a[i] - pkfx_scene.eye[i]; out[0] = sqrtf(PKFX_Dot3(b, b)); break;
    case PKFX_OP_SINCOS: out[0] = sinf(a[0]), out[1] = cosf(a[0]); break;
    case PKFX_OP_DOT: FOR_LOOP(i, op->arg[0].n) out[0] += a[i] * b[i]; break;
    case PKFX_OP_ALL: {
        pkfxWord_t all = { .i = -1 };
        FOR_LOOP(i, op->arg[0].n) { pkfxWord_t word = { .f = a[i] }; if (!word.i) all.i = 0; }
        out[0] = all.f;
        break;
    }
    case PKFX_OP_PUBLISH: PKFX_Publish(step, b[0], a); return;
    case PKFX_OP_FIND: PKFX_Find(step, a[0], out); break;
    default: break;
    }
    PKFX_SetLane(step, lane, out);
}

/* What spawners count with: x is the part of a spawn that is due, y how many there were, z how many there are now. */
static void PKFX_RunCounter(pkfxStep_t *step, uint32_t lane) {
    pkfxOp_t const *op = step->op;
    pkfxWord_t a[4], out[4] = { { 0 } };
    float b[4], c[4];
    PKFX_GetLane(step, op->arg[0], lane, &a->f);
    PKFX_GetLane(step, op->arg[1], lane, b);
    PKFX_GetLane(step, op->arg[2], lane, c);
    if (op->op == PKFX_OP_TRIGGER) {
        out[2].i = a[0].i & 1;
    } else if (op->op == PKFX_OP_EMIT) {
        float const due = a[0].f + (c[0] > 0 && b[0] > 0 ? b[0] / c[0] : 0);
        float const whole = isfinite(due) ? floorf(due) : 0;
        out[0].f = isfinite(due) ? due - whole : 0;
        out[2].i = (int32_t)MIN(whole, 4096.0f); /* PKFX_Kick allows less */
        out[1].i = a[1].i + out[2].i;
    } else { /* the times that lie between the last step's age and this one's */
        pkfxCurve_t const *times = &step->run->layer->samplers[op->ref].curve;
        FOR_LOOP(i, times->num_keys) out[2].i += times->times[i] >= b[0] && times->times[i] < c[0];
        out[1].i = a[1].i + out[2].i;
    }
    PKFX_SetLane(step, lane, &out->f);
}

#define PKFX_MAX_SPAWN 512u // particles one event may start in a step

/* Queues what each particle sends, for every layer that receives it. */
static void PKFX_Kick(pkfxStep_t *step) {
    pkfxKick_t const *kick = step->code->kicks + step->op->ref;
    pkfxEvent_t const *event = step->run->layer->events + kick->event;
    if (!event->num_targets) return;
    FOR_LOOP(lane, step->run->count) {
        pkfxWord_t count[4], before[4];
        PKFX_GetLane(step, kick->count, lane, &count->f);
        PKFX_GetLane(step, kick->before, lane, &before->f);
        if (count[2].i <= 0) continue;
        uint32_t const number = MIN((uint32_t)count[2].i, PKFX_MAX_SPAWN);
        FOR_LOOP(k, event->num_targets) {
            pkfxSpawn_t *spawn = PKFX_QueueSpawn();
            if (!spawn) return;
            spawn->layer_index = event->targets[k].layer;
            spawn->layer = step->run->instance->effect->layers + spawn->layer_index;
            spawn->slots = event->targets[k].slots;
            spawn->count = number;
            spawn->number = (uint32_t)before[1].i;
            spawn->phase = count[0].f;
            spawn->rate = kick->before.kind ? (float)count[2].i + count[0].f - before[0].f : 0;
            FOR_LOOP(i, kick->num_values) {
                uint32_t const slot = kick->values[i].slot;
                if (slot >= PKFX_MAX_SENT) continue;
                if (kick->values[i].counted) { spawn->counted |= 1u << slot; continue; }
                PKFX_GetLane(step, kick->values[i].from, lane, spawn->values[slot][0]);
                PKFX_GetLane(step, kick->values[i].to, lane, spawn->values[slot][1]);
            }
        }
    }
}

/* What a new particle got from the event that started it. */
static void PKFX_Receive(pkfxStep_t *step, uint32_t lane) {
    pkfxSpawn_t const *spawn = step->run->spawn;
    pkfxOp_t const *op = step->op;
    uint32_t const slot = spawn ? spawn->slots[op->ref] : 0xff, index = step->run->spawned + lane;
    pkfxWord_t out[4] = { { 0 } };
    if (slot >= PKFX_MAX_SENT) { /* nobody sent it */
        if (op->extra == PKFX_RECEIVE_TURN) out[3].f = 1;
        PKFX_SetLane(step, lane, &out->f);
        return;
    }
    float const *from = spawn->values[slot][0], *to = spawn->values[slot][1];
    float const after = spawn->phase + (float)(spawn->count - 1 - index);
    float const t = spawn->rate > 0 ? fminf(1, fmaxf(0, 1 - after / spawn->rate)) : 1;
    if (spawn->counted >> slot & 1) out[0].u = spawn->number + index;
    else if (op->extra == PKFX_RECEIVE_WHOLE) memcpy(out, to, sizeof(out));
    else FOR_LOOP(i, op->n) out[i].f = from[i] == to[i] ? from[i] : from[i] + (to[i] - from[i]) * t;
    PKFX_SetLane(step, lane, &out->f);
}

static void PKFX_KillLanes(pkfxStep_t *step) {
    pkfxWord_t const *dead = PKFX_Get(step, 0, 0);
    FOR_LOOP(i, step->n) if (dead[i].i) step->run->killed |= 1u << i;
}

void PKFX_Run(pkfxRun_t *run, pkfxCode_t const *code) {
    static pkfxStep_t step;
    step.run = run;
    step.code = code;
    run->killed = 0;
    FOR_LOOP(i, code->num_ops) {
        pkfxOp_t const *op = step.op = code->ops + i;
        step.n = op->uniform ? 1 : run->count;
        if (PKFX_RunFloat(&step) || PKFX_RunInt(&step)) continue;
        switch (op->op) {
        case PKFX_OP_LOAD: case PKFX_OP_STORE: PKFX_RunMemory(&step); break;
        case PKFX_OP_VECTOR: case PKFX_OP_SWIZZLE: PKFX_RunVector(&step); break;
        case PKFX_OP_ATTRIBUTE: case PKFX_OP_BUILTIN: PKFX_Builtin(&step); break;
        case PKFX_OP_EMIT: case PKFX_OP_TRIGGER: case PKFX_OP_STREAM: FOR_LOOP(k, step.n) PKFX_RunCounter(&step, k); break;
        case PKFX_OP_RECEIVE: FOR_LOOP(k, step.n) PKFX_Receive(&step, k); break;
        case PKFX_OP_KICK: PKFX_Kick(&step); break;
        case PKFX_OP_KILL: PKFX_KillLanes(&step); break;
        default:
            FOR_LOOP(k, step.n) PKFX_RunLane(&step, k);
        }
    }
}
