/*
 * pkfx_file.c -- The container of a .pkb: a list of objects, each with a class and typed fields, and a table of strings
 * (docs/nx/popcorn.md#the-container). Fields carry no type or length of their own, so a file is read only when every one
 * of its fields is known; the test is that each object ends where it says. Nothing is copied but where things are.
 */
#include "pkfx.h"
#include <stdarg.h>
#include <stdlib.h>

#define PKFX_MAGIC 0xCA000B11u // the first four bytes, little endian
#define PKFX_VERSION 0x01010502u // of every file of 3.0.1
#define PKFX_HEADER 28u // bytes before the count of objects of each class

/* What follows a field's number. References are object numbers from 1, strings indices from 0; both take four bytes. */
typedef enum {
    FIELD_NONE, FIELD_U32, FIELD_FLOAT, FIELD_BYTE, FIELD_VEC2, FIELD_VEC3, FIELD_VEC4,
    FIELD_U32S, FIELD_VEC4S /* a count of items comes first */
} pkfxFieldType_t;
static uint8_t const pkfx_field_size[] = { 0, 4, 4, 1, 8, 12, 16, 4, 16 };

typedef struct {
    cstring_t name;
    struct { uint8_t id, type; } fields[24];
} pkfxClassInfo_t;

#define U(ID) { ID, FIELD_U32 }
#define F(ID) { ID, FIELD_FLOAT }
#define B(ID) { ID, FIELD_BYTE }
#define V2(ID) { ID, FIELD_VEC2 }
#define V3(ID) { ID, FIELD_VEC3 }
#define V4(ID) { ID, FIELD_VEC4 }
#define A(ID) { ID, FIELD_U32S }
#define A4(ID) { ID, FIELD_VEC4S }

