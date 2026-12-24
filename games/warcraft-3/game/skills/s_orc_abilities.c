#include "s_skills.h"
#include "s_pulse_marks.h"
#include "hud/command_card_refresh.h"

/* Acpf and Aetf are reversible no-target unit morphs, not target Banish.
 * The authored UnitAbilities for both endpoints contains Acpf. We keep the
 * model change on the original edict and let the shared cast path own mana,
 * cooldown, validation, ability effects and command errors. */
#define SPIRIT_WALKER_ETHEREAL MAKEFOURCC('o','s','p','m')
#define SPIRIT_WALKER_CORPOREAL MAKEFOURCC('o','s','p','w')
#define SPIRIT_WALKER_CORPOREAL_SPELL MAKEFOURCC('A','c','p','f')
#define SPIRIT_WALKER_ETHEREAL_SPELL MAKEFOURCC('A','e','t','f')
#define ANCESTRAL_UNIT_TYPE_TAUREN 20u // handle value; UNIT_TYPE_TAUREN (common.txt)

/* Let the spell pipeline issue the right order before EFFECT. Handling A_ORDER
 * here would raise the issued event across an already dispatched EFFECT. */
cstring_t const corporeal_form_orders[] = { "corporealform", "unetherealform", NULL };
cstring_t const ethereal_form_orders[] = { "uncorporealform", "etherealform", NULL };

/* Resolve a Spirit Walker form pair from the ability's DataA1 (ethereal/normal)
 * and UnitID1 (corporeal/alternate), supporting both stock Acpf/Aetf on ospm/ospw
 * and custom w3u/w3a pairs (#2824). */
static bool spirit_walker_form_info(edict_t const *unit, uint32_t hint, uint32_t *active_out,
                                    uint32_t *target_out, bool *to_ethereal_out) {
    uint32_t code = hint;
    if (!unit) return false;
    if (!code) {
        abilityAliasRef_t ref = S_ResolveAbilityAlias((edict_t *)unit, SPIRIT_WALKER_CORPOREAL_SPELL);
        if (!ref.alias) ref = S_ResolveAbilityAlias((edict_t *)unit, SPIRIT_WALKER_ETHEREAL_SPELL);
        code = ref.alias;
    }
    if (!code) return false;
    uint32_t const base = G_AbilityCode(code);
    uint32_t normal = S_SpellDataId(code, 1, 1);
    uint32_t alternate = S_SpellUnitId(code, 1);
    if (!normal || !alternate) {
        if (base == SPIRIT_WALKER_CORPOREAL_SPELL) {
            normal = SPIRIT_WALKER_ETHEREAL;
            alternate = SPIRIT_WALKER_CORPOREAL;
        } else if (base == SPIRIT_WALKER_ETHEREAL_SPELL) {
            normal = SPIRIT_WALKER_CORPOREAL;
            alternate = SPIRIT_WALKER_ETHEREAL;
        } else return false;
    }
    /* Stock ospm/ospw both author Acpf; the corporeal form uses reciprocal Aetf. */
    if (code == SPIRIT_WALKER_CORPOREAL_SPELL && unit->class_id == SPIRIT_WALKER_CORPOREAL) {
        if (active_out) *active_out = SPIRIT_WALKER_ETHEREAL_SPELL;
        if (target_out) *target_out = SPIRIT_WALKER_ETHEREAL;
        if (to_ethereal_out) *to_ethereal_out = true;
        return true;
    }
    if (code == SPIRIT_WALKER_ETHEREAL_SPELL && unit->class_id == SPIRIT_WALKER_ETHEREAL) {
        if (active_out) *active_out = SPIRIT_WALKER_CORPOREAL_SPELL;
        if (target_out) *target_out = SPIRIT_WALKER_CORPOREAL;
        if (to_ethereal_out) *to_ethereal_out = false;
        return true;
    }
    if (unit->class_id == normal) {
        if (active_out) *active_out = code;
        if (target_out) *target_out = alternate;
        if (to_ethereal_out) *to_ethereal_out = (base == SPIRIT_WALKER_ETHEREAL_SPELL);
        return true;
    }
    if (unit->class_id == alternate) {
        if (active_out) *active_out = code;
        if (target_out) *target_out = normal;
        if (to_ethereal_out) *to_ethereal_out = (base == SPIRIT_WALKER_CORPOREAL_SPELL);
        return true;
    }
    return false;
}

