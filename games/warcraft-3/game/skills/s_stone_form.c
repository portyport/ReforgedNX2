#include "s_skills.h"
#include "hud/command_card_refresh.h"

cstring_t const stone_form_orders[] = { "stoneform", "unstoneform", NULL };

static bool stone_form_types(uint32_t code, uint32_t *base, uint32_t *stone) {
    AbilityData_t const *ability = G_AbilityData(code);
    if (!ability || !ability->id || !ability->level[0].data[0].id || !ability->level[0].unitID) return false;
    *base = ability->level[0].data[0].id;
    *stone = ability->level[0].unitID;
    return true;
}

static bool stone_form_order(edict_t *unit, cstring_t order, uint32_t code) {
    uint32_t base, stone, target;
    if (!unit || !order || !stone_form_types(code, &base, &stone)) return false;
    if (!strcmp(order, "unstoneform")) {
        if (unit->class_id != stone) return false;
        target = base;
    } else if (!strcmp(order, "stoneform")) {
        if (unit->class_id != base) return false;
        target = stone;
    } else return false;
    if (!G_TransformUnitType(unit, target)) return false;
    /* The 30 s cooldown (Cool1) belongs to leaving: 1.29.2's statues took `unstoneform` 3 s and 14 s after
     * `stoneform` (ai-spell-casting.md, #1671). The commit started it before this effect; entering clears it, and the
     * cast back starts it. The order back was refused until it ran out, and only the computer's Gargoyles cleared it. */
    if (target == stone) S_SpellEndCooldown(unit, code);
    /* Gargoyle Stone Form keeps the Gargoyle model and selects its authored
     * Alternate animation set for the statue presentation.  The alternate
     * unit type supplies gameplay stats; the model tag supplies the visible
     * stone form, matching Warcraft's Required Animation Names behavior. */
    G_AddUnitAnimationProperties(unit, "alternate", target == stone);
    unit->goalentity = NULL;
    unit->orders->resource_goal = NULL;
    move_reset_progress(unit);
    unit_stand(unit);
    return true;
}

static bool stone_form_can_transform(edict_t const *unit, uint32_t code) {
    uint32_t base, stone;
    return unit && stone_form_types(code, &base, &stone) &&
           (unit->class_id == base || unit->class_id == stone);
}

static bool stone_form_execute(edict_t *unit, uint32_t code) {
    uint32_t base, stone;
    if (!unit || !stone_form_types(code, &base, &stone)) return false;
    return stone_form_order(unit, unit->class_id == base ? "stoneform" : "unstoneform", code);
}

BZ_ABILITY_PROC(CAbilityStoneForm) {
    uint32_t code = call && call->item ? call->item->code : 0;
    switch (msg) {
    case A_COMMAND:
        return ent && call && call->entity && call->entity->client && S_FormCommand(call->entity, ent, code);
    case A_ORDER:
        /* Immediate orders use shared cast validation, preserving ownership and cooldown checks. */
        return false;
    /* Fix (#3313): a statue's button is Gargoyle Form (Unart, Untip); it showed the Stone Form the unit already has. */
    case A_TOGGLE_ON: {
        uint32_t base, stone;
        return ent && stone_form_types(code, &base, &stone) && ent->class_id == stone;
    }
    case A_VALIDATE:
        return stone_form_can_transform(ent, code);
    /* A landing (stoneform) keeps the Gargoyle until the morph's hold ends (S_SpellMorphMs, #1670); a takeoff
     * (unstoneform) has none and turns it now. */
    case A_EXECUTE:
        return call && call->item && (S_SpellMorphMs(ent, code) || stone_form_execute(ent, code));
    case A_MORPH_END:
        return call && call->item && stone_form_execute(ent, code);
    /* Fix (#3213): a statue a script creates is one from birth; only the cast set the tag, so it flapped its wings. */
    case A_UNIT_INIT:
        if (!code || ent->class_id != S_SpellUnitId(code, MAX(1u, S_SpellLevel(ent, code)))) return false;
        G_AddUnitAnimationProperties(ent, "alternate", true);
        return true;
    /* Fix (#1672): the statue regains DataE (Life Regeneration Rate, 8) a second on any ground; 1.29.2's went 228, 268,
     * 308 at 5, 10, 15 s while both forms' regenHP is blight-only. The engine's statue regained nothing. */
    case A_LIFE_REGEN: {
        uint32_t const level = MAX(1u, S_SpellLevel(ent, code));
        if (!code || ent->class_id != S_SpellUnitId(code, level)) return 0;
        return (intptr_t)(MAX(0.0f, S_SpellData(code, level, 5)) * 1000.0f + 0.5f);
    }
    default:
        return CAbilitySimpleSpell(ent, msg, call);
    }
}
