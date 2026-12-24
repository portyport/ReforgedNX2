/*
 * pkfx_code.c -- Translates a layer's program to the operations pkfx_vm.c runs.
 *
 * The bytecode gives every result a register of its own (docs/nx/popcorn.md#bytecode), thousands of them in the larger
 * programs. Here a register is free again after its last reader, results nobody reads are not computed, one that comes
 * out the same for all particles is computed once, and what the game's functions pass around as handles - contexts, an
 * event's values - is resolved: an event becomes one operation that names its values.
 */
#include "pkfx.h"
#include <stdlib.h>

#define PKFX_BLOB_HEADER 9u // words before the constants
#define PKFX_CONSTANT 32u // bytes of a constant: a scalar eight times, a pair four, a vector of four twice, or xyzxyzxy
#define PKFX_BANKS 4u // register banks by number; 0 holds the constants
#define PKFX_NO_OP UINT32_MAX // not the result of an operation

/* A result while its program is read. */
typedef struct {
    uint32_t op, last; /* that makes it, that reads it last */
    uint16_t slot;     /* its register in the end */
    bool uniform;
} pkfxResult_t;

typedef struct {
    pkfxSource_t const *source;
    pkfxEffect_t *effect;
    pkfxCode_t *out;
    uint8_t const *code;
    uint32_t size, at;
    pkfxValue_t externals, functions;
    pkfxArg_t *registers[PKFX_BANKS]; /* what each of the file's registers is; `at` is a result's number */
    uint32_t num_registers[PKFX_BANKS];
    pkfxResult_t *results;
    uint32_t num_results;
    struct { pkfxArg_t from, to; bool counted; } *elements; /* buildPayloadElement; registers hold their number */
    uint32_t num_elements;
} pkfxBuild_t;

static bool PKFX_Reject(pkfxBuild_t *build, cstring_t why, cstring_t what) {
    pkfxEffect_t *effect = build->effect;
    if (!effect->error[0]) snprintf(effect->error, sizeof(effect->error), "%s %s", why, what);
    return false;
}

static bool PKFX_RejectNumber(pkfxBuild_t *build, cstring_t why, uint32_t number) {
    char text[16];
    snprintf(text, sizeof(text), "%u", number);
    return PKFX_Reject(build, why, text);
}

/* An operand: index, bank and type, four bytes. */
typedef struct {
    uint32_t index;
    uint8_t bank, type;
} pkfxOperand_t;

static pkfxOperand_t PKFX_ReadOperand(uint8_t const *at) {
    return (pkfxOperand_t){ at[0] | (uint32_t)at[1] << 8, at[2] == 0xff ? 0xff : at[2] & 15, at[3] };
}

static bool PKFX_IsBool(uint8_t type) { return type >= 2 && type <= 5; }
static bool PKFX_IsInt(uint8_t type) { return type >= 0x1a && type <= 0x1d; }

static uint8_t PKFX_Parts(uint8_t type) {
    if (PKFX_IsBool(type)) return type - 1;
    if (PKFX_IsInt(type)) return type - 0x19;
    if (type >= 0x20 && type <= 0x23) return type - 0x1f;
    return type == 0x25 ? 4 : 0; /* an orientation, or a context, which has no value */
}

static bool PKFX_Argument(pkfxBuild_t *build, pkfxOperand_t operand, pkfxArg_t *out) {
    *out = (pkfxArg_t){ 0 };
    if (operand.bank == 0xff || (!operand.type && operand.bank)) return true;
    if (operand.bank >= PKFX_BANKS || operand.index >= build->num_registers[operand.bank])
        return PKFX_RejectNumber(build, "register out of range", operand.index);
    if (operand.bank) *out = build->registers[operand.bank][operand.index];
    else *out = (pkfxArg_t){ (uint16_t)operand.index, PKFX_ARG_CONST, PKFX_Parts(operand.type) };
    return true;
}

static bool PKFX_SetRegister(pkfxBuild_t *build, pkfxOperand_t operand, pkfxArg_t value) {
    if (operand.bank == 0xff) return true;
    if (!operand.bank || operand.bank >= PKFX_BANKS || operand.index >= build->num_registers[operand.bank])
        return PKFX_RejectNumber(build, "result out of range", operand.index);
    build->registers[operand.bank][operand.index] = value;
    return true;
}

/* Whether an operation gives each particle a value of its own, whatever its arguments are. */
static bool PKFX_Varies(pkfxOp_t const *op) {
    if (op->op == PKFX_OP_RAND || op->op == PKFX_OP_RAND_VECTOR || op->op == PKFX_OP_SHAPE || op->op == PKFX_OP_RECEIVE ||
        op->op == PKFX_OP_LOAD) return true;
    FOR_LOOP(i, 4) if (op->arg[i].kind == PKFX_ARG_LANES) return true;
    return false;
}

