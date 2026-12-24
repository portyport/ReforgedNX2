#include "s_skills.h"

static void raven_forward_end(edict_t *unit);
static void raven_reverse_end(edict_t *unit);
static bool raven_is_on(edict_t *unit, uint32_t code);

static umove_t raven_morph = { "morph", NULL, raven_forward_end, CAbilityRavenForm };
static umove_t raven_morph_alt = { "morph alternate", NULL, raven_reverse_end, CAbilityRavenForm };
typedef struct ravenform_s {
    AbilityData_t const *ability;
    uint32_t base_type;
    uint32_t raven_type;
} ravenForm_t;



static uint32_t const raven_codes[] = {
    MAKEFOURCC('A','m','r','f'), /* Medivh Crow Form */
    MAKEFOURCC('A','r','a','v'), /* Druid Storm Crow Form */
};

/* Play the authored morph sequence: Morph into the crow after its rebind, Morph Alternate out of it, on the crow
 * through the landing's hold (#1670) or on the normal form after an immediate rebind. The sequences are untagged, so
 * a crow plays them with its form tag (A_UNIT_INIT) lifted and keeps the tag for whatever it does next. */
static void raven_play_morph(edict_t *unit, uint32_t code, bool raven_form) {
    bool const crow = raven_is_on(unit, code);
    animation_t const *morph;

    if (crow) G_AddUnitAnimationProperties(unit, "alternate", false);
    /* Keep the morph as the active move, rather than only replacing the
     * animation pointer; the ordinary stand move can otherwise reassert its
     * animation while the geoset alpha track is revealing the new form. */
    unit_setmove(unit, raven_form ? &raven_morph : &raven_morph_alt);
    morph = unit->animation;
    if (crow) {
        G_AddUnitAnimationProperties(unit, "alternate", true);
        /* Keep the untagged Morph selected after restoring the form tag;
         * later cinematic orders must immediately use crow animations. */
        unit->animation = morph;
    }
    if (!morph) {
        fprintf(stderr, "WC3_RAVEN missing morph animation order=%s class=%.4s\n",
                raven_form ? "ravenform" : "unravenform", (cstring_t)&unit->class_id);
        /* TODO: Custom models may omit morph clips; complete the form after reporting the missing sequence. */
        (raven_form ? raven_forward_end : raven_reverse_end)(unit);
    }
    if (unit->animation) unit->s.frame = unit->animation->interval[0];
}

/* Takeoff is independent of the active order once the destination form has been installed. */
static void raven_begin_rise(edict_t *unit) {
    raven_t *raven = G_GetRaven(unit);
    assert(unit && raven);
    if (raven->rise_state != RAVEN_RISE_AFTER_MORPH) return;
    if (raven->rise_duration > 0.0f) {
        raven->rise_start = (float)G_Time();
        raven->rise_state = RAVEN_RISE_ACTIVE;
    } else {
        unit->unitinfo.FlyHeight = raven->fly_height;
        raven->rise_state = RAVEN_RISE_NONE;
        M_CheckGround(unit);
        gi.LinkEntity(unit);
    }
}

/* Destroyer Form's rise, whose start the ability knows: raven_update carries it out, as the crow's. */
void S_BeginRise(edict_t *unit, float height, uint32_t delay_ms, float seconds) {
    raven_t *raven = G_AddRaven(unit);
    raven->fly_height = height;
    raven->rise_start = (float)(G_Time() + delay_ms);
    raven->rise_duration = seconds;
    raven->rise_state = RAVEN_RISE_ACTIVE;
    unit->unitinfo.FlyHeight = 0.0f;
    M_CheckGround(unit);
    gi.LinkEntity(unit);
}

/* Fix (#3323): 1.29.2's GetUnitFlyHeight read the new form's 240 inside the order that turned a statue or a Druid
 * (destroyer-form-orders.j), its model still on the ground; ours read the height the model had reached. */
