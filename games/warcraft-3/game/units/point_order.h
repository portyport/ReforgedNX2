#ifndef BZ_POINT_ORDER_H
#define BZ_POINT_ORDER_H

#include "g_local.h"

typedef struct {
    uint32_t issuer_player;
    bool queue;
    float group_speed;
    uint32_t group_move_id;
    vec2_t const *group_goal;
    uint32_t movement_event_id;
    vec2_t const *point;
    edict_t *shared_route; /* a group's move: the waypoint whose route field its members walk by */
} pointOrderParams_t;

bool unit_issue_point_order(edict_t *self, cstring_t order, pointOrderParams_t const *params);

#endif
