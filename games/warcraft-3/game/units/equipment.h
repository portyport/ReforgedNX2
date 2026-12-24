#ifndef units_equipment_h
#define units_equipment_h

#include "g_local.h"
#include "units/inventory_size.h"

/* What a hero of 3.0's Forsaken Kingdom wears and carries in its bag (docs/games/warcraft-3/equipment.md). Both lie in
 * inventory_t.slots past the inventory: FIRST_WORN + loadoutslot, FIRST_BAG + place. */

typedef enum { /* equipmentType of common.j, ItemData's column `equipment` */
    EQUIPMENT_NONE, EQUIPMENT_HEAD, EQUIPMENT_CHEST, EQUIPMENT_GLOVES, EQUIPMENT_BOOTS, EQUIPMENT_RING,
    EQUIPMENT_PRIMARY, EQUIPMENT_OFFHAND, EQUIPMENT_TRINKET, EQUIPMENT_ANY,
} equipmentType_t;
#define ITEM_TAG_ANY 8 // itemTag of common.j

ItemData_t const *G_ItemRow(edict_t const *item); /* NULL without an item */
equipmentType_t G_EquipmentType(ItemData_t const *row);
uint32_t G_ItemTag(ItemData_t const *row);
/* The first ability of `code` the unit has or an item in its inventory gives it, 0 for none. */
uint32_t G_HeldAbility(edict_t const *unit, uint32_t code);
bool G_ItemGives(edict_t const *item, uint32_t code);
bool G_CanWearItems(edict_t const *unit);
uint32_t G_BagSize(edict_t const *unit);
bool G_HoldsPlace(edict_t const *unit, uint32_t slot); /* whether the unit has that place, empty or not */
bool G_ItemWorksAt(edict_t const *unit, edict_t const *item, uint32_t slot);
bool G_ItemFitsPlace(edict_t const *unit, edict_t const *item, uint32_t slot);
bool G_EquipItem(edict_t *unit, edict_t *item);
bool G_UnequipItem(edict_t *unit, edict_t *item);
void G_ShowInventoryFull(edict_t *unit);
bool G_IsWorn(edict_t const *item);
bool G_IsBagged(edict_t const *item);

/* units/talents.c */
uint32_t G_TalentTiers(edict_t const *unit);
uint32_t G_TalentCode(edict_t const *unit, uint32_t tier, uint32_t choice); /* both from 0; 0 for none */
void G_GrantTalentPoints(edict_t *unit, int32_t points);
bool G_TalentOpen(edict_t const *unit, uint32_t tier); /* a point to spend, and its turn */
bool G_TakeTalent(edict_t *unit, uint32_t tier, uint32_t choice);
void G_ResetTalents(edict_t *unit);
void G_RestoreTalents(edict_t *unit, uint8_t const taken[MAX_TALENT_TIERS], uint32_t points); /* a stored hero's */
#define TALENT_CHOICES 3 // abilities a tier offers; aabi's own least and most

/* hud/hud_equipment.c: the window a click on the backpack opens and closes */
bool UI_PackOpen(gameClient_t const *client, edict_t const *unit);
void UI_OpenPack(edict_t *player, edict_t *unit, bool open);

#endif