static void spirit_walker_morph_finished(edict_t *unit) {
    if (unit) unit_stand(unit);
}

static umove_t spirit_walker_morph = {
    "spell morph", NULL, spirit_walker_morph_finished, CAbilitySpiritWalkerForm
};

BZ_ABILITY_PROC(CAbilitySpiritWalkerForm) {
    uint32_t const hint = call && call->item ? call->item->code : 0;
    uint32_t active_code = 0, target = 0;
    bool to_ethereal = false;
    bool const resolved = spirit_walker_form_info(ent, hint, &active_code, &target, &to_ethereal);
    switch (msg) {
    /* Fix (#3313): the click cast without an order. Both stock forms hold Acpf, so 1.29.2's click issues its
     * `uncorporealform` for the one in the flesh, whose card shows Aetf, and `corporealform` for the ethereal one. */
    case A_COMMAND: {
        if (!resolved || !call || !call->entity || !call->entity->client) return false;
        bool const holds = active_code == SPIRIT_WALKER_ETHEREAL_SPELL && G_UnitAbilityLevel(ent, SPIRIT_WALKER_CORPOREAL_SPELL);
        return S_FormCommand(call->entity, ent, holds ? SPIRIT_WALKER_CORPOREAL_SPELL : active_code);
    }
    case A_VALIDATE:
        /* S_CastNoTargetSpell commits mana/cooldown before A_EXECUTE.
         * Missing custom-map endpoints must fail before that commit. */
        return resolved && (!hint || hint == active_code) && G_UnitUI(target)->modelFile != NULL;
    case A_EXECUTE:
    case A_MORPH_END: {
        if (!resolved || (hint && hint != active_code)) return false;
        if (msg == A_EXECUTE && S_SpellMorphMs(ent, active_code)) {
            unit_setmove(ent, &spirit_walker_morph);
            return true;
        }
        if (!G_TransformUnitType(ent, target)) return false;
        /* The transform replaces the command button. Move Aetf's authored
         * cooldown onto the visible Acpf button in Ethereal form; returning
         * to Corporeal clears Acpf so the newly visible Aetf button is ready. */
        if (to_ethereal) {
            float const cooldown = S_SpellNumber(active_code, ABILITY_NUMBER_COOLDOWN,
                                                  MAX(1u, G_UnitAbilityLevel(ent, active_code)));
            S_SpellEndCooldown(ent, active_code);
            if (cooldown > 0.0f) {
                uint32_t const other = active_code == SPIRIT_WALKER_ETHEREAL_SPELL
                    ? SPIRIT_WALKER_CORPOREAL_SPELL : active_code;
                S_SpellStartCooldownDuration(ent, other, cooldown);
            }
        } else {
            S_SpellEndCooldown(ent, active_code);
        }
        G_SpawnAbilityEffectTarget(active_code, WC3_EFFECT_CASTER, 0, ent, "chest", true);
        G_PlayAbilityEffectSound(active_code, &ent->s.origin2);
        ent->goalentity = NULL;
        if (ent->orders) ent->orders->resource_goal = NULL;
        move_reset_progress(ent);
        if (msg == A_MORPH_END) unit_stand(ent);
        else {
            unit_setmove(ent, &spirit_walker_morph);
            if (!ent->animation) spirit_walker_morph_finished(ent);
        }
        return true;
    }
    default:
        return CAbilitySimpleSpell(ent, msg, call);
    }
}


/* A corpse Ancestral Spirit raises: an owned, raisable non-Hero unit with the Tauren classification
 * (UnitBalance/UnitData `type` or UnitAddType/UnitRemoveType, measured in 1.29.2, #2824). */
static bool ancestral_spirit_raises(edict_t const *caster, edict_t *target) {
    return G_UnitIsRaisableCorpse(target) && !G_UnitIsHero(target) && target->s.player == caster->s.player &&
           G_UnitHasClassification(target, ANCESTRAL_UNIT_TYPE_TAUREN);
}

/* Whether the player has the food the raised corpse takes back (none for a no-food unit). 1.29.2 refused a script's
 * every Ancestral Spirit order at the food cap and took it once the cap was raised (ancestral-spirit-orders.j); its AI
 * gave the immediate order and stopped there (#581). */
