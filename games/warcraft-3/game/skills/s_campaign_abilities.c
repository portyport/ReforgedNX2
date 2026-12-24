#include "s_skills.h"
#include "hud/command_card_refresh.h"

static void campaign_status_execute(edict_t *caster, spellTarget_t st, abilityitem_t const *spell) {
    uint32_t level = S_SpellLevel(caster, spell->code);
    cstring_t buff = S_SpellBuffId(spell->code, level);
#if BZ_COMPAT_WORKAROUNDS
    /* RoC AbilityData omits BuffID; campaign Frost Armor uses BUfa too. */
    if ((!buff || strlen(buff) < 4) && G_AbilityCode(spell->code) == MAKEFOURCC('A','C','f','u'))
        buff = "BUfa";
#endif
    if (st.entity && buff) S_SpellApplyTimedStatus(st.entity, buff, level, S_SpellHeroDuration(spell->code, level, st.entity));
}

static void campaign_toggle_execute(edict_t *caster, spellTarget_t st, abilityitem_t const *spell) {
    (void)st;
    S_ToggleUnitAbilityStatus(caster, spell->code, S_SpellLevel(caster, spell->code));
}

/* Attribute Bonus (Aamk): passive hero skill granting DataA AGI, DataB INT, DataC STR per rank. */
void S_AttributeBonusStats(edict_t const *unit, int32_t *agi, int32_t *intel, int32_t *str) {
    int32_t a = 0, n = 0, s = 0;
    if (unit && unit->unit_state) {
        FOR_LOOP(i, MAX_HERO_ABILITIES) {
            heroability_t const *ha = &unit->unit_state->ranks[i];
            uint32_t const code = ha->level ? S_EngineeringResolve(unit, ha->code) : 0;
            if (!code || G_AbilityCode(code) != MAKEFOURCC('A','a','m','k')) continue;
            a += (int32_t)S_SpellData(code, ha->level, 1);
            n += (int32_t)S_SpellData(code, ha->level, 2);
            s += (int32_t)S_SpellData(code, ha->level, 3);
        }
    }
    if (agi) *agi = a;
    if (intel) *intel = n;
    if (str) *str = s;
}

BZ_ABILITY_PROC(CAbilityAttributeModSkill) {
    (void)call;
    if (!ent || !G_UnitIsHero(ent)) return false;
    if (msg == A_ENABLE || msg == A_DISABLE || msg == A_LEVEL_CHANGED) {
        G_HeroApplyLevel(ent, ent->unit_state ? ent->unit_state->hero.level : 1);
        G_InvalidateUnitInfoPanel(ent);
        return true;
    }
    return false;
}
BZ_SIMPLE_SPELL_PROC(AbilitySpawnTentacle) { S_SummonAbilityUnits(caster, spell->code, &st); }
/* Fix (#3065): Dark Conversion took any unit of its list. Its DataA names the races it takes, "commoner" in the stock
 * row: 1.29.2 takes a Villager of any owner and refuses a Footman, a Peasant, a Zombie and a Sheep
 * (spell-order-targets.j). */
static bool dark_conversion_validate(edict_t *caster, spellTarget_t st, abilityitem_t const *spell) {
    if (!caster || !spell || !st.entity) return false;
    cstring_t const races = G_AbilityLevel(spell->code, S_SpellLevel(caster, spell->code))->data[0].text;
    cstring_t const race = st.entity->data.UnitData ? st.entity->data.UnitData->race : NULL;
    return !races || !*races || (race && S_SpellTargetHasToken(races, race, NULL));
}

/* Dark Conversion consumes its victim only after publishing the spawned unit;
 * campaign JASS observes that summon and owns its final replacement/order. */
static void dark_conversion_execute(edict_t *caster, spellTarget_t st, abilityitem_t const *spell) {
    uint32_t level = S_SpellLevel(caster, spell->code), unit = S_SpellUnitId(spell->code, level);
    edict_t *summon;
    cstring_t buff;

    if (!caster || !st.entity || !unit) return;
    summon = S_SummonAbilityAt(caster, spell->code, unit, &st.entity->s.origin2, 0.0f);
    if (!summon) return;
    buff = S_SpellBuffId(spell->code, level);
    if (buff) S_SpellApplyTimedStatus(summon, buff, level, S_SpellDuration(spell->code, level, false));
    G_FreeEdict(st.entity);
}
BZ_VALIDATED_SPELL_PROC(AbilityDarkConversion, dark_conversion_validate, dark_conversion_execute)
BZ_SIMPLE_SPELL_PROC(AbilityShockwaveCampaign) { S_ShockwaveExecute(caster, st, spell); }
BZ_SIMPLE_SPELL_PROC(AbilityWarStompCampaign) {
    uint32_t level = S_SpellLevel(caster, spell->code);
    float area = S_SpellNumber(spell->code, ABILITY_NUMBER_AREA, level);
    float const damage = MAX(1.0f, S_SpellData(spell->code, level, 1));
    G_SpawnAbilityEffectTarget(spell->code, WC3_EFFECT_CASTER, 0, caster, NULL, true);
    FILTER_EDICTS(target, target != caster && S_SpellIsAliveTarget(target) && S_SpellHurtsSide(spell->code, caster, target) && G_UnitTargetType(target) == TARG_GROUND && S_SpellInArea(target, &caster->s.origin2, area)) {
        S_SpellDamage(target, caster, damage);
        if (!M_IsDead(target))
            S_DisableSource(S_SpellApplyStun(target, S_SpellResistantDuration(spell->code, level, target)), caster, spell->code);
    }
}
BZ_SIMPLE_SPELL_PROC(AbilityFeralSpiritCampaign) { S_SummonAbilityUnits(caster, spell->code, &st); }
BZ_SIMPLE_SPELL_PROC(AbilitySpiritBeast) { S_SummonAbilityUnits(caster, spell->code, &st); }
BZ_SIMPLE_SPELL_PROC(AbilityReincarnationCampaign) { campaign_toggle_execute(caster, st, spell); }
BZ_SIMPLE_SPELL_PROC(AbilityFeedbackCampaign) { campaign_toggle_execute(caster, st, spell); }
/* Abolish Magic removes hostile positive effects and allied negative effects. Positive buffs on friendly units and
 * statuses with no side stay. The side used to be only what the producer set, which most do not; the buff's own side
 * (g_buff_side.c) now covers the rest. */