float S_UnitFlyHeight(edict_t const *unit) {
    raven_t const *raven = G_GetRaven(unit);
    return raven && raven->rise_state != RAVEN_RISE_NONE ? raven->fly_height : unit->unitinfo.FlyHeight;
}

static void raven_forward_end(edict_t *unit) {
    G_AddUnitAnimationProperties(unit, "alternate", true);
    raven_begin_rise(unit);
    unit_stand(unit);
}

/* Advance the authored takeoff height (Raven Form's, Destroyer Form's) independently from animation. */
static void raven_update(edict_t *unit) {
    float elapsed;
    raven_t *raven = G_GetRaven(unit);
    if (!raven) return;
    /* Prologue01 replaces Morph with Move after 0.5s. Its endfunc then never runs;
     * finish the pending takeoff transition without replacing the new order. */
    if (raven->rise_state == RAVEN_RISE_AFTER_MORPH && unit->currentmove != &raven_morph)
        raven_begin_rise(unit);
    if (raven->rise_state != RAVEN_RISE_ACTIVE) return;
    elapsed = (float)G_Time() - raven->rise_start;
    if (elapsed < 0.0f) return; /* Destroyer Form's: its clip still breaks the statue */
    if (elapsed >= raven->rise_duration * 1000.0f) {
        unit->unitinfo.FlyHeight = raven->fly_height;
        raven->rise_state = RAVEN_RISE_NONE;
    } else {
        unit->unitinfo.FlyHeight = raven->fly_height * elapsed / (raven->rise_duration * 1000.0f);
    }
    M_CheckGround(unit);
    gi.LinkEntity(unit);
}

/* The landing's clip may end before the crow turns (its hold); it keeps standing as a crow until then. */
static void raven_reverse_end(edict_t *unit) {
    if (!raven_is_on(unit, 0)) G_AddUnitAnimationProperties(unit, "alternate", false);
    unit_stand(unit);
}

static bool raven_form_from_code(edict_t const *unit, uint32_t code, ravenForm_t *out) {
    AbilityData_t const *ability = code ? G_AbilityData(code) : NULL;
    uint32_t const base_type = ability ? ability->level[0].data[0].id : 0;
    uint32_t const raven_type = ability ? ability->level[0].unitID : 0;
    if (!ability || !ability->id || !base_type || !raven_type) return false;
    if (unit->class_id != base_type && unit->class_id != raven_type) return false;
    *out = (ravenForm_t){ .ability = ability, .base_type = base_type, .raven_type = raven_type };
    return true;
}

/* Preplaced campaign forms and custom war3map.w3a copies of Amrf/Arav resolve through the
 * ability's authored endpoints. Fix (#2814): previously only stock Amrf/Arav were checked,
 * rejecting custom Crow Form abilities that morph custom ground builders into flyers. */
static bool raven_form_data(edict_t *unit, uint32_t code, ravenForm_t *out) {
    if (!unit || !out) return false;
    if (code && raven_form_from_code(unit, code, out)) return true;
    FOR_LOOP(i, sizeof(raven_codes) / sizeof(raven_codes[0]))
        if (raven_form_from_code(unit, raven_codes[i], out)) return true;
    if (unit->data.UnitAbilities && unit->data.UnitAbilities->abilList) {
        PARSE_LIST(unit->data.UnitAbilities->abilList, token, parse_segment) {
            uint32_t id;
            abilityitem_t item;
            if (strlen(token) != 4) continue;
            memcpy(&id, token, sizeof(id));
            item = S_AbilityItem(id);
            if (item.ability && item.ability->proc == CAbilityRavenForm &&
                raven_form_from_code(unit, id, out))
                return true;
        }
    }
    if (unit->unit_state) {
        FOR_LOOP(i, ARRAY_COUNT(unit->unit_state->overrides.added)) {
            uint32_t const id = unit->unit_state->overrides.added[i];
            abilityitem_t const item = id ? S_AbilityItem(id) : (abilityitem_t){0};
            if (item.ability && item.ability->proc == CAbilityRavenForm &&
                raven_form_from_code(unit, id, out))
                return true;
        }
    }
    return false;
}

