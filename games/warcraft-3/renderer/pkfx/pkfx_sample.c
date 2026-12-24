/* pkfx_sample.c -- Where a program's values come from: random numbers, curves, shapes and turbulence. */
#include "pkfx.h"
#include <math.h>

/* xorshift32; the state is never 0. */
uint32_t PKFX_Random(uint32_t *state) {
    uint32_t x = *state ? *state : 0x9e3779b9u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    return *state = x;
}

/* Cubic between two keys. The file has the tangents ready for that: a key's incoming ones, then its outgoing ones. */
void PKFX_SampleCurve(pkfxCurve_t const *curve, float time, float *out) {
    uint32_t const n = curve->n, last = curve->num_keys ? curve->num_keys - 1 : 0;
    uint32_t key = 0;
    if (!curve->num_keys || !(time > curve->times[0]) || time >= curve->times[last]) {
        uint32_t const at = curve->num_keys && time >= curve->times[last] ? last : 0;
        FOR_LOOP(i, n) out[i] = curve->num_keys ? curve->values[at * n + i] : 0;
        return;
    }
    while (time >= curve->times[key + 1]) key++;
    float const *from = curve->values + key * n, *to = from + n;
    float const t = (time - curve->times[key]) / (curve->times[key + 1] - curve->times[key]);
    if (!curve->tangents) {
        FOR_LOOP(i, n) out[i] = from[i] + (to[i] - from[i]) * t;
        return;
    }
    float const *leaving = curve->tangents + (2 * key + 1) * n, *arriving = leaving + n;
    float const t2 = t * t, t3 = t2 * t, rise = 3 * t2 - 2 * t3;
    FOR_LOOP(i, n) out[i] = from[i] + (to[i] - from[i]) * rise + leaving[i] * (t3 - 2 * t2 + t) + arriving[i] * (t3 - t2);
}

static float PKFX_RandomIn(uint32_t *random, float from, float to) { return from + (to - from) * PKFX_Random01(random); }

/* A cylinder between two halves of a sphere: `height` is the cylinder's. A part of the sphere's is as far out as `part`. */
static void PKFX_SampleCapsule(pkfxShape_t const *shape, uint32_t *random, float inner, float part, float *flat, float *z) {
    float const r = shape->radius, flat_part = shape->surface ? r / 2 : (r * r - inner * inner) / 4, h = shape->height;
    float const round_part = shape->surface ? r * r : (r * r * r - inner * inner * inner) / 3; /* both over 4 pi */
    if (PKFX_Random01(random) * (flat_part * h + round_part) < flat_part * h) {
        *flat = sqrtf(inner * inner + (r * r - inner * inner) * part);
        *z = PKFX_RandomIn(random, -h / 2, h / 2);
        return;
    }
    float const radius = cbrtf(inner * inner * inner + (r * r * r - inner * inner * inner) * part), up = PKFX_RandomIn(random, -1, 1);
    *flat = radius * sqrtf(MAX(0, 1 - up * up));
    *z = radius * up + (up < 0 ? -h / 2 : h / 2);
}

/* A point of the shape, any part of it as likely as another. */
void PKFX_SampleShape(pkfxShape_t const *shape, uint32_t *random, float *out) {
    float at[3];
    if (shape->type == PKFX_BOX) {
        FOR_LOOP(i, 3) at[i] = PKFX_RandomIn(random, -shape->half[i], shape->half[i]);
    } else {
        float const angle = PKFX_RandomIn(random, 0, 2 * (float)M_PI), inner = MIN(shape->inner, shape->radius);
        float const part = shape->surface ? 1 : PKFX_Random01(random);
        float radius, flat, z;
        if (shape->type == PKFX_CYLINDER) {
            flat = sqrtf(inner * inner + (shape->radius * shape->radius - inner * inner) * part);
            z = PKFX_RandomIn(random, -shape->height / 2, shape->height / 2);
        } else if (shape->type == PKFX_CAPSULE) {
            PKFX_SampleCapsule(shape, random, inner, part, &flat, &z);
        } else if (shape->type == PKFX_CONE) { /* it stands on its base, where the others are about their middle */
            float const down = PKFX_Random01(random), from_tip = shape->surface ? sqrtf(down) : cbrtf(down);
            flat = shape->radius * from_tip * sqrtf(part);
            z = shape->height * (1 - from_tip);
        } else {
            float const least = inner * inner * inner, most = shape->radius * shape->radius * shape->radius;
            radius = cbrtf(least + (most - least) * part);
            z = PKFX_RandomIn(random, shape->type == PKFX_DOME && shape->cut ? 0 : -1, 1);
            flat = radius * sqrtf(MAX(0, 1 - z * z));
            z *= radius;
        }
        at[0] = cosf(angle) * flat, at[1] = sinf(angle) * flat, at[2] = z;
    }
    FOR_LOOP(i, 3) out[i] = shape->offset[i] + shape->turn[i][0] * at[0] + shape->turn[i][1] * at[1] + shape->turn[i][2] * at[2];
}

static float PKFX_Lattice(int32_t x, int32_t y, int32_t z, uint32_t part) {
    uint32_t hash = (uint32_t)x * 374761393u + (uint32_t)y * 668265263u + (uint32_t)z * 2147483647u + part * 1274126177u;
    hash = (hash ^ (hash >> 13)) * 1274126177u;
    return (float)((hash ^ (hash >> 16)) & 0xffff) * (2.0f / 65535.0f) - 1;
}

/* Smooth noise of our own that reaches `strength`; how the game's looks inside is not known, and it is always small
 * beside what it is added to. */
void PKFX_SampleTurbulence(pkfxTurbulence_t const *turbulence, float const *at, float *out) {
    int32_t cell[3];
    float part[3];
    FOR_LOOP(i, 3) {
        float const x = at[i] / turbulence->wavelength, whole = floorf(x);
        cell[i] = isfinite(whole) && fabsf(whole) < 1e9f ? (int32_t)whole : 0;
        part[i] = x - whole;
        part[i] = isfinite(part[i]) ? part[i] * part[i] * (3 - 2 * part[i]) : 0;
    }
    FOR_LOOP(i, 3) {
        float sum = 0;
        FOR_LOOP(k, 8) {
            uint32_t const x = k & 1, y = k >> 1 & 1, z = k >> 2;
            float const weight = (x ? part[0] : 1 - part[0]) * (y ? part[1] : 1 - part[1]) * (z ? part[2] : 1 - part[2]);
            sum += weight * PKFX_Lattice(cell[0] + (int32_t)x, cell[1] + (int32_t)y, cell[2] + (int32_t)z, i);
        }
        out[i] = sum * turbulence->strength;
    }
}
