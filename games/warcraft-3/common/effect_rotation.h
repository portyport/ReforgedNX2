#ifndef WC3_EFFECT_ROTATION_H
#define WC3_EFFECT_ROTATION_H

#include "common/shared.h"

/* Nonselectable point effects have no hover label or parent. Their game-owned value carries two
 * turns at the same resolution as the snapshot heading. In 1.29.2 Yaw turns X, Pitch Y and Roll Z. */
#define WC3_EFFECT_TURN 65536.0 // steps per revolution

static inline uint16_t W3_EffectTurn(float radians) {
    return (uint16_t)lround(remainder(radians, 2 * M_PI) * WC3_EFFECT_TURN / (2 * M_PI));
}

static inline uint32_t W3_EffectTilt(float yaw, float pitch) {
    return W3_EffectTurn(yaw) | ((uint32_t)W3_EffectTurn(pitch) << 16);
}

/* 3.0's turns, Rz(yaw) Ry(pitch) Rx(roll) in x, y and z, as the Rx(x) Ry(y) Rz(z) above that makes the same matrix. */
static inline vec3_t W3_EffectTurns3(vec3_t turn) {
    float const cy = cosf(turn.x), sy = sinf(turn.x), cp = cosf(turn.y), sp = sinf(turn.y);
    float const cr = cosf(turn.z), sr = sinf(turn.z);
    float const up = cy * sp * cr + sy * sr; /* the matrix's first row, third column */
    return (vec3_t){ atan2f(cy * sr - sy * sp * cr, cp * cr), asinf(MAX(-1.0f, MIN(1.0f, up))),
                     atan2f(sy * cr - cy * sp * sr, cy * cp) };
}

static inline vec3_t W3_EffectDegrees(uint32_t tilt, float roll) {
    return (vec3_t){ (uint16_t)tilt * (360 / WC3_EFFECT_TURN), (tilt >> 16) * (360 / WC3_EFFECT_TURN), RAD2DEG(roll) };
}

#endif