static bool abolish_removes(heroabilitystatus_t const *status, bool friendly) {
    return unit_status_side(status) == (friendly ? WC3_STATUS_BUFF_NEGATIVE : WC3_STATUS_BUFF_POSITIVE) &&
        unit_status_can_magic_dispel(status);
}

/* DataB (Summoned Unit Damage) is dealt to a unit of another side that was summoned. */
static bool abolish_hurts(edict_t *caster, uint32_t code, edict_t *target) {
    return S_SpellData(code, S_SpellLevel(caster, code), 2) > 0.0f && !S_SpellIsFriend(caster, target) &&
        (S_UnitIsSummoned(target) || (target->aiflags & AI_ILLUSION)) && /* a script's summons too (#1741) */
        !S_SummonIsDispelImmune(target);
}

/* Fix (#2270): Abolish Magic's own autocast casts for a buff to take off; a hostile summon is no reason. 1.29.2's
 * Dryad left a summon made by UnitAddType, by UnitApplyTimedLife or by an Archmage alone, and cast at one only when
 * ordered (abolish-autocast.j); it took Inner Fire off an enemy and Slow off a friend on its scan. Ours asked
 * S_DispelSense, which the computer's Purge and Dispel Magic keep, and cast at the summon until it died.
 * BZ_COMPAT_GUESS: which of several such units goes first is not measured; the nearest does. */
static bool abolish_autocast_sense(edict_t *caster, uint32_t code, edict_t *target) {
    bool const friendly = S_SharesSpells(caster, target);
    (void)code;
    if (!friendly && !S_SpellIsEnemy(caster, target)) return false;
    FOR_LOOP(i, target->unit_state ? MAX_UNIT_STATUSES : 0)
        if (abolish_removes(target->unit_state->statuses + i, friendly)) return true;
    return false;
}

/* The computer's and the creeps' reason to cast Purge or Dispel Magic (s_ai_cast.c), asked of each unit the area
 * would reach: the unit is an ally or an enemy and the cast would do something to it, the three effects the Ubertip
 * names ("Dispels positive buffs from enemy units, and negative buffs from friendly units. Deals <Aadm,DataB1>
 * damage to summoned units."). */
bool S_DispelSense(edict_t *caster, uint32_t code, edict_t *target) {
    return (S_SharesSpells(caster, target) || S_SpellIsEnemy(caster, target)) &&
        (abolish_hurts(caster, code, target) || abolish_autocast_sense(caster, code, target));
}

/* Abolish Magic (Aadm, the creeps' ACdm and ACd2, the Naga's Andm) is cast on one unit: the rows have a range
 * (Rng1=500) and no area. It used to be a point spell that searched Area1 around the point, which is 0 in every
 * stock row, and read DataA (Mana Loss) as a target count.
 * TODO: DataA (Mana Loss, 0 in every stock row) is not applied. */
static void abolish_execute(edict_t *caster, edict_t *target, uint32_t code) {
    bool friendly, affected = false;
    if (!target || !S_SpellIsAliveTarget(target)) return;
    friendly = S_SpellIsFriend(caster, target);
    FOR_LOOP(i, target->unit_state ? MAX_UNIT_STATUSES : 0) {
        heroabilitystatus_t *status = target->unit_state->statuses + i;
        if (!abolish_removes(status, friendly)) continue;
        unit_removestatus_deferred(target, status, STATUS_REMOVE_DISPEL);
        affected = true;
    }
    if (affected) {
        unit_refreshstatusflags(target);
        G_InvalidateUnitInfoPanel(target);
    }
    if (abolish_hurts(caster, code, target))
        affected |= S_SpellDamage(target, caster, S_SpellData(code, S_SpellLevel(caster, code), 2));
    if (affected) G_SpawnAbilityEffectTarget(code, WC3_EFFECT_TARGET, 0, target, NULL, true);
}

