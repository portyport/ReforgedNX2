#include "units/equipment.h"
#include "s_skills.h"

#define ID_ITEM_HEAL           MAKEFOURCC('A', 'I', 'h', 'e')
#define ID_ITEM_MANA           MAKEFOURCC('A', 'I', 'm', 'a')
#define ID_ITEM_LIFE_GAIN      MAKEFOURCC('A', 'I', 'm', 'i')
#define ID_ITEM_PERM_STR       MAKEFOURCC('A', 'I', 's', 'm')
#define ID_ITEM_PERM_AGI       MAKEFOURCC('A', 'I', 'a', 'm')
#define ID_ITEM_PERM_INT       MAKEFOURCC('A', 'I', 'i', 'm')
#define ID_ITEM_PERM_MULTI     MAKEFOURCC('A', 'I', 'x', 'm')
#define ID_ITEM_XP_GAIN        MAKEFOURCC('A', 'I', 'e', 'm')
#define ID_ITEM_LEVEL_GAIN     MAKEFOURCC('A', 'I', 'l', 'm')
#define ID_ITEM_FIGURINE       MAKEFOURCC('A', 'I', 'f', 's')
#define ID_ITEM_DEFENSE_AOE    MAKEFOURCC('A', 'I', 'd', 'a')
#define ID_ITEM_CHANGE_TIME    MAKEFOURCC('A', 'I', 'c', 't')
#define ID_SOUL_TRAP           MAKEFOURCC('A', 'I', 's', 'o')
#define ID_SOUL_POSSESSION     MAKEFOURCC('A', 's', 'o', 'u')
#define ID_FILLED_SOUL         MAKEFOURCC('s', 'o', 'u', 'l')

static edict_t *item_use_caster(edict_t *ent, abilityCall_t const *call);

/* ---- Active items (consume on use) -------------------------------------- */

/* A unit may carry souls and itself be trapped; retire only after both roles finish. */
static void soul_trap_free_unused(edict_t *unit) {
    soulTrap_t *souls = G_GetSoulTrap(unit);
    if (unit && souls && !souls->head && !souls->carrier &&
        !souls->item && !souls->trapped_ability_added &&
        !souls->possession_added) G_FreeSoulTrap(unit);
}

static bool soul_trap_valid_link(edict_t const *carrier, edict_t const *target) {
    soulTrap_t *souls = G_GetSoulTrap(target);
    return carrier && carrier->inuse && target && target->inuse && souls &&
        souls->carrier == carrier &&
        souls->carrier_spawn_time == carrier->spawn_time &&
        (target->aiflags & AI_SOUL_TRAPPED);
}

static void soul_trap_remove_possession(edict_t *carrier) {
    soulTrap_t *souls = G_GetSoulTrap(carrier);
    if (!carrier || !souls || !souls->possession_added || souls->head) return;
    souls->possession_added = false;
    if (G_ActorHasSkill(carrier, "Asou"))
        G_ActorRemoveSkill(carrier, ID_SOUL_POSSESSION);
}

static void soul_trap_unlink(edict_t *target) {
    soulTrap_t *souls = G_GetSoulTrap(target);
    edict_t *carrier, *current, *previous = NULL;
    uint32_t current_spawn, carrier_spawn, guard = 0;
    if (!target || !souls) return;
    carrier = souls->carrier;
    soulTrap_t *carrier_souls = G_GetSoulTrap(carrier);
    carrier_spawn = souls->carrier_spawn_time;
    if (carrier && carrier->inuse && carrier->spawn_time == carrier_spawn && carrier_souls) {
        current = carrier_souls->head;
        current_spawn = carrier_souls->head_spawn_time;
        while (current && guard++ < globals.max_edicts) {
            edict_t *next;
            uint32_t next_spawn;
            soulTrap_t const *current_souls = G_GetSoulTrap(current);
            if (!current->inuse || current->spawn_time != current_spawn || !current_souls) break;
            next = current_souls->next;
            next_spawn = current_souls->next_spawn_time;
            if (current == target) {
                if (previous) {
                    soulTrap_t *previous_souls = G_GetSoulTrap(previous);
                    previous_souls->next = next;
                    previous_souls->next_spawn_time = next_spawn;
                } else {
                    carrier_souls->head = next;
                    carrier_souls->head_spawn_time = next_spawn;
                }
                break;
            }
            previous = current;
            current = next;
            current_spawn = next_spawn;
        }
    }
    souls->carrier = souls->next = NULL;
    souls->carrier_spawn_time = souls->next_spawn_time = 0;
    target->aiflags &= ~AI_SOUL_TRAPPED;
    if (carrier && carrier->inuse && carrier->spawn_time == carrier_spawn) {
        G_RemoveUnitForcedVisibility(carrier, souls->viewer);
        soul_trap_remove_possession(carrier);
        if (carrier != target) soul_trap_free_unused(carrier);
    }
    souls->viewer = 0;
}

static void soul_trap_release_target(edict_t *target, vec2_t const *position, bool restore_world) {
    soulTrap_t *souls = G_GetSoulTrap(target);
    bool remove_asou;
    edict_t *item;
    uint32_t item_spawn;
    if (!target || !souls || !(target->aiflags & AI_SOUL_TRAPPED)) return;
    soul_trap_unlink(target);
    item = souls->item;
    item_spawn = souls->item_spawn_time;
    souls->item = NULL;
    souls->item_spawn_time = 0;
    if (item && item->inuse && item->spawn_time == item_spawn) {
        item_t *rec = G_GetItem(item);
        if (rec->soul_target == target && rec->soul_target_spawn_time == target->spawn_time) {
            rec->soul_target = NULL;
            rec->soul_target_spawn_time = 0;
            G_RemoveItem(item);
        }
    }
    remove_asou = souls->trapped_ability_added;
    souls->trapped_ability_added = false;
    if (restore_world && !M_IsDead(target)) {
        if (position) {
            target->s.origin2 = *position;
            target->s.origin.x = position->x;
            target->s.origin.y = position->y;
            target->s.origin.z = CM_GetHeightAtPoint(position->x, position->y);
        }
        target->s.renderfx &= ~RF_HIDDEN;
        target->svflags &= ~SVF_NOCLIENT;
        target->s.flags &= ~EF_NOT_SELECTABLE;
        if (target->stand) target->stand(target);
        gi.LinkEntity(target);
        if (target->s.flags & EF_FOW_BLOCKER) G_FowMarkBlockersDirty();
        if (G_UnitIsStructure(target)) CM_BakeStaticObstacles();
    }
    if (remove_asou && G_ActorHasSkill(target, "Asou"))
        G_ActorRemoveSkill(target, ID_SOUL_POSSESSION);
    soul_trap_free_unused(target);
}

static void soul_trap_release_carried(edict_t *carrier, vec2_t const *position, bool restore_world) {
    soulTrap_t *souls = G_GetSoulTrap(carrier);
    uint32_t guard = 0;
    if (!carrier || !souls) return;
    /* Releasing the last soul may free the carrier's record, so each pass re-reads it. */
    while ((souls = G_GetSoulTrap(carrier)) && souls->head && guard++ < globals.max_edicts) {
        edict_t *target = souls->head;
        uint32_t spawn_time = souls->head_spawn_time;
        if (!target->inuse || target->spawn_time != spawn_time || !soul_trap_valid_link(carrier, target)) {
            /* A retired/reused slot no longer owns the old list's next link. */
            souls->head = NULL;
            souls->head_spawn_time = 0;
            break;
        }
        soul_trap_release_target(target, position, restore_world && target != carrier);
    }
    soul_trap_remove_possession(carrier);
    soul_trap_free_unused(carrier);
}

static bool soul_trap_capture(edict_t *carrier, edict_t *target) {
    uint32_t const code = ID_SOUL_POSSESSION;
    if (!carrier || !carrier->inuse || M_IsDead(carrier) || !target || !target->inuse ||
        M_IsDead(target) || (target->aiflags & AI_SOUL_TRAPPED)) return false;
    /* A unit may be both carrier and target; the two records are distinct only when the edicts are. */
    soulTrap_t *carried = G_AddSoulTrap(carrier), *souls = G_AddSoulTrap(target);
    if (!G_ActorHasSkill(carrier, "Asou")) {
        if (!G_ActorAddSkill(carrier, code)) {
            fprintf(stderr, "Soul Trap: unable to add Asou possession state to carrier %.4s\n",
                    (cstring_t)&carrier->class_id);
            soul_trap_free_unused(target);
            soul_trap_free_unused(carrier);
            return false;
        }
        carried->possession_added = true;
    }
    if (target != carrier && !G_ActorHasSkill(target, "Asou")) {
        if (!G_ActorAddSkill(target, code)) {
            soul_trap_remove_possession(carrier);
            fprintf(stderr, "Soul Trap: unable to add Asou trapped state to target %.4s\n",
                    (cstring_t)&target->class_id);
            soul_trap_free_unused(target);
            soul_trap_free_unused(carrier);
            return false;
        }
        souls->trapped_ability_added = true;
    }
    souls->carrier = carrier;
    souls->carrier_spawn_time = carrier->spawn_time;
    souls->next = carried->head;
    souls->next_spawn_time = carried->head_spawn_time;
    carried->head = target;
    carried->head_spawn_time = target->spawn_time;
    souls->viewer = target->s.player;
    G_AddUnitForcedVisibility(carrier, souls->viewer);
    target->aiflags |= AI_SOUL_TRAPPED;
    S_SpellCancelChannel(target);
    G_ClearUnitOrderQueue(target);
    target->goalentity = target->combatentity = target->orders->resource_goal = NULL;
    if (target->stand) target->stand(target);
    target->s.renderfx |= RF_HIDDEN;
    target->svflags |= SVF_NOCLIENT;
    target->s.flags |= EF_NOT_SELECTABLE;
    if (target->s.flags & EF_FOW_BLOCKER) G_FowMarkBlockersDirty();
    if (G_UnitIsStructure(target)) CM_BakeStaticObstacles();
    gi.UnlinkEntity(target);
    FOR_LOOP(i, game.max_clients) {
        gameClient_t *client = game.clients + i;
        if (!client->connected || !(target->selected & G_ClientSelectionMask(client))) continue;
        G_DeselectEntity(client, target);
        G_SyncClientSelection(client);
    }
    target->selected = 0;
    G_InvalidateUnitShortcutsForUnit(target);
    return true;
}

/* AIso uses normal data-driven target filters; the target and carrier retain
 * identity while Asou owns release on death, explicit removal, or disposal. */
BZ_ABILITY_PROC(CAbilitySoulTrap) {
    if (!call || !call->item) return false;
    switch (msg) {
    case A_VALIDATE:
        return call->target && call->target->type == SPELL_TARGET_UNIT &&
            call->target->entity && call->target->entity->inuse &&
            !M_IsDead(call->target->entity) && !(call->target->entity->aiflags & AI_SOUL_TRAPPED);
    case A_EXECUTE:
        if (!call->target || call->target->type != SPELL_TARGET_UNIT ||
            !soul_trap_capture(ent, call->target->entity)) return false;
        if (call->source_item && call->source_item->inuse &&
            call->source_item->spawn_time == call->source_item_spawn_time) {
            item_t *rec = G_GetItem(call->source_item);
            if (rec->carrier == ent) {
                rec->soul_target = call->target->entity;
                rec->soul_target_spawn_time = call->target->entity->spawn_time;
            }
        }
        return true;
    default:
        return CAbilitySimpleSpell(ent, msg, call);
    }
}

