/* What a hero wears, and its bag: the equipment of 3.0.
 *
 * An item of the type Equipment says with ItemData's `equipment` where on the body it goes. Who has the ability AEqu
 * has nine such places, and one of the code AInx gives a bag; stock heroes get both from the backpack in their
 * inventory. A worn item works as one in the inventory does. One in the bag does nothing, and neither does a piece of
 * equipment in the inventory of somebody who could wear it. For a unit that cannot it works there, as any other item.
 *
 * Not checked against 3.0.1, only inferred from its data and common.j: that last rule, where the item goes that has to
 * make room, that a full inventory lets the next item into the bag, and equ1, "Equipment Level Threshold" (10 and 15 at
 * AEqu's first two levels), which nothing here reads. */
#include "units/equipment.h"

static uint32_t G_NameIndex(cstring_t name, cstring_t const *names, uint32_t count) {
    if (name) FOR_LOOP(i, count) if (!strcasecmp(name, names[i])) return i;
    return 0;
}

equipmentType_t G_EquipmentType(ItemData_t const *row) {
    static cstring_t const names[] = { "None", "Head", "Chest", "Gloves", "Boots", "Ring", "Primary", "Offhand", "Trinket" };
    return row ? (equipmentType_t)G_NameIndex(row->equipment, names, sizeof(names) / sizeof(*names)) : EQUIPMENT_NONE;
}

uint32_t G_ItemTag(ItemData_t const *row) {
    static cstring_t const names[] = { "Undefined", "Droppable", "Quest Reward", "Boss Drop", "Secret", "Puzzle", "World", "Shop" };
    return row ? G_NameIndex(row->tag, names, sizeof(names) / sizeof(*names)) : 0;
}

ItemData_t const *G_ItemRow(edict_t const *item) {
    return !item ? NULL : item->data.ItemData ? item->data.ItemData : G_ItemData(item->class_id);
}

static uint32_t G_ListedAbility(cstring_t abilities, uint32_t code) {
    if (!abilities) return 0;
    PARSE_LIST(abilities, name, parse_segment) {
        if (strlen(name) == 4 && G_AbilityCodeName(name) == code) return FS_SLKKey(name);
    }
    return 0;
}

bool G_ItemGives(edict_t const *item, uint32_t code) { return G_ListedAbility(G_ItemAbilityList(item), code) != 0; }

uint32_t G_HeldAbility(edict_t const *unit, uint32_t code) {
    char name[5] = { 0 };
    if (!unit || !unit->inuse || unit->targtype == TARG_ITEM) return 0;
    uint32_t found = unit->data.UnitAbilities ? G_ListedAbility(unit->data.UnitAbilities->abilList, code) : 0;
    if (found) return found;
    FOR_LOOP(i, unit->inventory ? MAX_INVENTORY : 0)
        if ((found = G_ListedAbility(G_ItemAbilityList(G_InventoryItem(unit, i)), code))) return found;
    memcpy(name, &code, 4);
    return G_ActorHasSkill(unit, name) ? code : 0;
}

bool G_CanWearItems(edict_t const *unit) { return G_HeldAbility(unit, MAKEFOURCC('A','E','q','u')) != 0; }

/* inv6, "Equipment Item Capacity", is the metadata's name for it, but the stock rows have their 30 in the first field. */
uint32_t G_BagSize(edict_t const *unit) {
    uint32_t const ability = G_HeldAbility(unit, MAKEFOURCC('A','I','n','x'));
    if (!ability) return 0;
    float const size = S_SpellData(ability, 1, 6) > 0 ? S_SpellData(ability, 1, 6) : S_SpellData(ability, 1, 1);
    return (uint32_t)MAX(0, MIN((int32_t)size, BAG_SLOTS));
}

/* A place with something in it stays the unit's when the backpack is gone, or the item in it would be out of reach. */
bool G_HoldsPlace(edict_t const *unit, uint32_t slot) {
    if (slot < MAX_INVENTORY) return slot < G_InventoryCapacity(unit);
    if (G_InventoryItem(unit, slot)) return true;
    if (slot < FIRST_BAG) return G_CanWearItems(unit);
    return slot < FIRST_BAG + G_BagSize(unit);
}

