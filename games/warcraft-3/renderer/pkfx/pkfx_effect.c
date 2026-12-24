/*
 * pkfx_effect.c -- Turns an open .pkb into an effect that pkfx_sim.c can play: its layers in the order of the file's
 * graph, each with the fields of a particle, the events it sends and to whom, samplers, renderers and two programs.
 * What the files mean is in docs/nx/popcorn.md#layers-and-events.
 */
#include "pkfx.h"
#include <math.h>
#include <stdlib.h>

#define PKFX_CHUNK 16384u // bytes; an effect takes 5 to 200 KB
#define PKFX_HASH_START 2166136261u // FNV-1a's

typedef struct pkfxChunk_s {
    struct pkfxChunk_s *next;
    size_t used, size;
} pkfxChunk_t;

void *PKFX_Alloc(pkfxEffect_t *effect, size_t size) {
    pkfxChunk_t *chunk = effect->memory;
    size = (size + 15) & ~(size_t)15;
    if (!chunk || chunk->used + size > chunk->size) {
        size_t const room = MAX(size, PKFX_CHUNK);
        chunk = calloc(1, sizeof(*chunk) + 16 + room);
        if (!chunk) { fprintf(stderr, "PKFX: no memory for an effect\n"); abort(); }
        chunk->size = room;
        chunk->next = effect->memory;
        effect->memory = chunk;
    }
    void *out = (uint8_t *)chunk + ((sizeof(*chunk) + 15) & ~(size_t)15) + chunk->used;
    chunk->used += size;
    effect->bytes += (uint32_t)size;
    return out;
}

void PKFX_FreeEffect(pkfxEffect_t *effect) {
    if (!effect) return;
    for (pkfxChunk_t *chunk = effect->memory, *next; chunk; chunk = next) {
        next = chunk->next;
        free(chunk);
    }
    free(effect);
}

static bool PKFX_Fail(pkfxEffect_t *effect, cstring_t why, uint32_t number) {
    if (!effect->error[0]) snprintf(effect->error, sizeof(effect->error), "%s %u", why, number);
    return false;
}

/* Words a value of one of the file's types takes in a particle; 0 for what is only a name for the engine. */
static uint32_t PKFX_TypeWords(uint32_t type) {
    switch (type) {
    case 1: case 25: case 31: return 1;
    case 26: case 32: return 2;
    case 27: case 33: return 3;
    case 28: case 34: case 36: return 4;
    default: return 0;
    }
}

uint32_t PKFX_Hash(cstring_t text) {
    uint32_t hash = PKFX_HASH_START;
    for (; *text; text++) hash = (hash ^ (uint8_t)*text) * 16777619u;
    return hash;
}

/* Fields: those with a constant are the same for every particle, the others get their place in it. */
static bool PKFX_LoadFields(pkfxEffect_t *effect, pkfxFile_t const *file, uint32_t object, pkfxLayer_t *layer) {
    pkfxValue_t const list = PKFX_Field(file, object, 2), consts = PKFX_Field(file, object, 0);
    layer->num_fields = (uint16_t)list.count;
    layer->fields = PKFX_Alloc(effect, MAX(1, list.count) * sizeof(*layer->fields));
    layer->life = layer->inv_life = PKFX_NONE;
    FOR_LOOP(i, list.count) {
        uint32_t const field = PKFX_ItemU32(list, i), constant = PKFX_FieldU32(file, field, 4, 0);
        pkfxField_t *out = layer->fields + i;
        char name[64];
        if (!PKFX_IsA(file, field, PKFX_LAYER_FIELD)) return PKFX_Fail(effect, "bad field", i);
        PKFX_FieldString(file, field, 0, name, sizeof(name));
        if (!strcmp(name, "self.lifeRatio")) layer->life = (uint16_t)i;
        if (!strcmp(name, "self.invLife")) layer->inv_life = (uint16_t)i;
        *out = (pkfxField_t){ .at = PKFX_NONE, .n = (uint8_t)PKFX_TypeWords(PKFX_FieldU32(file, field, 1, 0)) };
        if (constant == UINT32_MAX) {
            if (!out->n || !strcmp(name, "EffectID") || !strcmp(name, "_DRandCtx")) continue; /* the engine's own */
            out->at = layer->words;
            layer->words += out->n;
        } else {
            if (2 * constant + 1 >= consts.count) return PKFX_Fail(effect, "bad constant of field", i); /* 32 bytes each */
            memcpy(out->value, consts.at + 32 * constant, out->n * sizeof(*out->value));
        }
    }
    if (layer->life == PKFX_NONE || layer->inv_life == PKFX_NONE || layer->fields[layer->life].at == PKFX_NONE)
        return PKFX_Fail(effect, "no lifetime in object", object);
    if (layer->words > PKFX_PAGE_WORDS) return PKFX_Fail(effect, "particle too large in object", object);
    layer->capacity = (uint16_t)MIN(PKFX_LANES, PKFX_PAGE_WORDS / layer->words);
    return true;
}

