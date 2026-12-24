#include "s_skills.h"

#define ID_UNSUMMON_BUFF MAKEFOURCC('B','u','n','s')

static void unsummon_remove_status(edict_t *building) {
    if (!building) return;
    FOR_LOOP(i, building->unit_state ? MAX_UNIT_STATUSES : 0) {
        if (building->unit_state->statuses[i].level && building->unit_state->statuses[i].code == ID_UNSUMMON_BUFF)
            unit_removestatus(building, building->unit_state->statuses + i, STATUS_REMOVE_SCRIPT);
    }
    G_InvalidateUnitInfoPanel(building);
}

static void unsummon_add_status(edict_t *building) {
    if (!building || G_UnitStatusLevel(building, ID_UNSUMMON_BUFF)) return;
    unit_addstatus(building, "Buns", 1);
}

static bool unsummon_caster_immobile(edict_t const *caster) {
    return !caster || caster->movetype == MOVETYPE_NONE || (caster->aiflags & AI_IMMOBILE) ||
        (caster->data.UnitBalance && caster->data.UnitBalance->speed <= 0 && caster->unitinfo.MoveSpeed <= 0.0f);
}

/* Retail 1.29.2 (#2787): Auns adds authored Rng1 to footprint contact (stock Rng1=0 stays melee;
 * custom Rng1=600 casts at 600 past contact without walking in, and self-cast is always in range). */
bool S_UnsummonInRange(edict_t *worker, edict_t *building, uint32_t code, uint32_t level) {
    float range, footprint;

    if (!worker || !building) return false;
    if (worker == building) return true;
    range = code ? MAX(0.0f, S_SpellRange(code, level ? level : S_SpellLevel(worker, code))) : 0.0f;
    footprint = CM_DistanceToPathingFootprint(building, &worker->s.origin2);
    if (footprint < FLT_MAX) return footprint <= worker->collision + range;
    return Vector2_distance(&worker->s.origin2, &building->s.origin2) <=
        worker->collision + building->collision + range;
}

static bool unsummon_prepare_approach(edict_t *worker, edict_t *building, uint32_t code, uint32_t level) {
    vec2_t approach;
    float footprint;
    float const range = code ? MAX(0.0f, S_SpellRange(code, level ? level : S_SpellLevel(worker, code))) : 0.0f;
    float const reach = (worker ? worker->collision : 0.0f) + range;
    float const route_band = reach + CM_PathCellWorldSize() * 1.41421356237f;

    if (!worker || !building || unsummon_caster_immobile(worker)) return false;
    /* Fix (#2814): flyers and SetUnitPathing(u, false) workers fly/walk straight toward
     * the structure instead of picking ground-only approach slots on another side of a tower wall. */
    if (G_UnitHasFlag(worker, UNIT_FLAG_NO_PATHING) || (worker->aiflags & AI_FLYING) || !building->pathtex) {
        worker->goalentity = building;
        move_reset_progress(worker);
        return true;
    }
    if (CM_FindApproachPointToFootprintForRadius(
            building, &worker->s.origin2, route_band, worker->collision, &approach) &&
        CM_DistanceToPathingFootprint(building, &approach) <= reach) {
        worker->goalentity = Waypoint_add(&approach);
        move_reset_progress(worker);
        return worker->goalentity != NULL;
    }
    /* Static path cells are 32 units wide on retail maps.  A 16-unit Acolyte
     * radius rounds to one whole cell in the generic query, rejecting the
     * legal edge cell beside a completed footprint.  The inner query selects
     * the nearest legal ring; the exact footprint check keeps the route from
     * stopping at a merely nearby grid cell. */
    if (CM_FindInnerApproachPointToFootprintForRadius(
            building, &worker->s.origin2, reach, 0.0f, &approach) &&
        (footprint = CM_DistanceToPathingFootprint(building, &approach)) <= reach) {
        worker->goalentity = Waypoint_add(&approach);
        move_reset_progress(worker);
        return worker->goalentity != NULL;
    }
    return false;
}

static bool unsummon_target_valid(edict_t *worker, edict_t *building) {
    return worker && building && building->inuse &&
        building->spawn_time == G_GetUnsummon(worker)->target_spawn_time &&
        S_SpellIsAliveTarget(building) && building->s.player == worker->s.player &&
        G_UnitIsStructure(building);
}