bool G_ItemWorksAt(edict_t const *unit, edict_t const *item, uint32_t slot) {
    if (slot >= FIRST_BAG) return false;
    return slot >= FIRST_WORN || G_EquipmentType(G_ItemRow(item)) == EQUIPMENT_NONE || !G_CanWearItems(unit);
}

/* The two rings have a place each, any other kind one. */
static uint32_t G_WornPlace(edict_t const *unit, equipmentType_t type) {
    switch (type) {
        case EQUIPMENT_NONE: case EQUIPMENT_ANY: return ITEM_PLACES;
        case EQUIPMENT_RING:
            return FIRST_WORN + (G_InventoryItem(unit, FIRST_WORN + 4) && !G_InventoryItem(unit, FIRST_WORN + 5) ? 5 : 4);
        default: return FIRST_WORN + (uint32_t)type - (type > EQUIPMENT_RING ? 0 : 1);
    }
}

bool G_ItemFitsPlace(edict_t const *unit, edict_t const *item, uint32_t slot) {
    if (!G_HoldsPlace(unit, slot)) return false;
    if (slot < FIRST_WORN || slot >= FIRST_BAG) return true;
    equipmentType_t const type = G_EquipmentType(G_ItemRow(item));
    return type == EQUIPMENT_RING ? slot == FIRST_WORN + 4 || slot == FIRST_WORN + 5 : slot == G_WornPlace(unit, type);
}

bool G_IsWorn(edict_t const *item) {
    item_t const *rec = G_ItemState(item);
    return rec && rec->carrier && rec->inventory_slot >= FIRST_WORN && rec->inventory_slot < FIRST_BAG;
}

bool G_IsBagged(edict_t const *item) {
    item_t const *rec = G_ItemState(item);
    return rec && rec->carrier && rec->inventory_slot >= FIRST_BAG;
}

static void G_PublishWorn(edict_t *unit, edict_t *item, bool on) {
    G_PublishEventWithSource(unit, on ? EVENT_PLAYER_UNIT_EQUIP_ITEM : EVENT_PLAYER_UNIT_UNEQUIP_ITEM, item);
    G_PublishEventWithSource(unit, on ? EVENT_UNIT_EQUIP_ITEM : EVENT_UNIT_UNEQUIP_ITEM, item);
}

/* The bag before the inventory: that has six places, one of them the backpack's. */
static int32_t G_FreePlaceOffBody(edict_t const *unit) {
    uint32_t const bag = G_BagSize(unit);
    FOR_LOOP(i, bag) if (!G_InventoryItem(unit, FIRST_BAG + i)) return (int32_t)(FIRST_BAG + i);
    return G_FindFreeInventorySlot(unit);
}

/* Takes the item from the ground or from the unit's own inventory or bag. What it wore there goes to where the item
 * was, or off the body as UnequipItem has it. */
bool G_EquipItem(edict_t *unit, edict_t *item) {
    item_t const *rec = G_ItemState(item);
    if (!rec || !G_CanWearItems(unit) || M_IsDead(unit)) return false;
    uint32_t const place = G_WornPlace(unit, G_EquipmentType(G_ItemRow(item)));
    if (place >= FIRST_BAG) return false;
    if (rec->carrier == unit) {
        if (rec->inventory_slot < 0 || G_IsWorn(item)) return G_IsWorn(item);
        edict_t *const before = G_InventoryItem(unit, place);
        if (!G_MoveItemInInventory(unit, item, place)) return false;
        if (before) G_PublishWorn(unit, before, false);
    } else {
        if (!G_CanPickupItem(unit, item)) return false;
        edict_t *const before = G_InventoryItem(unit, place);
        if (before && !G_UnequipItem(unit, before)) return false;
        if (!G_AddItemToSlotInternal(unit, item, place, false)) return false;
    }
    G_PublishWorn(unit, item, true);
    return true;
}

bool G_UnequipItem(edict_t *unit, edict_t *item) {
    item_t const *rec = G_ItemState(item);
    if (!rec || rec->carrier != unit || !G_IsWorn(item)) return false;
    int32_t const place = G_FreePlaceOffBody(unit);
    if (place >= 0 ? !G_MoveItemInInventory(unit, item, (uint32_t)place)
                   : !G_DropItemAtScripted(unit, (uint32_t)rec->inventory_slot, &unit->s.origin2)) return false;
    G_PublishWorn(unit, item, false);
    return true;
}