static bool soul_trap_item_linked(edict_t const *carrier, edict_t const *item) {
    item_t *rec = G_ItemState(item);
    edict_t const *target;
    if (!carrier || !rec || !rec->soul_target) return false;
    target = rec->soul_target;
    soulTrap_t *souls = G_GetSoulTrap(target);
    return target->inuse && souls && target->spawn_time == rec->soul_target_spawn_time &&
        souls->item == item && souls->item_spawn_time == item->spawn_time &&
        soul_trap_valid_link(carrier, target);
}

static void soul_trap_finalize_consumed_item(edict_t *item) {
    edict_t *carrier, *target, *filled;
    item_t *rec = G_GetItem(item), *filled_rec;
    uint32_t carrier_spawn, target_spawn;
    int32_t slot;
    if (!item || !rec->soul_target) return;
    target = rec->soul_target;
    soulTrap_t *souls = G_GetSoulTrap(target);
    target_spawn = rec->soul_target_spawn_time;
    carrier = rec->pending_use_carrier;
    carrier_spawn = rec->pending_use_carrier_spawn_time;
    rec->soul_target = NULL;
    rec->soul_target_spawn_time = 0;
    if (!target->inuse || !souls || target->spawn_time != target_spawn || !(target->aiflags & AI_SOUL_TRAPPED) ||
        !carrier || !carrier->inuse || carrier->spawn_time != carrier_spawn || M_IsDead(carrier)) return;
    slot = rec->pending_use_slot;
    filled = slot >= 0 && slot < (int32_t)G_InventoryCapacity(carrier) ? G_InventoryItem(carrier, slot) : NULL;
    filled_rec = filled && filled->class_id == ID_FILLED_SOUL ? G_GetItem(filled) : NULL;
    if (filled_rec && !filled_rec->soul_target) {
        filled_rec->soul_target = target;
        filled_rec->soul_target_spawn_time = target_spawn;
        souls->item = filled;
        souls->item_spawn_time = filled->spawn_time;
        filled_rec->droppable_set = true;
        filled_rec->droppable = false;
        return;
    }
    if (!G_ItemData(ID_FILLED_SOUL)->file) {
        fprintf(stderr, "Soul Trap: ItemData row for filled item 'soul' is unresolved\n");
        return;
    }
    filled = SP_SpawnAtLocationNoBirth(ID_FILLED_SOUL, carrier->s.player, &carrier->s.origin2);
    if (!filled) return;
    filled_rec = G_GetItem(filled); /* The spawn attached the new item's record. */
    filled_rec->droppable_set = true;
    filled_rec->droppable = false;
    slot = rec->pending_use_slot;
    if (slot < 0 || slot >= (int32_t)G_InventoryCapacity(carrier) || G_InventoryItem(carrier, slot))
        slot = G_FindFreeInventorySlot(carrier);
    if (slot >= 0 && G_AddItemToSlotInternal(carrier, filled, (uint32_t)slot, false)) {
        filled_rec->soul_target = target;
        filled_rec->soul_target_spawn_time = target_spawn;
        souls->item = filled;
        souls->item_spawn_time = filled->spawn_time;
    } else {
        fprintf(stderr, "Soul Trap: could not place filled Soul in carrier inventory\n");
        G_RemoveItem(filled);
    }
}

BZ_ABILITY_PROC(CAbilitySoulTrapped) {
    soulTrap_t *souls = G_GetSoulTrap(ent);
    switch (msg) {
    case A_ITEM_PREVENT_DROP:
        return call && call->source_item && soul_trap_item_linked(ent, call->source_item);
    case A_ITEM_FINALIZE:
        if (call && call->source_item && call->source_item->inuse &&
            call->source_item->spawn_time == call->source_item_spawn_time &&
            G_GetItem(call->source_item)->pending_use_carrier == ent)
            soul_trap_finalize_consumed_item(call->source_item);
        return true;
    case A_ITEM_SCRIPT_REMOVE: {
        edict_t *item = call ? call->source_item : NULL;
        item_t *rec = G_GetItem(item);
        if (!soul_trap_item_linked(ent, item) || rec->carrier != ent ||
            rec->inventory_slot < 0 || rec->inventory_slot >= MAX_INVENTORY ||
            G_InventoryItem(ent, rec->inventory_slot) != item) return false;
        return G_DetachItemAtScripted(ent, (uint32_t)rec->inventory_slot);
    }
    case A_ITEM_SCRIPT_REATTACH: {
        edict_t *item = call ? call->source_item : NULL;
        item_t *rec = G_GetItem(item);
        int32_t slot;
        if (!soul_trap_item_linked(ent, item) || rec->carrier != ent ||
            rec->inventory_slot != -1 || rec->in_world) return false;
        slot = G_FindFreeInventorySlot(ent);
        return slot >= 0 && G_ReattachItemAtScripted(ent, item, (uint32_t)slot);
    }
    case A_DEATH:
        if (ent && souls && souls->head) soul_trap_release_carried(ent, &ent->s.origin2, true);
        souls = G_GetSoulTrap(ent); /* The carried release may have freed the record. */
        if (ent && souls && (ent->aiflags & AI_SOUL_TRAPPED)) soul_trap_release_target(ent, NULL, false);
        return true;
    case A_DISABLE:
        if (ent && souls && souls->head) soul_trap_release_carried(ent, &ent->s.origin2, true);
        souls = G_GetSoulTrap(ent); /* The carried release may have freed the record. */
        if (ent && souls && (ent->aiflags & AI_SOUL_TRAPPED)) soul_trap_release_target(ent, &ent->s.origin2, true);
        return true;
    case A_UNIT_REMOVE:
        if (ent && souls && souls->head) soul_trap_release_carried(ent, &ent->s.origin2, true);
        souls = G_GetSoulTrap(ent); /* The carried release may have freed the record. */
        if (ent && souls && (ent->aiflags & AI_SOUL_TRAPPED)) {
            souls->trapped_ability_added = false;
            soul_trap_release_target(ent, NULL, false);
        }
        return true;
    default:
        return CAbilityPassive(ent, msg, call);
    }
}

static bool item_heal_apply(edict_t *target, uint32_t code, uint32_t level) {
    float const amount = S_SpellData(code, level, 1);
    if (!S_SpellIsAliveTarget(target) || amount <= 0.0f || target->health.value >= target->health.max_value)
        return false;
    S_SpellHeal(target, amount);
    G_SpawnAbilityEffectTarget(code, WC3_EFFECT_TARGET, 0, target, NULL, true);
    return true;
}

BZ_ABILITY_PROC(CAbilityItemHeal) {
    if (msg == A_ITEM_USE && call && call->item)
        return item_heal_apply(item_use_caster(ent, call), call->item->code, 1u);
    if (msg == A_VALIDATE && call && call->item)
        return S_SpellIsAliveTarget(ent) && S_SpellData(call->item->code, S_SpellLevel(ent, call->item->code), 1) > 0.0f &&
            ent->health.value < ent->health.max_value;
    if (msg == A_EXECUTE && call && call->item)
        return item_heal_apply(ent, call->item->code, S_SpellLevel(ent, call->item->code));
    return CAbilitySimpleSpell(ent, msg, call);
}

/* Potion of Restoration (AIre) directly restores its authored health and mana
 * to the caster. It is distinct from AIra's area powerup behavior. */
static bool item_restore_apply(edict_t *target, uint32_t code, uint32_t level) {
    float const health = S_SpellData(code, level, 1);
    float const mana = S_SpellData(code, level, 2);
    bool changed = false;

    if (!S_SpellIsAliveTarget(target) || health < 0.0f || mana < 0.0f ||
        (target->health.value >= target->health.max_value &&
         target->mana.value >= target->mana.max_value)) return false;
    if (health > 0.0f && target->health.value < target->health.max_value) {
        S_SpellHeal(target, health);
        changed = true;
    }
    if (mana > 0.0f && target->mana.value < target->mana.max_value) {
        target->mana.value = MIN(target->mana.max_value, target->mana.value + mana);
        changed = true;
    }
    if (changed) G_SpawnAbilityEffectTarget(code, WC3_EFFECT_TARGET, 0, target, NULL, true);
    return changed;
}

BZ_ABILITY_PROC(CAbilityItemRestore) {
    if (msg == A_ITEM_USE && call && call->item)
        return item_restore_apply(item_use_caster(ent, call), call->item->code, 1u);
    if (msg == A_VALIDATE && call && call->item)
        return S_SpellIsAliveTarget(ent) &&
            (ent->health.value < ent->health.max_value || ent->mana.value < ent->mana.max_value ||
             S_SpellUnitCost(ent, call->item->code, S_SpellLevel(ent, call->item->code)) > 0.0f);
    if (msg == A_EXECUTE && call && call->item)
        return item_restore_apply(ent, call->item->code, S_SpellLevel(ent, call->item->code));
    return CAbilitySimpleSpell(ent, msg, call);
}

static bool item_retraining_can(edict_t const *hero) {
    if (!hero || !G_UnitIsHero(hero) || !hero->unit_state) return false;
    FOR_LOOP(i, MAX_HERO_ABILITIES)
        if (hero->unit_state->ranks[i].level > 0 && G_HeroHasCandidateSkill(hero, hero->unit_state->ranks[i].code))
            return true;
    return false;
}

BZ_ABILITY_PROC(CAbilityItemRetraining) {
    if (msg == A_ITEM_USE) {
        edict_t *hero = item_use_caster(ent, call);
        return hero && G_HeroRetrainSkills(hero);
    }
    if (msg == A_VALIDATE) return item_retraining_can(ent);
    if (msg == A_EXECUTE) return ent && G_HeroRetrainSkills(ent);
    return CAbilitySimpleSpell(ent, msg, call);
}

static bool item_invis_apply(edict_t *target, uint32_t code, uint32_t level) {
    abilityLevel_t const *row = G_AbilityLevel(code, level);
    cstring_t const buff = row ? row->buffID : NULL;
    float const duration = target ? S_SpellHeroDuration(code, level, target) : 0.0f;
    bool has_status_slot;

    if (!S_SpellIsAliveTarget(target) || duration <= 0.0f || !buff || strlen(buff) != 4)
        return false;
    has_status_slot = unit_findstatus(target, *((uint32_t const *)buff)) != NULL;
    if (!has_status_slot) {
        FOR_LOOP(i, target->unit_state ? MAX_UNIT_STATUSES : 0)
            if (!target->unit_state->statuses[i].level) { has_status_slot = true; break; }
    }
    if (!has_status_slot) return false;

    target->s.renderfx |= RF_HIDDEN;
    {
        heroabilitystatus_t *status = S_SpellApplyTimedStatus(target, buff, level, duration);
        if (status) {
            status->data = code;
            /* The timed buff owns its persistent TargetArt; expiry, dispel and
             * refresh use the common status-effect lifecycle. */
            unit_status_enabletargetart(target, status, "origin");
            return true;
        }
    }
    if (!S_UnitHasTemporaryInvisibility(target, NULL)) {
        fprintf(stderr, "WC3 invisibility item: authored status %.4s missing after use on unit %u\n",
                buff, target->s.number);
        target->s.renderfx &= ~RF_HIDDEN;
    }
    return false;
}

BZ_ABILITY_PROC(CAbilityItemInvis) {
    switch (msg) {
    case A_ITEM_USE:
        return call && call->item && item_invis_apply(item_use_caster(ent, call), call->item->code, 1u);
    case A_EXECUTE:
        return call && call->item && item_invis_apply(ent, call->item->code, S_SpellLevel(ent, call->item->code));
    case A_STATUS_REMOVE:
        if (ent && call && call->status.slot &&
            !S_UnitHasTemporaryInvisibility(ent, call->status.slot))
            ent->s.renderfx &= ~RF_HIDDEN;
        return true;
    default:
        return CAbilitySimpleSpell(ent, msg, call);
    }
}

