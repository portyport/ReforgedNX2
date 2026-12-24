#include "point_order.h"

bool G_IssueUnitPointOrder(edict_t *self, cstring_t order, vec2_t const *point,
                           bool queue, uint32_t issuer_player, float group_speed) {
    return unit_issue_point_order(self, order, &MAKE(pointOrderParams_t, .point = point, .queue = queue,
        .issuer_player = issuer_player, .group_speed = group_speed));
}

bool G_IssueGroupPointOrder(edict_t *self, cstring_t order, vec2_t const *slot, bool queue,
                            uint32_t issuer_player, float group_speed,
                            uint32_t group_move_id, vec2_t const *group_goal) {
    return group_goal && unit_issue_point_order(self, order, &MAKE(pointOrderParams_t, .point = slot, .queue = queue,
        .issuer_player = issuer_player, .group_speed = group_speed, .group_move_id = group_move_id,
        .group_goal = group_goal));
}
