/* The autocast a unit starts with: as it is made, as it takes its other form and as the research of it comes.
 * See docs/games/warcraft-3/form-autocast.md. */
#include "s_skills.h"
#include "s_form_autocast.h"
#include "units/unit_form.h"

/* Abilities that start with autocast on for a computer player's unit whose UnitAbilities.slk `auto` cell is blank,
 * by AbilityData `code`. Human players start off (#1696, #1793). Retail 1.29.2 also starts Raise Dead (Arai/ACrd) off
 * for every computer/neutral unit with a blank `auto` cell (#1841, #2824); units like Heretic (nhhr) author auto=Arai.
 * Carrion Beetles, Essence of Blight and Spirit Touch are deliberately not here. */
static uint32_t const autocast_on_codes[] = {
    MAKEFOURCC('A', 'm', 'b', 't'), /* Replenish Mana and Life */
};

/* UnitAbilities.slk `auto` (object field `udaa`) names the base rawcode even where abilList carries an alias of it
 * with the same AbilityData `code`: Kobold Geomancer has `auto=Aslo` and carries ACsw. The ability the unit
 * actually has, so the alias's own cost, range and data are what the autocast uses; 0 for none. */
uint32_t S_UnitAutoAbility(edict_t *ent) {
    uint32_t const code = ent->data.UnitAbilities ? ent->data.UnitAbilities->defaultActiveAbility : 0;
    return !code || G_UnitAbilityLevel(ent, code) ? code : S_ResolveAbilityAlias(ent, G_AbilityCode(code)).alias;
}

void G_ApplyDefaultAutocast(edict_t *ent) { G_ApplyFormAutocast(ent, 0); }

/* The on order of a unit that keeps its current one, a morph's: the events alone. */
static void form_autocast_order(edict_t *ent, uint32_t id) {
    G_PublishEventWithValue(ent, EVENT_PLAYER_UNIT_ISSUED_ORDER, NULL, (int32_t)id);
    G_PublishEventWithValue(ent, EVENT_UNIT_ISSUED_ORDER, NULL, (int32_t)id);
}

/* A unit that took off issues its new form's autocast now, at the end of its altitude's change (spell_rise_think). */
void S_RiseAutocastOrder(edict_t *ent) {
    uint32_t const code = ent->unit_state ? ent->unit_state->autocast : 0;
    if (code && G_UnitAutocastIsOn(ent, code)) form_autocast_order(ent, G_OrderId(S_ToggleOrder(code, true)));
}

/* Whether ability `code` names `type` as its unit's normal form (DataA) and `other` as the one it turns back from. */
static bool form_returns(uint32_t code, uint32_t type, uint32_t other) {
    AbilityData_t const *ability = code ? G_AbilityData(code) : NULL;
    return ability && ability->id && ability->level[0].data[0].id == type && ability->level[0].unitID == other;
}

/* Whether the unit just turned from `previous_type` back into the normal form of one of its abilities. */
static bool form_is_normal(edict_t const *ent, uint32_t previous_type) {
    if (ent->data.UnitAbilities && ent->data.UnitAbilities->abilList) {
        PARSE_LIST(ent->data.UnitAbilities->abilList, token, parse_segment) {
            if (strlen(token) == 4 && form_returns(FS_SLKKey(token), ent->class_id, previous_type)) return true;
        }
    }
    FOR_LOOP(i, ARRAY_COUNT(ent->unit_state->overrides.added))
        if (form_returns(ent->unit_state->overrides.added[i], ent->class_id, previous_type)) return true;
    return false;
}

/* The autocast the unit's new form has on, 0 for none; `code` is that form's default. Fix (#3324): each form keeps its
 * own switch. 1.29.2's Druid landed with Faerie Fire as it had it at the takeoff, and its crow took off again with the
 * crow's (crow-landing-autocast.j). The other form starts with its default on, the normal one with it off, in a unit
 * that was made in the other: a landed crow's was off until its player switched it on. Ours switched the default on at
 * every turn. An autocast still waiting for its research counts as off, and stays so in the form the unit has left. */
static uint32_t form_autocast_take(edict_t *ent, uint32_t previous_type, uint32_t code) {
    unitState_t *state = ent->unit_state;
    uint32_t const left = state->autocast && G_UnitAbilityResearchAvailable(ent, state->autocast) ? state->autocast : 0;
    bool const known = state->form_type == ent->class_id;
    uint32_t const kept = state->form_autocast;
    state->form_type = previous_type, state->form_autocast = left;
    if (!code) return 0;
    if (known ? !kept : form_is_normal(ent, previous_type)) {
        G_SetUnitAutocast(ent, state->autocast, false);
        return 0;
    }
    return known ? kept : code;
}

