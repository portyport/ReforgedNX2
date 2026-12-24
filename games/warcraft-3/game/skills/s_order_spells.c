#include "s_skills.h"
#include "hud/command_card_refresh.h"
#include "units/script_order.h"

/* Which of a unit's abilities answer an order, and the order offered to one after the other (#3128).
 *
 * The order went to the first ability found and was refused when that one could not take it: a Banshee with a map's
 * second Anti-magic Shell cast neither at an enemy. 1.29.2 asks the ability the unit got last first and goes on to the
 * next older one (tools/parity/probes/shared-orders.j, shared-orders-list.j; docs/games/warcraft-3/shared-orders.md). */

/* What is asked of each ability: the order by name, or by `id` for one the order table does not name; `toggle` asks for
 * a toggle or an autocast whose on or off order it is. */
typedef struct {
    cstring_t order;
    uint32_t id;
    bool toggle;
} orderAsk_t;

/* One ability of the unit: whether it has the spell and the spell answers the order, compared by id as retail resolves
 * the string. A spell answers S_AbilityOrder's; for `toggle` a toggle or an autocast spell its on and its off order
 * (S_ToggleOrder): a toggle's own procedure answers them (A_ORDER) since a cast would flip one already on, an autocast's
 * switch them as its right-click does. Before issue #709 only a toggle answered. */
static bool order_ability_answers(edict_t *ent, orderAsk_t const *ask, uint32_t code) {
    abilityitem_t const item = S_AbilityItem(code);
    uint32_t const id = ask->order ? G_OrderId(ask->order) : ask->id;
    uint32_t const flags = item.ability ? item.ability->flags : 0;
    bool const neutral_spell = item.ability && item.ability->proc == CAbilityNeutralSpell && ask->order;
    cstring_t own;
    /* Fix (#3096): an autocast that is no spell, Repair, Renew and Restoration, answers its own on and off orders.
     * 1.29.2's Wisp takes "renewon" and its Acolyte "restorationon"; ours took "repairon" from both instead. */
    if (!id || (!(flags & AB_SPELL) && !(ask->toggle ? flags & AB_AUTOCAST : neutral_spell)) ||
        (ask->toggle ? !(flags & (AB_TOGGLE | AB_AUTOCAST)) : (flags & AB_TOGGLE)) ||
        !G_UnitAbilityLevel(ent, code)) return false;
    if (!ask->order) return S_AbilityOrderId(ent, code) == id;
    own = S_AbilityOrder(ent, code);
    /* Get Corpse's only named order is its own, so it is no switch: 1.29.2 refuses "loadcorpse" without a target. */
    if (ask->toggle && (!(flags & AB_SPELL) || item.ability->proc == CAbilityCorpseLoad) && own && G_OrderId(own) == id)
        return false;
    if (ask->toggle) return S_ToggleOrderState(code, ask->order) >= 0;
    if (own && G_OrderId(own) == id) return true;
    if (S_AutocastSwitchOrder(code, ask->order)) return false;
    /* Fix (#1689): the orders its registry row names answer too. Storm Crow Form's "unravenform" found Medivh's Crow
     * Form row first (FindAbilityByOrder), which a Druid of the Talon lacks, and its profile Order is "ravenform". */
    for (cstring_t const *named = item.ability->orders; named && *named; named++)
        if (G_OrderId(*named) == id) return true;
    return false;
}

static void order_spell_add(orderSpells_t *out, uint32_t code) {
    FOR_LOOP(i, out->count) if (out->codes[i] == code) return;
    if (out->count < ORDER_SPELLS_MAX) out->codes[out->count++] = code;
    else fprintf(stderr, "Order spells: '%.4s' is past the %d a unit may have on one order\n", (cstring_t)&code, ORDER_SPELLS_MAX);
}

static void order_spell_try(edict_t *ent, orderAsk_t const *ask, uint32_t listed, orderSpells_t *out) {
    uint32_t const code = listed ? S_EngineeringResolve(ent, listed) : 0;
    if (code && order_ability_answers(ent, ask, code)) order_spell_add(out, code);
}

/* The abilities that answer, in the order 1.29.2 asks them: what a script added, the last one first, what a Hero
 * learned, and the type's own list from its end. HACK: a Hero's skill learned after the script's addition comes behind
 * it here; nothing records which came first. */
static void order_spells_collect(edict_t *ent, orderAsk_t const *ask, orderSpells_t *out) {
    out->count = 0;
    if (!ent || (!ask->order && !ask->id)) return;
    for (uint32_t i = ent->unit_state ? ARRAY_COUNT(ent->unit_state->overrides.added) : 0; i-- > 0;)
        order_spell_try(ent, ask, ent->unit_state->overrides.added[i], out);
    for (uint32_t i = ent->unit_state ? MAX_HERO_ABILITIES : 0; i-- > 0;)
        if (ent->unit_state->ranks[i].level && !S_SpellBookHoldsRank(ent, ent->unit_state->ranks[i].code))
            order_spell_try(ent, ask, ent->unit_state->ranks[i].code, out);
    if (!ent->data.UnitAbilities || !ent->data.UnitAbilities->abilList) return;
    uint32_t const own = out->count;
    PARSE_LIST(ent->data.UnitAbilities->abilList, token, parse_segment) {
        uint32_t listed = 0;
        if (strlen(token) != 4 || !G_ActorHasSkill(ent, token)) continue;
        memcpy(&listed, token, 4);
        order_spell_try(ent, ask, listed, out);
    }
    for (uint32_t i = own, k = out->count; i + 1 < k; i++) {
        uint32_t const last = out->codes[--k];
        out->codes[k] = out->codes[i], out->codes[i] = last;
    }
}

