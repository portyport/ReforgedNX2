/* The equipment, bag and talent natives of 3.0 (units/equipment.c, units/talents.c). common.j declares most of them twice,
 * with and without the prefix Blz; the two do the same. */

static edict_t *JassWornItem(jass_t *j) {
    edict_t *unit = jass_checkhandle(j, 1, "unit");
    uint32_t const *slot = jass_checkhandle(j, 2, "loadoutslot");
    return unit && slot && *slot < WORN_SLOTS ? G_InventoryItem(unit, FIRST_WORN + *slot) : NULL;
}
static uint32_t JassPushItem(jass_t *j, edict_t *item) {
    return item ? jass_pushlighthandle(j, item, "item") : jass_pushnullhandle(j, "item");
}
static uint32_t JassEventItem(jass_t *j, uint32_t unit_event) {
    uint32_t const event = (uint32_t)jass_getcontext(j)->eventType;
    return event == unit_event || event == unit_event + 1 ? GetManipulatedItem(j) : jass_pushnullhandle(j, "item");
}
uint32_t BlzGetEquippedItem(jass_t *j) { return JassEventItem(j, EVENT_UNIT_EQUIP_ITEM); }
uint32_t BlzGetUnequippedItem(jass_t *j) { return JassEventItem(j, EVENT_UNIT_UNEQUIP_ITEM); }

uint32_t BlzIsItemEquipped(jass_t *j) { return jass_pushboolean(j, G_IsWorn(jass_checkhandle(j, 1, "item"))); }
uint32_t BlzIsItemInBag(jass_t *j) { return jass_pushboolean(j, G_IsBagged(jass_checkhandle(j, 1, "item"))); }
uint32_t BlzGetItemEquipmentType(jass_t *j) {
    edict_t const *item = jass_checkhandle(j, 1, "item");
    return JassPushEnumHandle(j, "equipmentType", (int32_t)G_EquipmentType(G_ItemRow(item)));
}
uint32_t BlzGetItemTag(jass_t *j) {
    edict_t const *item = jass_checkhandle(j, 1, "item");
    return JassPushEnumHandle(j, "itemTag", (int32_t)G_ItemTag(G_ItemRow(item)));
}

uint32_t BlzUnitEquipItem(jass_t *j) {
    edict_t *unit = jass_checkhandle(j, 1, "unit"), *item = jass_checkhandle(j, 2, "item");
    return api_item_done(j, unit && G_EquipItem(unit, item));
}
uint32_t BlzUnitUnequipItem(jass_t *j) {
    edict_t *unit = jass_checkhandle(j, 1, "unit");
    if (unit && G_UnequipItem(unit, jass_checkhandle(j, 2, "item"))) G_RunEventsNow();
    return 0;
}
uint32_t BlzUnitUnequipItemFromSlot(jass_t *j) {
    edict_t *unit = jass_checkhandle(j, 1, "unit"), *item = JassWornItem(j);
    if (!item || !G_UnequipItem(unit, item)) return jass_pushnullhandle(j, "item");
    G_RunEventsNow();
    return JassPushItem(j, item->inuse ? item : NULL);
}

static bool JassUnitCarries(jass_t *j) {
    item_t const *rec = G_ItemState(jass_checkhandle(j, 2, "item"));
    return rec && rec->carrier && rec->carrier == jass_checkhandle(j, 1, "unit");
}
uint32_t BlzUnitHasItemBagged(jass_t *j) {
    return jass_pushboolean(j, JassUnitCarries(j) && G_IsBagged(jass_checkhandle(j, 2, "item")));
}
uint32_t BlzUnitHasItemEquipped(jass_t *j) {
    return jass_pushboolean(j, JassUnitCarries(j) && G_IsWorn(jass_checkhandle(j, 2, "item")));
}
uint32_t BlzUnitExtendedInventorySize(jass_t *j) {
    return jass_pushinteger(j, (int32_t)G_BagSize(jass_checkhandle(j, 1, "unit")));
}
uint32_t BlzUnitItemInBagSlot(jass_t *j) {
    edict_t *unit = jass_checkhandle(j, 1, "unit");
    int32_t const slot = jass_checkinteger(j, 2);
    return JassPushItem(j, unit && slot >= 0 && slot < BAG_SLOTS ? G_InventoryItem(unit, FIRST_BAG + (uint32_t)slot) : NULL);
}
uint32_t BlzUnitItemInEquipmentSlot(jass_t *j) { return JassPushItem(j, JassWornItem(j)); }
uint32_t BlzUnitHasLoadoutSlotEmpty(jass_t *j) { return jass_pushboolean(j, !JassWornItem(j)); }
uint32_t BlzUnitHasAnyItemEquipped(jass_t *j) {
    edict_t *unit = jass_checkhandle(j, 1, "unit");
    FOR_LOOP(i, unit ? WORN_SLOTS : 0) if (G_InventoryItem(unit, FIRST_WORN + i)) return jass_pushboolean(j, true);
    return jass_pushboolean(j, false);
}
uint32_t BlzUnitHasItemEquipmentOfType(jass_t *j) {
    edict_t *unit = jass_checkhandle(j, 1, "unit");
    uint32_t const *type = jass_checkhandle(j, 2, "equipmentType");
    FOR_LOOP(i, unit && type ? WORN_SLOTS : 0) {
        edict_t const *item = G_InventoryItem(unit, FIRST_WORN + i);
        if (item && (*type == EQUIPMENT_ANY || (uint32_t)G_EquipmentType(G_ItemRow(item)) == *type))
            return jass_pushboolean(j, true);
    }
    return jass_pushboolean(j, false);
}
uint32_t BlzUnitCanEquipItemOfEquipmentType(jass_t *j) {
    uint32_t const *type = jass_checkhandle(j, 2, "equipmentType");
    return jass_pushboolean(j, type && *type != EQUIPMENT_NONE && G_CanWearItems(jass_checkhandle(j, 1, "unit")));
}
uint32_t BlzResetUnitTalents(jass_t *j) {
    G_ResetTalents(jass_checkhandle(j, 1, "unit"));
    return 0;
}

static uint32_t JassFilteredItem(jass_t *j, bool any_morph, bool any_random) {
    uint32_t const *type = jass_checkhandle(j, 1, "itemtype"), *worn = jass_checkhandle(j, 3, "equipmentType");
    uint32_t const *tag = jass_checkhandle(j, 4, "itemTag");
    randomItem_t const want = {
        .level = jass_checkinteger(j, 2), .type = type ? *type : ITEM_TYPE_ANY, .filtered = true, .any_morph = any_morph,
        .any_random = any_random, .worn = worn ? *worn : EQUIPMENT_ANY, .tag = tag ? *tag : ITEM_TAG_ANY,
    };
    return jass_pushinteger(j, (int32_t)JassChooseRandomItem(&want));
}
uint32_t ChooseRandomItemExWithFilter(jass_t *j) { return JassFilteredItem(j, true, false); }
uint32_t ChooseRandomItemExWithFilterAndIncludes(jass_t *j) {
    return JassFilteredItem(j, jass_checkboolean(j, 5), jass_checkboolean(j, 6));
}
