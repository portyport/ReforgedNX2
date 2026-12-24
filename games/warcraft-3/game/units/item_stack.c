/* Items that share one place (3.x, ItemData's stackMax).
 *
 * An item with charges that a unit gets fills its items of that type first, up to stackMax charges each, and takes a
 * place of its own only for what is left. The campaign's keys, meat and potions do; no melee item has a stackMax.
 * TODO: the order of the events and which stack is filled first are not measured in the game. */
#include "item_stack.h"
#include "equipment.h"

static uint32_t stack_room(edict_t const *held, uint32_t class_id, ItemData_t const *data) {
    uint32_t const limit = data && data->stackMax > 0 ? (uint32_t)data->stackMax : 0;
    uint32_t const charges = held && held->class_id == class_id && !G_IsWorn(held) ? G_ItemCharges(held) : 0;
    return charges && charges < limit ? limit - charges : 0;
}

edict_t *G_ItemStackFor(edict_t const *unit, edict_t const *item) {
    if (!unit || !unit->inventory || !G_ItemCharges(item)) return NULL;
    FOR_LOOP(i, ITEM_PLACES) {
        edict_t *const held = G_InventoryItem(unit, i);
        if (held != item && stack_room(held, item->class_id, G_ItemRow(item))) return held;
    }
    return NULL;
}

bool G_ItemTypeStacks(edict_t const *unit, uint32_t class_id, ItemData_t const *data) {
    uint32_t room = 0;
    if (!unit || !unit->inventory || !data || data->uses <= 0) return false;
    FOR_LOOP(i, ITEM_PLACES) room += stack_room(G_InventoryItem(unit, i), class_id, data);
    return room >= (uint32_t)data->uses;
}

static void publish_stacked(edict_t *unit, edict_t *item, edict_t *target, uint32_t before) {
    static EVENTTYPE const types[] = { EVENT_PLAYER_UNIT_STACK_ITEM, EVENT_UNIT_STACK_ITEM };
    FOR_LOOP(i, 2) {
        gameEvent_t *const event = G_PublishEventWithValue(unit, types[i], item, (int32_t)before);
        if (event) event->sold_unit = target, event->sold_unit_spawn_time = target->spawn_time;
    }
}

edict_t *G_StackItem(edict_t *unit, edict_t *item) {
    for (edict_t *target; (target = G_ItemStackFor(unit, item));) {
        uint32_t const before = G_ItemCharges(target), charges = G_ItemCharges(item);
        uint32_t const moved = MIN(stack_room(target, item->class_id, G_ItemRow(item)), charges);
        G_SetItemCharges(target, before + moved);
        G_SetItemCharges(item, charges - moved);
        publish_stacked(unit, item, target, before);
        if (moved < charges) continue;
        G_AbsorbItem(item);
        return target;
    }
    return NULL;
}

void G_PublishAbsorbed(edict_t *unit, edict_t *item, edict_t *absorbing) {
    static EVENTTYPE const types[] = { EVENT_PLAYER_UNIT_PICKUP_ITEM, EVENT_UNIT_PICKUP_ITEM };
    FOR_LOOP(i, 2) {
        gameEvent_t *const event = G_PublishEventWithSource(unit, types[i], item);
        if (event) event->sold_unit = absorbing, event->sold_unit_spawn_time = absorbing->spawn_time;
    }
}
