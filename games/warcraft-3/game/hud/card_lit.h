#ifndef HUD_CARD_LIT_H
#define HUD_CARD_LIT_H

#include "../g_local.h"

/* Which button of a command card has the green frame of what the unit does now (hud_unit.c). */
bool G_CardUnitMoves(edict_t const *ent);
void G_LightCommandButton(edict_t *ent, uint32_t code, ability_t const *ability, gameCommandButton_t *button);
uint8_t G_HideRunningSpells(edict_t *ent, gameCommandButton_t *buttons, uint8_t count);
void G_DarkenRunningSpells(edict_t *ent, gameCommandButton_t *buttons, uint8_t count);
void G_DarkenHeldWork(edict_t *ent, gameCommandButton_t *buttons, uint8_t count);

#endif