bool S_AncestralSpiritFits(edict_t *caster, edict_t *corpse) {
    food_t const *food = G_GetFood(corpse);
    return corpse->data.UnitBalance && ((food && food->nofood) ||
        G_PlayerHasFoodFor(G_GetPlayerClientByNumber(caster->s.player), corpse->data.UnitBalance->foodUsed));
}

/* The nearest such corpse within Rng, or within Rng of its edge for the AI. */
edict_t *S_AncestralSpiritTarget(edict_t *caster, abilityitem_t const *spell, bool ai) {
    uint32_t level = S_SpellLevel(caster, spell->code);
    float range = S_SpellRange(spell->code, level), nearest = 0.0f;
    edict_t *selected = NULL;
    FILTER_EDICTS(target, ancestral_spirit_raises(caster, target)) {
        float distance = Vector2_distance(&target->s.origin2, &caster->s.origin2);
        float reach = range + (ai ? MAX(0.0f, target->collision) : 0.0f);
        if ((range <= 0.0f || distance <= reach) && (!selected || distance < nearest)) {
            nearest = distance; selected = target;
        }
    }
    return selected;
}

/* Revive the original edict so JASS handles, owner, unit type and runtime identity remain authoritative. */
static void ancestral_spirit_execute(edict_t *caster, edict_t *target, abilityitem_t const *spell) {
    uint32_t level = S_SpellLevel(caster, spell->code);
    if (!target) return;
    G_ReviveCorpse(target, S_SpellData(spell->code, level, 1));
    /* Aast DataB is the percentage of maximum mana restored by revival.
     * Do not change generic G_ReviveCorpse, which other spells also use. */
    target->mana.value = target->mana.max_value * MAX(0.0f, MIN(1.0f,
        S_SpellData(spell->code, level, 2)));
    /* Aast's target art is the Reincarnation return model; play its authored
     * Death flare sequence just as the passive Reincarnation lifecycle does. */
    S_SpawnReincarnationReturnEffect(target, spell->code, WC3_EFFECT_TARGET);
}

BZ_ABILITY_PROC(CAbilityAncestralSpirit) {
    if (msg == A_UPDATE) {
        S_AIAncestralSpirit(ent);
        return true;
    }
    /* Fix (#1765): "ancestralspirittarget" (852491) at a corpse, which 1.29.2 takes from a script and walks into range
     * for (tools/parity/probes/ancestral-spirit-orders.j). Its button and "ancestralspirit" take no target, and
     * "ancestralspirit" at a unit stays refused, as in 1.29.2; the engine refused both. */
    if (msg == A_ISSUED_TARGET_ORDER) {
        if (!call->order || G_OrderId(call->order) != G_OrderId("ancestralspirittarget"))
            return ABILITY_ORDER_UNHANDLED;
        /* An owned corpse passes the ordinary owner visibility check even in fog. Retail required sight of
         * its position before taking the aimed order on Lost Temple (#2251, spirit-edge.j). */
        if (!ancestral_spirit_raises(ent, call->entity) || !G_FowPointIsVisible(ent->s.player, &call->entity->s.origin2))
            return ABILITY_ORDER_REJECTED;
        return S_IssueAimedSpell(ent, call->item->code, call->entity) ?
            ABILITY_ORDER_ACCEPTED : ABILITY_ORDER_REJECTED;
    }
    if (msg == A_VALIDATE || msg == A_EXECUTE) {
        /* An aimed cast names its corpse: the AI's, which found it within reach (S_AIAncestralSpirit), and a target
         * order's, which the walk brings into range. One without searches by centre distance. */
        edict_t *aim = call->target ? call->target->entity : NULL;
        edict_t *corpse = aim ? (ancestral_spirit_raises(ent, aim) ? aim : NULL) :
            S_AncestralSpiritTarget(ent, call->item, false);
        if (!corpse || !S_AncestralSpiritFits(ent, corpse)) return false;
        if (msg == A_EXECUTE) ancestral_spirit_execute(ent, corpse, call->item);
        return true;
    }
    return CAbilitySimpleSpell(ent, msg, call);
}