static void PKFX_LoadCurve(pkfxEffect_t *effect, pkfxFile_t const *file, uint32_t object, bool stream, pkfxCurve_t *curve) {
    pkfxValue_t const times = PKFX_Field(file, object, stream ? 10 : 16), values = PKFX_Field(file, object, 17);
    pkfxValue_t const tangents = PKFX_Field(file, object, 18);
    float *data;
    curve->n = MIN(4, MAX(1, PKFX_FieldU32(file, object, 9, 1)));
    curve->num_keys = stream ? times.count : MIN(times.count, values.count / curve->n);
    data = PKFX_Alloc(effect, MAX(1, curve->num_keys) * (1 + 3 * curve->n) * sizeof(float));
    if (times.at) memcpy(data, times.at, curve->num_keys * sizeof(float));
    curve->times = data;
    if (stream || !curve->num_keys) return;
    curve->values = data += curve->num_keys;
    memcpy(data, values.at, curve->num_keys * curve->n * sizeof(float));
    if (tangents.count < 2 * curve->num_keys * curve->n) return;
    data += curve->num_keys * curve->n;
    curve->tangents = memcpy(data, tangents.at, 2 * curve->num_keys * curve->n * sizeof(float));
}

/* A shape is written with y up and is used with z up: (x, y, z) becomes (x, -z, y). */
static void PKFX_LoadShape(pkfxFile_t const *file, uint32_t object, pkfxShape_t *shape) {
    float box[3] = { 1, 1, 1 }, at[3] = { 0 }, angle[3] = { 0 }, scale[3] = { 1, 1, 1 }, turn[3][3];
    float s[3], c[3];
    static uint8_t const from[3] = { 0, 2, 1 };
    static float const sign[3] = { 1, -1, 1 };
    PKFX_FieldFloats(file, object, 16, box, 3);
    PKFX_FieldFloats(file, object, 13, at, 3);
    PKFX_FieldFloats(file, object, 14, angle, 3);
    PKFX_FieldFloats(file, object, 22, scale, 3);
    shape->type = (pkfxShapeType_t)PKFX_FieldU32(file, object, 15, 0);
    shape->surface = PKFX_FieldU32(file, object, 3, 0) == 2;
    pkfxValue_t const cut = PKFX_Field(file, object, 21);
    shape->cut = cut.at && cut.at[0];
    shape->radius = PKFX_FieldFloat(file, object, 17, 1);
    shape->inner = PKFX_FieldFloat(file, object, 18, 0);
    shape->height = PKFX_FieldFloat(file, object, 20, 0); /* a file never states a default, and heights of 1 are stated */
    FOR_LOOP(i, 3) shape->half[i] = box[from[i]] / 2, s[i] = sinf(angle[i] * (float)M_PI / 180), c[i] = cosf(angle[i] * (float)M_PI / 180);
    /* About x, then y, then z, still with y up. */
    turn[0][0] = c[1] * c[2]; turn[0][1] = s[0] * s[1] * c[2] - c[0] * s[2]; turn[0][2] = c[0] * s[1] * c[2] + s[0] * s[2];
    turn[1][0] = c[1] * s[2]; turn[1][1] = s[0] * s[1] * s[2] + c[0] * c[2]; turn[1][2] = c[0] * s[1] * s[2] - s[0] * c[2];
    turn[2][0] = -s[1]; turn[2][1] = s[0] * c[1]; turn[2][2] = c[0] * c[1];
    FOR_LOOP(i, 3) {
        shape->offset[i] = sign[i] * at[from[i]];
        FOR_LOOP(j, 3) shape->turn[i][j] = sign[i] * sign[j] * turn[from[i]][from[j]] * scale[from[j]];
    }
}