static pkfxClassInfo_t const pkfx_classes[PKFX_CLASS_COUNT] = {
    [PKFX_BLOB] = { "CCompilerBlobCache", { U(1), A(2), A(3), A(4), U(5), V4(27), V3(28), V2(29) } },
    [PKFX_BLOB_ENTRY] = { "CCompilerBlobCacheEntryPoint", { U(0), U(2) } },
    [PKFX_BLOB_EXTERNAL] = { "CCompilerBlobCacheExternal", { U(0), U(1), U(2), U(3), U(4), U(5), U(6) } },
    [PKFX_BLOB_ARGUMENT] = { "CCompilerBlobCacheFunctionArg", { U(0), U(1), U(2) } },
    [PKFX_BLOB_FUNCTION] = { "CCompilerBlobCacheFunctionDef", { U(0), U(1), U(2), A(3) } },
    [PKFX_LAYER] = { "CLayerCompileCache", { A4(0), A4(1), A(2), A(3), A(5), A(6), A(7), A(8), U(9), A(10), U(12), U(13),
                                             B(14), B(15), U(20), F(22), F(23) } },
    [PKFX_ATTRIBUTE] = { "CLayerCompileCacheAttrib", { U(0), U(2), U(3), U(4), V4(8), V4(9), V4(10) } },
    [PKFX_EVENT] = { "CLayerCompileCacheEvent", { U(0), U(1), A(2), U(3) } },
    [PKFX_PAYLOAD] = { "CLayerCompileCacheEventPayload", { U(0), U(1), U(2), U(3), U(4), U(5) } },
    [PKFX_LAYER_FIELD] = { "CLayerCompileCacheField", { U(0), U(1), U(2), U(3), U(4), U(5) } },
    [PKFX_RENDERER] = { "CLayerCompileCacheRenderer", { U(0), A(1), A(2), U(3), U(4) } },
    [PKFX_RENDERER_INPUT] = { "CLayerCompileCacheRendererParticleInput", { U(0), U(1), U(2), U(3) } },
    [PKFX_RENDERER_PROPERTY] = { "CLayerCompileCacheRendererProperty", { U(0), U(1), V4(2), U(3) } },
    [PKFX_SAMPLER] = { "CLayerCompileCacheSampler", { U(0), U(1), U(3), U(4) } },
    [PKFX_SPATIAL] = { "CLayerCompileCacheSpatialLayer", { U(0), U(1), U(2), F(3), A(4) } },
    [PKFX_SPATIAL_PAYLOAD] = { "CLayerCompileCacheSpatialLayerPayload", { U(0), U(1), U(2) } },
    [PKFX_GRAPH] = { "CLayerGraphCompileCache", { A(1), A(2), A(3), V3(4), V4(5) } },
    [PKFX_ENTRY_SLOT] = { "CLayerGraphCompileCache_EntrySlot", { U(0), U(1) } },
    [PKFX_EVENT_SLOT] = { "CLayerGraphCompileCache_EventSlot", { U(0), U(1), A(2) } },
    [PKFX_LAYER_SLOT] = { "CLayerGraphCompileCache_LayerSlot", { U(0), A(1), A(2) } },
    [PKFX_DECLARATION] = { "CParticleAttributeDeclaration", { U(0), U(1), V3(2), U(4), B(5), B(6), B(7), V4(13), V4(29), V4(39), B(45) } },
    [PKFX_ATTRIBUTE_LIST] = { "CParticleAttributeList", { A(0) } },
    [PKFX_EFFECT] = { "CParticleEffect", { U(1), U(3) } },
    [PKFX_PIN_IN] = { "CParticleNodePinIn", { U(0), U(1), B(2), U(3), U(4), V4(6), U(8), U(9) } },
    [PKFX_PIN_OUT] = { "CParticleNodePinOut", { U(0), U(1), B(2), U(4) } },
    [PKFX_CURVE] = { "CParticleNodeSamplerData_Curve", { V3(0), V3(1), V2(7), U(9), A(10), V4(11), U(14), B(15), A(16), A(17),
                                                         A(18) } },
    [PKFX_EVENT_STREAM] = { "CParticleNodeSamplerData_EventStream", { A(10) } },
    [PKFX_SHAPE] = { "CParticleNodeSamplerData_Shape", { V3(0), V3(1), U(3), V2(7), U(9), B(10), B(11), F(12), V3(13), V3(14), U(15),
                                                         V3(16), F(17), F(18), F(20), B(21), V3(22), V3(24) } },
    [PKFX_TURBULENCE] = { "CParticleNodeSamplerData_Turbulence", { V3(0), V2(7), F(11), F(12), F(18), U(19), F(20), F(21),
                                                                   A(22), F(23), F(24), F(25), F(26), F(27) } },
};

#undef U
#undef F
#undef B
#undef V2
#undef V3
#undef V4
#undef A
#undef A4

static uint32_t PKFX_ReadU32(uint8_t const *at) {
    uint32_t value;
    memcpy(&value, at, sizeof(value));
    return value;
}

static uint32_t PKFX_FieldType(uint32_t type, uint32_t id) {
    FOR_LOOP(i, sizeof(pkfx_classes->fields) / sizeof(*pkfx_classes->fields)) {
        if (pkfx_classes[type].fields[i].type == FIELD_NONE) break;
        if (pkfx_classes[type].fields[i].id == id) return pkfx_classes[type].fields[i].type;
    }
    return FIELD_NONE;
}

static bool PKFX_Refuse(pkfxFile_t *file, cstring_t format, ...) {
    va_list args;
    char why[sizeof(file->error)];
    va_start(args, format);
    vsnprintf(why, sizeof(why), format, args);
    va_end(args);
    PKFX_CloseFile(file);
    memcpy(file->error, why, sizeof(why));
    return false;
}