/* ---- Purge (Aprg / Apg2 / AIlp) ---------------------------------------------
 * Name=Purge
 * DataA=Movement Update Frequency / ubertip slow factor (fixtures often use a
 *   remaining-speed complement in (0,1]; stock DataA>=1 means factor 1/DataA)
 * DataC=Summoned Unit Damage; DataD=Unit Pause Duration; DataE=Hero Pause Duration
 * BuffID=Bprg (ROC Aprg may omit; fall back to Bprg).
 *
 * After any DataD/DataE pause, reduction lerps from the initial slow to 0 over
 * the remaining buff lifetime.
 */
static heroabilitystatus_t const *purge_status(edict_t const *unit) {
    /* Asked for every neighbour of a walking unit (s_move.c), so only the slots in use are read. */
    uint32_t used = unit && unit->unit_state ? unit_status_occupied_mask(unit->unit_state) : 0;
    for (; used; used &= used - 1) {
        heroabilitystatus_t const *slot = unit->unit_state->statuses + __builtin_ctz(used);
        abilityitem_t item;
        if (!slot->level || !slot->data) continue;
        if (slot->timestamp && slot->timestamp <= G_Time()) continue;
        item = S_AbilityItem(slot->data);
        if (item.ability && item.ability->proc == CAbilityPurge) return slot;
    }
    return NULL;
}

static float purge_pause_seconds(edict_t const *unit, heroabilitystatus_t const *slot) {
    return S_SpellData(slot->data, slot->level, G_UnitIsHero(unit) ? 5 : 4);
}

static void purge_execute(edict_t *caster, spellTarget_t st, abilityitem_t const *spell) {
    uint32_t level = S_SpellLevel(caster, spell->code);
    cstring_t buff;
    heroabilitystatus_t *slot;
    bool hostile;
    if (!st.entity) return;
    hostile = S_SpellIsEnemy(caster, st.entity);
    FOR_LOOP(i, st.entity->unit_state ? MAX_UNIT_STATUSES : 0) {
        heroabilitystatus_t *s = st.entity->unit_state->statuses + i;
        if (!s->level || !s->timestamp) continue;
        if (!unit_status_can_magic_dispel(s)) continue;
        unit_removestatus_deferred(st.entity, s, STATUS_REMOVE_DISPEL);
    }
    unit_refreshstatusflags(st.entity);
    G_InvalidateUnitInfoPanel(st.entity);
    /* Purge's cast impact is authored as SpecialArt, not TargetArt. */
    G_SpawnAbilityEffectTarget(spell->code, WC3_EFFECT_SPECIAL, 0, st.entity, "origin", true);
    /* The hostile-only movement effect is independent of Purge's dispel. */
    if (hostile) {
        buff = S_SpellBuffId(spell->code, level);
        if (!buff || strlen(buff) < 4) buff = "Bprg";
        /* Retail Purge uses HeroDur (5s) on Heroes/Resistant Skin, not unit Dur (15s). */
        slot = S_SpellApplyTimedStatus(st.entity, buff, level, S_SpellResistantDuration(spell->code, level, st.entity));
        if (slot) {
            slot->data = spell->code;
            S_DisableSource(slot, caster, spell->code);
            unit_status_enabletargetart(st.entity, slot, "origin");
        }
    }
    /* Purge summon damage (DataC) applies only to hostile summons when DataC > 0. */
    if (hostile && S_UnitIsSummoned(st.entity) && !S_SummonIsDispelImmune(st.entity)) {
        float const summon_dmg = S_SpellData(spell->code, level, 3);
        if (summon_dmg > 0.0f) S_SpellDamage(st.entity, caster, summon_dmg);
    }
}

BZ_SIMPLE_SPELL_PROC(AbilityPurge) { purge_execute(caster, st, spell); }

/* True while inside DataD (unit) / DataE (hero) pause window of an active Purge. */
bool S_PurgeIsImmobilized(edict_t const *unit) {
    heroabilitystatus_t const *slot = purge_status(unit);
    float pause;
    uint32_t start, pause_ms;
    if (!slot || !slot->duration_ms || slot->timestamp < slot->duration_ms) return false;
    pause = purge_pause_seconds(unit, slot);
    if (pause <= 0.0f) return false;
    start = slot->timestamp - slot->duration_ms;
    pause_ms = (uint32_t)(pause * 1000.0f);
    return G_Time() < start + pause_ms;
}

