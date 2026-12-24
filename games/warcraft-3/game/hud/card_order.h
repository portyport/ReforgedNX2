#ifndef HUD_CARD_ORDER_H
#define HUD_CARD_ORDER_H

/* Which of a command card's buttons takes its cell first (docs/games/warcraft-3/command-card-layout.md#card-order).
 * The order is one for the whole game, as in 1.29.2: what a unit type lists joins it as its first unit is made. */

#include "g_local.h"

/* One card to build (G_BuildCard). cancel_owner and cancel add the Cancel button of another unit of the subgroup, as
 * hud_subgroup_commands.c does for a busy peer; NULL without one, and unused when the unit's card has its own. */
typedef struct {
    edict_t *ent;
    edict_t *cancel_owner;
    cstring_t cancel;
    gameCommandButton_t *buttons; // out
    uint8_t max_buttons;
} cardRequest_t;

/* The card under construction, which the producer lists below add to. */
typedef struct {
    edict_t *ent;
    gameCommandButton_t *buttons;
    uint8_t max_buttons;
    uint8_t *count;
} cardButtons_t;

void G_ResetCardOrder(void); // a new map
void G_RegisterCardCommands(edict_t const *unit);
void G_SortCardButtons(gameCommandButton_t *buttons, uint8_t count);
uint8_t G_BuildCard(cardRequest_t const *card);

/* hud_unit.c: every button the unit offers, in the order a type of its own registers them, before any takes a cell. */
uint8_t G_CollectCommandButtons(edict_t *ent, gameCommandButton_t *buttons, uint8_t max_buttons);
void G_AddCommandButton(edict_t *ent, gameCommandButton_t *buttons, uint8_t max_buttons, uint8_t *count, cstring_t code, bool research, uint32_t level);

/* card_lists.c: a producer's Researches, Trains, dead Heroes and Upgrade. */
void G_AddResearchButtons(cardButtons_t const *card);
void G_AddTrainButtons(cardButtons_t const *card);
void G_AddReviveButtons(cardButtons_t const *card);
void G_AddUpgradeButtons(cardButtons_t const *card);

#endif