static bool PKFX_LoadSamplers(pkfxEffect_t *effect, pkfxFile_t const *file, uint32_t object, pkfxLayer_t *layer) {
    pkfxValue_t const list = PKFX_Field(file, object, 7), spatial = PKFX_Field(file, object, 6);
    char name[256];
    layer->num_samplers = (uint16_t)list.count;
    layer->samplers = PKFX_Alloc(effect, MAX(1, list.count) * sizeof(*layer->samplers));
    FOR_LOOP(i, list.count) {
        pkfxSampler_t *out = layer->samplers + i;
        uint32_t const data = PKFX_FieldU32(file, PKFX_ItemU32(list, i), 1, 0);
        if (!data || data > file->num_objects) return PKFX_Fail(effect, "sampler without data in object", object);
        out->type = (pkfxClass_t)file->classes[data];
        if (out->type == PKFX_CURVE || out->type == PKFX_EVENT_STREAM) {
            PKFX_LoadCurve(effect, file, data, out->type == PKFX_EVENT_STREAM, &out->curve);
        } else if (out->type == PKFX_SHAPE) {
            PKFX_LoadShape(file, data, &out->shape);
            if (out->shape.type > PKFX_CONE) return PKFX_Fail(effect, "unknown shape", out->shape.type);
        } else if (out->type == PKFX_TURBULENCE) {
            /* The defaults are assumed: docs/nx/popcorn.md#samplers. */
            out->turbulence.strength = PKFX_FieldFloat(file, data, 12, 0.1f);
            out->turbulence.wavelength = MAX(0.01f, PKFX_FieldFloat(file, data, 11, 1));
        } else {
            return PKFX_Fail(effect, "unknown sampler in object", object);
        }
    }
    layer->num_spatial = (uint16_t)spatial.count;
    layer->spatial = PKFX_Alloc(effect, MAX(1, spatial.count) * sizeof(*layer->spatial));
    FOR_LOOP(i, spatial.count) {
        PKFX_FieldString(file, PKFX_ItemU32(spatial, i), 0, name, sizeof(name));
        layer->spatial[i] = PKFX_Hash(name);
    }
    return true;
}

/* "_HD.w3mod/Textures/FX/Fire.tif" is Textures\FX\Fire.dds in the storage. */
static void PKFX_TexturePath(cstring_t from, char *out, uint32_t size) {
    cstring_t const layer = strcasestr(from, ".w3mod/");
    snprintf(out, size, "%s", layer ? layer + 7 : from);
    for (char *at = out; *at; at++) if (*at == '/') *at = '\\';
    char *dot = strrchr(out, '.');
    if (dot && (size_t)(dot - out) + 5 <= size) memcpy(dot, ".dds", 5);
}