/* Pause is full stop; afterward initial DataA slow recovers linearly over Dur-pause. */
float S_PurgeMoveReduction(edict_t const *unit) {
    heroabilitystatus_t const *slot = purge_status(unit);
    float dataA, initial, pause, progress;
    uint32_t start, pause_ms, slow_ms, elapsed;
    if (!slot) return 0.0f;
    if (S_PurgeIsImmobilized(unit)) return 1.0f;
    dataA = S_SpellData(slot->data, slot->level, 1);
    if (dataA <= 0.0f) initial = 1.0f;
    else if (dataA > 1.0f) initial = 1.0f - (1.0f / dataA); /* stock factor */
    else initial = 1.0f - dataA; /* fixture remaining-speed complement */
    if (initial <= 0.0f) return 0.0f;
    if (!slot->duration_ms || slot->timestamp < slot->duration_ms) return initial;
    start = slot->timestamp - slot->duration_ms;
    pause = purge_pause_seconds(unit, slot);
    pause_ms = (uint32_t)(MAX(0.0f, pause) * 1000.0f);
    if (slot->duration_ms <= pause_ms) return initial;
    slow_ms = slot->duration_ms - pause_ms;
    if (G_Time() <= start + pause_ms) return initial;
    elapsed = G_Time() - (start + pause_ms);
    progress = MIN(1.0f, (float)elapsed / (float)slow_ms);
    return initial * (1.0f - progress);
}

/* ---- Lightning Shield (Alsh) -----------------------------------------------
 * Name=Lightning Shield
 * Ubertip="Forms a shield of electricity around a target unit, dealing
 *          <Alsh,DataA1> damage per second to units around it. |nLasts
 *          <Alsh,Dur1> seconds."
 *
 * Applies the Blsh buff to the target and spawns a periodic thinker that
 * damages all other living units within Area of the carrier. The shielded unit is the damage source: 1.29.2's
 * GetEventDamageSource named the Footman carrying the wand's shield, not the Paladin who used it
 * (tools/parity/probes/lightning-shield-sleep.j); the engine credited the caster.
 */
#define LSH_TICK_MS 500 // ms; 1.29.2 deals DataA1 a second as two halves 0.5 s apart (tools/parity/probes/lightning-shield.j)

void lsh_think(edict_t *thinker) {
    edict_t *carrier = S_SpellChannelOwner(thinker);
    uint32_t level;
    float area, damage;
    /* Fix (#3114): a carrier that RemoveUnit took away this frame still hurt the units around it once more. */
    if (!carrier || G_IsDeferredFree(carrier) || !S_SpellChannelTarget(thinker)) { G_FreeEdict(thinker); return; }
    level = G_UnitStatusLevel(carrier, ID_LIGHTNING_SHIELD);
    if (!level || G_Time() >= thinker->spawn_time) { G_FreeEdict(thinker); return; }
    /* A paused carrier's shield strikes nobody and lasts longer by the pause (1.29.2, held-beats.j). */
    if (S_HoldPausedBurn(carrier, LSH_TICK_MS, &thinker->freetime, &thinker->spawn_time)) return;
    if (thinker->freetime && G_Time() < thinker->freetime) return;
    /* The cast's own alias (the wand's AIls, a creep's ACls), as every other spell reads its row; Alsh's was read. */
    area = S_SpellNumber(thinker->class_id, ABILITY_NUMBER_AREA, level);
    damage = S_SpellData(thinker->class_id, level, 1);
    /* Fix (#1546): measured in 1.29.2, a unit is hit when its body reaches into the area (centre within Area plus its
     * collision: Footmen 190 away were hit by Area 160, 204 away not), a sleeping creep is left alone and the damage
     * comes in halves every 0.5 s. The engine took centres within Area only, DataA1 once a second, and hit sleepers,
     * which woke a whole creep camp onto the caster. */
    pulseHit_t const hit = { .source = carrier, .buff = ID_LIGHTNING_SHIELD, .rank = level, .ms = LSH_TICK_MS,
                             .kind = PULSE_LIGHTNING_SHIELD, .damage = (int)MAX(1.0f, damage * LSH_TICK_MS / 1000.0f) };
    FILTER_EDICTS(target, target != carrier && S_SpellAreaReaches(target) && !G_UnitIsSleeping(target) &&
                  Vector2_distance(&target->s.origin2, &carrier->s.origin2) <= area + MAX(0.0f, target->collision))
        S_PulseDamage(target, &hit);
    thinker->freetime = G_Time() + LSH_TICK_MS;
}