/* Potion of Invulnerability (AIvu). The Bvul timed status contributes the
 * invulnerable state without clearing any other invulnerability source when
 * the potion expires, gets dispelled, or is overwritten. */
static bool item_invul_apply(edict_t *unit, uint32_t code, uint32_t level) {
    cstring_t buff;
    float duration;
    heroabilitystatus_t *status;
    if (!S_SpellIsAliveTarget(unit)) return false;
    buff = S_SpellBuffId(code, level);
    duration = S_SpellHeroDuration(code, level, unit);
    if (!buff || strlen(buff) < 4 || duration <= 0.0f) return false;
    status = S_SpellApplyTimedTargetStatus(unit, code, level, buff, duration);
    if (!status) return false; /* Full status table must not consume the potion. */
    G_InvalidateUnitInfoPanel(unit);
    return true;
}

BZ_ABILITY_PROC(CAbilityItemInvul) {
    if (msg == A_ITEM_USE && call && call->item)
        return item_invul_apply(item_use_caster(ent, call), call->item->code, 1u);
    if (msg == A_EXECUTE && call && call->item)
        return item_invul_apply(ent, call->item->code, S_SpellLevel(ent, call->item->code));
    return CAbilitySimpleSpell(ent, msg, call);
}

/* Vampiric Potion (AIpv) and custom unit/hero aliases (e.g. aite=0): DataA adds
 * flat attack damage and DataB grants life steal against authored targs (stock
 * organic enemies) for Dur/HeroDur seconds under BuffID (stock BIpv). */
static bool item_vampirism_apply(edict_t *unit, uint32_t code, uint32_t level) {
    cstring_t buff;
    float duration, damage_bonus, life_steal;
    heroabilitystatus_t *status;
    uint32_t slot = 0;
    if (!S_SpellIsAliveTarget(unit)) return false;
    buff = S_SpellBuffId(code, level);
    if (!buff || strlen(buff) < 4) buff = "BIpv";
    duration = S_SpellHeroDuration(code, level, unit);
    if (duration <= 0.0f) return true;
    status = S_SpellApplyTimedStatusFromAbility(unit, code, level, buff, duration);
    if (!status) return false;
    damage_bonus = S_SpellData(code, level, 1);
    life_steal = S_SpellData(code, level, 2);
    if (damage_bonus != 0.0f)
        unit_status_setmodifier(status, slot++, &MAKE(wc3_status_modifier_t,
            .type = WC3_STATUS_MOD_ATTACK_DAMAGE_FLAT, .policy = WC3_STATUS_MOD_ADD,
            .value = damage_bonus, .owner = WC3_STATUS_MOD_OWNER_AUTHORED));
    if (life_steal > 0.0f)
        unit_status_setmodifier(status, slot++, &MAKE(wc3_status_modifier_t,
            .type = WC3_STATUS_MOD_LIFE_STEAL_PERCENT, .family = G_AbilityCode(code),
            .policy = WC3_STATUS_MOD_STRONGEST_POSITIVE,
            .value = life_steal, .owner = WC3_STATUS_MOD_OWNER_AUTHORED));
    G_InvalidateUnitInfoPanel(unit);
    return true;
}

BZ_ABILITY_PROC(CAbilityItemVampirism) {
    if (msg == A_ITEM_USE && call && call->item)
        return item_vampirism_apply(item_use_caster(ent, call), call->item->code, 1);
    if (msg == A_EXECUTE && call && call->item)
        return item_vampirism_apply(ent, call->item->code, S_SpellLevel(ent, call->item->code));
    return CAbilitySimpleSpell(ent, msg, call);
}

static bool item_mana_restore_apply(edict_t *target, uint32_t code, uint32_t level) {
    float const amount = S_SpellData(code, level, 1);
    if (!target || amount <= 0.0f || target->mana.value >= target->mana.max_value) return false;
    target->mana.value = MIN(target->mana.max_value, target->mana.value + amount);
    G_SpawnAbilityEffectTarget(code, WC3_EFFECT_TARGET, 0, target, NULL, true);
    return true;
}

BZ_ABILITY_PROC(CAbilityItemManaRestore) {
    if (msg == A_ITEM_USE && call && call->item)
        return item_mana_restore_apply(item_use_caster(ent, call), call->item->code, 1u);
    if (msg == A_VALIDATE && call && call->item)
        return S_SpellIsAliveTarget(ent) && S_SpellData(call->item->code, S_SpellLevel(ent, call->item->code), 1) > 0.0f &&
            (ent->mana.value < ent->mana.max_value ||
             S_SpellUnitCost(ent, call->item->code, S_SpellLevel(ent, call->item->code)) > 0.0f);
    if (msg == A_EXECUTE && call && call->item)
        return item_mana_restore_apply(ent, call->item->code, S_SpellLevel(ent, call->item->code));
    return CAbilitySimpleSpell(ent, msg, call);
}

/* Sacrificial Skull (Ablp) adds authored loose Blight at a selected point. */
BZ_ABILITY_PROC(CAbilityItemBlight) {
    if (msg == A_VALIDATE) {
        spellTarget_t const *target = call ? call->target : NULL;
        return call && call->item && target && target->type == SPELL_TARGET_POINT &&
               S_SpellNumber(call->item->code, ABILITY_NUMBER_AREA, 1) > 0.0f;
    }
    if (msg == A_EXECUTE) {
        spellTarget_t const *target = call ? call->target : NULL;
        float const radius = call && call->item ?
            S_SpellNumber(call->item->code, ABILITY_NUMBER_AREA, 1) : 0.0f;
        bool const creates_blight = call && call->item && S_SpellData(call->item->code, 1, 2) != 0.0f;
        if (!target || target->type != SPELL_TARGET_POINT || !(radius > 0.0f) || !creates_blight) return false;
        G_SetBlightRadius(&target->point, radius, creates_blight);
        return true;
    }
    return CAbilitySimpleSpell(ent, msg, call);
}

/* Scroll of Life Regen (AIsl) and Lesser Clarity Potion (AIpl) share the
 * authored AIrg regeneration family. DataA/Duration restore life; DataB/Dur
 * restore mana. Statuses keep ticking independently of the item's lifetime. */
#define ITEM_REGEN_TICK_MS 1000u
#define ITEM_REGEN_SCROLL MAKEFOURCC('A','I','s','l')
#define ITEM_REGEN_SALVE MAKEFOURCC('A','I','r','l')
#define ITEM_REGEN_LIFE_BUFF MAKEFOURCC('B','I','r','l')

/* Both stock life restorers use the second AIrg token. Single-token rows keep their own buff. */
static cstring_t item_life_buff(uint32_t code, uint32_t level) {
    if (code != ITEM_REGEN_SCROLL && code != ITEM_REGEN_SALVE) return NULL;
    cstring_t const buff = S_SpellBuffToken(S_SpellBuffId(code, level), 1);
    return buff && FS_SLKKey(buff) == ITEM_REGEN_LIFE_BUFF ? buff : NULL;
}

static bool item_regeneration_ability(uint32_t code) {
    return G_AbilityCode(code) == MAKEFOURCC('A','I','r','g') ||
           code == ITEM_REGEN_SCROLL || code == MAKEFOURCC('A','I','p','l') ||
           code == MAKEFOURCC('A','I','r','l') || code == MAKEFOURCC('A','I','p','r') ||
           (code >= MAKEFOURCC('A','I','p','1') && code <= MAKEFOURCC('A','I','p','6'));
}
static bool item_regeneration_unit_target(uint32_t code) {
    return code == ITEM_REGEN_SALVE || (S_SpellRange(code, 1) > 0.0f && S_SpellData(code, 1, 4) == 0.0f);
}
static bool item_replenishment_potion(uint32_t code) {
    return code >= MAKEFOURCC('A','I','p','1') && code <= MAKEFOURCC('A','I','p','4');
}
/* Clarity's first mana arrives on the timer (#2535), so its last pulse falls at expiry too. */
static bool item_delayed_potion(uint32_t code) {
    return code == MAKEFOURCC('A','I','p','r') || item_replenishment_potion(code);
}
static bool item_regeneration_self_only(uint32_t code) {
    abilityLevel_t const *row = G_AbilityLevel(code, 1);
    return code == MAKEFOURCC('A','I','p','l') || code == MAKEFOURCC('A','I','p','r') ||
           item_replenishment_potion(code) || (row && row->area <= 0.0f);
}
static void item_regeneration_end(edict_t *target, heroabilitystatus_t *status) {
    if (!target || !status || !status->level) return;
    unit_removestatus(target, status, STATUS_REMOVE_SCRIPT);
}
static void item_regeneration_pulse(edict_t *target, uint32_t code, uint32_t level) {
    float const duration = S_SpellHeroDuration(code, level, target);
    float const health = S_SpellData(code, level, 1);
    float const mana = S_SpellData(code, level, 2);
    if (!(duration > 0.0f)) return;
    if (health > 0.0f) S_SpellHeal(target, health / duration);
    if (mana > 0.0f) {
        target->mana.value = MIN(target->mana.max_value, target->mana.value + mana / duration);
        G_InvalidateUnitInfoPanel(target);
    }
}

static bool item_regeneration_unit_cast(edict_t *ent, abilityMsg_t msg, abilityCall_t const *call) {
    edict_t *target = call->target->type == SPELL_TARGET_UNIT ? call->target->entity : NULL;
    uint32_t const code = call->item->code;
    uint32_t const rank = MAX(1u, S_SpellLevel(ent, code));
    cstring_t const life = item_life_buff(code, rank);
    cstring_t buff = life ? life : S_SpellBuffToken(S_SpellBuffId(code, rank), 0);
    abilityLevel_t const *row = G_AbilityLevel(code, rank);
    float const duration = S_SpellHeroDuration(code, rank, target);
    if (!buff) buff = "BIrg";
    if (!target || !row || !(duration > 0.0f) ||
        !S_SpellIsAliveTarget(target) || !S_SpellIsFriend(ent, target) ||
        !S_SpellAllowsTarget(code, ent, target)) return false;
    if (msg == A_VALIDATE) return target->health.value < target->health.max_value;
    heroabilitystatus_t *status = S_SpellApplyTimedTargetStatus(target, code, rank, buff, duration);
    if (!status) return false;
    status->data = code;
    status->source_ability = code;
    status->rank = rank;
    status->source = target;
    status->source_spawn_time = target->spawn_time;
    status->next_tick = G_Time() + ITEM_REGEN_TICK_MS;
    if (!life) item_regeneration_pulse(target, code, rank);
    G_SpawnAbilityEffectTarget(code, WC3_EFFECT_TARGET, 0, target, NULL, true);
    return true;
}

