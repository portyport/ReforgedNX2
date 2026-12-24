#include "s_skills.h"

/* Charge Gold and Lumber (AAns): retail RTTI CAbilityNeutralSpell derives from
 * CAbilityButton (AAbt), not CAbilitySpell (AAsp). It exposes a command-card
 * button, answers its DataE (Ans5) Base Order ID (default "neutralspell"),
 * charges DataA (Ndt1) gold and DataB (Ndt2) lumber from the owning player
 * (or clicking player when DataF/Ans6 is 0), ignores mana/cooldown, and fires
 * ISSUED_ORDER followed by SPELL_EFFECT (no CHANNEL/CAST/FINISH/ENDCAST), with
 * resource deduction occurring after SPELL_EFFECT triggers run (measured 1.29.2, #2787). */
static cstring_t neutral_spell_order(edict_t *caster, uint32_t code) {
    cstring_t const base = G_AbilityLevel(code, S_SpellLevel(caster, code))->data[4].text; /* DataE / Ans5 */
    return base && *base ? base : "neutralspell";
}

static bool neutral_spell_execute(edict_t *clent, edict_t *caster, uint32_t code, cstring_t order_name) {
    uint32_t level, payer_num, order_id;
    int32_t gold_cost, lumber_cost;
    bool charge_owner;
    gameClient_t *payer;
    cstring_t order;

    if (!caster || !caster->inuse || M_IsDead(caster) || !code || !G_UnitAbilityLevel(caster, code))
        return false;
    if (!G_UnitAbilityResearchAvailable(caster, code)) {
        if (clent) G_ShowCommandErrorText(clent, "Requires training.");
        return false;
    }
    if (!G_IsUnitAbilityAvailable(caster, code)) {
        if (clent) G_ShowCommandErrorText(clent, "This ability is unavailable.");
        return false;
    }

    level = S_SpellLevel(caster, code);
    gold_cost = MAX(0, (int32_t)S_SpellData(code, level, 1));
    lumber_cost = MAX(0, (int32_t)S_SpellData(code, level, 2));
    charge_owner = S_SpellData(code, level, 6) != 0.0f;

    if (charge_owner) {
        payer_num = caster->s.player;
    } else if (clent && clent->client) {
        payer_num = clent->client->ps.number;
    } else {
        return false;
    }

    payer = G_GetPlayerClientByNumber(payer_num);
    if ((!payer || payer->ps.number != payer_num) && (gold_cost > 0 || lumber_cost > 0))
        return false;
    if (gold_cost > 0 && payer->ps.stats[PLAYERSTATE_RESOURCE_GOLD] < gold_cost) {
        if (clent) G_ShowCommandErrorKey(clent, "Nogold", NULL);
        return false;
    }
    if (lumber_cost > 0 && payer->ps.stats[PLAYERSTATE_RESOURCE_LUMBER] < lumber_cost) {
        if (clent) G_ShowCommandErrorKey(clent, "Nolumber", NULL);
        return false;
    }

    order = order_name && *order_name ? order_name : neutral_spell_order(caster, code);
    order_id = G_OrderId(order);
    G_PublishIssuedImmediateOrder(caster, order_id, caster->s.player, order);
    S_SpellPublishEffect(caster, code);
    G_RunEventsNow();

    if (payer && payer->ps.number == payer_num && (gold_cost > 0 || lumber_cost > 0)) {
        if (gold_cost > 0) G_AddResource(&payer->ps, PLAYERSTATE_RESOURCE_GOLD, -gold_cost);
        if (lumber_cost > 0) G_AddResource(&payer->ps, PLAYERSTATE_RESOURCE_LUMBER, -lumber_cost);
        G_RefreshResourceBar(G_GetPlayerEntityByNumber(payer_num));
    }
    return true;
}

BZ_ABILITY_PROC(CAbilityNeutralSpell) {
    uint32_t const code = call && call->item ? call->item->code : 0;
    switch (msg) {
    case A_BASE_ORDER:
        return code ? (intptr_t)neutral_spell_order(ent, code) : 0;
    case A_COMMAND: {
        edict_t *clent = call ? call->entity : NULL;
        edict_t *caster = clent && clent->client ? G_GetMainSelectedUnit(clent->client) : ent;
        return neutral_spell_execute(clent, caster, code, NULL);
    }
    case A_ORDER:
        return neutral_spell_execute(NULL, ent, code, call ? call->order : NULL);
    default:
        return CAbilityPassive(ent, msg, call);
    }
}