static bool PKFX_Emit(pkfxBuild_t *build, pkfxOp_t op, pkfxOperand_t result) {
    pkfxCode_t *out = build->out;
    op.n = PKFX_Parts(result.type);
    op.dst = PKFX_NONE;
    if (result.bank != 0xff && result.type) {
        op.uniform = !PKFX_Varies(&op);
        op.dst = (uint16_t)build->num_results;
        build->results[build->num_results] = (pkfxResult_t){ .op = out->num_ops, .last = PKFX_NO_OP, .uniform = op.uniform };
        if (!PKFX_SetRegister(build, result, (pkfxArg_t){ op.dst, op.uniform ? PKFX_ARG_UNIFORM : PKFX_ARG_LANES, op.n })) return false;
        build->num_results++;
    }
    out->ops[out->num_ops++] = op;
    return true;
}

/* Values that are known now become constants. */
static bool PKFX_SetConstant(pkfxBuild_t *build, pkfxOperand_t result, pkfxWord_t const *value, uint8_t n) {
    pkfxCode_t *out = build->out;
    memcpy(out->consts[out->num_consts], value, sizeof(*out->consts));
    return PKFX_SetRegister(build, result, (pkfxArg_t){ (uint16_t)out->num_consts++, PKFX_ARG_CONST, n });
}

static uint32_t PKFX_External(pkfxBuild_t const *build, uint32_t index) { return PKFX_ItemU32(build->externals, index); }

static uint32_t PKFX_FieldNamed(pkfxBuild_t const *build, uint32_t name) {
    pkfxFile_t const *file = build->source->file;
    pkfxValue_t const fields = PKFX_Field(file, build->source->object, 2);
    FOR_LOOP(i, fields.count) if (PKFX_FieldU32(file, PKFX_ItemU32(fields, i), 0, 0) == name) return i;
    return PKFX_NONE;
}

/* An attribute the effect does not declare keeps the value the layer has for it. */
static bool PKFX_LoadAttribute(pkfxBuild_t *build, pkfxOperand_t result, cstring_t name, uint32_t string) {
    pkfxFile_t const *file = build->source->file;
    pkfxValue_t const known = PKFX_Field(file, build->source->object, 3);
    pkfxWord_t value[4] = { { 0 } };
    FOR_LOOP(i, build->effect->num_attributes)
        if (build->effect->attributes[i].name == PKFX_Hash(name + 4))
            return PKFX_Emit(build, (pkfxOp_t){ .op = PKFX_OP_ATTRIBUTE, .ref = (uint16_t)i }, result);
    FOR_LOOP(i, known.count)
        if (PKFX_FieldU32(file, PKFX_ItemU32(known, i), 0, 0) == string)
            PKFX_FieldFloats(file, PKFX_ItemU32(known, i), 10, &value->f, 4);
    return PKFX_SetConstant(build, result, value, PKFX_Parts(result.type));
}

static bool PKFX_ReadLoad(pkfxBuild_t *build, uint8_t const *at) {
    pkfxOperand_t const result = PKFX_ReadOperand(at + 1);
    pkfxFile_t const *file = build->source->file;
    uint32_t const string = PKFX_FieldU32(file, PKFX_External(build, at[5] | (uint32_t)at[6] << 8), 0, 0);
    char name[80];
    PKFX_String(file, string, name, sizeof(name));
    if (!result.type) return PKFX_SetRegister(build, result, (pkfxArg_t){ 0 });
    if (!strcmp(name, "scene.dt")) return PKFX_Emit(build, (pkfxOp_t){ .op = PKFX_OP_BUILTIN, .ref = PKFX_DT }, result);
    if (!strcmp(name, "scene.time")) return PKFX_Emit(build, (pkfxOp_t){ .op = PKFX_OP_BUILTIN, .ref = PKFX_TIME }, result);
    if (!strncmp(name, "__a_", 4)) return PKFX_LoadAttribute(build, result, name, string);
    uint32_t const field = PKFX_FieldNamed(build, string);
    if (field == PKFX_NONE) return PKFX_Reject(build, "nothing to load named", name);
    pkfxField_t const *from = build->source->layer->fields + field;
    if (from->at == PKFX_NONE) return PKFX_SetConstant(build, result, from->value, from->n);
    return PKFX_Emit(build, (pkfxOp_t){ .op = PKFX_OP_LOAD, .ref = (uint16_t)field }, result);
}