static bool item_regeneration_area_cast(edict_t *ent, abilityMsg_t msg, abilityCall_t const *call) {
    bool const check = msg == A_VALIDATE;
    edict_t *caster = msg == A_ITEM_USE ? item_use_caster(ent, call) : ent;
    uint32_t const code = call->item->code;
    uint32_t const rank = msg == A_ITEM_USE ? 1u : MAX(1u, S_SpellLevel(ent, code));
    cstring_t const scroll_buff = code == ITEM_REGEN_SCROLL ? item_life_buff(code, rank) : NULL;
    cstring_t buff = code == MAKEFOURCC('A','I','p','l') ? "BIrg" : S_SpellBuffToken(S_SpellBuffId(code, rank), 0);
    float const duration = caster ? S_SpellHeroDuration(code, rank, caster) : 0.0f;
    abilityLevel_t const *row = G_AbilityLevel(code, rank);
    /* AIrg children can omit BuffID in older/classic datasets. */
    if (scroll_buff) buff = scroll_buff;
    if (!buff) buff = "BIrg";
    if (!caster || !(duration > 0.0f) || !row || !(row->area >= 0.0f)) return false;
    if (check) {
        bool const allow_full = S_SpellData(code, rank, 3) != 0.0f;
        float const hp = S_SpellData(code, rank, 1), mp = S_SpellData(code, rank, 2);
        /* Retail 1.29.2 refuses self-only mana/HP potions at full resource when DataC (Allow When Full) is 0. */
        if (item_regeneration_self_only(code) && !allow_full && !call->source_item &&
            code != MAKEFOURCC('A','I','p','r') &&
            (hp <= 0.0f || caster->health.value >= caster->health.max_value) &&
            (mp <= 0.0f || caster->mana.value >= caster->mana.max_value)) return false;
        return true;
    }
    /* Fix (#2302): Area counts the unit's collision (S_SpellInArea), as in 1.29.2: area-items.j's Footmen at
     * Area + 30 were taken, at + 40 not. Ours measured the centre. */
    FILTER_EDICTS(target, S_SpellIsAliveTarget(target) &&
                 S_SpellAllowsAreaTarget(code, caster, target) &&
                 S_SpellIsFriend(caster, target) &&
                 (item_regeneration_self_only(code) ? target == caster : S_SpellInArea(target, &caster->s.origin2, row->area))) {
        heroabilitystatus_t const *previous = scroll_buff ? unit_findstatus(target, ITEM_REGEN_LIFE_BUFF) : NULL;
        uint32_t const next_tick = previous && previous->source_ability == code &&
            previous->timestamp > G_Time() ? previous->next_tick : 0;
        heroabilitystatus_t *status = S_SpellApplyTimedTargetStatus(target, code, rank, buff, duration);
        if (!status) continue;
        status->data = code;
        status->source_ability = code;
        status->rank = rank;
        /* The regeneration outlives the consumed item and its carrier. */
        status->source = target;
        status->source_spawn_time = target->spawn_time;
        status->next_tick = next_tick ? next_tick : G_Time() + ITEM_REGEN_TICK_MS;
        if (!scroll_buff && !item_delayed_potion(code)) item_regeneration_pulse(target, code, rank);
    }
    return true;
}

BZ_ABILITY_PROC(CAbilityItemRegeneration) {
    if ((msg == A_VALIDATE || msg == A_EXECUTE) && call && call->item && call->target &&
        item_regeneration_unit_target(call->item->code))
        return item_regeneration_unit_cast(ent, msg, call);
    if (msg == A_STATUS_REMOVE && call && call->status.reason == STATUS_REMOVE_EXPIRE && call->status.slot) {
        heroabilitystatus_t *status = call->status.slot;
        bool const life = status->code == ITEM_REGEN_LIFE_BUFF && item_life_buff(status->source_ability, status->rank);
        if ((life || item_delayed_potion(status->source_ability)) && status->timestamp &&
            status->timestamp <= G_Time() && !M_IsDead(ent)) {
            /* The last pulse lands at expiry for scrolls, salves and delayed potions. The sweep expires it
             * before dispatching ticks. A refresh off phase only pays the pulses that were due by expiry. */
            while (unit_status_take_due_tick(status, ITEM_REGEN_TICK_MS, status->timestamp - 1u))
                item_regeneration_pulse(ent, status->source_ability, status->rank);
            if (status->next_tick == status->timestamp)
                item_regeneration_pulse(ent, status->source_ability, status->rank);
            return true;
        }
    }
    if (msg == A_STATUS_TICK && call && call->status.slot) {
        heroabilitystatus_t *status = call->status.slot;
        uint32_t const code = status->source_ability ? status->source_ability : status->data;
        uint32_t const rank = status->rank ? status->rank : MAX(1u, status->level);
        /* Status expiration is processed before a final deadline in the
         * generic sweep. Resolve that due pulse at its exact expiry first. */
        if (status->timestamp && status->timestamp <= G_Time() &&
            unit_status_take_due_tick(status, ITEM_REGEN_TICK_MS, status->timestamp - 1u)) {
            item_regeneration_pulse(ent, code, rank);
            return true;
        }
    }
    if (msg == A_DAMAGED && ent && call && call->entity && ent->unit_state) {
        bool interrupted = false;
        FOR_LOOP(i, MAX_UNIT_STATUSES) {
            heroabilitystatus_t *status = ent->unit_state->statuses + i;
            bool const life = status->code == ITEM_REGEN_LIFE_BUFF &&
                (status->source_ability == ITEM_REGEN_SCROLL || status->source_ability == ITEM_REGEN_SALVE);
            if (!status->level || (!life && status->code != MAKEFOURCC('B','I','r','g')) ||
                !item_regeneration_ability(status->source_ability)) continue;
            item_regeneration_end(ent, status);
            interrupted = true;
        }
        return interrupted;
    }
    if (msg == A_STATUS_TICK && call && call->status.slot) {
        heroabilitystatus_t *status = call->status.slot;
        uint32_t const code = status->source_ability ? status->source_ability : status->data;
        uint32_t const rank = status->rank ? status->rank : MAX(1u, status->level);
        while (unit_status_take_due_tick(status, ITEM_REGEN_TICK_MS, G_Time()))
            item_regeneration_pulse(ent, code, rank);
        return true;
    }
    if ((msg == A_VALIDATE || msg == A_ITEM_USE || msg == A_EXECUTE) && call && call->item)
        return item_regeneration_area_cast(ent, msg, call);
    return CAbilitySimpleSpell(ent, msg, call);
}

/* World powerups target the collecting unit; ordinary carried item use keeps
 * the existing selected-unit client contract. Never read a client from a
 * server-side collector. */
static edict_t *item_stat_recipient(edict_t *ent) {
    if (!ent) return NULL;
    return ent->client ? G_GetMainSelectedUnit(ent->client) : ent;
}

BZ_ABILITY_PROC(CAbilityMaxLifeMod) {
    if (msg != A_ITEM_USE) return false;
    edict_t *target = item_stat_recipient(ent);
    uint32_t code = call && call->item ? call->item->code : ID_ITEM_LIFE_GAIN;
    float amount = S_SpellData(code, 1, 1);

    if (!target || amount <= 0) {
        return false;
    }
    target->health.max_value += amount;
    G_AddHealth(target, amount);
    G_SpawnAbilityEffectTarget(code, WC3_EFFECT_TARGET, 0, target, NULL, true);
    return true;
}

/* AIaa: a powerup that adds DataA to the base damage of both weapons for good, the way a tome adds attributes. */
BZ_ABILITY_PROC(CAbilityAttackMod) {
    if (msg != A_ITEM_USE) return false;
    edict_t *target = item_stat_recipient(ent);
    uint32_t code = call && call->item ? call->item->code : 0;
    float amount = S_SpellData(code, 1, 1);
    if (!target || !amount) return false;
    G_ApplyPermanentAttackDamageBonus(target, amount);
    G_SpawnAbilityEffectTarget(code, WC3_EFFECT_TARGET, 0, target, NULL, true);
    return true;
}

/* WarSmash: CAbilityItemPermanentStatGain.checkBeforeQueue
 * Permanently adds to hero base stats, consumes the item. */
BZ_ABILITY_PROC(CAbilityStrengthMod) {
    if (msg != A_ITEM_USE) return false;
    edict_t *target = item_stat_recipient(ent);
    uint32_t code = call && call->item ? call->item->code : 0;
    int32_t const str = (int32_t)S_SpellData(code, 1, 3);
    int32_t const agi = (int32_t)S_SpellData(code, 1, 1);
    int32_t const intel = (int32_t)S_SpellData(code, 1, 2);
    doodadHero_t *hero;

    if (!target || !G_UnitIsHero(target)) {
        return false;
    }
    /* The gain is also recorded in perm_*: G_HeroApplyLevel rebuilds the attributes on every level-up, and it used to
     * drop a tome added only to str/agi/intel at the next level. */
    hero = &target->unit_state->hero;
    hero->perm_str += str; hero->perm_agi += agi; hero->perm_intel += intel;
    hero->str = (uint32_t)MAX(0, (int32_t)hero->str + str);
    hero->agi = (uint32_t)MAX(0, (int32_t)hero->agi + agi);
    hero->intel = (uint32_t)MAX(0, (int32_t)hero->intel + intel);
    G_RecomputeHeroStats(target);
    G_SpawnAbilityEffectTarget(code, WC3_EFFECT_TARGET, 0, target, NULL, true);
    return true;
}

/* WarSmash: CAbilityItemExperienceGain — grants XP. */
BZ_ABILITY_PROC(CAbilityExperienceMod) {
    if (msg != A_ITEM_USE) return false;
    edict_t *target = item_stat_recipient(ent);
    uint32_t code = call && call->item ? call->item->code : ID_ITEM_XP_GAIN;
    uint32_t amount = (uint32_t)S_SpellData(code, 1, 1);

    if (!target || !G_UnitIsHero(target) || amount == 0) {
        return false;
    }
    G_HeroSetXP(target, target->unit_state->hero.xp + amount);
    G_SpawnAbilityEffectTarget(code, WC3_EFFECT_TARGET, 0, target, NULL, true);
    return true;
}

/* 3.0's Tome of Talent. */
BZ_ABILITY_PROC(CAbilityTalentPoint) {
    if (msg != A_ITEM_USE) return false;
    edict_t *target = item_stat_recipient(ent);
    uint32_t const code = call && call->item ? call->item->code : 0;
    if (!target || !G_UnitIsHero(target)) return false;
    G_GrantTalentPoints(target, (int32_t)S_SpellData(code, 1, 1));
    G_SpawnAbilityEffectTarget(code, WC3_EFFECT_TARGET, 0, target, NULL, true);
    return true;
}

/* WarSmash: CAbilityItemLevelGain — grants hero level. */
BZ_ABILITY_PROC(CAbilityLevelMod) {
    if (msg != A_ITEM_USE) return false;
    edict_t *target = item_stat_recipient(ent);
    uint32_t code = call && call->item ? call->item->code : ID_ITEM_LEVEL_GAIN;
    uint32_t levels = (uint32_t)S_SpellData(code, 1, 1);

    if (!target || !G_UnitIsHero(target) || levels == 0) {
        return false;
    }
    uint32_t target_level = MIN(target->unit_state->hero.level + levels, G_MaxHeroLevel());
    uint32_t target_xp = G_HeroXPForLevel(target_level);
    if (target_xp <= target->unit_state->hero.xp) {
        return false;
    }
    G_HeroSetXP(target, target_xp);
    G_SpawnAbilityEffectTarget(code, WC3_EFFECT_TARGET, 0, target, NULL, true);
    return true;
}

/* Figurine items and Book of the Dead share AIfs. Most figurines author one
 * summoned unit in DataC; Book of the Dead authors two unit types in DataC/D
 * with their counts in DataA/B. Fix (#3078): each unit's summon triggers run before the next is made, as in 1.29.2
 * (enter-ways.j, case "figurine"); all were made first, so a trigger that counts or removes them saw them all. */
