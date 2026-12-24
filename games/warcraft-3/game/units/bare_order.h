#ifndef UNITS_BARE_ORDER_H
#define UNITS_BARE_ORDER_H

#include "server/game.h"

/* A script's orders without the target they need, and the order ids that have no name of their own. The ById order
 * entries of units/m_unit.c ask these; docs/games/warcraft-3/bare-orders.md has what 1.29.2 does with each. */

#define ORDER_ID_CANCEL 851976 // order id; 1.29.2's Cancel button (IssueImmediateOrderById(site, 851976), issue #700)
#define ORDER_ID_AI_ATTACK 851970 // order id; an attack at a unit or point that keeps this id in 1.29.2 (#3132); no name
#define ORDER_ID_AI_MOVE 851988 // order id; "AImove" in 1.29.2's table, a move that keeps this id (#3132)

typedef enum {
    BARE_ORDER_OTHER, /* no id of these: the usual order entries answer it */
    BARE_ORDER_REFUSED,
    BARE_ORDER_TAKEN,
} bareOrderResult_t;

/* The order `id` without a target: an issued event and the unit stands, with no current order. False: not its order. */
bool G_TakeBareOrder(edict_t *self, uint32_t id);
/* Ends an order that is over at once: the unit stands. `hold` is G_OrderHoldsAcquire from before the order. */
bool G_StandFromOrder(edict_t *self, bool hold);
/* The unit- or point-target spell `code`, ordered as `order` with no target. */
bool G_TakeBareSpellOrder(edict_t *self, uint32_t code, cstring_t order);
void G_PublishAutocastOrder(edict_t *self, uint32_t code, bool on); /* a right click on the autocast's button */
bareOrderResult_t G_NamelessTargetOrder(edict_t *self, uint32_t id, edict_t *target);
bool G_UnitProduces(edict_t const *self); /* trains, researches, upgrades or revives */
/* Whether `id` is a point order of these. The native answers false to each of them, also where the unit goes. */
bool G_NamelessPointOrder(edict_t *self, uint32_t id, vec2_t const *point);

#endif
