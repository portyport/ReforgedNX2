/*
 * g_item_order.c — a unit's order to use an item it carries, given without a click: by a script (common.j's
 * UnitUseItem, UnitUseItemPoint and UnitUseItemTarget) or by a computer player's hero.
 *
 * The use runs the click path of the item's slot (G_UseItemWithController), so the item's ability decides its target
 * type, range, cooldown group, charges and legality, and a target out of range is walked to. That path takes the
 * caster from the selection of the owner's command client and arms a target prompt on that client. The order selects
 * the unit alone for the call, answers the prompt with its own target, and puts back the selection, the focus and the
 * target mode the client had. docs/games/warcraft-3/script-item-use.md.
 */
#include "g_local.h"
#include "hud/command_card_refresh.h"
#include "skills/s_skills.h"
#include "script_order.h"
#include "bare_order.h"
#include "jass/jass.h"
#include "script/event_filters.h"

/* A use without a target that is under way, on the stack of G_UseItemNow. A listener can use another item, but cannot
 * spend the one it is currently inspecting. */
typedef struct drink_s {
    edict_t *unit, *item;
    uint32_t unit_serial, item_serial, slot;
    uint32_t code; /* the ability its spell events name */
    struct drink_s *outer;
} drink_t;
static drink_t *drinking;

static bool drink_unit_lives(drink_t const *drink) {
    edict_t *unit = drink->unit;
    return unit->inuse && unit->serial == drink->unit_serial && !G_IsDeferredFree(unit) && !M_IsDead(unit);
}

static bool drink_carried(drink_t const *drink) {
    edict_t *item = drink->item;
    return item->inuse && item->serial == drink->item_serial && !G_IsDeferredFree(item) &&
           G_InventoryItem(drink->unit, drink->slot) == item;
}

/* Dispatch only this order. A deferred RemoveUnit still owes its unit listener until the call unwinds (#2535). */
static void drink_event(edict_t *unit, edict_t *subject, EVENTTYPE type, uint32_t id) {
    if (!level.vm) return;
    uint32_t const serial = unit->serial, count = G_EventRegistryHighWater();
    gameEvent_t event = { .edict = unit, .type = type, .value = (int32_t)id };
    FOR_LOOP(i, count) {
        event_t *reg = level.events.handlers + i;
        if (!unit->inuse || unit->serial != serial) break;
        if (!reg->inuse || reg->type != type || reg->subject != subject) continue;
        if (reg->subject_spawn_tracked && reg->subject_spawn_time != subject->spawn_time) continue;
        if (G_EventFilterPasses(reg, &event)) jass_calltriggerevent_now(level.vm, reg->trigger, &event);
    }
}

/* The slot's order and its events. A replacement order or item ends the accepted use without spending it: false. */
static bool drink_order(drink_t const *drink, uint32_t id) {
    edict_t *unit = drink->unit;
    G_RecordNonpointOrder(unit, id, NULL);
    drink_event(unit, G_GetPlayerEntityByNumber(unit->s.player), EVENT_PLAYER_UNIT_ISSUED_ORDER, id);
    if (unit->inuse && unit->serial == drink->unit_serial) {
        if (G_IsDeferredFree(unit)) G_EndCurrentOrder(unit);
        drink_event(unit, unit, EVENT_UNIT_ISSUED_ORDER, id);
    }
    return drink_unit_lives(drink) && G_GetCurrentOrderId(unit) == id && drink_carried(drink);
}

/* The accepted use: the spell events around the effect, then the spent charge and the use events. A trigger that gives
 * the unit an order, or takes it or the item away, cuts it (S_WorkCastBegin): no FINISH, no use event, no charge. In
 * 1.29.2 the effect still came while the unit had any order at all, the slot's after RemoveItem or a new "move", and did
 * not after a "stop", a death or RemoveUnit. */