static void PKFX_LoadProperties(pkfxFile_t const *file, uint32_t object, pkfxRenderer_t *out) {
    pkfxValue_t const list = PKFX_Field(file, object, 2);
    PATHSTR diffuse = "", distortion = "", alpha = "";
    bool atlas = false, remap = false, two_sizes = false, soft = false;
    uint32_t transparent = 0;
    out->columns = out->rows = 1;
    FOR_LOOP(i, list.count) {
        uint32_t const property = PKFX_ItemU32(list, i);
        pkfxValue_t const raw = PKFX_Field(file, property, 2);
        char name[48];
        uint32_t value[4] = { 0 };
        if (raw.at) memcpy(value, raw.at, sizeof(value));
        PKFX_FieldString(file, property, 0, name, sizeof(name));
        if (!strcmp(name, "BillboardingMode")) out->facing = (pkfxFacing_t)MIN(value[0], PKFX_IN_PLANE);
        else if (!strcmp(name, "Transparent.Type")) transparent = value[0];
        else if (!strcmp(name, "Diffuse.DiffuseMap")) PKFX_FieldString(file, property, 3, diffuse, sizeof(diffuse));
        else if (!strcmp(name, "Distortion.DistortionMap")) PKFX_FieldString(file, property, 3, distortion, sizeof(distortion));
        else if (!strcmp(name, "AlphaRemap.AlphaMap")) PKFX_FieldString(file, property, 3, alpha, sizeof(alpha));
        else if (!strcmp(name, "AlphaRemap")) remap = value[0] != 0;
        else if (!strcmp(name, "Atlas")) atlas = value[0] != 0;
        else if (!strcmp(name, "EnableSize2D")) two_sizes = value[0] != 0;
        else if (!strcmp(name, "Atlas.Blending")) out->flipbook_blend = value[0] != 0;
        else if (!strcmp(name, "TextureUVs.FlipU")) out->flip_u = value[0] != 0;
        else if (!strcmp(name, "TextureUVs.FlipV")) out->flip_v = value[0] != 0;
        else if (!strcmp(name, "FlipUVs")) out->flip_v |= value[0] != 0;
        else if (!strcmp(name, "SoftParticles")) soft = value[0] != 0;
        else if (!strcmp(name, "SoftParticles.SoftnessDistance")) memcpy(&out->soft, value, sizeof(out->soft));
        else if (!strcmp(name, "Atlas.SubDiv"))
            out->columns = (uint8_t)MIN(64, MAX(1, value[0])), out->rows = (uint8_t)MIN(64, MAX(1, value[1]));
    }
    if (!soft || !(out->soft > 0)) out->soft = 0;
    if (!atlas) out->columns = out->rows = 1;
    if (!two_sizes && out->inputs[PKFX_IN_SIZE] != PKFX_NONE) out->inputs[PKFX_IN_SIZE2] = PKFX_NONE; /* a field nobody set */
    out->distortion = distortion[0] != 0;
    out->blend = transparent == 0 ? BLEND_MODE_ADD : transparent == 1 ? BLEND_MODE_ADDALPHA : BLEND_MODE_BLEND;
    PKFX_TexturePath(out->distortion ? distortion : diffuse, out->texture, sizeof(out->texture));
    if (remap) PKFX_TexturePath(alpha, out->alpha_map, sizeof(out->alpha_map));
}

/* The first inputs have numbers of their own, the material's come after 100 with a name. */
static uint32_t PKFX_InputOf(pkfxFile_t const *file, uint32_t object) {
    static struct { cstring_t name; pkfxInput_t input; } const named[] = {
        { "Color", PKFX_IN_COLOR }, { "TextureID", PKFX_IN_FRAME }, { "Cursor", PKFX_IN_CURSOR },
        { "UVOffset", PKFX_IN_UV_OFFSET }, { "UVScale", PKFX_IN_UV_SCALE }, { "TextureU", PKFX_IN_TEXTURE_U },
    };
    static uint8_t const numbered[] = {
        PKFX_IN_POSITION, PKFX_IN_SIZE, PKFX_IN_ENABLED, PKFX_IN_COUNT, PKFX_IN_AXIS, PKFX_IN_NORMAL, PKFX_IN_ROTATION,
        PKFX_IN_SIZE2, PKFX_IN_COUNT, PKFX_IN_PARENT, PKFX_IN_SELF,
    };
    uint32_t const id = PKFX_FieldU32(file, object, 0, 0);
    if (id < sizeof(numbered)) return numbered[id];
    FOR_LOOP(i, sizeof(named) / sizeof(*named))
        if (PKFX_StringIs(file, PKFX_FieldU32(file, object, 2, 0), named[i].name)) return named[i].input;
    return PKFX_IN_COUNT;
}

static bool PKFX_LoadRenderers(pkfxEffect_t *effect, pkfxFile_t const *file, uint32_t object, pkfxLayer_t *layer) {
    pkfxValue_t const list = PKFX_Field(file, object, 8);
    layer->num_renderers = (uint16_t)list.count;
    layer->renderers = PKFX_Alloc(effect, MAX(1, list.count) * sizeof(*layer->renderers));
    effect->num_renderers += list.count;
    FOR_LOOP(i, list.count) {
        pkfxRenderer_t *out = layer->renderers + i;
        uint32_t const renderer = PKFX_ItemU32(list, i);
        pkfxValue_t const inputs = PKFX_Field(file, renderer, 1);
        FOR_LOOP(k, PKFX_IN_COUNT) out->inputs[k] = PKFX_NONE;
        out->ribbon = PKFX_FieldU32(file, renderer, 0, 0) == 1;
        out->order = (int16_t)PKFX_FieldU32(file, renderer, 4, 0);
        FOR_LOOP(k, inputs.count) {
            uint32_t const input = PKFX_InputOf(file, PKFX_ItemU32(inputs, k));
            uint32_t const field = PKFX_FieldU32(file, PKFX_ItemU32(inputs, k), 1, 0);
            if (field >= layer->num_fields) return PKFX_Fail(effect, "bad input of renderer", renderer);
            if (input < PKFX_IN_COUNT) out->inputs[input] = (uint16_t)field;
        }
        PKFX_LoadProperties(file, renderer, out);
        if (out->inputs[PKFX_IN_POSITION] == PKFX_NONE) return PKFX_Fail(effect, "no position for renderer", renderer);
    }
    return true;
}