/* The strings come last; their first `num_classes` name the classes. */
static bool PKFX_ReadStrings(pkfxFile_t *file, uint32_t at) {
    if (at > file->size - 4) return PKFX_Refuse(file, "no string table");
    file->num_strings = PKFX_ReadU32(file->data + at);
    at += 4;
    if (file->num_strings > file->size - at) return PKFX_Refuse(file, "%u strings", file->num_strings);
    file->strings = calloc(MAX(1, file->num_strings), sizeof(*file->strings));
    if (!file->strings) return PKFX_Refuse(file, "no memory");
    FOR_LOOP(i, file->num_strings) {
        if (at >= file->size || at + 1 + file->data[at] > file->size) return PKFX_Refuse(file, "string %u ends early", i);
        file->strings[i] = at;
        at += 1 + file->data[at];
    }
    return at == file->size || PKFX_Refuse(file, "%u bytes after the strings", file->size - at);
}

/* Bytes from the field at `at`, whose number is read, to the next one; 0 when it is not known or ends past `end`. */
static uint32_t PKFX_FieldSpan(pkfxFile_t const *file, uint32_t type, uint32_t at, uint32_t end) {
    uint32_t const size = pkfx_field_size[type];
    if (type < FIELD_U32S) return end - at >= size ? size : 0;
    if (end - at < 4) return 0;
    uint32_t const count = PKFX_ReadU32(file->data + at);
    return count <= (end - at - 4) / size ? 4 + count * size : 0;
}

static bool PKFX_ReadObject(pkfxFile_t *file, uint32_t object, uint32_t at, uint32_t end, uint8_t const *types, uint32_t num_types) {
    uint32_t type, count, last = 0;
    char name[80];
    if (end - at < 7) return PKFX_Refuse(file, "object %u ends early", object);
    type = PKFX_ReadU32(file->data + at + 1);
    if (type >= num_types) return PKFX_Refuse(file, "object %u has class %u of %u", object, type, num_types);
    if (types[type] == PKFX_CLASS_UNKNOWN) {
        PKFX_String(file, type, name, sizeof(name));
        return PKFX_Refuse(file, "class %s is not known", name);
    }
    file->classes[object] = types[type];
    file->objects[object] = at + 5;
    count = file->data[at + 5] | (uint32_t)file->data[at + 6] << 8;
    at += 7;
    FOR_LOOP(i, count) {
        if (end - at < 2) return PKFX_Refuse(file, "object %u ends early", object);
        uint32_t const id = file->data[at] | (uint32_t)file->data[at + 1] << 8, kind = PKFX_FieldType(types[type], id);
        if (!kind || (i && id <= last)) return PKFX_Refuse(file, "field %u of %s is not known", id, pkfx_classes[types[type]].name);
        uint32_t const span = PKFX_FieldSpan(file, kind, at + 2, end);
        if (!span) return PKFX_Refuse(file, "field %u of object %u ends early", id, object);
        at += 2 + span;
        last = id;
    }
    return at == end || PKFX_Refuse(file, "object %u (%s) has %u bytes left", object, pkfx_classes[types[type]].name, end - at);
}

bool PKFX_OpenFile(pkfxFile_t *file, void const *data, uint32_t size) {
    uint8_t types[256] = { 0 };
    uint32_t num_types, at;
    char name[80];

    *file = (pkfxFile_t){ .data = data, .size = size };
    if (size < PKFX_HEADER + 4 || PKFX_ReadU32(file->data) != PKFX_MAGIC) return PKFX_Refuse(file, "not a .pkb");
    if (PKFX_ReadU32(file->data + 4) != PKFX_VERSION) return PKFX_Refuse(file, "version %08x", PKFX_ReadU32(file->data + 4));
    file->num_objects = PKFX_ReadU32(file->data + 12);
    num_types = PKFX_ReadU32(file->data + 16);
    if (num_types > sizeof(types) || PKFX_HEADER + 8 * num_types > size || file->num_objects > size / 11)
        return PKFX_Refuse(file, "%u objects of %u classes", file->num_objects, num_types);
    if (!PKFX_ReadStrings(file, PKFX_ReadU32(file->data + 20))) return false;
    if (num_types > file->num_strings) return PKFX_Refuse(file, "classes without a name");
    FOR_LOOP(i, num_types) {
        PKFX_String(file, i, name, sizeof(name));
        for (uint32_t k = PKFX_CLASS_UNKNOWN + 1; k < PKFX_CLASS_COUNT; k++)
            if (!strcmp(name, pkfx_classes[k].name)) types[i] = (uint8_t)k;
    }
    file->objects = calloc(file->num_objects + 1, sizeof(*file->objects));
    file->classes = calloc(file->num_objects + 1, 1);
    if (!file->objects || !file->classes) return PKFX_Refuse(file, "no memory");
    at = PKFX_HEADER + 8 * num_types;
    for (uint32_t i = 1; i <= file->num_objects; i++) {
        if (size - at < 4 || PKFX_ReadU32(file->data + at) > size - at - 4) return PKFX_Refuse(file, "object %u ends early", i);
        uint32_t const end = at + 4 + PKFX_ReadU32(file->data + at);
        if (!PKFX_ReadObject(file, i, at + 4, end, types, num_types)) return false;
        at = end;
    }
    return true;
}