/* What is the same for all particles is not stored. */
static bool PKFX_ReadStore(pkfxBuild_t *build, uint8_t const *at) {
    pkfxOp_t op = { .op = PKFX_OP_STORE };
    pkfxFile_t const *file = build->source->file;
    uint32_t const string = PKFX_FieldU32(file, PKFX_External(build, at[5] | (uint32_t)at[6] << 8), 0, 0);
    uint32_t const field = PKFX_FieldNamed(build, string);
    char name[80];
    PKFX_String(file, string, name, sizeof(name));
    if (field == PKFX_NONE) return PKFX_Reject(build, "nothing to store named", name);
    if (build->source->layer->fields[field].at == PKFX_NONE) return true;
    op.ref = (uint16_t)field;
    op.n = build->source->layer->fields[field].n;
    if (!PKFX_Argument(build, PKFX_ReadOperand(at + 1), op.arg)) return false;
    build->out->ops[build->out->num_ops] = op;
    build->out->ops[build->out->num_ops++].dst = PKFX_NONE;
    return true;
}

static uint8_t PKFX_UnaryOp(uint32_t sub) {
    static struct { uint8_t sub, op; } const unary[] = {
        { 0, PKFX_OP_SQRT }, { 1, PKFX_OP_RSQRT }, { 7, PKFX_OP_SINCOS }, { 13, PKFX_OP_EXP }, { 17, PKFX_OP_RCP },
        { 18, PKFX_OP_ABS }, { 19, PKFX_OP_SIGN }, { 22, PKFX_OP_FRACT }, { 23, PKFX_OP_FRACT }, { 24, PKFX_OP_SATURATE },
        { 49, PKFX_OP_ALL }, { 51, PKFX_OP_FINITE },
    };
    FOR_LOOP(i, sizeof(unary) / sizeof(*unary)) if (unary[i].sub == sub) return unary[i].op;
    return PKFX_OP_COUNT;
}

/* Whole numbers and truth values have operations of their own; both kinds stand in the same order in pkfxOpcode_t. */
static uint8_t PKFX_BinaryOp(uint32_t sub, uint8_t type) {
    static uint8_t const plain[] = { PKFX_OP_ADD, PKFX_OP_SUB, PKFX_OP_MUL, PKFX_OP_DIV, PKFX_OP_MOD, PKFX_OP_NEG };
    static uint8_t const compare[] = { PKFX_OP_LT, PKFX_OP_LE, PKFX_OP_GT, PKFX_OP_GE, PKFX_OP_EQ, PKFX_OP_NE };
    uint8_t const whole = PKFX_IsInt(type) || PKFX_IsBool(type) ? PKFX_OP_IADD - PKFX_OP_ADD : 0;
    if (sub < sizeof(plain)) return plain[sub] + whole;
    if (sub == 8) return PKFX_OP_AND;
    if (sub == 9) return PKFX_OP_OR;
    if (sub == 11) return PKFX_OP_NOT;
    if (sub >= 12 && sub <= 17) return compare[sub - 12] + whole;
    if (sub == 27) return PKFX_OP_MIN + whole;
    if (sub == 28) return PKFX_OP_MAX + whole;
    if (sub == 30 && !whole) return PKFX_OP_CROSS;
    return sub == 29 && !whole ? PKFX_OP_DOT : PKFX_OP_COUNT;
}

static uint8_t PKFX_ConvertOp(uint8_t to, uint8_t from) {
    if (PKFX_IsBool(from)) return PKFX_IsInt(to) ? PKFX_OP_BOOL_TO_INT : PKFX_IsBool(to) ? PKFX_OP_MOVE : PKFX_OP_BOOL_TO_FLOAT;
    if (PKFX_IsInt(from) == PKFX_IsInt(to)) return PKFX_IsBool(to) ? PKFX_OP_COUNT : PKFX_OP_MOVE;
    return PKFX_IsInt(from) ? PKFX_OP_TO_FLOAT : PKFX_OP_TO_INT;
}