/* Rebind in place so script handles and selection survive both morph directions. */
static bool raven_form_turn(edict_t *unit, uint32_t code, bool raven_form) {
    ravenForm_t form = {0};
    uint32_t target_type;

    if (!raven_form_data(unit, code, &form)) {
        fprintf(stderr, "Raven Form: no transform endpoints for %.4s\n", (cstring_t)&unit->class_id);
        return false;
    }
    target_type = raven_form ? form.raven_type : form.base_type;

    if (unit->class_id == target_type) {
        return true;
    }
    if (raven_form ? unit->class_id != form.base_type : unit->class_id != form.raven_type) {
        return false;
    }

    /* Fix (#1670): the turn kept the old immediate order path's G_ClearUnitOrderQueue. A cast's queued orders wait
     * for its hold and run after it (#1474); the landing turns at the hold's end and must not drop them. */
    if (!G_TransformUnitType(unit, target_type)) {
        fprintf(stderr, "Raven Form: cannot transform %.4s to %.4s\n", (cstring_t)&unit->class_id, (cstring_t)&target_type);
        return false;
    }

    raven_t *raven = G_AddRaven(unit);
    raven->rise_state = RAVEN_RISE_NONE;
    if (raven_form) {
        raven->fly_height = unit->unitinfo.FlyHeight;
        raven->rise_duration = form.ability->level[0].data[2].number;
        raven->rise_state = RAVEN_RISE_AFTER_MORPH;
        unit->unitinfo.FlyHeight = 0.0f;
        M_CheckGround(unit);
        gi.LinkEntity(unit);
    }

    unit->goalentity = NULL;
    unit->orders->resource_goal = NULL;
    move_reset_progress(unit);
    unit_stand(unit);
    return true;
}

static bool raven_is_on(edict_t *unit, uint32_t code) {
    ravenForm_t form;
    return raven_form_data(unit, code, &form) && unit->class_id == form.raven_type;
}

/* Fix (#1689, #1718, #1670): Storm Crow Form is a cast. Its orders took the immediate path, so 1.29.2's Cost1 (50
 * each way) was never taken, a Druid without Redt turned anyway, and the landing (DataD + Dur, 1.6 s) turned at once.
 * The shared cast now pays, validates and holds; the takeoff turns at its effect, the landing at A_MORPH_END. */
BZ_ABILITY_PROC(CAbilityRavenForm) {
    uint32_t const code = call && call->item ? call->item->code : 0;
    ravenForm_t form;
    switch (msg) {
    /* Fix (#3313): the shared click of a form, which names a refusal ("Not enough mana."); this one said nothing. */
    case A_COMMAND: return ent && call && call->entity && call->entity->client && S_FormCommand(call->entity, ent, code);
    case A_TOGGLE_ON: return raven_is_on(ent, code);
    case A_ORDER: return false; /* the shared cast's, which refuses the form the unit has (spell_form_kept) */
    case A_VALIDATE: return code && raven_form_data(ent, code, &form) && G_UnitAbilityResearchAvailable(ent, code);
    case A_EXECUTE: {
        bool const into = code && !raven_is_on(ent, code);
        if (!code || (!S_SpellMorphMs(ent, code) && !raven_form_turn(ent, code, into))) return false;
        raven_play_morph(ent, code, into);
        return true;
    }
    case A_MORPH_END: return code && raven_form_turn(ent, code, !raven_is_on(ent, code));
    case A_UPDATE: raven_update(ent); return true;
    /* The crow's own tag, from birth (#3221): its model has no clip for the `alternateex` its type asks for. */
    case A_UNIT_INIT:
        if (raven_is_on(ent, code)) G_AddUnitAnimationProperties(ent, "alternate", true);
        return true;
    default: return false;
    }
}