static bool item_figurine_apply(edict_t *target, uint32_t code, uint32_t level) {
    uint32_t first_unit = S_SpellDataId(code, level, 3);
    uint32_t second_unit = S_SpellDataId(code, level, 4);
    uint32_t first_count, second_count, total_count, summoned = 0;
    float const duration = S_SpellDuration(code, level, false);

    /* Later/custom figurine rows may use the dedicated UnitID field. */
    if (!first_unit) first_unit = S_SpellUnitId(code, level);
    first_count = first_unit ? (uint32_t)MIN(32.0f, MAX(1.0f, S_SpellData(code, level, 1))) : 0;
    second_count = second_unit ? (uint32_t)MIN(32.0f, MAX(0.0f, S_SpellData(code, level, 2))) : 0;
    total_count = first_count + second_count;
    if (!target || !total_count) return false;

    FOR_LOOP(i, total_count) {
        uint32_t const unit_id = i < first_count ? first_unit : second_unit;
        edict_t *summon = S_SummonAbilityAhead(target, code, unit_id, duration);
        if (!summon) continue;
        G_SpawnAbilityEffectTarget(code, WC3_EFFECT_TARGET, 0, summon, NULL, true);
        summoned++;
        G_RunEventsNow();
    }
    return summoned != 0;
}

BZ_ABILITY_PROC(CAbilityFigurineSkeleton) {
    if (msg == A_ITEM_USE && call && call->item)
        return item_figurine_apply(item_use_caster(ent, call), call->item->code, 1u);
    if (msg == A_EXECUTE && call && call->item)
        return item_figurine_apply(ent, call->item->code, S_SpellLevel(ent, call->item->code));
    return CAbilitySimpleSpell(ent, msg, call);
}

/* Item-use recipient: a client's selection, the acquiring unit, or the item carrier. */
static edict_t *item_use_caster(edict_t *ent, abilityCall_t const *call) {
    if (ent && ent->client) return G_GetMainSelectedUnit(ent->client);
    if (ent && ent->inuse && ent->targtype != TARG_ITEM) return ent;
    item_t const *rec = G_ItemState(call ? call->source_item : NULL);
    return rec ? rec->carrier : NULL;
}

/* Choose uniformly from valid critters authored for the map's main tileset.
 * Tileset-specific membership comes from UnitBalance.tilesets; '*' means all. */
static uint32_t item_random_tileset_critter(char tileset) {
    uint32_t selected = 0, count = 0;
    if (!tileset) return 0;
    FOR_LOOP(i, g_UnitDataCount) {
        UnitData_t const *unit = g_UnitData + i;
        UnitBalance_t const *balance;
        cstring_t tilesets;
        if (!unit->id || !unit->valid || !unit->race || strcasecmp(unit->race, "critters")) continue;
        balance = G_UnitBalance(unit->id);
        tilesets = balance->tilesets && *balance->tilesets ? balance->tilesets : G_UnitUI(unit->id)->tilesets;
        if (balance->id != unit->id || !tilesets || !*tilesets ||
            (!strchr(tilesets, tileset) && !strchr(tilesets, '*'))) continue;
        if ((uint32_t)G_Rand() % ++count == 0) selected = unit->id;
    }
    return selected;
}

static bool sanctuary_id_is_townhall(uint32_t unit_id) {
    return unit_id && G_UnitRowsHaveClassification(G_UnitBalance(unit_id), G_UnitData(unit_id), "townhall");
}

/* Town hall profile upgrade chains provide an authored tier order. Return the
 * number of remaining TownHall forms so the terminal form wins selection. */
static uint32_t sanctuary_townhall_upgrade_depth(uint32_t unit_id, uint32_t depth) {
    cstring_t upgrades;
    uint32_t remaining = 0;
    if (!unit_id || depth >= 8 || !(upgrades = G_UnitProfile(unit_id)->upgrade) || !*upgrades) return 0;
    PARSE_LIST(upgrades, token, parse_segment) {
        uint32_t next = FS_SLKKey(token);
        if (sanctuary_id_is_townhall(next))
            remaining = MAX(remaining, 1u + sanctuary_townhall_upgrade_depth(next, depth + 1));
    }
    return remaining;
}

/* Retail 1.29.2: pick the owner's highest-tier completed UNIT_TYPE_TOWNHALL,
 * breaking ties by nearest distance to the teleported unit (#2779). */
static edict_t *sanctuary_highest_townhall(uint32_t player, vec2_t const *from) {
    edict_t *best = NULL;
    uint32_t best_depth = UINT32_MAX;
    float best_dist = FLT_MAX;
    FILTER_EDICTS(hall, hall->s.player == player && S_SpellIsAliveTarget(hall) &&
                  S_UnitIsTownHall(hall) && !G_GetConstruction(hall) && !G_UnitHasFlag(hall, UNIT_FLAG_TRAINING)) {
        uint32_t const remaining = sanctuary_townhall_upgrade_depth(hall->class_id, 0);
        float const dist = from ? Vector2_distance(&hall->s.origin2, from) : 0.0f;
        if (!best || remaining < best_depth ||
            (remaining == best_depth && (dist < best_dist || (dist == best_dist && hall->s.number < best->s.number)))) {
            best = hall;
            best_depth = remaining;
            best_dist = dist;
        }
    }
    return best;
}

#define SANCTUARY_TICK_MS 1000u
static void sanctuary_heal_tick(edict_t *target, heroabilitystatus_t *status) {
    float const amount = S_SpellData(status->source_ability, status->rank, 1);
    if (amount > 0.0f && target->health.value < target->health.max_value)
        S_SpellHeal(target, MIN(amount, target->health.max_value - target->health.value));
}

/* Staff of Sanctuary sends a friendly target to the user's highest-tier
 * completed town hall, then owns BNsa's immobility and authored healing ticks. */
BZ_ABILITY_PROC(CAbilityItemSanctuary) {
    abilityitem_t const *spell = call ? call->item : NULL;
    if (msg == A_UPDATE && ent && !M_IsDead(ent) && ent->unit_state) {
        bool updated = false;
        FOR_LOOP(i, MAX_UNIT_STATUSES) {
            heroabilitystatus_t *status = ent->unit_state->statuses + i;
            if (!status->level || status->code != MAKEFOURCC('B','N','s','a') ||
                G_AbilityCode(status->source_ability) != MAKEFOURCC('A','N','s','a')) continue;
            updated = true;
            while (unit_status_take_due_tick(status, SANCTUARY_TICK_MS, G_Time()))
                sanctuary_heal_tick(ent, status);
            if (status->level && ent->health.value >= ent->health.max_value) {
                unit_expirestatus(ent, status);
                break;
            }
        }
        return updated;
    }
    if (msg == A_STATUS_REMOVE && call && call->status.slot &&
        call->status.slot->code == MAKEFOURCC('B','N','s','a')) {
        call->status.slot->state_mask &= ~WC3_STATUS_STATE_STUNNED;
        return true;
    }
    if (msg == A_STATUS_TICK && call && call->status.slot) {
        heroabilitystatus_t *status = call->status.slot;
        while (unit_status_take_due_tick(status, SANCTUARY_TICK_MS, G_Time()))
            sanctuary_heal_tick(ent, status);
        /* ANsa authors Dur=0: BNsa lasts until the target is fully healed. */
        if (ent->health.value >= ent->health.max_value && status->level)
            unit_expirestatus(ent, status);
        return true;
    }
    if (msg == A_VALIDATE) {
        edict_t *target = call && call->target ? call->target->entity : NULL;
        return spell && ent && target && target != ent && S_SpellIsAliveTarget(target) &&
               S_SpellAllowsTarget(spell->code, ent, target) &&
               sanctuary_highest_townhall(ent->s.player, &target->s.origin2) != NULL;
    }
    if (msg == A_EXECUTE) {
        edict_t *target = call && call->target ? call->target->entity : NULL;
        edict_t *hall = ent && target ? sanctuary_highest_townhall(ent->s.player, &target->s.origin2) : NULL;
        vec2_t requested, position;
        if (!spell || !target || target == ent || !hall || !S_SpellAllowsTarget(spell->code, ent, target))
            return false;
        cstring_t const buff = S_SpellBuffToken(S_SpellBuffId(spell->code, S_SpellLevel(ent, spell->code)), 0);
        float const duration = S_SpellDuration(spell->code, S_SpellLevel(ent, spell->code), false);
        if (!buff || !isfinite(duration) || duration < 0.0f) return false;
        heroabilitystatus_t *status = S_SpellApplyTimedTargetStatus(target, spell->code,
            S_SpellLevel(ent, spell->code), buff, duration);
        if (!status) return false;
        requested = hall->s.origin2;
        if (!G_FindUnitUnstuckPosition(target, &requested, &position)) position = requested;
        S_SpellRelocateUnit(target, spell->code, &position);
        status->data = spell->code;
        status->source_ability = spell->code;
        status->rank = S_SpellLevel(ent, spell->code);
        status->state_mask |= WC3_STATUS_STATE_STUNNED;
        status->source = target;
        status->source_spawn_time = target->spawn_time;
        status->next_tick = G_Time() + SANCTUARY_TICK_MS;
        sanctuary_heal_tick(target, status);
        if (target->health.value >= target->health.max_value)
            unit_expirestatus(target, status);
        G_SpawnAbilityEffectTarget(spell->code, WC3_EFFECT_TARGET, 0, target, NULL, true);
        return true;
    }
    return CAbilitySimpleSpell(ent, msg, call);
}

/* Staff of Preservation moves one friendly unit to the user's highest-tier
 * completed town hall. Targeting, range, mana, and cooldown use the spell path. */
BZ_ABILITY_PROC(CAbilityItemPreservation) {
    abilityitem_t const *spell = call ? call->item : NULL;
    if (msg == A_VALIDATE) {
        edict_t *target = call && call->target ? call->target->entity : NULL;
        return spell && ent && target && target != ent && S_SpellIsAliveTarget(target) &&
               S_SpellAllowsTarget(spell->code, ent, target) &&
               sanctuary_highest_townhall(ent->s.player, &target->s.origin2) != NULL;
    }
    if (msg == A_EXECUTE) {
        edict_t *target = call && call->target ? call->target->entity : NULL;
        edict_t *hall = ent && target ? sanctuary_highest_townhall(ent->s.player, &target->s.origin2) : NULL;
        vec2_t requested, position;
        if (!spell || !target || target == ent || !S_SpellIsAliveTarget(target) || !hall ||
            !S_SpellAllowsTarget(spell->code, ent, target)) return false;
        requested = hall->s.origin2;
        if (!G_FindUnitUnstuckPosition(target, &requested, &position)) position = requested;
        S_SpellRelocateUnit(target, spell->code, &position);
        return true;
    }
    return CAbilitySimpleSpell(ent, msg, call);
}

/* Dust of Appearance stamps nearby hostile/neutral units with the authored
 * Bdet status. The status carries the detecting player through its lifetime. */
static bool item_detect_by_buff_apply(edict_t *caster, uint32_t code, uint32_t level) {
    float radius, duration;
    if (!caster || caster->s.player >= MAX_PLAYERS) return false;
    radius = S_SpellNumber(code, ABILITY_NUMBER_AREA, level);
    duration = S_SpellDuration(code, level, false);
    if (radius <= 0.0f || duration <= 0.0f) return false;
    FILTER_EDICTS(target, target != caster && S_SpellIsAliveTarget(target) &&
                  S_SpellAllowsAreaTarget(code, caster, target) &&
                  S_SpellInArea(target, &caster->s.origin2, radius)) {
        heroabilitystatus_t *status = S_SpellApplyTimedStatusFromAbility(target, code, level, "Bdet", duration);
        if (!status) continue;
        status->data = caster->s.player + 1;
        G_InvalidateUnitInfoPanel(target);
    }
    G_SpawnAbilityEffectTarget(code, WC3_EFFECT_CASTER, 0, caster, NULL, true);
    return true;
}

