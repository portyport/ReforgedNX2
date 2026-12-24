#ifndef UNITS_NEUTRAL_ORDER_H
#define UNITS_NEUTRAL_ORDER_H

#include "server/game.h"

/* What an IssueNeutral*Order native gives with its order. */
typedef enum {
    NEUTRAL_ORDER_IMMEDIATE = 1,
    NEUTRAL_ORDER_POINT = 2,
    NEUTRAL_ORDER_TARGET = 4,
} neutralOrderForm_t;

/* Whether `unit` takes the order `id` in that form from `player`, who need not be its owner. Whether the unit has the
 * order at all is the order entries' answer (units/script_order.h). */
bool G_NeutralMayOrder(uint32_t player, edict_t *unit, uint32_t id, neutralOrderForm_t form);

#endif