/* Which value of the event each one is that the layer reads, by name. */
static void PKFX_MatchPayloads(pkfxFile_t const *file, pkfxValue_t sent, uint32_t receiver, uint8_t *slots) {
    pkfxValue_t const wanted = PKFX_Field(file, receiver, 2);
    memset(slots, 0xff, PKFX_MAX_PAYLOADS);
    FOR_LOOP(i, MIN(wanted.count, PKFX_MAX_PAYLOADS)) FOR_LOOP(k, sent.count)
        if (PKFX_FieldU32(file, PKFX_ItemU32(wanted, i), 0, 0) == PKFX_FieldU32(file, PKFX_ItemU32(sent, k), 0, 0)) slots[i] = (uint8_t)k;
}

/* A layer's events are in the order of its slot's outgoing event slots, which name the layers they reach. */
static bool PKFX_LoadEvents(pkfxEffect_t *effect, pkfxFile_t const *file, uint32_t graph, uint32_t index) {
    pkfxValue_t const slots = PKFX_Field(file, graph, 2), events = PKFX_Field(file, graph, 3);
    uint32_t const slot = PKFX_ItemU32(slots, index);
    pkfxValue_t const out = PKFX_Field(file, slot, 2), sent = PKFX_Field(file, slot + 1, 5);
    pkfxLayer_t *layer = effect->layers + index;
    layer->num_events = (uint16_t)sent.count;
    layer->events = PKFX_Alloc(effect, MAX(1, sent.count) * sizeof(*layer->events));
    FOR_LOOP(i, sent.count) {
        pkfxEvent_t *event = layer->events + i;
        pkfxValue_t const values = PKFX_Field(file, PKFX_ItemU32(sent, i), 2);
        pkfxValue_t const targets = PKFX_Field(file, PKFX_ItemU32(events, PKFX_ItemU32(out, i)), 2);
        if (i >= out.count) continue;
        if (values.count > PKFX_MAX_SENT || targets.count > PKFX_MAX_LAYERS) return PKFX_Fail(effect, "too large an event of layer", index);
        event->num_values = (uint8_t)values.count;
        event->num_targets = (uint8_t)targets.count;
        event->targets = PKFX_Alloc(effect, MAX(1, targets.count) * sizeof(*event->targets));
        FOR_LOOP(k, targets.count) {
            uint32_t const target = PKFX_ItemU32(targets, k);
            if (target >= effect->num_layers) return PKFX_Fail(effect, "bad target of layer", index);
            event->targets[k].layer = (uint8_t)target;
            PKFX_MatchPayloads(file, values, PKFX_FieldU32(file, PKFX_ItemU32(slots, target) + 1, 12, 0), event->targets[k].slots);
        }
    }
    return true;
}

/* The programs: 0 starts particles; 3 moves them on, or 4 where there is no 3, which leaves out what 3 may do less often. */
static bool PKFX_LoadPrograms(pkfxEffect_t *effect, pkfxFile_t const *file, uint32_t object, pkfxLayer_t *layer) {
    pkfxValue_t const list = PKFX_Field(file, object, 10);
    uint32_t init = 0, evolve = 0;
    FOR_LOOP(i, list.count) {
        uint32_t const blob = PKFX_ItemU32(list, i), kind = PKFX_FieldU32(file, blob, 1, 0);
        if (!PKFX_IsA(file, blob, PKFX_BLOB)) return PKFX_Fail(effect, "bad program in object", object);
        if (kind == 0) init = blob;
        else if (kind == 3 || (kind == 4 && !evolve)) evolve = blob;
    }
    pkfxSource_t source = { file, effect, layer, object, init };
    if (init && !PKFX_LoadCode(&source, &layer->init)) return false;
    source.blob = evolve;
    return !evolve || PKFX_LoadCode(&source, &layer->evolve);
}