/* The operations that are not calls: the result's operand at `result`, then `count` operands from `first`. */
static bool PKFX_ReadPlain(pkfxBuild_t *build, uint8_t const *at, uint32_t length) {
    uint32_t const code = at[0];
    uint32_t result = 2, first = 6, count = (length - 6) / 4;
    pkfxOp_t op = { 0 };
    if (code == 0x4a || code == 0x4b || code == 0x52) result = 1, first = 5, count = (length - 5) / 4;
    if (code == 0x4d) result = 4, first = 8, count = 1;
    uint8_t const to = at[result + 3], from = at[first + 3];
    switch (code) {
    case 0x4a: op.op = PKFX_OP_MOVE; break;
    case 0x4b: op.op = PKFX_ConvertOp(to, from); break;
    case 0x4c: op.op = PKFX_OP_VECTOR; break;
    case 0x4d: op.op = PKFX_OP_SWIZZLE; op.ref = (uint16_t)(at[2] | (at[3] >> 4) << 8); break;
    case 0x4e: case 0x50: op.op = PKFX_BinaryOp(at[1], from); break;
    case 0x4f: op.op = PKFX_UnaryOp(at[1]); break;
    case 0x51: op.op = at[1] ? PKFX_OP_COUNT : PKFX_OP_LERP; break;
    default: op.op = PKFX_OP_SELECT; break;
    }
    if (op.op == PKFX_OP_COUNT) return PKFX_RejectNumber(build, "unknown operation", code << 8 | at[1]);
    FOR_LOOP(i, count) if (!PKFX_Argument(build, PKFX_ReadOperand(at + first + 4 * i), op.arg + i)) return false;
    return PKFX_Emit(build, op, PKFX_ReadOperand(at + result));
}

typedef enum {
    CALL_PLAIN, CALL_MASKED, CALL_SAMPLE, CALL_SHAPE, CALL_GENERATE, CALL_DURATION, CALL_RECEIVE,
    CALL_BEGIN, CALL_APPEND, CALL_ELEMENT, CALL_KICK, CALL_ALLOCATE, CALL_PUBLISH, CALL_FIND
} pkfxCallKind_t;

/* The game's functions: what they become, and how many of their arguments that takes. */
static struct { cstring_t name; uint8_t kind, op, ref, args; } const pkfx_calls[] = {
    { "rand", CALL_PLAIN, PKFX_OP_RAND, 0, 2 },
    { "vrand", CALL_PLAIN, PKFX_OP_RAND_VECTOR, 0, 2 },
    { "rgb2hsv", CALL_PLAIN, PKFX_OP_TO_HSV, 0, 1 },
    { "hsv2rgb", CALL_PLAIN, PKFX_OP_FROM_HSV, 0, 1 },
    { "radians.rotate", CALL_PLAIN, PKFX_OP_TURN, 0, 3 },
    { "rotate", CALL_PLAIN, PKFX_OP_ROTATE, 0, 2 },
    { "orientation_axisSide", CALL_PLAIN, PKFX_OP_AXIS_SIDE, 0, 1 },
    { "orientation_axisUp", CALL_PLAIN, PKFX_OP_AXIS_UP, 0, 1 },
    { "orientation_axisForward", CALL_PLAIN, PKFX_OP_AXIS_FORWARD, 0, 1 },
    { "orientation_mult", CALL_PLAIN, PKFX_OP_TURN_TWICE, 0, 2 },
    { "scene.orientation_f_norm", CALL_PLAIN, PKFX_OP_FACE, 0, 1 },
    { "scene.intersect", CALL_PLAIN, PKFX_OP_TRACE, 0, 3 },
    { "view.distance", CALL_PLAIN, PKFX_OP_VIEW_DISTANCE, 0, 1 },
    { "view.position", CALL_PLAIN, PKFX_OP_BUILTIN, PKFX_VIEW_POSITION, 0 },
    { "view.resolution", CALL_PLAIN, PKFX_OP_BUILTIN, PKFX_VIEW_SIZE, 0 },
    { "effect.age", CALL_PLAIN, PKFX_OP_BUILTIN, PKFX_AGE, 0 },
    { "effect.isRunning", CALL_PLAIN, PKFX_OP_BUILTIN, PKFX_RUNNING, 0 },
    { "effect.position", CALL_PLAIN, PKFX_OP_BUILTIN, PKFX_POSITION, 0 },
    { "effect.axisSide", CALL_PLAIN, PKFX_OP_BUILTIN, PKFX_SIDE, 0 },
    { "effect.axisForward", CALL_PLAIN, PKFX_OP_BUILTIN, PKFX_FORWARD, 0 },
    { "effect.axisUp", CALL_PLAIN, PKFX_OP_BUILTIN, PKFX_UP, 0 },
    { "_pksi_War3.HasTeleported_SI", CALL_PLAIN, PKFX_OP_BUILTIN, PKFX_TELEPORTED, 0 },
    { "self.kill", CALL_PLAIN, PKFX_OP_KILL, 0, 1 },
    { "trigger", CALL_PLAIN, PKFX_OP_TRIGGER, 0, 1 },
    { "xform_l2w_f_masked", CALL_MASKED, PKFX_OP_TO_WORLD, 0, 1 },
    { "xform_l2w_d_masked", CALL_MASKED, PKFX_OP_TO_WORLD, 0, 1 },
    { "xform_w2w_f_masked", CALL_MASKED, PKFX_OP_FOLLOW, 0, 1 },
    { "xform_w2l_f_masked", CALL_MASKED, PKFX_OP_TO_LOCAL, 0, 1 },
    { "xform_w2l_d_masked", CALL_MASKED, PKFX_OP_TO_LOCAL, 0, 1 },
    { "sample", CALL_SAMPLE, PKFX_OP_CURVE, 0, 1 },
    { "samplePosition", CALL_SHAPE, PKFX_OP_SHAPE, 0, 0 },
    { "generate", CALL_GENERATE, PKFX_OP_EMIT, 0, 3 },
    { "duration", CALL_DURATION, 0, 0, 0 },
    { "extractPayloadElementF1", CALL_RECEIVE, PKFX_OP_RECEIVE, 0, 0 },
    { "extractPayloadElementF3", CALL_RECEIVE, PKFX_OP_RECEIVE, 0, 0 },
    { "extractPayloadElementF4", CALL_RECEIVE, PKFX_OP_RECEIVE, 0, 0 },
    { "extractPayloadElementI1", CALL_RECEIVE, PKFX_OP_RECEIVE, PKFX_RECEIVE_WHOLE, 0 },
    { "extractPayloadElementO", CALL_RECEIVE, PKFX_OP_RECEIVE, PKFX_RECEIVE_TURN, 0 },
    { "initPayload", CALL_BEGIN, 0, 0, 2 },
    { "buildPayloadElement", CALL_ELEMENT, 0, 0, 4 },
    { "appendPayload", CALL_APPEND, 0, 0, 3 },
    { "kick", CALL_KICK, PKFX_OP_KICK, 0, 1 },
    { "allocatePayload", CALL_ALLOCATE, 0, 0, 0 },
    { "insert", CALL_PUBLISH, PKFX_OP_PUBLISH, 0, 2 },
    { "closestF3", CALL_FIND, PKFX_OP_FIND, 0, 1 },
};

