#include "s_skills.h"
#include "hud/command_card_refresh.h"

cstring_t const crypt_fiend_burrow_orders[] = { "burrow", "unburrow", NULL };

#define FIEND_NORMAL MAKEFOURCC('u','c','r','y')
#define FIEND_BURROWED MAKEFOURCC('u','c','r','m')
#define FIEND_BURROW_ABILITY MAKEFOURCC('A','b','u','r')

/* The end of a morph clip stands the fiend in the form it is becoming: buried (Alternate) after Burrow, risen after
 * Unburrow. The clips (1.0 s) end before the type changes (1.45 s, #1670), so the unit's type cannot tell. */
static void crypt_fiend_burrow_morph_end(edict_t *unit) {
    G_AddUnitAnimationProperties(unit, "alternate", true);
    unit_stand(unit);
}

static void crypt_fiend_unburrow_morph_end(edict_t *unit) {
    G_AddUnitAnimationProperties(unit, "alternate", false);
    unit_stand(unit);
}

static umove_t crypt_fiend_burrow_morph = {
    "morph", NULL, crypt_fiend_burrow_morph_end, CAbilityCryptFiendBurrow
};

static umove_t crypt_fiend_unburrow_morph = {
    "morph alternate", NULL, crypt_fiend_unburrow_morph_end, CAbilityCryptFiendBurrow
};

static void crypt_fiend_burrow_play_morph(edict_t *unit, bool burrowed) {
    animation_t const *morph;
    /* Both stock forms use CryptFiend.mdx. The destination's Alternate tag
     * selects the buried idle, while the transition itself is untagged. */
    if (burrowed) G_AddUnitAnimationProperties(unit, "alternate", false);
    unit_setmove(unit, burrowed ? &crypt_fiend_burrow_morph : &crypt_fiend_unburrow_morph);
    morph = unit->animation;
    G_AddUnitAnimationProperties(unit, "alternate", true);
    if (morph) {
        /* Keep the untagged Morph clip selected while the burrow tag is active. */
        unit->animation = morph;
        unit->s.frame = morph->interval[0];
    } else {
        /* Custom models may omit morph clips; retain the correct form and
         * immediately settle into its matching stand animation. */
        (burrowed ? crypt_fiend_burrow_morph_end : crypt_fiend_unburrow_morph_end)(unit);
    }
}

/* Resolve normal (DataA1) and burrowed (UnitID1) forms from any Abur-based
 * ability (Abur, Abu2, Abu3, Abu5, or custom w3a copy), falling back to stock
 * ucry/ucrm only when a minimal fixture omits those fields on stock Abur (#2824). */
static bool crypt_fiend_burrow_types(edict_t const *unit, uint32_t hint, uint32_t *code_out,
                                     uint32_t *normal_out, uint32_t *burrowed_out) {
    uint32_t code = hint, level = 1, normal, burrowed;
    if (!unit) return false;
    if (!code) {
        abilityAliasRef_t const ref = S_ResolveAbilityAlias((edict_t *)unit, FIEND_BURROW_ABILITY);
        code = ref.alias;
        level = ref.level ? ref.level : 1u;
    } else {
        level = MAX(1u, S_SpellLevel(unit, code));
    }
    if (!code) return false;
    normal = S_SpellDataId(code, level, 1);
    burrowed = S_SpellUnitId(code, level);
    if (code == FIEND_BURROW_ABILITY) {
        if (!normal) normal = FIEND_NORMAL;
        if (!burrowed) burrowed = FIEND_BURROWED;
    }
    if (!normal || !burrowed) return false;
    if (code_out) *code_out = code;
    if (normal_out) *normal_out = normal;
    if (burrowed_out) *burrowed_out = burrowed;
    return true;
}

/* Its flag is Permanent Invisibility's, which answers most units at once; only the types tell the two apart. */
bool S_UnitIsBurrowed(edict_t const *unit) {
    uint32_t burrowed;
    return unit && (unit->runtime.flags & UNIT_BALANCE_PERMANENT_INVISIBLE) &&
        crypt_fiend_burrow_types(unit, 0, NULL, NULL, &burrowed) && unit->class_id == burrowed;
}