void G_ApplyFormAutocast(edict_t *ent, uint32_t previous_type) {
    uint32_t code = S_UnitAutoAbility(ent);
    /* A unit has one autocast slot, so an `auto` the unit carries keeps it; otherwise the first
     * fallback ability the game switches on for computer players takes it. */
    playerType_t const player_type = level.mapinfo && ent->s.player < MAX_PLAYERS
        ? level.mapinfo->players[ent->s.player].playerType : kPlayerTypeNone;
    FOR_LOOP(i, code || player_type == kPlayerTypeHuman ? 0 : sizeof(autocast_on_codes) / sizeof(*autocast_on_codes)) {
        if ((code = S_ResolveAbilityAlias(ent, autocast_on_codes[i]).alias)) break;
    }
    if (previous_type && ent->unit_state) code = form_autocast_take(ent, previous_type, code);
    /* Fix (#3293): no order while the autocast waits for its research. 1.29.2's Shaman and Dryad made without theirs issued
     * none, nor did a Crypt Fiend made or risen from its burrow without Web (autocast-pending-order.j); ours did. */
    if (!code || !G_SetUnitAutocast(ent, code, true) || !G_UnitAutocastIsOn(ent, code)) return;
    /* Fix (#3323): a unit that takes off issues it later (S_RiseAutocastOrder); the Destroyer did as it turned. */
    if (previous_type && S_SpellIsRising(ent)) return;
    /* Fix (#938): the unit is made issuing its autocast's on order, which it does not carry out. 1.29.2's Shadow
     * Priests issued `creephealon`, a player's Priest `healon` and Sorceress `slowon` inside CreateUnit; the engine
     * issued nothing. A trigger registered later does not hear it (#937). */
    uint32_t const id = G_OrderId(S_ToggleOrder(code, true));
    /* Fix (#3293): a form that turns back keeps its order. 1.29.2's landing Druid and rising Crypt Fiend read
     * `unravenform` and `unburrow` at their autocast's order and to ENDCAST (spell-end-moments.j); ours ended it here. */
    if (previous_type && G_GetCurrentOrderId(ent) && S_SpellIsHeld(ent)) {
        form_autocast_order(ent, id);
        return;
    }
    G_PublishIssuedImmediateOrder(ent, id, ent->s.player, S_ToggleOrder(code, true));
    G_EndCurrentOrder(ent);
}

/* Switches on the unit's default autocast if it waited for `techid`, with its on order; true if it did. */
static bool research_autocast(edict_t *ent, uint32_t techid, int32_t old_level, int32_t new_level) {
    uint32_t const code = ent->unit_state && !M_IsDead(ent) && !(ent->aiflags & AI_ILLUSION) ? S_UnitAutoAbility(ent) : 0;
    uint32_t research = 0;
    int32_t need = 0;
    if (!code || !G_UnitAbilityResearchRequirement(ent, code, &research, &need) || research != techid) return false;
    if (old_level >= need || new_level < need) return false;
    if (!G_SetUnitAutocast(ent, code, true) || !G_UnitAutocastIsOn(ent, code)) return false;
    form_autocast_order(ent, G_OrderId(S_ToggleOrder(code, true)));
    ent->unit_state->autocast_scan = level.time + FRAMETIME;
    return true;
}

/* Fix (#3296): the research of a unit's default autocast switches it on, and the unit issues the on order. 1.29.2's
 * Crypt Fiend, Shaman, Dryad and Storm Crow did, inside the script's call (autocast-at-research.j), so the triggers run
 * here. Only the form the unit has hears of it: a Fiend in its burrow rose with Web off. Ours switched it on without
 * the order, and in the other form too. The idle scan starts anew: the crow cast half a second later (#2244). */
void S_ResearchAutocasts(uint32_t player, uint32_t techid, int32_t old_level, int32_t new_level) {
    bool any = false;
    FILTER_EDICTS(ent, ent->inuse && !(ent->svflags & SVF_OWNER_ONLY) && ent->s.player == player && ent->data.UnitBalance)
        any |= research_autocast(ent, techid, old_level, new_level);
    if (any) G_RunEventsNow();
}