/* Name=Abolish Magic
 * Untip="|cffc3dbffRight-click to activate auto-casting.|r"
 * The default of the Dryad and of the creeps carrying ACdm or Andm (`auto=Aadm`); its procedure answered none of
 * the autocast messages, so the button could not be switched on and nothing was ever dispelled by itself. */
BZ_ABILITY_PROC(CAbilityAbolishMagic) {
    if (msg == A_EXECUTE && call && call->item) {
        abolish_execute(ent, call->target ? call->target->entity : NULL, call->item->code);
        return true;
    }
    if (msg == A_AUTOCAST_ACQUIRE && call && call->item)
        return S_AutocastAcquireSensed(ent, call->item->code, abolish_autocast_sense);
    return CAbilityModalSpell(ent, msg, call);
}
cstring_t const submerge_orders[] = { "submerge", "unsubmerge", NULL };

/* The end of a morph clip stands the Naga in the form it is becoming, since the clips (0.57 s) end before the type
 * changes (0.6 to 0.7 s, #3213), as a Crypt Fiend's. */
static void submerge_morph_end(edict_t *unit) {
    G_AddUnitAnimationProperties(unit, "alternate", true);
    unit_stand(unit);
}

static void surface_morph_end(edict_t *unit) {
    G_AddUnitAnimationProperties(unit, "alternate", false);
    unit_stand(unit);
}

static umove_t submerge_morph = { "morph", NULL, submerge_morph_end, CAbilitySubmergeMyrmidon };
static umove_t surface_morph = { "morph alternate", NULL, surface_morph_end, CAbilitySubmergeMyrmidon };

static void submerge_play_morph(edict_t *unit, bool entering) {
    animation_t const *morph;
    /* Submerged Naga forms use the Alternate family for their submerged idle.
     * Keep the transition clip selected as that tag changes across the morph. */
    if (entering) G_AddUnitAnimationProperties(unit, "alternate", false);
    unit_setmove(unit, entering ? &submerge_morph : &surface_morph);
    morph = unit->animation;
    G_AddUnitAnimationProperties(unit, "alternate", true);
    if (morph) {
        unit->animation = morph;
        unit->s.frame = morph->interval[0];
    } else {
        (entering ? submerge_morph_end : surface_morph_end)(unit);
    }
}

#define ID_ASB1 MAKEFOURCC('A','s','b','1')
#define ID_ASB2 MAKEFOURCC('A','s','b','2')
#define ID_ASB3 MAKEFOURCC('A','s','b','3')
#define ID_ANSU MAKEFOURCC('A','N','s','u')

static bool submerge_base_code(uint32_t code) {
    uint32_t const base = G_AbilityCode(code);
    return base == ID_ASB1 || base == ID_ASB2 || base == ID_ASB3 || base == ID_ANSU;
}

/* Hidden under water: from the moment it has the submerged type until it begins to surface. */
bool S_UnitIsSubmerged(edict_t const *unit) {
    if (!unit) return false;
    FOR_LOOP(i, unit->unit_state ? MAX_UNIT_STATUSES : 0) {
        heroabilitystatus_t const *status = unit->unit_state->statuses + i;
        if (status->level && submerge_base_code(status->code)) return true;
    }
    return false;
}

static bool submerge_types(uint32_t code, uint32_t *normal, uint32_t *submerged) {
    AbilityData_t const *ability = G_AbilityData(code);
    if (!ability || !ability->id || !ability->level[0].data[0].id || !ability->level[0].unitID) return false;
    if (normal) *normal = ability->level[0].data[0].id;
    if (submerged) *submerged = ability->level[0].unitID;
    return true;
}

static bool submerge_deep_water(edict_t const *unit) {
    return unit && CM_TerrainPointIsSwimmable(&unit->s.origin2) &&
           !CM_TerrainPointIsWalkable(&unit->s.origin2);
}

static uint32_t submerge_find_code(edict_t const *unit) {
    char const *abilities;
    if (!unit) return 0;
    FOR_LOOP(i, unit->unit_state ? MAX_UNIT_STATUSES : 0) {
        heroabilitystatus_t const *status = unit->unit_state->statuses + i;
        if (status->level && submerge_base_code(status->code)) return status->code;
    }
    if ((abilities = unit->data.UnitAbilities ? unit->data.UnitAbilities->abilList : NULL)) {
        PARSE_LIST(abilities, token, parse_segment) {
            uint32_t code = 0;
            if (strlen(token) != 4) continue;
            memcpy(&code, token, 4);
            if (submerge_base_code(code) && G_UnitAbilityLevel(unit, code)) return code;
        }
    }
    FOR_LOOP(i, (unit->unit_state ? ARRAY_COUNT(unit->unit_state->overrides.added) : 0)) {
        uint32_t const code = unit->unit_state->overrides.added[i];
        if (code && submerge_base_code(code) && G_UnitAbilityLevel(unit, code)) return code;
    }
    FOR_LOOP(i, unit->unit_state ? MAX_HERO_ABILITIES : 0) {
        uint32_t const code = unit->unit_state->ranks[i].level ? unit->unit_state->ranks[i].code : 0;
        if (code && submerge_base_code(code) && G_UnitAbilityLevel(unit, code)) return code;
    }
    return 0;
}

/* Whether the unit has the type that lies under water. Its status says whether it is hidden, which ends as it begins
 * to surface, before its type changes. */