static void PKFX_LoadAttributes(pkfxEffect_t *effect, pkfxFile_t const *file, uint32_t list) {
    static cstring_t const names[PKFX_PARAMETER_COUNT] = {
        [PKFX_SPEED] = "Game.SpeedMultiplier", [PKFX_COLOR] = "Game.ColorMultiplier", [PKFX_TEAM_COLOR] = "Game.TeamColor",
        [PKFX_TARGET] = "Game.TargetPosition", [PKFX_RATE] = "Game.EmissionRateMultiplier",
        [PKFX_LIFESPAN] = "Game.LifespanMultiplier", [PKFX_SCALE] = "Game.Scale", [PKFX_WEATHER_SIZE] = "Weather.Size",
        [PKFX_WEATHER_RATE] = "Weather.EmissionRate", [PKFX_WEATHER_CENTER] = "Weather.TileCenter",
    };
    pkfxValue_t const declared = PKFX_Field(file, list, 0);
    effect->num_attributes = MIN(declared.count, PKFX_MAX_ATTRIBUTES);
    FOR_LOOP(i, effect->num_attributes) {
        uint32_t const object = PKFX_ItemU32(declared, i);
        pkfxAttribute_t *out = effect->attributes + i;
        char name[80];
        PKFX_FieldFloats(file, object, 13, out->value, 4);
        PKFX_FieldString(file, object, 0, name, sizeof(name));
        out->name = PKFX_Hash(name);
        for (uint32_t k = PKFX_CUSTOM + 1; k < PKFX_PARAMETER_COUNT; k++)
            if (!strcmp(name, names[k])) out->type = (pkfxParameter_t)k;
    }
}

static bool PKFX_ReadEffect(pkfxEffect_t *effect, pkfxFile_t const *file) {
    uint32_t root = 0;
    for (uint32_t i = 1; i <= file->num_objects && !root; i++) if (PKFX_IsA(file, i, PKFX_EFFECT)) root = i;
    uint32_t const graph = PKFX_FieldU32(file, root, 1, 0);
    pkfxValue_t const slots = PKFX_Field(file, graph, 2);
    if (root && !graph) return true; /* an effect its makers emptied: there is nothing to play */
    if (!PKFX_IsA(file, graph, PKFX_GRAPH)) return PKFX_Fail(effect, "no graph in effect", root);
    if (slots.count > PKFX_MAX_LAYERS) return PKFX_Fail(effect, "too many layers:", slots.count);
    PKFX_LoadAttributes(effect, file, PKFX_FieldU32(file, root, 3, 0));
    effect->layers = PKFX_Alloc(effect, MAX(1, slots.count) * sizeof(*effect->layers));
    effect->num_layers = slots.count;
    FOR_LOOP(i, slots.count) {
        uint32_t const object = PKFX_ItemU32(slots, i) + 1; /* a slot's layer comes after it */
        pkfxLayer_t *layer = effect->layers + i;
        if (!PKFX_IsA(file, object, PKFX_LAYER)) return PKFX_Fail(effect, "no layer in slot", i);
        if (!PKFX_LoadFields(effect, file, object, layer) || !PKFX_LoadSamplers(effect, file, object, layer) ||
            !PKFX_LoadRenderers(effect, file, object, layer) || !PKFX_LoadEvents(effect, file, graph, i) ||
            !PKFX_LoadPrograms(effect, file, object, layer)) return false;
    }
    return true;
}

pkfxEffect_t *PKFX_LoadEffect(void const *data, uint32_t size) {
    pkfxEffect_t *effect = calloc(1, sizeof(*effect));
    pkfxFile_t file;
    if (!effect) return NULL;
    if (!PKFX_OpenFile(&file, data, size)) {
        snprintf(effect->error, sizeof(effect->error), "%s", file.error);
        return effect;
    }
    if (!PKFX_ReadEffect(effect, &file)) {
        if (!effect->error[0]) snprintf(effect->error, sizeof(effect->error), "not understood");
        effect->num_layers = 0;
    }
    PKFX_CloseFile(&file);
    return effect;
}