/* The order table names only some stock abilities' orders; the others answer the order S_AbilityOrder gives them,
 * or for `toggle` the on and off orders S_ToggleOrder gives them. The first that answers, 0 when none does. */
uint32_t S_UnitAbilityForOrder(edict_t *ent, cstring_t order, bool toggle) {
    orderSpells_t all;
    order_spells_collect(ent, &MAKE(orderAsk_t, .order = order, .toggle = toggle), &all);
    return all.count ? all.codes[0] : 0;
}

void S_UnitSpellsForOrderId(edict_t *ent, uint32_t id, orderSpells_t *out) {
    order_spells_collect(ent, &MAKE(orderAsk_t, .id = id), out);
}

uint32_t S_UnitAbilityForOrderId(edict_t *ent, uint32_t id) {
    orderSpells_t all;
    S_UnitSpellsForOrderId(ent, id, &all);
    return all.count ? all.codes[0] : 0;
}

/* The spell the unit's current order names, from the order to the end of its cast or channel; 0 for any other order.
 * Fix (#3277): by the name too, for a spell with a second order. Get Corpse's button issues "loadcorpseinstant", which
 * only the spell's registry row names, so the wagon's walk to the corpse lit Move. */
uint32_t S_UnitOrderedSpell(edict_t *ent) {
    uint32_t const id = G_GetCurrentOrderId(ent), code = id ? S_UnitAbilityForOrderId(ent, id) : 0;
    cstring_t const name = id && !code ? G_OrderId2String(id) : NULL;
    return name ? S_UnitAbilityForOrder(ent, name, false) : code;
}

/* Every spell of the unit on `order`, with `code`, the one the order table names for it (G_UnitSpellForOrder), last
 * when it does not answer by itself. */
void S_UnitSpellsForOrder(edict_t *ent, cstring_t order, uint32_t code, orderSpells_t *out) {
    order_spells_collect(ent, &MAKE(orderAsk_t, .order = order), out);
    if (code) order_spell_add(out, code);
}

/* A target or point order goes to one spell after the other until one takes it. In 1.29.2 a spell on cooldown, one it
 * cannot pay, one whose targets leave this one out, one not researched and one SetPlayerAbilityAvailable took away all
 * pass it on. One that issued the order and then failed was cut by a trigger: the order is spent. */
bool S_IssueOrderSpells(spellOrder_t const *o) {
    uint32_t const mark = level.events.write;
    orderSpells_t all;
    S_UnitSpellsForOrder(o->caster, o->order, o->code, &all);
    FOR_LOOP(i, all.count) {
        spellOrder_t one = *o;
        one.code = all.codes[i];
        if (S_IssueSpellOrder(&one)) return true;
        if (level.events.write != mark) return false;
    }
    return false;
}

/* The button of a form: every selected unit of the subgroup gets the order that turns it to its other form. Fix (#3293):
 * the click of Burrow, Submerge and Stone Form cast without an order, so its spell events read none. True when a unit
 * took it. Fix (#3313): with none, the player reads why the lead cannot cast ("Not enough mana."); the order alone
 * says nothing. */
bool S_FormCommand(edict_t *clent, edict_t *lead, uint32_t code) {
    uint32_t const type = lead->class_id; /* read first: the lead may turn before the others */
    cstring_t const order = S_ToggleOrder(code, type != S_SpellUnitId(code, MAX(1u, S_SpellLevel(lead, code))));
    bool any = false;
    FOR_CONTROLLABLE_SELECTED_UNITS(clent->client, unit)
        if (unit->class_id == type && G_UnitAbilityLevel(unit, code)) any |= unit_issueimmediateorder(unit, order);
    if (any) G_RefreshCommandCardPreservingMode(clent);
    else S_SpellReportRefusal(clent, lead, code);
    return any;
}

/* The orders 1.29.2 takes again while the cast they began lasts, its backswing too: the native answers true, nothing is
 * raised and the first cast goes on (corpse-orders.j, burrow-spell-events.j). Other spells are S_SpellOrderedAgain's:
 * those without a target answer false (Thunder Clap, recast-orders.j). */
bool S_OrderCastGoesOn(edict_t *unit, uint32_t order) {
    static struct { cstring_t order; abilityProc_t proc; } const casts[] = {
        { "unloadallcorpses", CAbilityCorpseDrop },
        { "battlestations", CAbilityBattlestations },
        { "standdown", CAbilityStandDown },
    };
    FOR_LOOP(i, sizeof(casts) / sizeof(casts[0])) {
        if (order != G_OrderId(casts[i].order)) continue;
        FILTER_EDICTS(cast, cast->inuse && cast->owner == unit && cast->think == S_SpellTargetApproachThink) {
            ability_t const *spell = S_SpellAbilityForCode(cast->class_id);
            if (spell && spell->proc == casts[i].proc) return true;
        }
    }
    return false;
}