/* The fiend takes its other type at the morph's end (A_MORPH_END, #1670), in place, standing in that form. */
static bool crypt_fiend_burrow_turn(edict_t *unit, uint32_t hint) {
    uint32_t normal, burrowed, target;
    if (!crypt_fiend_burrow_types(unit, hint, NULL, &normal, &burrowed)) return false;
    target = unit->class_id == normal ? burrowed : normal;
    if (!G_TransformUnitType(unit, target)) return false;
    (target == burrowed ? crypt_fiend_burrow_morph_end : crypt_fiend_unburrow_morph_end)(unit);
    return true;
}

static bool crypt_fiend_burrow_can_cast(edict_t const *unit, uint32_t hint, uint32_t *code_out,
                                        uint32_t *normal_out, uint32_t *burrowed_out) {
    uint32_t code = 0, normal = 0, burrowed = 0;
    if (!crypt_fiend_burrow_types(unit, hint, &code, &normal, &burrowed)) return false;
    if (unit->class_id != normal && unit->class_id != burrowed) return false;
    if (!G_UnitAbilityResearchAvailable(unit, code)) return false;
    if (code_out) *code_out = code;
    if (normal_out) *normal_out = normal;
    if (burrowed_out) *burrowed_out = burrowed;
    return true;
}

BZ_ABILITY_PROC(CAbilityCryptFiendBurrow) {
    uint32_t const hint = call && call->item ? call->item->code : 0;
    uint32_t code = 0, normal = 0, burrowed = 0;
    switch (msg) {
    case A_COMMAND:
        return ent && call && call->entity && call->entity->client && crypt_fiend_burrow_can_cast(ent, hint, &code, NULL, NULL) &&
            S_FormCommand(call->entity, ent, code);
    /* Fix (#3293): the order goes to the shared cast, which runs under it (unit_immediate_spell_order). Taken here, it
     * cast without one: no order event, and CHANNEL to ENDCAST read 0 where 1.29.2's read `burrow`. */
    case A_ORDER:
        return false;
    case A_TOGGLE_ON:
        return crypt_fiend_burrow_types(ent, hint, NULL, &normal, &burrowed) && ent->class_id == burrowed;
    case A_VALIDATE:
        return crypt_fiend_burrow_can_cast(ent, hint, NULL, NULL, NULL);
    case A_EXECUTE: {
        bool entering;
        if (!crypt_fiend_burrow_can_cast(ent, hint, &code, &normal, &burrowed)) return false;
        entering = ent->class_id == normal;
        ent->goalentity = NULL;
        if (ent->orders) ent->orders->resource_goal = NULL;
        move_reset_progress(ent);
        /* The fiend keeps its type through the morph's hold (S_SpellMorphMs, #1670); a row without a Dur turns it now. */
        if (!S_SpellMorphMs(ent, code) && !crypt_fiend_burrow_turn(ent, code)) return false;
        crypt_fiend_burrow_play_morph(ent, entering);
        return true;
    }
    case A_MORPH_END:
        return crypt_fiend_burrow_turn(ent, hint);
    /* Fix (#1685): the burrowed form is invisible to enemies from the moment it is that type, at the burrow's end and
     * when placed so. 1.29.2's Fiends turned invisible at 1.5 s and stayed so; neither form's data lists Permanent
     * Invisibility, and the engine's stayed visible. SP_SpawnUnit clears runtime.flags and sends A_UNIT_INIT on every
     * type rebind, so rising clears it. It shares Permanent Invisibility's flag; with no Apiv, a cast (unburrow) ends it
     * (S_PermanentInvisibilityReveal). */
    case A_UNIT_INIT: {
        if (!ent || !hint || ent->class_id != S_SpellUnitId(hint, MAX(1u, S_SpellLevel(ent, hint)))) return false;
        ent->runtime.flags |= UNIT_BALANCE_PERMANENT_INVISIBLE;
        if (ent->vision) ent->vision->reveal_until = 0;
        /* Fix (#3213): one a script creates burrowed lies under its mound from birth; only the cast set the tag, so it
         * stood above the ground. */
        G_AddUnitAnimationProperties(ent, "alternate", true);
        return true;
    }
    default:
        return CAbilitySimpleSpell(ent, msg, call);
    }
}