void PKFX_CloseFile(pkfxFile_t *file) {
    free(file->objects);
    free(file->strings);
    free(file->classes);
    *file = (pkfxFile_t){ 0 };
}

pkfxValue_t PKFX_Field(pkfxFile_t const *file, uint32_t object, uint32_t field) {
    if (!object || object > file->num_objects) return (pkfxValue_t){ 0 };
    uint8_t const *at = file->data + file->objects[object];
    uint32_t count = at[0] | (uint32_t)at[1] << 8;
    for (at += 2; count; count--) {
        uint32_t const id = at[0] | (uint32_t)at[1] << 8, type = PKFX_FieldType(file->classes[object], id);
        bool const many = type >= FIELD_U32S;
        uint32_t const items = many ? PKFX_ReadU32(at + 2) : 1;
        at += many ? 6 : 2;
        if (id == field) return (pkfxValue_t){ at, items };
        if (id > field) break;
        at += items * pkfx_field_size[type];
    }
    return (pkfxValue_t){ 0 };
}

uint32_t PKFX_FieldU32(pkfxFile_t const *file, uint32_t object, uint32_t field, uint32_t absent) {
    pkfxValue_t const value = PKFX_Field(file, object, field);
    return value.at ? PKFX_ReadU32(value.at) : absent;
}

float PKFX_FieldFloat(pkfxFile_t const *file, uint32_t object, uint32_t field, float absent) {
    PKFX_FieldFloats(file, object, field, &absent, 1);
    return absent;
}

/* Leaves `out` as it was when the field is absent. */
void PKFX_FieldFloats(pkfxFile_t const *file, uint32_t object, uint32_t field, float *out, uint32_t count) {
    pkfxValue_t const value = PKFX_Field(file, object, field);
    if (value.at) memcpy(out, value.at, count * sizeof(*out));
}

uint32_t PKFX_ItemU32(pkfxValue_t value, uint32_t index) { return index < value.count ? PKFX_ReadU32(value.at + 4 * index) : 0; }

void PKFX_String(pkfxFile_t const *file, uint32_t index, char *out, uint32_t size) {
    uint8_t const *at = index < file->num_strings ? file->data + file->strings[index] : NULL;
    uint32_t const length = at ? MIN((uint32_t)at[0], size - 1) : 0;
    if (at) memcpy(out, at + 1, length);
    out[length] = '\0';
}

/* A name that is not there is the first string: the writer leaves out what is 0. */
void PKFX_FieldString(pkfxFile_t const *file, uint32_t object, uint32_t field, char *out, uint32_t size) {
    PKFX_String(file, PKFX_FieldU32(file, object, field, 0), out, size);
}

bool PKFX_StringIs(pkfxFile_t const *file, uint32_t index, cstring_t text) {
    uint8_t const *at = index < file->num_strings ? file->data + file->strings[index] : NULL;
    return at && at[0] == strlen(text) && !memcmp(at + 1, text, at[0]);
}

bool PKFX_IsA(pkfxFile_t const *file, uint32_t object, pkfxClass_t type) {
    return object && object <= file->num_objects && file->classes[object] == type;
}