static bool submerge_is_down(edict_t const *unit, uint32_t code) {
    uint32_t submerged;
    return unit && submerge_types(code, NULL, &submerged) && unit->class_id == submerged;
}

/* Both ways need deep water: 1.29.2 refused `unsubmerge` to a Naga created submerged on dry ground (#3213). */
static bool submerge_validate(edict_t *unit, uint32_t code) {
    uint32_t normal, submerged;
    return unit && submerge_types(code, &normal, &submerged) &&
        (unit->class_id == normal || unit->class_id == submerged) && submerge_deep_water(unit);
}

/* Hides a submerged Naga from its enemies, or shows it. */
static void submerge_hide(edict_t *unit, uint32_t code, bool hide) {
    if (hide != S_UnitIsSubmerged(unit)) S_ToggleUnitAbilityStatus(unit, code, MAX(1u, G_UnitAbilityLevel(unit, code)));
    if (hide) unit->s.renderfx |= RF_HIDDEN;
    else unit->s.renderfx &= ~RF_HIDDEN;
    gi.LinkEntity(unit);
}

/* The Naga takes its other type, in place. */
static bool submerge_turn(edict_t *unit, uint32_t code) {
    uint32_t normal, submerged;
    bool const entering = !submerge_is_down(unit, code);
    if (!submerge_types(code, &normal, &submerged) || !G_TransformUnitType(unit, entering ? submerged : normal)) return false;
    submerge_hide(unit, code, entering);
    (entering ? submerge_morph_end : surface_morph_end)(unit);
    return true;
}

/* Fix (#3213): the Naga keeps its type for its row's Dur (S_SpellMorphMs) and turns at A_MORPH_END, invisible from
 * then on, and one that surfaces shows at the order (input-created-water.j). Ours waited the cast point, 0.5 s, and
 * turned it at the effect. */
static bool submerge_execute(edict_t *unit, uint32_t code) {
    bool const entering = !submerge_is_down(unit, code);
    if (!submerge_validate(unit, code)) return false;
    if (!entering) submerge_hide(unit, code, false);
    unit->goalentity = NULL;
    unit->orders->resource_goal = NULL;
    move_reset_progress(unit);
    if (!S_SpellMorphMs(unit, code) && !submerge_turn(unit, code)) return false;
    submerge_play_morph(unit, entering);
    return true;
}

static intptr_t submerge_ability(edict_t *ent, abilityMsg_t msg, abilityCall_t const *call) {
    uint32_t code = call && call->item ? call->item->code : 0;
    bool active;

    if (!code) code = submerge_find_code(ent);
    active = submerge_is_down(ent, code);
    switch (msg) {
    case A_COMMAND: {
        bool invalid_water = false;
        if (!ent || !call || !call->entity || !call->entity->client || !code) return false;
        if (S_FormCommand(call->entity, ent, code)) return true;
        FOR_CONTROLLABLE_SELECTED_UNITS(call->entity->client, unit)
            invalid_water |= unit->class_id == ent->class_id && !submerge_is_down(unit, code) && !submerge_deep_water(unit);
        if (invalid_water) G_ShowCommandErrorKey(call->entity, "Cantsubmergethere", NULL);
        return false;
    }
    /* Fix (#3293): the order goes to the shared cast, which runs under it (unit_immediate_spell_order). Taken here, it
     * cast without one and its spell events read 0. */
    case A_ORDER:
        return false;
    case A_TOGGLE_ON:
        return active;
    case A_VALIDATE:
        return code && submerge_validate(ent, code);
    case A_EXECUTE:
        return code && submerge_execute(ent, code);
    case A_MORPH_END:
        return code && submerge_turn(ent, code);
    /* Fix (#3213): a Naga a script creates submerged lies under water from birth, unseen by its enemies, and can
     * surface. It swam above the water, everyone saw it and `unsubmerge` was refused, as only the cast set this. */
    case A_UNIT_INIT:
        if (!active) return false;
        submerge_hide(ent, code, true);
        G_AddUnitAnimationProperties(ent, "alternate", true);
        return true;
    default:
        return CAbilitySimpleSpell(ent, msg, call);
    }
}

BZ_ABILITY_PROC(CAbilitySubmergeMyrmidon) { return submerge_ability(ent, msg, call); }
BZ_ABILITY_PROC(CAbilitySubmergeRoyalGuard) { return submerge_ability(ent, msg, call); }
BZ_ABILITY_PROC(CAbilitySubmergeSnapDragon) { return submerge_ability(ent, msg, call); }

static bool ensnare_is_flyer(edict_t const *unit) {
    cstring_t movetp;
    if (!unit) return false;
    if (unit->aiflags & AI_FLYING) return true;
    movetp = unit->data.UnitData ? unit->data.UnitData->moveTypeName : NULL;
    return movetp && !strcasecmp(movetp, "fly");
}

static heroabilitystatus_t *ensnare_status(edict_t *unit) {
    if (!unit) return NULL;
    FOR_LOOP(i, unit->unit_state ? MAX_UNIT_STATUSES : 0) {
        heroabilitystatus_t *slot = unit->unit_state->statuses + i;
        if (!slot->level) continue;
        if (S_StatusIsEnsnare(slot->code))
            return slot;
    }
    return NULL;
}