static void drink_run(drink_t const *drink, abilityCall_t *call) {
    edict_t *unit = drink->unit;
    /* A Blademaster who drank left his Wind Walk at once (item-use-interrupt.j), as with any cast. */
    S_UnitStatusAbilityEvent(unit, A_SPELL_COMMIT, &MAKE(abilityCall_t, .item = call->item));
    bool const whole = S_WorkCastBegin(unit, drink->code, S_SpellSelfTarget(unit, drink->code), NULL);
    if (!drink_unit_lives(drink) || !G_GetCurrentOrderId(unit)) return;
    if (!S_AbilityMessage(unit, A_ITEM_USE, call)) {
        if (S_WorkCastCut(unit)) G_RunEventsNow();
        return;
    }
    /* An item use has no cast sound: it plays its Effectsound here, as a pickup does (#756). */
    G_CastEffectSound(unit, drink->code, &MAKE(spellTarget_t, .type = SPELL_TARGET_NONE));
    /* A cut use that had its effect cools down too: the potion that healed under a new "move" was refused after it. */
    if (drink_carried(drink)) G_StartItemCooldown(unit, drink->item, drink->code, 1);
    if (!whole) return;
    S_ItemCastFinish(unit);
    if (unit->inuse && unit->serial == drink->unit_serial && drink_carried(drink)) G_SpendItemUse(unit, drink->item);
}

/* Uses the item in `slot`, whose ability takes no target and accepted the use (#3291). False: a trigger of the cast it
 * cuts took the unit or the item away. 1.29.2 casts it as an instant spell under the slot's order, inside the call
 * (item-spell-events.j): the order's event, CHANNEL, CAST and EFFECT before anything is applied, FINISH and ENDCAST after
 * it, the use events last. The order ends what the unit did, as any order does: a walking hero stopped on the spot and an
 * Archmage's Blizzard ended, and unlike after an instant spell the unit takes on an enemy beside it at once, also when it
 * had an order: it hit 0.6 s after the potion (item-use-interrupt.j). Ours applied the item first, raised no spell event,
 * gave the use events no order and let the unit walk on or go on channeling with no order at all. */
bool G_UseItemNow(edict_t *unit, uint32_t slot, abilityCall_t *call) {
    edict_t *item = G_InventoryItem(unit, slot);
    uint32_t const id = ORDER_ID_USESLOT1 + slot;
    drink_t drink = { unit, item, unit->serial, item->serial, slot, call->item->code, drinking };
    drinking = &drink;
    bool const taken = G_CutChannelForOrder(unit) && drink_carried(&drink);
    if (taken) {
        S_SpellCancelChannel(unit);
        if (drink_order(&drink, id)) drink_run(&drink, call);
    }
    drinking = drink.outer;
    if (taken && drink_unit_lives(&drink) && G_GetCurrentOrderId(unit) == id) {
        G_StandFromOrder(unit, false);
        if (unit->currentmove && unit->currentmove->think == ai_stand) G_UnitAcquire(unit);
    }
    return taken;
}

/* RemoveItem of an item in the middle of its use: 1.29.2 raises ENDCAST inside the native, the item still in its slot. */
void G_CutItemUse(edict_t const *item) {
    for (drink_t *d = drinking; d; d = d->outer) {
        if (d->item != item || d->item_serial != item->serial || !drink_unit_lives(d)) continue;
        workCast_t const *cast = G_GetWorkCast(d->unit);
        if (cast && cast->code == d->code) G_CutChannelForOrder(d->unit);
        return;
    }
}

/* The ability a click on the item's slot runs: the first of its abilList that is an item use or a command, as in
 * G_UseItemWithController. NULL for an item that is not usable or has nothing to use. */
static ability_t const *G_ItemUseAbility(edict_t const *item, uint32_t *code) {
    cstring_t const list = item && item->data.ItemData && item->data.ItemData->usable ? G_ItemAbilityList(item) : NULL;
    if (!list) return NULL;
    PARSE_LIST(list, name, parse_segment) {
        ability_t const *ability = FindAbilityForCommand(name);
        if (!ability || !((ability->flags & AB_ITEM) || S_AbilityHasCommand(ability))) continue;
        *code = FS_SLKKey(name);
        return ability;
    }
    return NULL;
}