typedef struct {
    pkfxOperand_t result;
    pkfxArg_t arg[4];
    char bound[80]; /* the external whose function it is, if any */
    pkfxOp_t op;
} pkfxCall_t;

static uint32_t PKFX_ConstantOf(pkfxBuild_t const *build, pkfxArg_t arg) {
    return arg.kind == PKFX_ARG_CONST ? build->out->consts[arg.at][0].u : UINT32_MAX;
}

static uint32_t PKFX_NamedIn(pkfxBuild_t const *build, uint32_t list, cstring_t name) {
    pkfxValue_t const items = PKFX_Field(build->source->file, build->source->object, list);
    FOR_LOOP(i, items.count)
        if (PKFX_StringIs(build->source->file, PKFX_FieldU32(build->source->file, PKFX_ItemU32(items, i), 0, 0), name)) return i;
    return PKFX_NONE;
}

/* A register that stands for a kick or an element while the program is read. */
static bool PKFX_SetHandle(pkfxBuild_t *build, pkfxCall_t const *call, uint32_t number) {
    return PKFX_SetRegister(build, call->result, (pkfxArg_t){ .at = (uint16_t)number });
}

static bool PKFX_ReadPayloadCall(pkfxBuild_t *build, pkfxCall_t *call, pkfxCallKind_t kind) {
    pkfxCode_t *out = build->out;
    pkfxKick_t *kick;
    uint32_t const flags = PKFX_ConstantOf(build, call->arg[3]);
    if (kind == CALL_BEGIN) {
        kick = out->kicks + out->num_kicks;
        *kick = (pkfxKick_t){ .count = call->arg[1], .event = (uint16_t)PKFX_NamedIn(build, 5, call->bound) };
        if (kick->event == PKFX_NONE) return PKFX_Reject(build, "no event named", call->bound);
        if (call->arg[1].kind >= PKFX_ARG_UNIFORM) {
            pkfxOp_t const *from = out->ops + build->results[call->arg[1].at].op;
            if (from->op == PKFX_OP_EMIT) kick->before = from->arg[0];
        }
        return PKFX_SetHandle(build, call, out->num_kicks++);
    }
    if (kind == CALL_ELEMENT) {
        build->elements[build->num_elements].from = call->arg[1];
        build->elements[build->num_elements].to = call->arg[2];
        build->elements[build->num_elements].counted = flags == 0x300;
        return PKFX_SetHandle(build, call, build->num_elements++);
    }
    if (kind == CALL_ALLOCATE) return PKFX_SetHandle(build, call, 0);
    if (!strncmp(call->bound, "__spatialLayer_", 15)) /* its one value takes the place of the handle */
        return PKFX_SetRegister(build, call->result, call->arg[1]);
    if (call->arg[0].at >= out->num_kicks) return PKFX_Reject(build, "no event for a value of", call->bound);
    kick = out->kicks + call->arg[0].at;
    if (kick->num_values >= PKFX_MAX_SENT) return PKFX_Reject(build, "too many values for", call->bound);
    if (call->arg[2].at >= build->num_elements) return PKFX_Reject(build, "bad value for", call->bound);
    kick->values[kick->num_values].slot = (uint8_t)PKFX_ConstantOf(build, call->arg[1]);
    kick->values[kick->num_values].counted = build->elements[call->arg[2].at].counted;
    kick->values[kick->num_values].from = build->elements[call->arg[2].at].from;
    kick->values[kick->num_values++].to = build->elements[call->arg[2].at].to;
    return PKFX_SetHandle(build, call, call->arg[0].at);
}