static float ensnare_authored_height(edict_t const *unit) {
    return unit && unit->data.UnitData ? G_UnitFlyHeight(unit->data.UnitData) : 0.0f;
}

/* Apply DataA/B land: zero DataA snaps; otherwise start at DataB (else current/authored). */
static void ensnare_begin_land(edict_t *unit, uint32_t spell_code, uint32_t level) {
    float adjust, height;
    if (!unit || !ensnare_is_flyer(unit)) {
        if (unit) G_FreeEnsnare(unit);
        return;
    }
    adjust = S_SpellData(spell_code, level, 1);
    height = S_SpellData(spell_code, level, 2);
    if (height <= 0.0f) height = unit->unitinfo.FlyHeight > 0.0f ? unit->unitinfo.FlyHeight : ensnare_authored_height(unit);
    if (adjust <= 0.0f) {
        unit->unitinfo.FlyHeight = 0.0f;
        G_FreeEnsnare(unit);
    } else {
        ensnare_t *snare = G_AddEnsnare(unit);
        snare->adjust = adjust;
        snare->height = height;
        snare->start = G_Time();
        snare->phase = ENSNARE_HEIGHT_LAND;
        unit->unitinfo.FlyHeight = height;
    }
    M_CheckGround(unit);
    gi.LinkEntity(unit);
}

static void ensnare_set_height(edict_t *unit, float height) {
    unit->unitinfo.FlyHeight = MAX(0.0f, height);
    M_CheckGround(unit);
    gi.LinkEntity(unit);
}

/* Advance land/rise owned by CAbilityEnsnare (AB_UPDATE). */
static void ensnare_update(edict_t *unit) {
    float frac, target;
    ensnare_t *snare = G_GetEnsnare(unit);
    if (!snare || M_IsDead(unit)) { if (snare && M_IsDead(unit)) G_FreeEnsnare(unit); return; }
    if (snare->phase == ENSNARE_HEIGHT_NONE || snare->adjust <= 0.0f) return;
    frac = ((float)G_Time() - (float)snare->start) / (snare->adjust * 1000.0f);
    if (snare->phase == ENSNARE_HEIGHT_LAND) {
        if (frac >= 1.0f) {
            ensnare_set_height(unit, 0.0f);
            snare->phase = ENSNARE_HEIGHT_NONE;
        } else {
            ensnare_set_height(unit, snare->height * MAX(0.0f, 1.0f - frac));
        }
        return;
    }
    target = snare->height > 0.0f ? snare->height : ensnare_authored_height(unit);
    if (frac >= 1.0f) {
        ensnare_set_height(unit, target);
        G_FreeEnsnare(unit);
    } else {
        ensnare_set_height(unit, target * MAX(0.0f, frac));
    }
}

bool S_StatusIsEnsnare(uint32_t code) {
    return code == MAKEFOURCC('B', 'e', 'n', 's') || code == MAKEFOURCC('B', 'e', 'n', 'a') ||
        code == MAKEFOURCC('B', 'e', 'n', 'g') || code == MAKEFOURCC('B','w','e','a') ||
        code == MAKEFOURCC('B','w','e','b');
}

bool S_UnitIsEnsnared(edict_t const *unit) {
    /* Ensnare/Web remain distinct from Entangling Roots (which also disarms).
     * They are bound status families, so avoid making ROOTED mean Ensnared. */
    if (unit) FOR_LOOP(i, unit->unit_state ? MAX_UNIT_STATUSES : 0)
        if (S_StatusIsEnsnare(unit->unit_state->statuses[i].code) && S_UnitHasStatus(unit, unit->unit_state->statuses[i].code)) return true;
    return false;
}

/* DataC, Melee Attack Range: the least the netted unit's own attack reaches (s_attack.c); 0 when not ensnared. */
float S_EnsnareMeleeRange(edict_t const *unit) {
    heroabilitystatus_t const *slot = ensnare_status((edict_t *)unit);
    if (!slot || !slot->data) return 0.0f;
    return S_SpellData(slot->data, slot->level, 3);
}

static bool ensnare_authored_flyer(edict_t const *unit) {
    cstring_t movetp = unit && unit->data.UnitData ? unit->data.UnitData->moveTypeName : NULL;
    return movetp && !strcasecmp(movetp, "fly");
}

/* Restore authored flight after the last bind ends. Dispel/expiry mid-land
 * converts the stored DataA land into a rise; a snapped land restores height
 * immediately. Unrelated flight state is never touched. */
static void ensnare_restore_flight(edict_t *unit) {
    ensnare_t *snare;
    if (!unit || M_IsDead(unit) || !ensnare_authored_flyer(unit) || (unit->aiflags & AI_FLYING)) return;
    unit->aiflags |= AI_FLYING;
    unit->targtype = TARG_AIR;
    snare = G_GetEnsnare(unit);
    if (snare && snare->phase == ENSNARE_HEIGHT_LAND && snare->adjust > 0.0f) {
        snare->height = G_UnitFlyHeight(unit->data.UnitData);
        snare->start = G_Time();
        snare->phase = ENSNARE_HEIGHT_RISE;
        unit->unitinfo.FlyHeight = 0.0f;
    } else if ((!snare || snare->phase != ENSNARE_HEIGHT_RISE) && unit->unitinfo.FlyHeight <= 0.0f) {
        unit->unitinfo.FlyHeight = G_UnitFlyHeight(unit->data.UnitData);
    }
    M_CheckGround(unit);
}

