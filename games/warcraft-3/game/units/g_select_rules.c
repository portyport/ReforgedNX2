/* Retail 1.29.2's click and box selection rules: which of the units a click or a drag box hit end up selected.
 * The client sends what it hit; the game decides. Read from the 1.29.2 exe (CSelectMode/CDragSelectMode); the rules
 * and their addresses are in docs/games/warcraft-3/selection-and-control.md. */
#include "g_local.h"

static void G_SelectRuleAdd(edict_t **out, uint32_t *count, edict_t *ent) {
    FOR_LOOP(i, *count) if (out[i] == ent) return;
    if (*count < G_SelectionLimit()) out[(*count)++] = ent;
}

/* Shift keeps the current selection only while its main unit is one the player controls and of the same kind
 * (structure or not) as what is added; 0x5fff10 and 0x5fa130 replace the selection otherwise, so an inspected enemy
 * never becomes the base of a group and units and buildings never mix. */
static uint32_t G_SelectRuleBase(gameClient_t *client, bool structure, edict_t **out) {
    edict_t *main = G_GetMainSelectedUnit(client);
    uint32_t count = 0;

    if (!main || !G_UnitCanControl(client, main) || G_UnitIsStructure(main) != structure) return 0;
    FOR_SELECTED_UNITS(client, ent) G_SelectRuleAdd(out, &count, ent);
    return count;
}

/* Fills out (G_SelectionLimit() entries at most) with the membership a click or box leaves. cand holds the
 * selectable units the client hit, n > 0 of them; flags are selectFlags_t. One candidate is a click (0x5fff10): it
 * selects any unit for inspection, and with Shift takes a selected unit out or adds a controllable one. An additive
 * same-type expansion adds even when the anchor is the sole candidate. A group uses the box rule (0x5fa130):
 * it keeps the controllable units, the player's own before shared-control ones (the order of the
 * candidate builder 0x601410), structures only when it holds no controllable unit, and the first candidate alone when
 * it holds nothing the player controls, even with Shift. */
uint32_t G_SelectRules(gameClient_t *client, edict_t *const *cand, uint32_t n, uint32_t flags, edict_t **out) {
    bool const add = flags & SELECT_ADD;
    edict_t *first = NULL;
    bool units = false;
    uint32_t count = 0, type = 0;

    if (n == 1) {
        if (add && !(flags & SELECT_SAME_TYPE) && G_IsEntitySelected(client, cand[0])) {
            FOR_SELECTED_UNITS(client, ent) if (ent != cand[0]) G_SelectRuleAdd(out, &count, ent);
            return count;
        }
        if (add && G_UnitCanControl(client, cand[0])) count = G_SelectRuleBase(client, G_UnitIsStructure(cand[0]), out);
        G_SelectRuleAdd(out, &count, cand[0]);
        return count;
    }
    FOR_LOOP(i, n) {
        if (!G_UnitCanControl(client, cand[i])) continue;
        if (!first) first = cand[i];
        if (!G_UnitIsStructure(cand[i])) units = true;
    }
    if (!first) {
        out[0] = cand[0];
        return 1;
    }
    if (add) count = G_SelectRuleBase(client, !units, out);
    /* A box of structures alone keeps one type (unit +0x34 in 0x5fa130): that of the main unit when Shift keeps the
     * selection, else the first candidate's. Only the box commit asks for this (0x5fa130's seventh argument is 0);
     * a control-group recall keeps a mixed set and sends no "box". Before, a box kept every structure. */
    if (!units && (flags & SELECT_BOX)) type = (count ? G_GetMainSelectedUnit(client) : first)->class_id;
    FOR_LOOP(pass, 2) FOR_LOOP(i, n) {
        edict_t *ent = cand[i];
        if (G_UnitCanControl(client, ent) && G_UnitIsStructure(ent) != units && (!type || ent->class_id == type) &&
            (ent->s.player == client->ps.number) == (pass == 0))
            G_SelectRuleAdd(out, &count, ent);
    }
    return count;
}