static bool unsummon_thinker_target_valid(edict_t *thinker, edict_t *building) {
    return thinker && building && S_SpellChannelTarget(thinker) == building &&
        S_SpellIsAliveTarget(building) && building->s.player == thinker->s.player &&
        G_UnitIsStructure(building);
}

static void unsummon_cancel_approach(edict_t *worker) {
    unsummon_t *job = G_GetUnsummon(worker);
    if (!job) return;
    job->target = NULL;
    job->target_spawn_time = 0;
    job->ability = job->level = 0;
    job->approaching = job->starting = false;
    if (worker->goalentity) worker->goalentity = NULL;
    move_reset_progress(worker);
}

static void ai_unsummon_walk(edict_t *worker);
static umove_t unsummon_move_walk = { "walk", ai_unsummon_walk, NULL, CAbilityUnsummon, .travel = true };
static umove_t unsummon_move_channel = { "stand channel", ai_idle, NULL, CAbilityUnsummon };

/* The building's own race, as authored in its unit data: neither the caster's race nor UnitAddType's undead type counts
 * in 1.29.2 (#2837, unsummon-race.j). Every owned building was taken before. */
static bool unsummon_undead_building(edict_t const *building) {
    return building->data.UnitData && WC3_RaceFromString(building->data.UnitData->race) == RACE_UNDEAD;
}

/* Owned living structure of race undead only; self-cast requires "self" in targs, and immobile casters require range
 * (#2787). `player` is the player whose click this is, who reads 1.29.2's line for the refusal; NULL for an order from a
 * script or the computer, and for the check at the cast. */
static bool unsummon_validate(edict_t *caster, spellTarget_t st, abilityitem_t const *spell, edict_t *player) {
    edict_t *building = st.entity;
    uint32_t const code = spell ? spell->code : MAKEFOURCC('A', 'u', 'n', 's');
    uint32_t const level = caster ? S_SpellLevel(caster, code) : 1u;

    if (!caster || !building || !S_SpellIsAliveTarget(building) ||
        building->s.player != caster->s.player || !G_UnitIsStructure(building)) return false;
    if (G_BuildingIsUnsummoning(building)) return G_ShowCommandErrorKey(player, "Notunsummoned", NULL), false;
    if (!unsummon_undead_building(building)) return G_ShowCommandErrorKey(player, "Undeadbuilding", NULL), false;
    if (caster == building) {
        abilityLevel_t const *row = G_AbilityLevel(code, level);
        if (!row || !row->targs || !(S_SpellTargetMask(row->targs) & BZ_TARG_BIT(TARG_SELF)))
            return false;
    }
    if (unsummon_caster_immobile(caster) && !S_UnsummonInRange(caster, building, code, level))
        return false;
    /* Retail rejects incomplete structures before mana spend; the old path
     * treated every allied building as a valid Unsummon target. */
    if (G_GetConstruction(building)) return G_ShowCommandErrorKey(player, "Underconstruction", NULL), false;
    return true;
}

static void unsummon_credit(edict_t *thinker, edict_t *building, float removed_health) {
    UnitBalance_t const *bal;
    gameClient_t *client;
    float rate, fraction;
    int32_t gold_total, lumber_total, gold, lumber;
    unsummon_t *job = G_GetUnsummon(thinker);

    if (!job || !building || removed_health <= 0.0f || building->health.max_value <= 0.0f) return;
    bal = building->data.UnitBalance;
    if (!bal) bal = G_UnitBalance(building->class_id);
    if (!bal) return;

    /* Track demolition attributable to Unsummon rather than the building's
     * current HP.  Enemy damage therefore reduces the eventual refund, while
     * cumulative totals avoid losing the last resource to per-tick float *rounding. */
    job->removed_health += removed_health;
    rate = MAX(0.0f, S_SpellData(thinker->class_id, thinker->resources, 1));
    fraction = MIN(1.0f, job->removed_health / building->health.max_value);
    gold_total = (int32_t)floorf(MAX(0, bal->goldCost) * rate * fraction + 0.0001f);
    lumber_total = (int32_t)floorf(MAX(0, bal->lumberCost) * rate * fraction + 0.0001f);
    gold = MAX(0, gold_total - job->gold_paid);
    lumber = MAX(0, lumber_total - job->lumber_paid);
    job->gold_paid = gold_total;
    job->lumber_paid = lumber_total;
    if (gold <= 0 && lumber <= 0) return;

    client = G_GetPlayerClientByNumber(building->s.player);
    if (client && client->ps.number == building->s.player) {
        G_AddResource(&client->ps, PLAYERSTATE_RESOURCE_GOLD, gold);
        G_AddResource(&client->ps, PLAYERSTATE_RESOURCE_LUMBER, lumber);
        G_RefreshResourceBar(G_GetPlayerEntityByNumber(building->s.player));
    }
}