/* Lightning Shield owns a periodic thinker. Reject capacity failures before
 * committing the cast and never spawn that thinker without its carrier buff. */
static cstring_t lightning_shield_buff(abilityitem_t const *spell, uint32_t level) {
    cstring_t buff = spell ? S_SpellBuffId(spell->code, level) : NULL;
    if (buff) return buff;
#if BZ_COMPAT_WORKAROUNDS
    /* RoC 1.0 omits Alsh's BuffID; the corresponding status is Blsh. */
    if (spell && (G_AbilityCode(spell->code) == MAKEFOURCC('A','l','s','h') ||
                  G_AbilityCode(spell->code) == MAKEFOURCC('A','C','l','s'))) return "Blsh";
#endif
    return NULL;
}

/* Fix (#3065): `friend` in the list let the caster shield itself. 1.29.2 refuses that to a unit's own spell without a
 * `self` in the list, which the stock rows (ground,friend,enemy,neutral) lack (spell-order-targets.j). The Wand of
 * Lightning Shield's row is an item's and takes its Hero: a computer's did, 9 s into a fight (player-ai.md). */
static bool lightning_shield_validate(edict_t *caster, spellTarget_t st, abilityitem_t const *spell) {
    uint32_t level;
    cstring_t buff;
    wc3_status_apply_check_t check;
    if (!caster || !spell || !st.entity || !S_SpellIsAliveTarget(st.entity)) return false;
    level = S_SpellLevel(caster, spell->code);
    if (st.entity == caster && !G_AbilityData(spell->code)->item &&
        !S_SpellTargetHasToken(G_AbilityLevel(spell->code, level)->targs, "self", NULL)) return false;
    buff = lightning_shield_buff(spell, level);
    if (!buff || strlen(buff) < 4) return false;
    check = unit_status_checkapplication(st.entity, &(status_application_t){
        .buff = buff, .level = level
    });
    return check == WC3_STATUS_APPLY_REUSE || check == WC3_STATUS_APPLY_FREE_SLOT;
}

static void lightning_shield_execute(edict_t *caster, spellTarget_t st, abilityitem_t const *spell) {
    uint32_t level = S_SpellLevel(caster, spell->code);
    float dur = S_SpellDuration(spell->code, level, false);
    cstring_t buff = lightning_shield_buff(spell, level);
    edict_t *thinker;
    if (!st.entity || !buff || strlen(buff) < 4) return;
    if (!S_SpellApplyTimedStatus(st.entity, buff, level, dur)) return;
    unit_status_enabletargetart(st.entity, unit_findstatus(st.entity, FS_SLKKey(buff)), "origin");
    thinker = S_SpellIdentityThinker(st.entity, spell->code, caster);
    if (!thinker) return;
    thinker->spawn_time = G_Time() + (uint32_t)(dur * 1000.0f);
    thinker->think = lsh_think; lsh_think(thinker);
}

BZ_VALIDATED_SPELL_PROC(AbilityLightningShield, lightning_shield_validate, lightning_shield_execute)

/* ---- Healing Ward (Ahwd) ---------------------------------------------------
 * Name=Healing Ward
 * Ubertip="Summons an immovable ward that heals <Aoar,DataA1,%>% of a nearby
 *          friendly non-mechanical unit's hit points per second. |nLasts
 *          <Ahwd,Dur1> seconds."
 *
 * Spawns the ward unit at the target point; the ward's Aoar ability drives the
 * S_RegenerationHealthAura path in s_hero_passives.c.
 */
BZ_WARD_SPELL_PROC(AbilityHealingWard) {
    uint32_t level = S_SpellLevel(caster, spell->code);
    S_SummonAbilityAt(caster, spell->code, S_SpellUnitId(spell->code, level), &st.point,
                      S_SpellDuration(spell->code, level, false));
}

/* Passive marker for the regen-life aura families (Aoar/Aabr).
 * The per-second HP regeneration is computed by S_RegenerationHealthAura; this
 * procedure exists only to provide a named TFT-class entry in the registry. */
BZ_ABILITY_PROC(CAbilityAuraRegenLife) { return CAbilityPassive(ent, msg, call); }
