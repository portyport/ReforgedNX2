#ifndef S_DETECTION_H
#define S_DETECTION_H

#include "common/shared.h"
#include "core/component.h"

/* Contacts at the detector's last scan. Later edict lifetimes cannot inherit a set bit. */
typedef struct {
    component_t component;
    uint32_t serial, offset; /* ms from timer birth to the enclosing simulation boundary */
    uint32_t contacts[(MAX_GAME_ENTITIES + 31) / 32];
} detection_t;

#endif
