#ifndef game_component_h
#define game_component_h

#include <stdint.h>

/* Intrusive owner list; links are process-owned and rebuilt after loading. */
typedef struct component_s {
    uint32_t id;
    struct component_s *next;
} component_t;

#endif