/* A_STATUS_REFRESH: reconcile derived flight state with binds that remain. */
static void ensnare_refresh(edict_t *unit) {
    if (!unit) return;
    if (S_UnitIsEnsnared(unit)) {
        if (unit->aiflags & AI_FLYING) {
            unit->aiflags &= ~AI_FLYING;
            unit->targtype = TARG_GROUND;
            M_CheckGround(unit);
        }
    } else ensnare_restore_flight(unit);
}

/* A_STATUS_REMOVE: inverse while the expiring slot is still valid. Buff
 * expiry starts a gradual rise when DataA was non-zero; flight restores only
 * when no other Ensnare bind remains on the victim. */
static void ensnare_remove(edict_t *unit, heroabilitystatus_t const *expiring) {
    float adjust, target;
    if (!unit || !expiring) return;
    if (M_IsDead(unit)) { G_FreeEnsnare(unit); return; }
    /* Web and Ensnare share one height transition: removing either cannot release the other. */
    FOR_LOOP(i, unit->unit_state ? MAX_UNIT_STATUSES : 0) {
        heroabilitystatus_t const *slot = unit->unit_state->statuses + i;
        if (slot->level && slot != expiring && S_StatusIsEnsnare(slot->code)) return;
    }
    if (ensnare_is_flyer(unit)) {
        ensnare_t *snare = G_GetEnsnare(unit);
        adjust = expiring->data ? S_SpellData(expiring->data, expiring->level, 1) : (snare ? snare->adjust : 0.0f);
        target = ensnare_authored_height(unit);
        if (adjust > 0.0f) {
            if (!snare) snare = G_AddEnsnare(unit);
            snare->adjust = adjust;
            snare->height = target > 0.0f ? target : snare->height;
            snare->start = G_Time();
            snare->phase = ENSNARE_HEIGHT_RISE;
            unit->unitinfo.FlyHeight = 0.0f;
        } else G_FreeEnsnare(unit);
    }
    ensnare_restore_flight(unit);
}

static void ensnare_bind(edict_t *target, abilityitem_t const *spell, uint32_t level) {
    cstring_t list, buff;
    heroabilitystatus_t *slot;
    list = G_AbilityLevel(spell->code, level)->buffID;
    buff = S_SpellBuffToken(list, ensnare_is_flyer(target) ? 0 : 1);
    if (!buff || strlen(buff) < 4) buff = S_SpellBuffToken(list, 0);
    /* ROC omits BuffID. Use each family's authored TFT token, preserving Web's air bind. */
    if (!buff || strlen(buff) < 4) buff = spell->ability->proc == CAbilityWeb ? "Bwea" : "Bens";
    float const duration = S_SpellResistantDuration(spell->code, level, target);
    slot = S_SpellApplyTimedTargetStatus(target, spell->code, level, buff, duration);
    if (!slot) return; /* A failed allocation must not start a ground-bind transition. */
    slot->data = spell->code;
    /* Ensnare/Web are physical binds, not removable by magical dispels.
     * Limit classification to stock identities; custom BuffIDs retain policy. */
    if (S_StatusIsEnsnare(slot->code))
        slot->buff_flags = (slot->buff_flags & ~(WC3_STATUS_BUFF_MAGICAL | WC3_STATUS_BUFF_TRANSFERABLE)) |
                           WC3_STATUS_BUFF_NEGATIVE | WC3_STATUS_BUFF_PHYSICAL;
    ensnare_begin_land(target, spell->code, level);
    ensnare_refresh(target);
    S_NetEndsWork(target); /* took the goal of every order away and crashed at a tree (s_bind.c) */
}

/* The net's hit for nothing comes as it arrives, and a second zero once it lies (#3103, buff-events.j); Web has one more
 * before it. A caster gone by then raises none. */
static void ensnare_land(edict_t *caster, edict_t *target, abilityitem_t const *spell, uint32_t rank) {
    if (caster && !S_SpellHoldTouch(target, caster)) return;
    if (caster && spell->ability->proc == CAbilityWeb && !S_DisableEvent(target, caster)) return;
    ensnare_bind(target, spell, rank);
    if (caster && !S_SharesSpells(caster, target) && S_DisableEvent(target, caster)) S_SpellHoldAnswer(target, caster);
}

/* The casting rank travels with the net. Only the original target can catch it. */
static void ensnare_hit(edict_t *net) {
    edict_t *target = S_SpellProjectileTarget(net);
    abilityitem_t spell = S_AbilityItem(net->class_id);
    if (S_SpellIsAliveTarget(target)) ensnare_land(S_SpellProjectileOwner(net), target, &spell, net->resources);
    G_FreeEdict(net);
}

static umove_t ensnare_move = { .animation = "stand", .endfunc = ensnare_hit };

/* #2292: applying Ensnare at EFFECT started both the bind and its expiry clock
 * before the net arrived. Web delegates here only for the bind itself. */