uint32_t G_ItemUseCode(edict_t const *item) {
    uint32_t code = 0;
    return G_ItemUseAbility(item, &code) ? code : 0;
}

/* Does a carried item's ability go off with the click on its slot (a potion)? One that takes a unit or a point asks for
 * it, also where a rune uses the same ability at its pickup: 1.29.2's Wand of Negation (AIdi), and items that carry
 * Aspp, APwt or a map's copy of the Healing Salve (item-aims.j). Every AB_ITEM row went off at once here (#2995). */
bool G_ItemUseIsInstant(ability_t const *ability, uint32_t code) {
    return ability->flags & AB_ITEM && S_SpellTargetTypeForCode(ability, code) == SPELL_TARGET_NONE;
}

/* Does the order's aim fit what the ability takes? A cast takes its row's target type, and a unit-or-point cast
 * either; a potion takes nothing. */
static bool G_ItemUseFits(ability_t const *ability, uint32_t code, spellTargetType_t aim) {
    spellTargetType_t const type = S_SpellTargetTypeForCode(ability, code);
    return type == aim || (type == SPELL_TARGET_UNIT_OR_POINT && aim != SPELL_TARGET_NONE);
}

/* Does `unit` carry `item` in one of its slots? */
static bool G_ItemCarriedBy(edict_t *unit, edict_t *item) {
    item_t const *rec = G_ItemState(item);
    return rec && rec->carrier == unit && !rec->in_world && rec->inventory_slot >= 0 &&
           G_InventoryItem(unit, rec->inventory_slot) == item;
}

/* Runs the click and answers its prompt with `aim` while `unit` is the client's only selected unit. A prompt-less
 * use was taken when it spent the item, a charge, or started the item's cooldown group. */
static bool G_UseItemSelected(edict_t *clent, edict_t *unit, edict_t *item, spellTarget_t const *aim, uint32_t code) {
    gameClient_t *client = clent->client;
    int32_t const slot = G_ItemState(item)->inventory_slot;
    uint32_t const charges = G_ItemCharges(item), group = G_ItemCooldownCode(item, code);
    bool const ready = !group || S_SpellCooldownReady(unit, group);
    for (drink_t *d = drinking; d; d = d->outer)
        if (d->item == item && d->item_serial == item->serial) return false;
    if (G_UseItemWithController(unit, (uint32_t)slot, clent)) return true;
    if (!client->menu.on_entity_selected && !client->menu.on_location_selected)
        return G_InventoryItem(unit, slot) != item || G_ItemCharges(item) != charges ||
               (ready && group && !S_SpellCooldownReady(unit, group));
    bool const taken = aim->type == SPELL_TARGET_UNIT ? S_SpellEntityTarget(clent, aim->entity) :
        aim->type == SPELL_TARGET_POINT && client->menu.on_location_selected &&
        client->menu.on_location_selected(clent, &aim->point);
    /* An answered prompt may stay armed for a Shift chain; clear synthetic callbacks without
     * emitting svc_cursor or Get_Commands_f to the player's live HUD (#2789). */
    if (client->menu.on_entity_selected || client->menu.on_location_selected) {
        S_AbilityTargetModeExit(clent);
        memset(&client->menu, 0, sizeof(client->menu));
    }
    return taken;
}

/* True when `unit` took the order to use `item`, which it must carry in a slot, at `aim`: SPELL_TARGET_NONE, a
 * unit (entity) or a point. False for an item it does not carry, an item with nothing to use, an aim the item's
 * ability does not take, or a use the ability refuses (cooldown, an illegal target, the unit cannot act). */