void unsummon_think(edict_t *thinker) {
    edict_t *caster = thinker ? thinker->owner : NULL;
    unsummon_t const *job = G_GetUnsummon(thinker);
    edict_t *building = job ? job->target : NULL;
    float damage, removed;

    if (!thinker) return;
    assert(job); /* The channel thinker is created with its demolition record. */
    if (job->approaching) return;
    if (!unsummon_thinker_target_valid(thinker, building) || M_IsDead(building)) {
        if (S_SpellChannelTarget(thinker) == building) unsummon_remove_status(building);
        S_SpellEndChannel(thinker);
        return;
    }

    damage = MAX(0.0f, S_SpellData(thinker->class_id, thinker->resources, 2)) * ((float)FRAMETIME / 1000.0f);
    if (damage <= 0.0f) {
        unsummon_remove_status(building);
        S_SpellEndChannel(thinker);
        return;
    }
    removed = MIN(building->health.value, damage);
    unsummon_credit(thinker, building, removed);
    G_AddHealth(building, -removed);
    if (building->health.value <= 0.0f) {
        unsummon_remove_status(building);
        unit_die(building, caster && caster->inuse ? caster : NULL);
        S_SpellEndChannel(thinker);
    }
}

static void unsummon_start(edict_t *worker, edict_t *thinker) {
    unsummon_t *job = G_GetUnsummon(worker);
    edict_t *building = job ? job->target : NULL;

    if (!worker || !thinker || !unsummon_target_valid(worker, building)) {
        if (worker) S_SpellCancelChannel(worker);
        return;
    }
    job->starting = true;
    job->approaching = false;
    G_GetUnsummon(thinker)->approaching = false;
    G_GetChannel(worker)->origin = worker->s.origin2;
    worker->goalentity = NULL;
    unit_setmove(worker, &unsummon_move_channel);
    job->starting = false;
    /* Buns names UnsummonTarget as its TargetArt, so the status shows it while it lasts; the channel also spawned
     * its own copy, which drew the model twice. */
    unsummon_add_status(building);
}

static void ai_unsummon_walk(edict_t *worker) {
    channel_t *cast = G_GetChannel(worker);
    unsummon_t const *job = G_GetUnsummon(worker);
    edict_t *building = job ? job->target : NULL;
    float distance, footprint, step;
    bool in_range, ready, blocked;
    edict_t *thinker = NULL;

    if (!job || !job->approaching || !unsummon_target_valid(worker, building)) {
        if (worker && cast && cast->code) S_SpellCancelChannel(worker);
        return;
    }
    in_range = S_UnsummonInRange(worker, building, job->ability, job->level);
    distance = M_DistanceToGoal(worker);
    step = unit_movedistance(worker);
    footprint = CM_DistanceToPathingFootprint(building, &worker->s.origin2);
    ready = in_range || (footprint < FLT_MAX &&
        footprint <= worker->collision + MAX(0.0f, S_SpellRange(job->ability, job->level)) +
            CM_PathCellWorldSize() * 1.41421356237f);
    if (ready) {
        /* An older persistent demolition may still belong to this worker; only
         * the thinker created by this approach order may start here. */
        FILTER_EDICTS(ent, ent->inuse && ent->think == unsummon_think &&
            ent->owner == worker && ent->class_id == job->ability &&
            G_GetChannel(ent)->serial == cast->serial &&
            G_GetUnsummon(ent)->target == building &&
            S_SpellChannelTarget(ent) == building) {
            thinker = ent;
            break;
        }
        if (thinker) unsummon_start(worker, thinker);
        return;
    }
    if (!worker->goalentity && !unsummon_prepare_approach(worker, building, job->ability, job->level)) {
        S_SpellCancelChannel(worker);
        return;
    }
    blocked = move_is_blocked(worker, distance, step);
    if (blocked || worker->movement->flow_unreachable ||
        (worker->movement->flow_goal_reached && !S_UnsummonInRange(worker, building, job->ability, job->level))) {
        S_SpellCancelChannel(worker);
        return;
    }
    unit_changeangle_for_radius_worker(worker, worker->collision);
    unit_moveindirection(worker);
}