static void ensnare_execute(edict_t *caster, edict_t *target, abilityitem_t const *spell) {
    uint32_t const rank = S_SpellLevel(caster, spell->code);
    cstring_t speed = spell->ability->proc == CAbilityEnsnare ? S_SpellString(spell->code, "Missilespeed", 0) : NULL;
    float const velocity = speed ? (float)atof(speed) : 0;
    if (velocity <= 0) {
        ensnare_land(caster, target, spell, rank);
        return;
    }
    edict_t *net = S_SpawnUnitTargetSpellMissile(caster, spell->code, target, velocity, &ensnare_move);
    if (!net) {
        fprintf(stderr, "ensnare_execute: no edict for the net, bind lost\n");
        return;
    }
    net->resources = rank;
    G_LaunchMissile(net);
}

/* Name=Ensnare — bind; air takes Bena and lands via DataA/B (AB_UPDATE advances height). */
BZ_ABILITY_PROC(CAbilityEnsnare) {
    if (msg == A_UPDATE) { ensnare_update(ent); return true; }
    if (msg == A_STATUS_REFRESH) { ensnare_refresh(ent); return true; }
    if (msg == A_STATUS_REMOVE) {
        if (call) ensnare_remove(ent, call->status.slot);
        return true;
    }
    if (msg == A_EXECUTE) {
        if (!call || !call->item || !call->target || !call->target->entity) return false;
        ensnare_execute(ent, call->target->entity, call->item);
        return true;
    }
    return CAbilitySimpleSpell(ent, msg, call);
}

/* Web shares the bind/landing mechanism, but only accepts flying enemies and supports autocast. */
BZ_ABILITY_PROC(CAbilityWeb) {
    if (msg == A_AUTOCAST_ON || msg == A_AUTOCAST_SET) return CAbilityModalSpell(ent, msg, call);
    if (msg == A_VALIDATE) {
        edict_t *target = call && call->target ? call->target->entity : NULL;
        /* Fix (#1660): the targs mask decides the side, so a Neutral Passive flyer is taken as in 1.29.2. */
        return call && call->item && target && target != ent && target->targtype == TARG_AIR &&
            S_SpellIsAliveTarget(target) && S_SpellAllowsTarget(call->item->code, ent, target);
    }
    /* The shared acquisition: the nearest enemy flyer A_VALIDATE accepts that is not webbed yet. This took the
     * first enemy flyer in entity order, webbed or not. */
    if (msg == A_AUTOCAST_ACQUIRE && call && call->item)
        return S_AutocastAcquireUnit(ent, call->item->code, false, false, G_AcquisitionRange(ent));
    return CAbilityEnsnare(ent, msg, call);
}

BZ_SIMPLE_SPELL_PROC(AbilityFrostArmorCampaign) { campaign_status_execute(caster, st, spell); }
/* Parasite (ANpa/ACpa) is a timed hostile infection, not a cosmetic buff.
 * DataA is damage per second; a victim that dies while infected spawns the
 * UnitID minion for the original caster. The victim's status keeps the source
 * generation, level and tick deadline, including across save/load. */
#define PARASITE_TICK_MS 1000u
/* Autocast's reason to cast (`auto=ANpa` on the Naga Sirens and, as ACpa, the Eredar Diabolist): an enemy. The
 * shared acquisition passes over one that carries the parasite already (S_SpellTargetHasOwnBuff).
 * BZ_COMPAT_GUESS: retail does not say which enemy goes first; the nearest does. */
static bool parasite_sense(edict_t *caster, uint32_t code, edict_t *target) {
    (void)code;
    return S_SpellIsEnemy(caster, target);
}