/* The calls that belong to one of the layer's samplers. */
static bool PKFX_ReadSamplerCall(pkfxBuild_t *build, pkfxCall_t *call, pkfxCallKind_t kind) {
    uint32_t const index = PKFX_NamedIn(build, 7, call->bound);
    if (index == PKFX_NONE) return PKFX_Reject(build, "no sampler named", call->bound);
    pkfxSampler_t const *sampler = build->source->layer->samplers + index;
    call->op.ref = (uint16_t)index;
    if (kind == CALL_DURATION) {
        pkfxWord_t value[4] = { { 0 } };
        if (sampler->type != PKFX_EVENT_STREAM) return PKFX_Reject(build, "no duration of", call->bound);
        if (sampler->curve.num_keys) value->f = sampler->curve.times[sampler->curve.num_keys - 1];
        return PKFX_SetConstant(build, call->result, value, 1);
    }
    if (kind == CALL_SAMPLE && sampler->type == PKFX_TURBULENCE) call->op.op = PKFX_OP_TURBULENCE;
    else if (kind == CALL_GENERATE && sampler->type == PKFX_EVENT_STREAM) call->op.op = PKFX_OP_STREAM;
    else if (sampler->type != (kind == CALL_SHAPE ? PKFX_SHAPE : PKFX_CURVE)) return PKFX_Reject(build, "bad use of", call->bound);
    return PKFX_Emit(build, call->op, call->result);
}

static bool PKFX_FinishCall(pkfxBuild_t *build, pkfxCall_t *call, pkfxCallKind_t kind) {
    uint32_t number;
    memcpy(call->op.arg, call->arg, sizeof(call->arg));
    switch (kind) {
    case CALL_SAMPLE: case CALL_SHAPE: case CALL_DURATION: return PKFX_ReadSamplerCall(build, call, kind);
    case CALL_GENERATE: if (call->bound[0]) return PKFX_ReadSamplerCall(build, call, kind); break;
    case CALL_BEGIN: case CALL_APPEND: case CALL_ELEMENT: case CALL_ALLOCATE: return PKFX_ReadPayloadCall(build, call, kind);
    case CALL_MASKED:
        call->op.extra = PKFX_ConstantOf(build, call->arg[1]) & 3;
        call->op.arg[1] = (pkfxArg_t){ 0 };
        break;
    case CALL_RECEIVE:
        number = PKFX_ConstantOf(build, call->arg[0]);
        if (number >= PKFX_MAX_PAYLOADS) return PKFX_RejectNumber(build, "bad value of an event", number);
        call->op.extra = (uint8_t)call->op.ref;
        call->op.ref = (uint16_t)number;
        call->op.arg[0] = (pkfxArg_t){ 0 };
        break;
    case CALL_KICK:
        call->op.ref = call->arg[0].at;
        call->op.arg[0] = (pkfxArg_t){ 0 };
        break;
    case CALL_PUBLISH: case CALL_FIND: /* "__spatialLayer_0": the first in the layer's list */
        number = (uint32_t)atoi(call->bound + MIN(strlen(call->bound), strlen("__spatialLayer_")));
        if (number >= build->source->layer->num_spatial) return PKFX_Reject(build, "no spatial layer named", call->bound);
        call->op.ref = (uint16_t)number;
        break;
    default: break;
    }
    return PKFX_Emit(build, call->op, call->result);
}

