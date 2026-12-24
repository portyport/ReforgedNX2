#ifndef api_order_result_h
#define api_order_result_h

#include "g_local.h"
#include "jass/jass.h"
#include "units/script_order.h"

/* What the order natives answer (api_unit.h, api_neutral_order.h). 1.29.2 runs a script order's ISSUED_ORDER triggers
 * before the Issue* or Group* native returns (#1274, probe issue-order-events.j: each trigger logged between the
 * script's line before the call and its line after). Queued for the frame's pass, they ran after the script had gone
 * on. Earlier queued events go first, as with KillUnit. */
static uint32_t api_order_result(jass_t *j, bool accepted) {
    G_RunEventsNow();
    return jass_pushboolean(j, accepted);
}
/* Fix (#1532): 1.29.2's IssuePointOrder* answer false for smart at a point, though the unit takes it: the issued order
 * event fired, its current order was smart and it walked there (tools/parity/probes/order-returns.j). "move" there,
 * and smart at a unit or an item, answered true. So does an uprooted Ancient's "root", which it takes as well (#3210,
 * input-root-order.j), and a building, which the worker walks off to build (#3097, point-build-answer.j). Group point
 * orders are not measured and keep their answer. */
static uint32_t api_point_order_result(jass_t *j, uint32_t order, bool accepted) {
    return api_order_result(j, accepted && order != G_OrderId("smart") && order != G_OrderId("root") &&
        !G_UnitIsBuilding(order));
}

static uint32_t api_script_point_order(jass_t *j, edict_t *unit, uint32_t order, vec2_t const *point) {
    bool held_for_construction;
    bool const accepted = G_ScriptPointOrder(unit, order, point, &held_for_construction);
    if (held_for_construction) return jass_pushboolean(j, accepted);
    return api_point_order_result(j, order, accepted);
}
#endif