BZ_ABILITY_PROC(CAbilityItemDetectByBuff) {
    if (msg == A_ITEM_USE && call && call->item)
        return item_detect_by_buff_apply(item_use_caster(ent, call), call->item->code, 1u);
    if (msg == A_EXECUTE && call && call->item)
        return item_detect_by_buff_apply(ent, call->item->code, S_SpellLevel(ent, call->item->code));
    return CAbilitySimpleSpell(ent, msg, call);
}

/* Crystal Ball reveals a point and gives the viewer temporary detection over
 * units in its authored area. Terrain reveal is maintained by the same
 * generation-guarded area thinker used by Flare. */
BZ_SIMPLE_SPELL_PROC(AbilityItemDetectAoe) {
    uint32_t code, level;
    float radius, duration;
    cstring_t buff;
    edict_t *thinker;
    if (!caster || !spell || st.type != SPELL_TARGET_POINT || caster->s.player >= MAX_PLAYERS)
        return;
    code = spell->code;
    level = 1;
    radius = S_SpellNumber(code, ABILITY_NUMBER_AREA, level);
    duration = S_SpellDuration(code, level, false);
    buff = S_SpellBuffId(code, level);
    if (!(radius > 0.0f) || !(duration > 0.0f) || !buff || strlen(buff) < 4) return;
    /* The thinker owns detection at the point, including units entering or
     * leaving later. Bdet on individual units would follow them like Dust. */
    thinker = G_Spawn();
    if (!thinker) return;
    thinker->owner = caster;
    thinker->class_id = code;
    thinker->s.origin2 = st.point;
    /* The player and area make it an area reveal the fog update applies again each frame (G_FowIsAreaReveal). */
    thinker->s.player = caster->s.player; thinker->collision = radius;
    G_AddChannel(thinker);
    G_GetChannel(thinker)->owner_spawn_time = caster->spawn_time;
    thinker->spawn_time = G_Time() + (uint32_t)(duration * 1000.0f);
    thinker->think = human_ability_think;
    human_ability_think(thinker);
}

/* Mechanical Critter creates a player-owned scout chosen for this map's terrain. */
static bool item_mechanical_critter_apply(edict_t *caster, uint32_t code) {
    uint32_t unit_id;
    edict_t *critter;
    if (!caster || !level.mapinfo) return false;
    unit_id = item_random_tileset_critter(level.mapinfo->mainGroundType);
    if (!unit_id) {
        fprintf(stderr, "WC3 Mechanical Critter: no valid critter for tileset '%c'\n",
                level.mapinfo->mainGroundType ? level.mapinfo->mainGroundType : '?');
        return false;
    }
    critter = S_SummonAbilityAhead(caster, code, unit_id, 0.0f);
    if (!critter) return false;
    G_SpawnAbilityEffectTarget(code, WC3_EFFECT_TARGET, 0, critter, NULL, true);
    return true;
}

BZ_ABILITY_PROC(CAbilityMechanicalCritter) {
    if (msg == A_ITEM_USE && call && call->item)
        return item_mechanical_critter_apply(item_use_caster(ent, call), call->item->code);
    if (msg == A_EXECUTE && call && call->item)
        return item_mechanical_critter_apply(ent, call->item->code);
    return CAbilitySimpleSpell(ent, msg, call);
}

/* Item Temporary Speed Bonus / Scroll of Haste / Rune Speed AOE.
 * The authored ability supplies duration, area, target mask and BuffID; DataA is
 * the percentage bonus S_ItemSpeedBonus reads (the Scroll's 200% is what takes
 * a unit to the maximum).  Like Area Healing, a use with valid data succeeds
 * even when no unit qualifies. */
static bool item_speed_apply(edict_t *caster, uint32_t code, uint32_t level, bool area_effect) {
    abilityLevel_t const *row = G_AbilityLevel(code, level);
    cstring_t buff = row ? row->buffID : NULL;

    if (!caster || !buff || strlen(buff) < 4) return false;
    /* Fix (#2302): Area counts the unit's collision (S_SpellInArea), as in 1.29.2: area-items.j's Footmen at
     * Area + 30 were taken, at + 40 not. Ours measured the centre. */
    FILTER_EDICTS(target, S_SpellIsAliveTarget(target) && S_SpellAllowsAreaTarget(code, caster, target) &&
                  (area_effect ? S_SpellInArea(target, &caster->s.origin2, row->area) : target == caster)) {
        float const duration = S_SpellHeroDuration(code, level, target);
        heroabilitystatus_t *status = duration > 0.0f ? S_SpellApplyTimedTargetStatus(target, code, level, buff, duration) : NULL;
        if (status) {
            status->data = code;
            /* The one-shot ability TargetArt is separate from the buff's
             * persistent TargetArt (owned by the status lifecycle). */
            G_SpawnAbilityEffectTarget(code, WC3_EFFECT_TARGET, 0, target, NULL, true);
        }
    }
    return true;
}

/* Fix (#1694): Area Healing and Mana Regain take a unit whose collision circle reaches into Area (S_SpellInArea), as
 * 1.29.2's Scrolls reached a Priest 609 from the user with Area 600 (item-aura.j); the centre alone stopped short.
 *
 * Item Area Healing (AIha): use the acquiring unit as the AoE origin, including
 * when activated by a world powerup without an inventory slot.  All recipients
 * use the authored ability target mask and heal independently.  Full-health
 * recipients do not prevent a rune from being consumed.
 *
 * Fix (#3069): the effect plays on every unit the item takes, at full life too, as in 1.29.2 (input-rune-full.j); ours
 * played it only on units it healed. */
static bool item_heal_aoe_apply(edict_t *caster, uint32_t code, uint32_t level) {
    abilityLevel_t const *row = G_AbilityLevel(code, level);
    float amount, area;
    if (!caster || !row) return false;
    amount = S_SpellData(code, level, 1); /* DataA / Hit Points Gained */
    area = row->area;
    if (!(amount > 0.0f) || !(area >= 0.0f)) return false;

    FILTER_EDICTS(target, S_SpellIsAliveTarget(target) &&
                 S_SpellAllowsAreaTarget(code, caster, target) &&
                 S_SpellIsFriend(caster, target) &&
                 S_SpellInArea(target, &caster->s.origin2, area)) {
        S_SpellHeal(target, amount);
        G_SpawnAbilityEffectTarget(code, WC3_EFFECT_TARGET, 0, target, NULL, true);
    }
    return true;
}

BZ_ABILITY_PROC(CAbilityItemHealAoe) {
    if (msg == A_ITEM_USE && call && call->item)
        return item_heal_aoe_apply(item_use_caster(ent, call), call->item->code, 1u);
    if (msg == A_EXECUTE && call && call->item)
        return item_heal_aoe_apply(ent, call->item->code, S_SpellLevel(ent, call->item->code));
    return CAbilitySimpleSpell(ent, msg, call);
}

/* TFT Mana Runes (AImr / APmr / APmg): restore the authored DataA
 * amount to each eligible friendly unit within the authored Area. Use the
 * actual picker as origin; full-mana groups still consume the powerup.
 * Fix (#3069): a unit at full mana shows the effect too, one that has no mana at all does not (input-rune-full.j). */
static bool item_mana_aoe_apply(edict_t *caster, uint32_t code, uint32_t level) {
    abilityLevel_t const *row = G_AbilityLevel(code, level);
    float amount, area;
    if (!caster || !row) return false;
    amount = S_SpellData(code, level, 1); /* DataA / Mana Gained */
    area = row->area;
    if (!(amount > 0.0f) || !(area >= 0.0f)) return false;

    FILTER_EDICTS(target, S_SpellIsAliveTarget(target) &&
                 S_SpellAllowsAreaTarget(code, caster, target) &&
                 S_SpellIsFriend(caster, target) &&
                 S_SpellInArea(target, &caster->s.origin2, area)) {
        if (!(target->mana.max_value > 0.0f)) continue;
        target->mana.value = MIN(target->mana.max_value, target->mana.value + amount);
        G_SpawnAbilityEffectTarget(code, WC3_EFFECT_TARGET, 0, target, NULL, true);
    }
    return true;
}

BZ_ABILITY_PROC(CAbilityItemManaAoe) {
    if (msg == A_ITEM_USE && call && call->item)
        return item_mana_aoe_apply(item_use_caster(ent, call), call->item->code, 1u);
    if (msg == A_EXECUTE && call && call->item)
        return item_mana_aoe_apply(ent, call->item->code, S_SpellLevel(ent, call->item->code));
    return CAbilitySimpleSpell(ent, msg, call);
}

/* Area Heal/Mana Regain (AIra, Rune of Restoration): DataA heals and
 * DataB restores mana. Both resources are independently capped per target;
 * use one authored target search so a target missing either resource qualifies.
 * A well-formed powerup is consumed even when no resource is missing.
 * Fix (#3069): the effect plays on every unit it takes, with mana or not, whole or not (input-rune-full.j). */
static bool item_restore_aoe_apply(edict_t *caster, uint32_t code, uint32_t level) {
    abilityLevel_t const *row = G_AbilityLevel(code, level);
    float health, mana;
    if (!caster || !row || !(row->area >= 0.0f)) return false;
    health = S_SpellData(code, level, 1); /* DataA / Hit Points Gained */
    mana = S_SpellData(code, level, 2);   /* DataB / Mana Points Gained */
    if (!(health >= 0.0f) || !(mana >= 0.0f)) return false;

    /* Fix (#2302): Area counts the unit's collision (S_SpellInArea), as in 1.29.2: area-items.j's Footmen at
     * Area + 30 were taken, at + 40 not. Ours measured the centre. */
    FILTER_EDICTS(target, S_SpellIsAliveTarget(target) &&
                 S_SpellAllowsAreaTarget(code, caster, target) &&
                 S_SpellIsFriend(caster, target) && S_SpellInArea(target, &caster->s.origin2, row->area)) {
        S_SpellHeal(target, health);
        target->mana.value = MIN(target->mana.max_value, target->mana.value + mana);
        G_SpawnAbilityEffectTarget(code, WC3_EFFECT_TARGET, 0, target, NULL, true);
    }
    return true;
}

BZ_ABILITY_PROC(CAbilityItemRestoreAoe) {
    if (msg == A_ITEM_USE && call && call->item)
        return item_restore_aoe_apply(item_use_caster(ent, call), call->item->code, 1u);
    if (msg == A_EXECUTE && call && call->item)
        return item_restore_aoe_apply(ent, call->item->code, S_SpellLevel(ent, call->item->code));
    return CAbilitySimpleSpell(ent, msg, call);
}

/* Glyph of Omniscience (AIrv): temporary full-map visibility for the
 * collecting player's fog grid, not the global FogEnable cheat. */
static bool item_reveal_map_apply(edict_t *caster, uint32_t code, uint32_t level) {
    float duration;
    if (!caster || caster->s.player >= MAX_PLAYERS || !G_AbilityLevel(code, level)) return false;
    duration = S_SpellDuration(code, level, false);
    /* Stock AIrv reveals for five seconds. Preserve custom Dur overrides. */
    if (!(duration > 0.0f)) duration = 5.0f;
    G_FowRevealEntireMapTimed(caster->s.player, duration);
    G_SpawnAbilityEffectTarget(code, WC3_EFFECT_TARGET, 0, caster, NULL, true);
    return true;
}

BZ_ABILITY_PROC(CAbilityItemRevealEntireMap) {
    if (msg == A_ITEM_USE && call && call->item)
        return item_reveal_map_apply(item_use_caster(ent, call), call->item->code, 1u);
    if (msg == A_EXECUTE && call && call->item)
        return item_reveal_map_apply(ent, call->item->code, S_SpellLevel(ent, call->item->code));
    return CAbilitySimpleSpell(ent, msg, call);
}

