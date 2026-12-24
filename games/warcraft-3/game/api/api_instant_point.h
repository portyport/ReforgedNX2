#ifndef api_instant_point_h
#define api_instant_point_h

#include "g_local.h"
#include "jass/jass.h"

/* #2020: the instant widget is the carried item. An ordinary point order lacks that operand.
 * Retail accepts dropitem without an issued-order event and releases the item on approach. */
static uint32_t api_instant_point(jass_t *j, uint32_t order) {
    edict_t *unit = jass_checkhandle(j, 1, "unit");
    vec2_t const point = { jass_checknumber(j, 3), jass_checknumber(j, 4) };
    edict_t *item = jass_checkhandle(j, 5, "widget");
    if (order != G_OrderId("dropitem") || !unit || M_IsDead(unit) || !G_IsItem(item))
        return jass_pushboolean(j, false);
    return jass_pushboolean(j, G_OrderDropItemAt(unit, item, &point));
}

static uint32_t IssueInstantPointOrder(jass_t *j) {
    return api_instant_point(j, G_StringOrderId(jass_checkstring(j, 2)));
}

static uint32_t IssueInstantPointOrderById(jass_t *j) {
    return api_instant_point(j, (uint32_t)jass_checkinteger(j, 2));
}
#endif