static bool PKFX_ReadCall(pkfxBuild_t *build, uint8_t const *at) {
    pkfxFile_t const *file = build->source->file;
    uint32_t const sampler = at[2] | (uint32_t)at[3] << 8, count = at[6];
    uint32_t const function = PKFX_ItemU32(build->functions, at[4] | (uint32_t)at[5] << 8);
    pkfxCall_t call = { .result = PKFX_ReadOperand(at + 7) };
    char name[80];
    PKFX_FieldString(file, function, 0, name, sizeof(name));
    if (sampler != 0xffff) PKFX_FieldString(file, PKFX_External(build, sampler), 0, call.bound, sizeof(call.bound));
    FOR_LOOP(i, sizeof(pkfx_calls) / sizeof(*pkfx_calls)) {
        if (strcmp(name, pkfx_calls[i].name)) continue;
        uint32_t const args = pkfx_calls[i].kind == CALL_MASKED ? 2 : pkfx_calls[i].kind == CALL_RECEIVE ? 1 : pkfx_calls[i].args;
        FOR_LOOP(k, MIN(count, args))
            if (!PKFX_Argument(build, PKFX_ReadOperand(at + 12 + 5 * k), call.arg + k)) return false;
        call.op = (pkfxOp_t){ .op = pkfx_calls[i].op, .ref = pkfx_calls[i].ref };
        return PKFX_FinishCall(build, &call, (pkfxCallKind_t)pkfx_calls[i].kind);
    }
    return PKFX_Reject(build, "unknown function", name);
}

/* Bytes of the instruction at `at`; 0 when it is not known. */
static uint32_t PKFX_InstructionLength(uint8_t const *at, uint32_t left) {
    switch (at[0]) {
    case 0x43: case 0x44: return 7;
    case 0x4a: case 0x4b: return 9;
    case 0x4c: return left > 1 ? 10u + 4u * at[1] : 0;
    case 0x4d: return 12;
    case 0x4e: case 0x50: return 14;
    case 0x4f: return 10;
    case 0x51: return 18;
    case 0x52: return 17;
    case 0x53: return left > 6 ? 11u + 5u * at[6] : 0;
    default: return 0;
    }
}

static bool PKFX_ReadProgram(pkfxBuild_t *build) {
    while (build->at < build->size) {
        uint8_t const *at = build->code + build->at;
        uint32_t const length = PKFX_InstructionLength(at, build->size - build->at);
        if (!length || length > build->size - build->at || (at[0] == 0x4c && at[1] > 3))
            return PKFX_RejectNumber(build, "unknown instruction", at[0]);
        bool const good = at[0] == 0x43 ? PKFX_ReadLoad(build, at) : at[0] == 0x44 ? PKFX_ReadStore(build, at) :
                          at[0] == 0x53 ? PKFX_ReadCall(build, at) : PKFX_ReadPlain(build, at, length);
        if (!good) return false;
        build->at += length;
    }
    return true;
}

/* Every argument of an operation; those of an event's values follow its own. */
static uint32_t PKFX_ArgumentsOf(pkfxCode_t *code, pkfxOp_t *op, pkfxArg_t **out) {
    uint32_t count = 0;
    FOR_LOOP(i, 4) if (op->arg[i].kind >= PKFX_ARG_UNIFORM) out[count++] = op->arg + i;
    if (op->op != PKFX_OP_KICK) return count;
    pkfxKick_t *kick = code->kicks + op->ref;
    if (kick->count.kind >= PKFX_ARG_UNIFORM) out[count++] = &kick->count;
    if (kick->before.kind >= PKFX_ARG_UNIFORM) out[count++] = &kick->before;
    FOR_LOOP(i, kick->num_values) {
        if (kick->values[i].from.kind >= PKFX_ARG_UNIFORM) out[count++] = &kick->values[i].from;
        if (kick->values[i].to.kind >= PKFX_ARG_UNIFORM) out[count++] = &kick->values[i].to;
    }
    return count;
}

#define PKFX_MOST_ARGUMENTS (6 + 2 * PKFX_MAX_SENT) // of one operation

/* Backwards: an operation without a result does something; one with a result counts when it is read. */
static void PKFX_DropUnread(pkfxBuild_t *build) {
    pkfxCode_t *code = build->out;
    pkfxArg_t *args[PKFX_MOST_ARGUMENTS];
    for (uint32_t i = code->num_ops; i--;) {
        pkfxOp_t *op = code->ops + i;
        if (op->dst != PKFX_NONE && build->results[op->dst].last == PKFX_NO_OP) { op->op = PKFX_OP_COUNT; continue; }
        uint32_t const count = PKFX_ArgumentsOf(code, op, args);
        FOR_LOOP(k, count) {
            pkfxResult_t *result = build->results + args[k]->at;
            if (result->last == PKFX_NO_OP) result->last = i;
        }
    }
}