/* Glyph of Fortification / Ultravision (AIgf / AIgu): the glyph ability
 * grants an authored upgrade to its owner. Unit effects are recalculated by
 * the ordinary researched-tech transition, including future unit spawns. */
BZ_ABILITY_PROC(CAbilityItemGlyphUpgrade) {
    edict_t *caster;
    gameClient_t *owner;
    abilityLevel_t const *row;
    UpgradeData_t const *upgrade;
    uint32_t code, upgrade_id;
    int32_t levels, current, maximum;

    if (msg != A_ITEM_USE || !call || !call->item) return false;
    caster = item_use_caster(ent, call);
    if (!caster || caster->s.player >= MAX_PLAYERS) return false;
    owner = G_GetPlayerClientByNumber(caster->s.player);
    code = call->item->code;
    row = G_AbilityLevel(code, 1);
    if (!owner || !row) return false;

    /* Iglu is the upgrade rawcode (UnitID); Igl1 is the number of levels.
     * Some custom data exporters place Iglu in DataB instead. */
    upgrade_id = row->unitID ? row->unitID : row->data[1].id;
    levels = (int32_t)row->data[0].number;
    upgrade = upgrade_id ? G_UpgradeData(upgrade_id) : NULL;
    if (!upgrade || upgrade->id != upgrade_id || levels <= 0) return false;
    current = G_GetPlayerTechResearchedLevel(owner, upgrade_id);
    maximum = G_GetPlayerTechMaxAllowed(owner, upgrade_id);
    if (maximum >= 0 && current >= maximum) return true;
    if (maximum >= 0) levels = MIN(levels, maximum - current);
    G_AddPlayerTechResearched(owner, upgrade_id, levels);
    G_SpawnAbilityEffectTarget(code, WC3_EFFECT_TARGET, 0, caster, NULL, true);
    return true;
}

/* Area Dispel (AIdi / AIds / APdi): powerup/item use dispels around the caster;
 * unit/building spell casts (retail 1.29.2 PORD 852271) dispel at the target point. */
static bool item_dispel_aoe_apply(edict_t *caster, uint32_t code, uint32_t level, vec2_t const *origin) {
    abilityLevel_t const *row = G_AbilityLevel(code, level);
    if (!caster || !origin || !row || !(row->area >= 0.0f)) return false;
    S_DispelMagicArea(caster, code, level, origin);
    G_SpawnAbilityEffectAtPoint(code, WC3_EFFECT_EFFECT, 0, origin, true);
    return true;
}

BZ_ABILITY_PROC(CAbilityItemDispelAoe) {
    if (msg == A_ITEM_USE && call && call->item) {
        edict_t *caster = item_use_caster(ent, call);
        if (!caster) return false;
        return item_dispel_aoe_apply(caster, call->item->code, 1u, &caster->s.origin2);
    }
    if (msg == A_VALIDATE && call && call->item)
        return call->target && call->target->type == SPELL_TARGET_POINT;
    if (msg == A_EXECUTE && call && call->item && call->target && call->target->type == SPELL_TARGET_POINT)
        return item_dispel_aoe_apply(ent, call->item->code, S_SpellLevel(ent, call->item->code), &call->target->point);
    return CAbilitySimpleSpell(ent, msg, call);
}

/* Rune of Shielding (ANse): a one-use, untimed BNss protection per eligible
 * ally around the unit that takes the rune. A carried item with it asks for
 * the area's point, as 1.29.2's does (item-aims.j, #2995). Stock zero Dur is intentional: only an incoming block or dispel
 * removes it. Re-pickup does not stack charges or create an expiry timer. */
static bool item_spell_shield_aoe_apply(edict_t *caster, uint32_t code, uint32_t level, vec2_t const *origin) {
    abilityLevel_t const *row = G_AbilityLevel(code, level);
    cstring_t buff = row ? row->buffID : NULL;
    if (!caster || !row || !buff || strlen(buff) < 4 || row->area < 0.0f) return false;
    /* Fix (#2302): Area counts the unit's collision (S_SpellInArea), as in 1.29.2: area-items.j's Footmen at
     * Area + 30 were taken, at + 40 not. Ours measured the centre. */
    FILTER_EDICTS(target, S_SpellIsAliveTarget(target) && S_SpellIsFriend(caster, target) &&
                 S_SpellAllowsAreaTarget(code, caster, target) && S_SpellInArea(target, origin, row->area)) {
        if (G_UnitStatusLevel(target, FS_SLKKey(buff))) continue;
        /* The shield charge is untimed. Its buff (BNss) owns persistent art,
         * which the shared status lifecycle removes when a spell consumes it. */
        heroabilitystatus_t *status = S_SpellApplyTimedTargetStatus(target, code, level, buff, 0.0f);
        if (status) {
            unit_status_enabletargetart(target, status, "origin");
            /* Emit the authored activation art only when a new charge was
             * applied. The buff effect remains status-owned until blocked or
             * dispelled, and is not recreated for duplicate pickups. */
            G_SpawnAbilityEffectTarget(code, WC3_EFFECT_TARGET, 0, target, NULL, true);
        }
    }
    return true; /* Powerups consume even if all eligible allies already have shields. */
}

BZ_ABILITY_PROC(CAbilitySpellShieldAoe) {
    if (msg == A_ITEM_USE && call && call->item) {
        edict_t *caster = item_use_caster(ent, call);
        return caster && item_spell_shield_aoe_apply(caster, call->item->code, 1u, &caster->s.origin2);
    }
    if (msg == A_EXECUTE && call && call->item && call->target && call->target->type == SPELL_TARGET_POINT)
        return item_spell_shield_aoe_apply(ent, call->item->code, S_SpellLevel(ent, call->item->code), &call->target->point);
    return CAbilitySimpleSpell(ent, msg, call);
}

/* TFT Resurrection Runes (APrl / APrr): DataA is the maximum number of
 * nearby friendly ordinary corpses to restore and Area is the search radius.
 * Match the shared Resurrection spell's corpse policy: Heroes keep their altar
 * revival lifecycle, structures are not eligible, and higher-level corpses are
 * preferred before lower-level corpses with distance breaking equal-level ties.
 * With no eligible corpse, report the failed use and leave the rune in-world. */
static bool item_resurrection_preferred(edict_t const *candidate, edict_t const *current, edict_t const *caster) {
    int32_t candidate_level, current_level;

    if (!current) return true;
    candidate_level = G_CorpseUnitLevel(candidate);
    current_level = G_CorpseUnitLevel(current);
    if (candidate_level != current_level) return candidate_level > current_level;
    return Vector2_distance(&candidate->s.origin2, &caster->s.origin2) <
           Vector2_distance(&current->s.origin2, &caster->s.origin2);
}

static bool item_resurrection_has_corpse(edict_t *caster, uint32_t code, uint32_t level) {
    abilityLevel_t const *row = G_AbilityLevel(code, level);
    if (!caster || !row || !(row->area >= 0.0f)) return false;
    FILTER_EDICTS(target, G_UnitIsRaisableCorpse(target) && !G_UnitIsHero(target) &&
                 !G_UnitIsStructure(target) && S_SharesSpells(caster, target) &&
                 S_SpellInArea(target, &caster->s.origin2, row->area))
        return true;
    G_ShowCommandErrorKey(G_GetPlayerEntityByNumber(caster->s.player),
                          "Cantfindfriendlycorpse", "There are no corpses of friendly units nearby.");
    return false;
}

static bool item_resurrection_apply(edict_t *caster, uint32_t code, uint32_t level) {
    abilityLevel_t const *row = G_AbilityLevel(code, level);
    uint32_t count = 0, limit;
    bool raised_invulnerable;

    if (!caster || !row || !(row->area >= 0.0f)) return false;
    limit = (uint32_t)MAX(0.0f, S_SpellData(code, level, 1)); /* DataA / Number of Corpses Raised */
    raised_invulnerable = S_SpellData(code, level, 2) != 0.0f; /* DataB / Raised Units Are Invulnerable */

    while (count < limit) {
        edict_t *selected = NULL;
        /* Fix (#2302): Area counts the unit's collision (S_SpellInArea), as in 1.29.2: area-items.j's Footmen at
         * Area + 30 were taken, at + 40 not. Ours measured the centre. */
        FILTER_EDICTS(target, G_UnitIsRaisableCorpse(target) && !G_UnitIsHero(target) &&
                     !G_UnitIsStructure(target) && S_SharesSpells(caster, target) &&
                     S_SpellInArea(target, &caster->s.origin2, row->area)) {
            if (item_resurrection_preferred(target, selected, caster)) selected = target;
        }
        if (!selected) {
            if (!count) {
                G_ShowCommandErrorKey(G_GetPlayerEntityByNumber(caster->s.player),
                                      "Cantfindfriendlycorpse", "There are no corpses of friendly units nearby.");
                return false;
            }
            break;
        }
        G_ReviveCorpse(selected, 1.0f);
        if (raised_invulnerable) G_SetUnitFlag(selected, UNIT_FLAG_INVULNERABLE, true);
        G_SpawnAbilityEffectTarget(code, WC3_EFFECT_TARGET, 0, selected, NULL, true);
        count++;
    }
    return true;
}

BZ_ABILITY_PROC(CAbilityItemResurrection) {
    if (msg == A_ITEM_USE && call && call->item)
        return item_resurrection_apply(item_use_caster(ent, call), call->item->code, 1u);
    if (msg == A_VALIDATE && call && call->item)
        return item_resurrection_has_corpse(ent, call->item->code, S_SpellLevel(ent, call->item->code));
    if (msg == A_EXECUTE && call && call->item)
        return item_resurrection_apply(ent, call->item->code, S_SpellLevel(ent, call->item->code));
    return CAbilitySimpleSpell(ent, msg, call);
}

/* Chest of Gold / Gold Coins. DataA can grant or drain gold (negative
 * values in custom maps), clamped to the player resource range.
 * DataA is the authored gold change; a powerup
 * executes on its actual picker rather than on a local client's selection.
 * Resource pickups grant their full amount and do not pass through the
 * worker-harvesting upkeep tax calculation. */
BZ_ABILITY_PROC(CAbilityItemGold) {
    edict_t *caster;
    gameClient_t *owner;
    float amount;
    uint32_t balance, result;

    if (msg != A_ITEM_USE || !call || !call->item) return false;
    caster = item_use_caster(ent, call);
    if (!caster || caster->s.player >= MAX_PLAYERS) return false;
    owner = G_GetPlayerClientByNumber(caster->s.player);
    if (!owner) return false;
    amount = S_SpellData(call->item->code, 1, 1); /* DataA / Gold Given */
    if (!isfinite(amount)) return false;
    balance = owner->ps.stats[PLAYERSTATE_RESOURCE_GOLD];
    result = (uint32_t)MAX(0.0, MIN((double)RESOURCE_MAX, (double)balance + (double)amount));
    owner->ps.stats[PLAYERSTATE_RESOURCE_GOLD] = result;
    if (result > balance) G_ResourceGainEvent(caster, owner->ps.number, PLAYERSTATE_RESOURCE_GOLD, (int32_t)(result - balance));
    return true;
}

/* Bundle of Lumber (AIlu): DataA is a direct resource change, not
 * harvested income, so upkeep does not reduce it. Custom maps can author
 * negative lumber values; clamp both ends of the player resource range. */