bool G_OrderUseItem(edict_t *unit, edict_t *item, spellTarget_t const *aim) {
    edict_t *clent = unit && unit->s.player < MAX_PLAYERS ? G_GetPlayerEntityByNumber(unit->s.player) : NULL;
    gameClient_t *client = clent ? clent->client : NULL;
    edict_t *old[WC3_SELECTION_MAX], *main;
    ability_t const *ability;
    uint32_t code = 0, count;
    menu_t menu;
    bool taken = false;
    if (!client || !aim || !G_ItemCarriedBy(unit, item) || (aim->type == SPELL_TARGET_UNIT && !aim->entity) ||
        !(ability = G_ItemUseAbility(item, &code)) || !G_ItemUseFits(ability, code, aim->type)) return false;
    /* An item spell 1.29.2 lets no script order (AB_NO_SCRIPT_ORDER): UnitUseItem of a Rod of Necromancy returned
     * false beside a corpse, where the click raises (#710); this path used it as the click does. */
    if (ability->flags & AB_NO_SCRIPT_ORDER) return false;
    main = G_GetMainSelectedUnit(client);
    count = G_GetOrderedSelectedUnits(client, old, WC3_SELECTION_MAX);
    menu = client->menu;
    memset(&client->menu, 0, sizeof(client->menu));
    FOR_LOOP(i, count) G_DeselectEntity(client, old[i]);
    G_SelectEntity(client, unit);
    /* TODO: a unit no player can select (Locust, hidden) cannot be the caster of this path; such a use is refused. */
    /* Suppress HUD/cursor packets while borrowing the owner's command client so scripted item
     * use never wipes an open Build/Hero Skills submenu or placement ghost (#2789). */
    clientMenuUISuppress_t suppress;
    G_PushClientMenuUISuppress(&suppress, clent);
    if (G_GetMainSelectedUnit(client) == unit) taken = G_UseItemSelected(clent, unit, item, aim, code);
    G_PopClientMenuUISuppress(&suppress);
    G_DeselectEntity(client, unit);
    FOR_LOOP(i, count) G_SelectEntity(client, old[i]);
    if (main) G_FocusSelectedUnit(client, main);
    client->menu = menu;
    G_InvalidateCommands(client);
    return taken;
}

/* The issued-order events of an item's use: its inventory slot's order, useslot1..6, at the use's target (#1552).
 * 1.29.2 issued them for a script's UnitUseItemPoint (point), UnitUseItemTarget (target) and UnitUseItem of a potion
 * (immediate), 852010 for a Flare Gun in slot 3 (tools/parity/probes/item-use-order.j), and the order was the unit's
 * current order until the use's effect. An item's click and a script's use share the click path, which issued none. */
void G_PublishItemSlotOrder(edict_t *unit, int32_t slot, spellTarget_t const *st) {
    uint32_t const id = ORDER_ID_USESLOT1 + (uint32_t)slot;
    if (st->type == SPELL_TARGET_UNIT) G_PublishIssuedTargetOrder(unit, id, st->entity, unit->s.player, NULL);
    else if (st->type == SPELL_TARGET_POINT) G_PublishIssuedPointOrder(unit, id, &st->point, unit->s.player, NULL);
    else G_PublishIssuedImmediateOrder(unit, id, unit->s.player, NULL);
}

/* What common.j's UnitUseItem answers (#1525, tools/parity/probes/unit-use-item-salve.j): whether the use was taken for
 * an item whose ability takes nothing, and true without using it for one that takes a unit or a point (a Healing
 * Salve, a Wand of Lightning Shield, a Flare Gun), as 1.29.2 does. It answered false for those. An item the unit does
 * not carry, one with nothing to use and one no script may order (AB_NO_SCRIPT_ORDER, #710) stay false. */
bool G_ScriptUseItem(edict_t *unit, edict_t *item) {
    ability_t const *ability;
    uint32_t code = 0;
    if (G_ItemCarriedBy(unit, item) && (ability = G_ItemUseAbility(item, &code)) &&
        !(ability->flags & AB_NO_SCRIPT_ORDER) && !G_ItemUseFits(ability, code, SPELL_TARGET_NONE))
        return true;
    return G_OrderUseItem(unit, item, &MAKE(spellTarget_t, .type = SPELL_TARGET_NONE));
}