BZ_ABILITY_PROC(CAbilityParasiteCampaign) {
    heroabilitystatus_t *slot;
    edict_t *source;
    uint32_t code, rank;
    if ((msg == A_STATUS_TICK || msg == A_STATUS_DEATH) && call && call->status.slot) {
        slot = call->status.slot;
        source = S_SpellStatusSource(slot);
        code = slot->source_ability ? slot->source_ability : slot->data;
        rank = slot->rank ? slot->rank : MAX(1u, slot->level);
        if (msg == A_STATUS_DEATH) {
            uint32_t unitid = code ? S_SpellUnitId(code, rank) : 0;
            if (source && unitid)
                S_SummonAbilityAt(source, code, unitid, &ent->s.origin2,
                                  MAX(0.0f, S_SpellData(code, rank, 2)));
            unit_expirestatus(ent, slot);
            return true;
        }
        if (!source || !code) { unit_expirestatus(ent, slot); return true; }
        while (unit_status_take_due_tick(slot, PARASITE_TICK_MS, G_Time())) {
            /* The deadline advances before damage because lethal hits invoke
             * A_STATUS_DEATH recursively through unit_die. */
            float damage = MAX(0.0f, S_SpellData(code, rank, 1));
            if (damage > 0.0f) S_SpellTickDamage(ent, source, damage, TICK_PLAIN);
            if (M_IsDead(ent)) break;
        }
        return true;
    }
    if (msg == A_EXECUTE && call && call->target && call->item && call->target->entity) {
        uint32_t level = S_SpellLevel(ent, call->item->code);
        cstring_t buff = S_SpellBuffId(call->item->code, level);
        if (!buff) return false;
        slot = S_SpellApplyTimedTargetStatus(call->target->entity, call->item->code, level,
                                              buff, S_SpellHeroDuration(call->item->code, level,
                                                                         call->target->entity));
        if (!slot) return false;
        slot->data = call->item->code;
        slot->source_ability = call->item->code;
        slot->rank = level;
        slot->source = ent;
        slot->source_spawn_time = ent->spawn_time;
        slot->next_tick = G_Time() + PARASITE_TICK_MS;
        slot->buff_flags |= WC3_STATUS_BUFF_NEGATIVE | WC3_STATUS_BUFF_MAGICAL;
        S_DisableEvent(call->target->entity, ent); /* a zero once it lies, as 1.29.2 (#3103, buff-splash.j) */
        return true;
    }
    if (msg == A_AUTOCAST_ACQUIRE && call && call->item)
        return S_AutocastAcquireSensed(ent, call->item->code, parasite_sense);
    /* The parent answers the autocast selection, which this procedure refused before. */
    return CAbilityModalSpell(ent, msg, call);
}
BZ_SIMPLE_SPELL_PROC(AbilityCycloneCampaign) { campaign_status_execute(caster, st, spell); }
BZ_SIMPLE_SPELL_PROC(AbilitySummoningRitual) { S_SummonAbilityUnits(caster, spell->code, &st); }
BZ_SIMPLE_SPELL_PROC(AbilitySummonQuilbeastCampaign) { S_SummonAbilityUnits(caster, spell->code, &st); }
BZ_SIMPLE_SPELL_PROC(AbilitySummonMisha) {
    uint32_t retired = 0;
    /* Rexxar's campaign Misha is the one-unit counterpart to Feral Spirit:
     * recasting replaces only the living Misha summoned by this caster. */
    if (!caster) return;
    FILTER_EDICTS(unit, unit->inuse && unit->owner == caster &&
                  unit->summon_ability == spell->code && !M_IsDead(unit)) {
        if (WC3_MISHA_DEBUG_ENABLED() && spell->code == MAKEFOURCC('A','r','s','g'))
            fprintf(stderr, "WC3_MISHA retire-existing caster=%u summon=%u id=%.4s health=%.1f/%.1f\n",
                    (unsigned)caster->s.number, (unsigned)unit->s.number,
                    (cstring_t)&unit->class_id, unit->health.value, unit->health.max_value);
        if (unit->die) unit->die(unit, caster);
        else unit_die(unit, caster);
        retired++;
    }
    if (WC3_MISHA_DEBUG_ENABLED() && spell->code == MAKEFOURCC('A','r','s','g'))
        fprintf(stderr, "WC3_MISHA execute caster=%u ability=Arsg mana=%.1f retired=%u\n",
                (unsigned)caster->s.number, caster->mana.value, retired);
    S_SummonAbilityUnits(caster, spell->code, &st);
}
BZ_SIMPLE_SPELL_PROC(AbilityBattleRoar) {
    uint32_t level = S_SpellLevel(caster, spell->code); cstring_t buff = S_SpellBuffId(spell->code, level);
    float area = S_SpellNumber(spell->code, ABILITY_NUMBER_AREA, level);
    FILTER_EDICTS(target, S_SpellIsAliveTarget(target) && S_SpellAllowsSide(spell->code, caster, target) && Vector2_distance(&target->s.origin2, &caster->s.origin2) <= area)
        if (buff) S_SpellApplyTimedStatus(target, buff, level, S_SpellDuration(spell->code, level, false));
}
BZ_SIMPLE_SPELL_PROC(AbilityStormBoltCampaign) {
    if (!st.entity || !S_SpellIsAliveTarget(st.entity)) return;
    S_StormBoltCampaignLaunch(caster, st, spell);
}
BZ_SIMPLE_SPELL_PROC(AbilityBreathOfFireCampaign) { S_BrewmasterBreathOfFire(caster, &st.point, spell->code); }
BZ_SIMPLE_SPELL_PROC(AbilityDrunkenHazeCampaign) { S_BrewmasterDrunkenHaze(caster, st.entity, spell->code); }
BZ_SIMPLE_SPELL_PROC(AbilityHealingWaveCampaign) { campaign_status_execute(caster, st, spell); }
BZ_SIMPLE_SPELL_PROC(AbilityHexCampaign) { campaign_status_execute(caster, st, spell); }
BZ_WARD_SPELL_PROC(AbilitySerpentWard) { S_SummonAbilityUnits(caster, spell->code, &st); }
BZ_SIMPLE_SPELL_PROC(AbilityShockwaveCairne) { S_ShockwaveExecute(caster, st, spell); }
BZ_SIMPLE_SPELL_PROC(AbilityEnduranceAuraCampaign) { campaign_toggle_execute(caster, st, spell); }
BZ_SIMPLE_SPELL_PROC(AbilityReincarnationCairne) { campaign_toggle_execute(caster, st, spell); }
BZ_SIMPLE_SPELL_PROC(AbilityVoodooSpirits) { S_SummonAbilityUnits(caster, spell->code, &st); }