BZ_ABILITY_PROC(CAbilityItemLumber) {
    edict_t *caster;
    gameClient_t *owner;
    float amount;
    uint32_t balance, result;

    if (msg != A_ITEM_USE || !call || !call->item) return false;
    caster = item_use_caster(ent, call);
    if (!caster || caster->s.player >= MAX_PLAYERS) return false;
    owner = G_GetPlayerClientByNumber(caster->s.player);
    if (!owner) return false;
    amount = S_SpellData(call->item->code, 1, 1); /* DataA / Lumber Given */
    if (!isfinite(amount)) return false;
    balance = owner->ps.stats[PLAYERSTATE_RESOURCE_LUMBER];
    result = (uint32_t)MAX(0.0, MIN((double)RESOURCE_MAX, (double)balance + (double)amount));
    owner->ps.stats[PLAYERSTATE_RESOURCE_LUMBER] = result;
    if (result > balance) G_ResourceGainEvent(caster, owner->ps.number, PLAYERSTATE_RESOURCE_LUMBER, (int32_t)(result - balance));
    return true;
}

BZ_ABILITY_PROC(CAbilityItemSpeed) {
    if (msg == A_ITEM_USE && call && call->item)
        return item_speed_apply(item_use_caster(ent, call), call->item->code, 1u, false);
    if (msg == A_EXECUTE && call && call->item)
        return item_speed_apply(ent, call->item->code, S_SpellLevel(ent, call->item->code), false);
    return CAbilitySimpleSpell(ent, msg, call);
}

BZ_ABILITY_PROC(CAbilityItemSpeedAoe) {
    if (msg == A_ITEM_USE && call && call->item)
        return item_speed_apply(item_use_caster(ent, call), call->item->code, 1u, true);
    if (msg == A_EXECUTE && call && call->item)
        return item_speed_apply(ent, call->item->code, S_SpellLevel(ent, call->item->code), true);
    return CAbilitySimpleSpell(ent, msg, call);
}

/* The status a speed item (AIsp, AIsa, APsa or a map's alias of them) left on the unit; data is the item's rawcode. */
static heroabilitystatus_t const *item_speed_status(edict_t const *unit) {
    FOR_LOOP(i, unit && unit->unit_state ? MAX_UNIT_STATUSES : 0) {
        heroabilitystatus_t const *status = unit->unit_state->statuses + i;
        ability_t const *ability = status->level && status->data ? S_AbilityItem(status->data).ability : NULL;
        if (ability && (ability->proc == CAbilityItemSpeed || ability->proc == CAbilityItemSpeedAoe)) return status;
    }
    return NULL;
}

bool S_ItemSpeedActive(edict_t const *unit) { return item_speed_status(unit) != NULL; }

/* DataA ("Movement Speed Increase") of the item that applied the status, as a fraction: Potion of Speed 0.6, Scroll
 * and Rune of Speed 2. unit_effective_speed used to return MaxUnitSpeed outright while the status lasted; the bonus
 * now goes into the product like any other, so a Peasant with a potion runs at 304 and the limits cap the rest. */
float S_ItemSpeedBonus(edict_t const *unit) {
    heroabilitystatus_t const *status = item_speed_status(unit);
    return status ? S_SpellData(status->data, 1, 1) : 0.0f;
}

/* Rune of Rebirth does not charm an arbitrary nearby monster.  WC3's
 * SetItemDropID records the monster type for the dropped rune; on pickup the
 * collecting player receives that unit.  The slain monster is no longer a
 * live entity to transfer, so use the normal unit spawn/food lifecycle.
 * An unassociated rune must not fabricate a monster. */
BZ_ABILITY_PROC(CAbilityItemRebirth) {
    edict_t *picker, *rune, *reborn;
    uint32_t unit_id;
    if (msg != A_ITEM_USE || !call || !call->item) return false;
    picker = item_use_caster(ent, call);
    rune = call->source_item;
    item_t *rec = G_ItemState(rune);
    if (!picker || !rune || !rec || !rec->in_world ||
        rune->spawn_time != call->source_item_spawn_time) return false;
    unit_id = rec->drop_id;
    if (!unit_id || G_UnitData(unit_id)->id != unit_id) return false;
    reborn = SP_SpawnAtLocation(unit_id, picker->s.player, &rune->s.origin2);
    if (!reborn) return false;
    G_ActivateUnitFood(reborn);
    G_PublishSummonEvents(picker, reborn); /* 1.29.2 tells of it as a summon (enter-ways.j, case "rune") */
    G_SpawnAbilityEffectTarget(call->item->code, WC3_EFFECT_TARGET, 0, reborn, NULL, true);
    return true;
}

/* Quake's itemlist decides what a touch picks up; here the AB_POWERUP row
 * flag decides which item abilities are consumed on pickup. Shops ask by type. */
abilityitem_t S_ItemTypePowerup(edict_t const *unit, uint32_t class_id, ItemData_t const *data) {
    cstring_t abilities = unit && data && data->powerup && data->usable && G_InventoryCanUseItems(unit) ?
        G_ItemTypeAbilityList(class_id, data) : NULL;
    if (!abilities) return MAKE(abilityitem_t, 0);
    PARSE_LIST(abilities, ability_name, parse_segment) {
        abilityitem_t const powerup = S_AbilityItem(FS_SLKKey(ability_name));
        if (powerup.ability && powerup.ability->flags & AB_POWERUP) return powerup;
    }
    return MAKE(abilityitem_t, 0);
}

abilityitem_t S_ItemPowerup(edict_t const *unit, edict_t const *item) {
    return G_IsItem(item) ? S_ItemTypePowerup(unit, item->class_id, item->data.ItemData) : MAKE(abilityitem_t, 0);
}

/* Scroll of Protection / item defense AOE (AIda). Warcraft data carries the
 * defense amount in DataA, radius in Area, duration in Dur/HeroDur and the
 * visible status rawcode in BuffID. Unit/building casts (e.g. Burbenog TD Mass
 * Cancellation dummy buttons with DataA=0/Area=0) succeed even with no targets. */
static bool item_defense_aoe_apply(edict_t *caster, uint32_t code, uint32_t level, bool require_hit) {
    float const bonus = S_SpellData(code, level, 1);
    float const area = S_SpellNumber(code, ABILITY_NUMBER_AREA, level);
    cstring_t const buff = S_SpellBuffId(code, level);
    uint32_t affected = 0;

    if (!caster) return false;
    if (bonus <= 0.0f || area < 0.0f || !buff || strlen(buff) < 4) return !require_hit;

#define ITEM_DEFENSE_AOE_TARGET(t) \
    ((t)->inuse && S_SpellIsAliveTarget(t) && S_SpellIsFriend(caster, (t)) && \
     S_SpellAllowsTarget(code, caster, (t)) && \
     S_SpellInArea((t), &caster->s.origin2, area))

    FILTER_EDICTS(target, ITEM_DEFENSE_AOE_TARGET(target)) {
        float const duration = S_SpellHeroDuration(code, level, target);
        if (S_SpellApplyTimedTargetStatus(target, code, level, buff, duration))
            affected++;
    }
#undef ITEM_DEFENSE_AOE_TARGET

    return !require_hit || affected != 0;
}

BZ_ABILITY_PROC(CAbilityItemDefenseAoe) {
    if (msg == A_ITEM_USE && call && call->item)
        return item_defense_aoe_apply(item_use_caster(ent, call), call->item->code, 1u, true);
    if (msg == A_EXECUTE && call && call->item)
        return item_defense_aoe_apply(ent, call->item->code, S_SpellLevel(ent, call->item->code), false);
    return CAbilitySimpleSpell(ent, msg, call);
}

/* Warsmash itemSimple.json: AIct (itemchangetimeofday) reads DataA/DataB as
 * hour/minute and Dur as the false-time lifetime.  The false clock is a
 * simulation override, not a renderer-only tint, so all day/night consumers
 * see the same temporary time. */
static bool item_change_tod_apply(edict_t *caster, uint32_t code, uint32_t level) {
    int32_t const hour = (int32_t)S_SpellData(code, level, 1);
    int32_t const minute = (int32_t)S_SpellData(code, level, 2);
    float const duration = S_SpellDuration(code, level, false);
    if (!caster) return false;
    G_SetFalseTimeOfDay(hour, minute, duration);
    return true;
}

BZ_ABILITY_PROC(CAbilityItemChangeTOD) {
    if (msg == A_ITEM_USE && call && call->item)
        return item_change_tod_apply(item_use_caster(ent, call), call->item->code, 1u);
    if (msg == A_EXECUTE && call && call->item)
        return item_change_tod_apply(ent, call->item->code, S_SpellLevel(ent, call->item->code));
    return CAbilitySimpleSpell(ent, msg, call);
}

/* Stock Build Tiny abilities share the ordinary point-targeted item pipeline.
 * Unlike worker construction, these items do not charge the building cost or
 * install a builder.  The successful A_EXECUTE result lets the inventory
 * caller consume the item only after a building has been created. */
uint32_t S_TinyStructureUnitId(edict_t const *caster, uint32_t code, uint32_t level) {
    uint32_t id = S_SpellUnitId(code, level);
    bool overridden = G_AbilityHasUnitIdOverride(code);
    /* Only the stock AIbg endpoint is race-dependent. The stock AbilityData
     * row names the Human Town Hall; expand only that authored endpoint by
     * owner race. Explicit W3A UnitID overrides remain exact.
     * AIbl and every other Tiny Structure use their authored UnitID directly. */
    if (code == MAKEFOURCC('A','I','b','g') && caster &&
        !overridden &&
        id == MAKEFOURCC('h','t','o','w')) {
        gameClient_t const *owner = G_GetPlayerClientByNumber(caster->s.player);
        if (owner) switch (owner->ps.race) {
        case kPlayerRaceHuman: id = MAKEFOURCC('h','t','o','w'); break;
        case kPlayerRaceUndead: id = MAKEFOURCC('u','n','p','l'); break;
        case kPlayerRaceNightElf: id = MAKEFOURCC('e','t','o','l'); break;
        case kPlayerRaceOrc: id = MAKEFOURCC('o','g','r','e'); break;
        default: break;
        }
    }
    return id;
}

BZ_ABILITY_PROC(CAbilityTinyStructure) {
    uint32_t code = call && call->item ? call->item->code : 0;
    uint32_t level = code ? MAX(1u, S_SpellLevel(ent, code)) : 0;
    uint32_t unit_id = code ? S_TinyStructureUnitId(ent, code, level) : 0;
    vec2_t snapped;
    if (msg != A_VALIDATE && msg != A_EXECUTE)
        return CAbilitySimpleSpell(ent, msg, call);
    if (!ent || !call || !call->target ||
        call->target->type != SPELL_TARGET_POINT || !unit_id ||
        !G_UnitIsBuilding(unit_id) || M_IsDead(ent) ||
        G_EvaluateBuildPlacement(ent, unit_id, &call->target->point, &snapped) != PLACE_OK)
        return false;
    if (msg == A_VALIDATE) return true;
    edict_t *building = SP_SpawnAtLocation(unit_id, ent->s.player, &snapped);
    if (!building) return false;
    /* A displacement failure is a failed cast: do not consume the item or
     * leave a newly spawned, blocking structure behind. */
    if (!G_DisplaceBuildOccupants(ent, building)) {
        G_FreeEdict(building);
        return false;
    }
    if (!G_StartTinyConstruction(ent, building, S_SpellDuration(code, level, false))) {
        G_FreeEdict(building);
        return false;
    }
    G_UnitEnteredWorld(building);
    G_PublishEvent(building, EVENT_PLAYER_UNIT_CONSTRUCT_START);
    if (building->inuse && G_GetConstruction(building) &&
        S_SpellDuration(code, level, false) <= 0.0f)
        G_CompleteConstruction(building);
    return true;
}