static void unsummon_execute(edict_t *caster, spellTarget_t st, abilityitem_t const *spell) {
    edict_t *thinker;
    uint32_t level;

    if (!unsummon_validate(caster, st, spell, NULL)) return;
    level = S_SpellLevel(caster, spell->code);
    if (S_SpellData(spell->code, level, 2) <= 0.0f) {
        S_SpellCancelChannel(caster);
        return;
    }
    thinker = S_SpellChannelTargetThinker(caster, spell->code, st.entity);
    thinker->s.player = st.entity->s.player;
    thinker->resources = level;
    thinker->think = unsummon_think;
    /* The thinker owns the demolition ledger; the caster mirrors the approach so Move cannot cancel it. */
    unsummon_t *job = G_AddUnsummon(thinker), *approach = G_AddUnsummon(caster);
    job->target = approach->target = st.entity;
    job->target_spawn_time = approach->target_spawn_time = st.entity->spawn_time;
    job->ability = approach->ability = spell->code;
    job->level = approach->level = level;
    job->approaching = approach->approaching = true;
    if (S_UnsummonInRange(caster, st.entity, spell->code, level)) {
        unsummon_start(caster, thinker);
    } else if (unsummon_prepare_approach(caster, st.entity, spell->code, level)) {
        approach->starting = true;
        unit_setmove(caster, &unsummon_move_walk);
        approach->starting = false;
    } else {
        S_SpellCancelChannel(caster);
    }
}

static void unsummon_cancel_owned(edict_t *caster, uint32_t code) {
    channel_t *caster_cast = G_GetChannel(caster);
    if (!caster || !code) return;
    for (uint32_t i = 1; i < globals.num_edicts; i++) {
        edict_t *thinker = g_edicts + i;
        channel_t *thinker_cast = G_GetChannel(thinker);
        unsummon_t *job = G_GetUnsummon(thinker);
        if (!thinker->inuse || thinker->think != unsummon_think ||
            thinker->class_id != code || !job || !job->approaching || S_SpellChannelOwner(thinker) != caster)
            continue;
        /* S_SpellCancelChannel clears code before A_CANCEL, but preserves serial.
         * A retired approach thinker must not cancel a later cast of this code.
         * Started demolition is intentionally independent of later cancellation. */
        if (!caster_cast || !thinker_cast ||
            thinker_cast->serial != caster_cast->serial) continue;
        {
            edict_t *target = S_SpellChannelTarget(thinker);
            if (target) unsummon_remove_status(target);
        }
        job->target = NULL;
        job->approaching = false;
        thinker->goalentity = NULL;
        unsummon_cancel_approach(caster);
    }
}

BZ_ABILITY_PROC(CAbilityUnsummon) {
    channel_t *cast = G_GetChannel(ent);
    spellTarget_t target = (msg == A_VALIDATE || msg == A_EXECUTE) && call && call->target ?
        *call->target : MAKE(spellTarget_t, .type = SPELL_TARGET_NONE);
    switch (msg) {
    case A_VALIDATE:
        return unsummon_validate(ent, target, call ? call->item : NULL, call ? call->entity : NULL);
    case A_EXECUTE:
        unsummon_execute(ent, target, call ? call->item : NULL);
        return true;
    case A_CANCEL:
        unsummon_cancel_owned(ent, call && call->item ? call->item->code : MAKEFOURCC('A','u','n','s'));
        return true;
    case A_MOVE_LEAVE: {
        unsummon_t const *job = G_GetUnsummon(ent);
        if (job && job->starting) return true;
        if (ent && cast && cast->code) S_SpellCancelChannel(ent);
        return true;
    }
    default:
        return CAbilitySimpleSpell(ent, msg, call);
    }
}