/* Forwards: a result takes a free register, before its arguments give theirs back, so that the two are never one. */
static bool PKFX_GiveRegisters(pkfxBuild_t *build) {
    pkfxCode_t *code = build->out;
    bool used[2][PKFX_MAX_REGISTERS] = { { false } };
    pkfxArg_t *args[PKFX_MOST_ARGUMENTS];
    uint32_t kept = 0;
    FOR_LOOP(i, code->num_ops) {
        pkfxOp_t *op = code->ops + i;
        if (op->op == PKFX_OP_COUNT) continue;
        if (op->dst != PKFX_NONE) {
            pkfxResult_t *result = build->results + op->dst;
            uint16_t *most = result->uniform ? &code->num_uniforms : &code->num_lanes;
            uint16_t slot = 0;
            while (slot < PKFX_MAX_REGISTERS && used[result->uniform][slot]) slot++;
            if (slot == PKFX_MAX_REGISTERS) return PKFX_RejectNumber(build, "too many registers in object", build->source->object);
            used[result->uniform][slot] = true;
            *most = MAX(*most, slot + 1);
            op->dst = result->slot = slot;
        }
        uint32_t const count = PKFX_ArgumentsOf(code, op, args);
        FOR_LOOP(k, count) {
            pkfxResult_t const *result = build->results + args[k]->at;
            if (result->last == i) used[result->uniform][result->slot] = false;
        }
        FOR_LOOP(k, count) args[k]->at = build->results[args[k]->at].slot;
        code->ops[kept++] = *op;
    }
    code->num_ops = kept;
    return true;
}

static bool PKFX_Translate(pkfxBuild_t *build) {
    if (!PKFX_ReadProgram(build)) return false;
    PKFX_DropUnread(build);
    return PKFX_GiveRegisters(build);
}

static void *PKFX_Keep(pkfxEffect_t *effect, void const *from, size_t size) {
    return size ? memcpy(PKFX_Alloc(effect, size), from, size) : NULL;
}

bool PKFX_LoadCode(pkfxSource_t const *source, pkfxCode_t *out) {
    pkfxValue_t const blob = PKFX_Field(source->file, source->blob, 2);
    uint32_t const const_bytes = PKFX_ItemU32(blob, 2), code_bytes = PKFX_ItemU32(blob, 3), body = 4 * (blob.count - PKFX_BLOB_HEADER);
    uint32_t const consts = const_bytes / PKFX_CONSTANT, most = code_bytes / 7 + 1;
    pkfxBuild_t build = { .source = source, .effect = source->effect, .out = out, .size = code_bytes };
    if (blob.count < PKFX_BLOB_HEADER || const_bytes % PKFX_CONSTANT || const_bytes > body || code_bytes > body - const_bytes)
        return PKFX_RejectNumber(&build, "bad program in object", source->object);
    build.code = blob.at + 4 * PKFX_BLOB_HEADER + const_bytes;
    build.externals = PKFX_Field(source->file, source->blob, 3);
    build.functions = PKFX_Field(source->file, source->blob, 4);
    build.num_registers[0] = consts;
    /* Room for each field and attribute that turns out to be constant. */
    void *known = out->consts = calloc(consts + most, sizeof(*out->consts));
    pkfxOp_t *ops = out->ops = calloc(most, sizeof(*out->ops));
    pkfxKick_t *kicks = out->kicks = calloc(most, sizeof(*out->kicks));
    build.results = calloc(most, sizeof(*build.results));
    build.elements = calloc(most, sizeof(*build.elements));
    bool good = known && ops && kicks && build.results && build.elements;
    FOR_LOOP(i, good ? consts : 0) memcpy(out->consts[i], blob.at + 4 * PKFX_BLOB_HEADER + PKFX_CONSTANT * i, sizeof(*out->consts));
    out->num_consts = consts;
    for (uint32_t i = 1; i < PKFX_BANKS; i++) {
        build.num_registers[i] = MIN(PKFX_ItemU32(blob, 5 + i), 65536);
        build.registers[i] = calloc(build.num_registers[i] + 1, sizeof(**build.registers));
        good = good && build.registers[i];
    }
    good = good && PKFX_Translate(&build);
    out->ops = PKFX_Keep(source->effect, ops, good ? out->num_ops * sizeof(*ops) : 0);
    out->kicks = PKFX_Keep(source->effect, kicks, good ? out->num_kicks * sizeof(*kicks) : 0);
    out->consts = PKFX_Keep(source->effect, known, good ? out->num_consts * sizeof(*out->consts) : 0);
    free(known);
    for (uint32_t i = 1; i < PKFX_BANKS; i++) free(build.registers[i]);
    free(build.elements);
    free(build.results);
    free(kicks);
    free(ops);
    return good;
}
