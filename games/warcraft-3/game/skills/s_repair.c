#include "s_skills.h"
#include "s_repair_cost.h"
#include "units/construction_finish.h"
#include <float.h>

bool repair_build_primary(edict_t *ent, edict_t *building);
void repair_build_legacy(edict_t *ent, edict_t *building);

static umove_t repair_move_walk;
static umove_t repair_move_work;
static umove_t repair_generic_move_walk;
static umove_t repair_generic_move_work;
static umove_t repair_legacy_move_work;

static bool repair_autocast_is_on(edict_t *ent);

/* The next repair_begin is the worker's own choice (its autocast, the site it just placed), which it takes back. */
static bool repair_self_given;

static void repair_code_string(uint32_t code, char out[5]) {
    memcpy(out, &code, 4);
    out[4] = '\0';
}

static abilityProc_t repair_handler(uint32_t code) {
    char rawcode[5];
    ability_t const *ability;
    if (!code) return NULL;
    repair_code_string(code, rawcode);
    ability = FindAbilityForCommand(rawcode);
    return ability ? ability->proc : NULL;
}

static uint32_t repair_find_code(edict_t *ent, abilityProc_t wanted, uint32_t preferred) {
    uint32_t fallback = 0;
    cstring_t abilities;

    if (!ent || !ent->data.UnitAbilities) return 0;
    abilities = ent->data.UnitAbilities->abilList;
    if (!abilities) return 0;

    PARSE_LIST(abilities, ability_name, parse_segment) {
        ability_t const *ability = FindAbilityForCommand(ability_name);
        abilityProc_t handler = ability ? ability->proc : NULL;
        uint32_t code;
        if (handler != CAbilityRepair && handler != CAbilityRepairGeneric) continue;
        if (wanted && handler != wanted) continue;
        code = FS_SLKKey(ability_name);
        if (preferred && code == preferred) return code;
        if (!fallback) fallback = code;
    }
    return fallback;
}

static AbilityData_t const *repair_data(edict_t *ent) {
    buildwork_t const *work = G_GetBuildwork(ent);
    return work && work->ability ? G_AbilityData(work->ability) : NULL;
}

static bool repair_list_has_token(cstring_t list, cstring_t full, cstring_t short_name) {
    if (!list || !*list || !full || !*full) return false;
    PARSE_LIST(list, item, parse_segment) {
        if (!strcasecmp(item, full) || (short_name && !strcasecmp(item, short_name))) return true;
    }
    return false;
}

static bool repair_target_has_classification(edict_t const *target, cstring_t wanted) {
    cstring_t classifications;

    if (!target || !wanted || !*wanted) return false;
    classifications = target->data.UnitBalance ? target->data.UnitBalance->type : NULL;
    if (!classifications || !*classifications) {
        classifications = target->data.UnitData ? target->data.UnitData->unitClassification : NULL;
    }
    return repair_list_has_token(classifications, wanted, NULL);
}

static bool repair_target_category_allowed(edict_t const *target, AbilityData_t const *data) {
    cstring_t targets;
    bool building;

    if (!target) return false;
    building = G_UnitIsStructure(target) || G_GetConstruction(target) != NULL;
    targets = data ? data->level[0].targs : NULL;

    /* Preserve the legacy completed-building fallback for sparse ROC/custom
     * rows that omit targs.  Expanding that fallback to ordinary units would
     * make Repair heal arbitrary organic units, so non-buildings require an
     * authored mechanical category. */
    if (!targets || !*targets) return building;

    if (repair_list_has_token(targets, "nonancient", "nona") &&
        repair_target_has_classification(target, "ancient")) {
        return false;
    }
    if (repair_list_has_token(targets, "ancient", "anci") &&
        !repair_target_has_classification(target, "ancient")) {
        return false;
    }

    if (building) {
        if (repair_list_has_token(targets, "structure", "stru")) return true;
#if BZ_COMPAT_WORKAROUNDS
        /* RoC's Human Ahrp row lists mechanical,friend,nonancient but omits
         * structure even though Peasants repair buildings. Keep the exception
         * tied to that legacy rawcode and its characteristic target mask. */
        return data && data->id == MAKEFOURCC('A','h','r','p') &&
               repair_list_has_token(targets, "mechanical", "mech") &&
               repair_list_has_token(targets, "friend", "frie") &&
               !repair_list_has_token(targets, "structure", "stru");
#else
        return false;
#endif
    }
    if (!repair_target_has_classification(target, "mechanical") ||
        !repair_list_has_token(targets, "mechanical", "mech")) {
        return false;
    }

    /* WC3 target categories overlap: a mechanical unit is still authored as
     * ground or air in UnitData.targType. Honor those physical target classes
     * when the Repair row constrains them. */
    if (repair_list_has_token(targets, "air", NULL) ||
        repair_list_has_token(targets, "ground", "grou")) {
        if (G_UnitTargetType(target) == TARG_AIR)
            return repair_list_has_token(targets, "air", NULL);
        if (G_UnitTargetType(target) == TARG_GROUND)
            return repair_list_has_token(targets, "ground", "grou");
        return false;
    }
    return true;
}

static bool repair_target_relation_allowed(edict_t *ent, edict_t *target, AbilityData_t const *data) {
    cstring_t targets;

    if (!ent || !target) return false;
    if (target->s.player == ent->s.player) return true;
    targets = data ? data->level[0].targs : NULL;
    if (!targets || !*targets) return false;

    /* Stock Repair uses Friend: owner or ally. Keep enemy/neutral targeting
     * out until the rest of Repair's relation-mask surface is needed. */
    if (repair_list_has_token(targets, "friend", "frie") ||
        repair_list_has_token(targets, "allies", "alli")) {
        return S_SharesSpells(ent, target);
    }
    return false;
}

static bool repair_target_is_float(edict_t const *target) {
    cstring_t movetp = target && target->data.UnitData ? target->data.UnitData->moveTypeName : NULL;
    return movetp && !strcasecmp(movetp, "float");
}

static bool repair_primary_active(edict_t *building) {
    construction_t *site = G_GetConstruction(building);
    edict_t *worker;
    if (!building || !site) return false;
    worker = site->primary_builder;
    return worker && worker->inuse && !(worker->svflags & SVF_DEADMONSTER) && worker->build == building &&
           worker->currentmove && worker->currentmove->proc == CAbilityRepair;
}

static void repair_promote_primary(edict_t *building, edict_t const *exclude) {
    construction_t *site = G_GetConstruction(building);
    if (!building || !site || !site->paused) return;
    FILTER_EDICTS(other, other != exclude && other->inuse && !(other->svflags & SVF_DEADMONSTER) &&
                  other->build == building && other->currentmove && other->currentmove->proc == CAbilityRepair) {
        buildwork_t *other_work = G_GetBuildwork(other);
        if (!other_work) continue;
        other_work->primary = true;
        site->primary_builder = other;
        S_RepairBuilderChanged(building);
        return;
    }
}

/* The repair ability's Effectsoundlooped (Renew's WispRenewLoop, Restore's AcolyteRestoreLoop) sounds from the
 * worker while it works on the building, as 1.29.2 plays it; it was silent (#756). Like the movement loop it never
 * takes or clears a slot another loop holds. */
static void repair_loop_sound(edict_t *ent, bool on) {
    buildwork_t const *work = G_GetBuildwork(ent);
    uint16_t const loop = work ? (uint16_t)G_AbilityEffectSoundIndex(work->ability, true) : 0;
    if (!loop) return;
    if (on && !ent->s.sound) ent->s.sound = loop;
    else if (!on && ent->s.sound == loop) ent->s.sound = 0;
}

/* `building` is named by the caller: a unit told to stand has cleared its build by now, and the other workers there must
 * still hear that it left. */
static void repair_release(edict_t *ent, edict_t *building) {
    bool was_primary;
    buildwork_t *work = G_GetBuildwork(ent);
    if (!work) return;
    S_WorkCastCut(ent); /* a repair that had not finished */
    repair_loop_sound(ent, false);
    was_primary = work->primary;
    construction_t *site = G_GetConstruction(building);
    bool const helped = site && !was_primary && ent->currentmove == &repair_move_work;
    if (was_primary && building && site && site->primary_builder == ent) {
        site->primary_builder = NULL;
    }
    if (ent->build == building) ent->build = NULL;
    *work = (buildwork_t){ .component = work->component };
    if (was_primary && building && site && !site->primary_builder)
        repair_promote_primary(building, ent);
    if (helped) S_RepairHelperLeft(building);
}

void S_CancelRepair(edict_t *ent) {
    abilityProc_t ability;
    edict_t *building;
    edict_t *goal;
    buildwork_t const *work = G_GetBuildwork(ent);

    if (!work || !work->ability) return;
    ability = repair_handler(work->ability);
    if (ability != CAbilityRepair && ability != CAbilityRepairGeneric) return;
    building = ent->build;
    goal = ent->goalentity;
    /* A replacement order installs its goal before unit_setmove() cancels the
     * old Repair move. Preserve that replacement goal, but still retire the
     * Repair-owned goal on an ordinary Stop/stand transition. unit_stand()
     * clears build before switching moves, so when no build pointer remains the
     * current Repair goal is the best surviving identity for the old target. */
    if (!building && ent->currentmove && ent->currentmove->proc == ability)
        building = goal;
#ifdef WC3_DEBUG_AUTOCAST
    if (G_AutocastDebugLevel() >= 1) {
        fprintf(stderr,
                "WC3_AUTOREPAIR cancel worker=%ld build=%ld goal=%ld move=%s autocast=%d\n",
                g_edicts ? (long)(ent - g_edicts) : -1L,
                building && g_edicts ? (long)(building - g_edicts) : -1L,
                goal && g_edicts ? (long)(goal - g_edicts) : -1L,
                ent->currentmove && ent->currentmove->animation ? ent->currentmove->animation : "<none>",
                repair_autocast_is_on(ent) ? 1 : 0);
    }
#endif
    repair_release(ent, building);
    if (ent->goalentity == building) ent->goalentity = NULL;
}

/* Finish Repair consistently: completed Town Halls return their workers to gold mining. */
static void repair_stop_reason(edict_t *ent, cstring_t reason) {
    edict_t *building = ent ? ent->build : NULL;
    construction_t *site = G_GetConstruction(building);
    /* Fix (#2824): previously hardcoded htow, skipping custom w3u Town Halls. Retail 1.29.2
     * resumes gold harvesting after finishing any building that returns gold (Argl/Argd),
     * even without the townhall classification, and stays idle for non-dropoff halls. */
    bool resume_harvest = building && ent && building->s.player == ent->s.player &&
                          S_UnitTypeReturnsGold(building->class_id) && reason &&
                          (!strcmp(reason, "construction_complete") || !strcmp(reason, "repair_complete") ||
                           (!strcmp(reason, "work_target_invalid") && !site &&
                            building->health.value >= building->health.max_value));
#ifdef WC3_DEBUG_AUTOCAST
    if (G_AutocastDebugLevel() >= 1 && ent) {
        fprintf(stderr,
                "WC3_AUTOREPAIR stop worker=%ld build=%ld reason=%s hp=%.1f/%.1f autocast=%d\n",
                g_edicts ? (long)(ent - g_edicts) : -1L,
                building && g_edicts ? (long)(building - g_edicts) : -1L,
                reason ? reason : "unknown",
                building ? building->health.value : 0.0f,
                building ? building->health.max_value : 0.0f,
                repair_autocast_is_on(ent) ? 1 : 0);
    }
#else
    (void)reason;
#endif
#ifdef WC3_DEBUG_BUILD
    fprintf(stderr, "WC3_BUILD repair-stop worker=%ld reason=%s building=%ld id=%.4s active=%d hp=%.1f/%.1f primary=%d move=%s goal=%ld\n",
            ent && g_edicts ? (long)(ent - g_edicts) : -1L, reason ? reason : "unknown",
            building && g_edicts ? (long)(building - g_edicts) : -1L,
            building ? (cstring_t)&building->class_id : "----",
            building ? (site != NULL) : 0,
            building ? building->health.value : 0.0f, building ? building->health.max_value : 0.0f,
            ent && G_GetBuildwork(ent)->primary ? 1 : 0,
            ent && ent->currentmove && ent->currentmove->animation ? ent->currentmove->animation : "<none>",
            ent && ent->goalentity && g_edicts ? (long)(ent->goalentity - g_edicts) : -1L);
#endif
    /* The order is still current for these triggers, as in 1.29.2 (#3201); one of them may give the worker another. */
    if (ent && !S_WorkCastFinish(ent)) return;
    if (ent) ent->goalentity = NULL;
    repair_release(ent, ent ? ent->build : NULL);
    if (resume_harvest) {
        /* Retail returns Town Hall builders to work after the final Repair tick;
         * standing here left the Human04 workers idle.  Remaining builders see
         * work_target_invalid after the first builder fills the shared target. */
        unit_issueimmediateorder(ent, "autoharvestgold");
        return;
    }
    if (ent && ent->stand) ent->stand(ent);
}

static bool repair_target_valid(edict_t *ent, edict_t *target, uint32_t code, bool primary) {
    construction_t *site = G_GetConstruction(target);
    abilityProc_t handler = repair_handler(code);
    AbilityData_t const *data = G_AbilityData(code);

    if (!ent || !target || !target->inuse || M_IsDead(target)) return false;
    if (!target->data.UnitBalance || !repair_target_category_allowed(target, data)) return false;
    if (!repair_target_relation_allowed(ent, target, data)) return false;
    /* Liquid Fire prevents repair until its timed status expires. */
    if (G_UnitIsStructure(target) &&
        G_UnitStatusLevel(target, MAKEFOURCC('B','l','i','q'))) return false;

    if (site) {
        /* Human power building is construction ownership, not ordinary Friend
         * Repair. Do not let an allied worker become another player's primary
         * or additional builder through this completed-unit target expansion. */
        if (target->s.player != ent->s.player) return false;
        /* Power Build is a Human construction rule. Orc, Undead, and Night
         * Elf structures progress autonomously and ordinary Repair must not
         * become an accidental second construction clock for them. */
        if (site->type != CONSTRUCTION_HUMAN) return false;
        /* DataD is the extra-worker power-build ratio. The primary Human
         * builder always contributes at 1.0 and must not be rejected merely
         * because DataD is zero/missing for additional workers. */
        return handler == CAbilityRepair && data && site->paused &&
               (primary || data->level[0].data[3].number > 0.0f);
    }
    /* A target that turned whole at the worker's hands or by a script keeps it at work until it next looks (#3274). */
    workCast_t const *cast = G_GetWorkCast(ent);
    return target->health.value < target->health.max_value || (cast && cast->finished && ent->build == target);
}

static float repair_range(AbilityData_t const *data, edict_t const *target) {
    float range = data ? MAX(0.0f, data->level[0].range) : 0.0f;

    /* Repair DataE is the naval range bonus. Warsmash applies it only to unit
     * targets whose authored movement type is float. */
    if (data && repair_target_is_float(target)) {
        range += MAX(0.0f, data->level[0].data[4].number);
    }
    return range;
}

/* Work may begin only from the worker's current position.  Do not include the
 * next movement step here: doing so makes walk hand off early, then the work
 * state immediately fail the same range check before applying repair/build
 * progress, producing a walk/work oscillation with zero HP/progress change. */
static bool repair_reaches(edict_t const *ent, edict_t *target, AbilityData_t const *data) {
    float const range = repair_range(data, target);
    if (G_UnitIsStructure(target)) {
        float const footprint = CM_DistanceToPathingFootprint(target, &ent->s.origin2);
        if (footprint < FLT_MAX) return footprint <= ent->collision + range;
    }
    return Vector2_distance(&target->s.origin2, &ent->s.origin2) <= ent->collision + target->collision + range;
}

static bool repair_in_range(edict_t *ent, edict_t *target) {
    return ent && target && repair_reaches(ent, target, repair_data(ent));
}

/* A net and roots keep the worker from repairing even what it stands beside, Purge's pause from walking there. 1.29.2
 * refuses the order then (net-new-orders.j, #2139); ours took it and marched on the spot. */
static bool repair_held_back(edict_t const *ent, edict_t *target, uint32_t code) {
    return S_BindBarsWork(ent) || (S_UnitIsBound(ent) && !repair_reaches(ent, target, G_AbilityData(code)));
}

static void repair_set_work(edict_t *ent) {
    edict_t *building = ent ? ent->build : NULL;

    if (!ent || !building) return;
    ent->goalentity = building;
    move_reset_progress(ent);
    if (repair_handler(G_GetBuildwork(ent)->ability) == CAbilityRepairGeneric)
        unit_setmove(ent, &repair_generic_move_work);
    else
        unit_setmove(ent, &repair_move_work);
    repair_loop_sound(ent, true); /* after the move, whose pose ends the walk's movement loop */
}

/* The worker is at the building: Repair's spell events, once for the order (#3201). They name the building's place too,
 * except where the worker gave itself the work. false: a trigger took it off the work. */
static bool repair_cast_begin(edict_t *ent) {
    edict_t *building = ent->build;
    buildwork_t const *work = G_GetBuildwork(ent);
    if (S_WorkCastActive(ent)) return true;
    if (!S_WorkCastBegin(ent, work->ability, building, work->self_given ? NULL : &building->s.origin2) ||
        ent->build != building) return false;
    G_GetWorkCast(ent)->finished = !G_GetConstruction(building);
    if (S_RepairPayFirst(ent, building)) return true;
    /* The player spent the money while the worker walked (#3322). */
    repair_stop_reason(ent, "unaffordable");
    return false;
}

/* 1.29.2 answers true to a script's second repair order at the building under repair and goes on without an event. */
bool S_RepairGoesOn(edict_t const *ent, uint32_t order, edict_t const *building) {
    buildwork_t const *work = G_GetBuildwork(ent);
    return work && work->ability && S_WorkCastActive(ent) && ent->build == building && G_GetCurrentOrderId(ent) == order;
}

bool S_RepairStartNow(edict_t *ent) {
    if (ent->currentmove != &repair_move_work && ent->currentmove != &repair_generic_move_work) return false;
    repair_cast_begin(ent);
    return true;
}

/* A candidate interaction point is claimed when another worker assigned to the
 * same building already stands on it or is walking to it.  Collect the claimed
 * positions once per slot search so the per-candidate check below is a tight
 * array loop instead of re-scanning every edict for each 30-degree step. */
#define REPAIR_MAX_SLOT_CLAIMS 64

static uint32_t repair_collect_slot_claims(edict_t *self, edict_t *building,
                                           vec2_t *points, float *radii) {
    uint32_t count = 0;

    FILTER_EDICTS(other, other != self && other->inuse && !M_IsDead(other) &&
                  other->build == building) {
        float const rr = self->collision + other->collision + 2.0f;
        if (count < REPAIR_MAX_SLOT_CLAIMS) {
            points[count] = other->s.origin2;
            radii[count] = rr;
            count++;
        }
        if (other->goalentity && count < REPAIR_MAX_SLOT_CLAIMS) {
            points[count] = other->goalentity->s.origin2;
            radii[count] = rr;
            count++;
        }
    }
    return count;
}

static bool repair_point_claimed(vec2_t const *point, vec2_t const *points,
                                 float const *radii, uint32_t count) {
    for (uint32_t i = 0; i < count; i++)
        if (Vector2_distance(&points[i], point) < radii[i])
            return true;
    return false;
}

/* Pick a repair/build position around the target footprint.  The nearest legal
 * point is preferred, but when another worker already claims it, rotate around
 * the footprint in 30-degree steps so a group surrounds the building instead of
 * queueing on one spot. */
static bool repair_find_interaction_slot(edict_t *self, edict_t *building,
                                         float interaction_range, vec2_t *out) {
    uint8_t const flags = M_UnitStaticPathingFlags(self);
    vec2_t nearest;
    vec2_t const center = building->s.origin2;
    vec2_t claims[REPAIR_MAX_SLOT_CLAIMS];
    float claim_radii[REPAIR_MAX_SLOT_CLAIMS];
    uint32_t const nclaims = repair_collect_slot_claims(self, building, claims, claim_radii);
    float base, radius;

    if (!CM_FindApproachPointToFootprintForRadius(building, &self->s.origin2,
                                                  interaction_range, self->collision, &nearest))
        return false;
    if (!repair_point_claimed(&nearest, claims, claim_radii, nclaims)) {
        *out = nearest;
        return true;
    }
    base = atan2f(nearest.y - center.y, nearest.x - center.x);
    radius = Vector2_distance(&center, &nearest);
    for (int step = 1; step <= 6; step++) {
        for (int sign = -1; sign <= 1; sign += 2) {
            float const angle = base + (float)sign * (float)step * (30.0f * (float)M_PI / 180.0f);
            vec2_t const cand = Vector2_mad(&center, radius,
                                            &MAKE(vec2_t, cosf(angle), sinf(angle)));
            if (CM_DistanceToPathingFootprint(building, &cand) > interaction_range) continue;
            if (!CM_PointIsPathableForRadiusFlags(&cand, self->collision, flags)) continue;
            if (!CM_LineIsPathableForRadiusFlags(&self->s.origin2, &cand, self->collision, flags)) continue;
            if (repair_point_claimed(&cand, claims, claim_radii, nclaims)) continue;
            *out = cand;
            return true;
        }
    }
    *out = nearest; /* every slot is claimed: queue on the nearest one */
    return true;
}

static bool repair_prepare_approach(edict_t *ent) {
    edict_t *building = ent ? ent->build : NULL;
    vec2_t approach;
    float interaction_range;
    bool found;

    if (!ent || !building) return false;
    interaction_range = ent->collision + repair_range(repair_data(ent), building);

    /* Mobile mechanical units are live movement goals, not static pathing
     * footprints. Following the entity also lets Repair track a target that
     * moves while the worker is approaching it. */
    if (!G_UnitIsStructure(building)) {
        ent->goalentity = building;
        move_reset_progress(ent);
        return true;
    }

    /* Fix (#2814): flyers and SetUnitPathing(u, false) builders fly/walk straight toward
     * the structure using their own pathing layer. Calling ground-only repair_find_interaction_slot
     * first used to steer flying builders sideways around adjacent towers to an open ground edge. */
    if (G_UnitHasFlag(ent, UNIT_FLAG_NO_PATHING) || (ent->aiflags & AI_FLYING) || !building->pathtex) {
        ent->goalentity = building;
        move_reset_progress(ent);
        return true;
    }

    found = repair_find_interaction_slot(ent, building, interaction_range, &approach);
    if (found) {
        ent->goalentity = Waypoint_add(&approach);
        move_reset_progress(ent);
        return true;
    }

    return false;
}

static bool repair_set_walk(edict_t *ent) {
    if (!repair_prepare_approach(ent)) {
        repair_stop_reason(ent, "no_approach");
        return false;
    }
    repair_loop_sound(ent, false); /* walking back into range is not work */
    if (repair_handler(G_GetBuildwork(ent)->ability) == CAbilityRepairGeneric)
        unit_setmove(ent, &repair_generic_move_walk);
    else
        unit_setmove(ent, &repair_move_walk);
    return true;
}

static void ai_repair_walk(edict_t *ent) {
    edict_t *building = ent ? ent->build : NULL;
    float distance, step;
    buildwork_t const *work = G_GetBuildwork(ent);

    if (!building || !repair_target_valid(ent, building, work->ability, work->primary)) {
        repair_stop_reason(ent, "walk_target_invalid");
        return;
    }
    if (repair_in_range(ent, building)) {
        repair_set_work(ent);
        repair_cast_begin(ent);
        return;
    }

    distance = M_DistanceToGoal(ent);
    step = unit_movedistance(ent);
    if (move_is_blocked(ent, distance, step)) {
        repair_stop_reason(ent, "walk_blocked");
        return;
    }

    unit_changeangle_for_radius(ent, ent->collision);

    if (ent->movement->flow_goal_reached && !repair_in_range(ent, building)) {
        repair_stop_reason(ent, "walk_goal_reached_out_of_range");
        return;
    }
    if (ent->movement->flow_unreachable) {
        repair_stop_reason(ent, "walk_unreachable");
        return;
    }
    unit_moveindirection(ent);
}

static void ai_repair(edict_t *ent) {
    edict_t *building = ent ? ent->build : NULL;
    construction_t *site = G_GetConstruction(building);
    AbilityData_t const *data;
    edictStat_s *hp;

    buildwork_t const *work = G_GetBuildwork(ent);
    if (!building || !repair_target_valid(ent, building, work->ability, work->primary)) {
        repair_stop_reason(ent, "work_target_invalid");
        return;
    }
    if (S_UnitIsFreezingBreathFrozen(building)) return;
    if (!repair_in_range(ent, building)) {
        repair_set_walk(ent);
        return;
    }
    /* Work no order call began: a queued order's. Its triggers may have changed the building, so look again. */
    if (!S_WorkCastActive(ent)) {
        if (repair_cast_begin(ent)) ai_repair(ent);
        return;
    }

    data = repair_data(ent);
    hp = &building->health;
    unit_facegoal(ent);

    if (site) {
        float ratio;
        float duration;
        float hp_gain;
        float start_hp;

        if (!site->paused || !data) {
            repair_stop_reason(ent, "construction_not_paused_or_no_data");
            return;
        }
        if (!work->primary && !repair_primary_active(building)) {
            G_GetBuildwork(ent)->primary = true;
            site->primary_builder = ent;
            S_RepairBuilderChanged(building);
        }
        if (G_GetBuildwork(ent)->primary) {
            if (site->primary_builder != ent) {
                repair_stop_reason(ent, "lost_primary_builder");
                return;
            }
            ratio = 1.0f;
        } else {
            ratio = data->level[0].data[3].number;
            if (ratio <= 0.0f) {
                repair_stop_reason(ent, "invalid_power_build_ratio");
                return;
            }
        }
        duration = MAX(1.0f, (float)building->data.UnitBalance->buildTime * 1000.0f);
        site->progress += (float)FRAMETIME * ratio;
        G_UpdateConstructionAnimation(building);
        start_hp = MAX(1.0f, hp->max_value * 0.10f);
        hp_gain = (hp->max_value - start_hp) * ((float)FRAMETIME * ratio / duration);
        G_AddHealth(building, hp_gain);
#ifdef WC3_DEBUG_BUILD
        fprintf(stderr, "WC3_BUILD repair-progress worker=%ld move=%s primary=%u ratio=%.3f building=%ld id=%.4s progress=%.1f/%.1f health=%.1f/%.1f frame=%u\n",
                (long)(ent - g_edicts), ent->currentmove && ent->currentmove->animation ? ent->currentmove->animation : "<none>",
                work->primary, ratio, (long)(building - g_edicts),
                (cstring_t)&building->class_id, site->progress,
                duration, hp->value, hp->max_value, building->s.frame);
#endif
        if (site->progress >= duration) {
            uint32_t const worker_serial = ent->serial, building_serial = building->serial;
            umove_t const *work_move = ent->currentmove;
            G_CompleteConstruction(building);
            if (G_ConstructionUnitCurrent(ent, worker_serial) &&
                ent->currentmove == work_move && ent->build == building) {
                /* The same slot may now hold another unit. Release the old Repair without touching that unit. */
                if (building->serial != building_serial) ent->build = NULL;
                repair_stop_reason(ent, "construction_complete");
            }
        } else if (S_RepairPay(ent, building, (float)FRAMETIME / 1000.0f) == REPAIR_SHORT) {
            FILTER_EDICTS(other, S_RepairHelps(other, building)) repair_stop_reason(other, "unaffordable");
        }
        return;
    }

    bool whole = hp->value >= hp->max_value;
    if (data) {
        UnitBalance_t const *balance = building->data.UnitBalance;
        float seconds = (float)FRAMETIME / 1000.0f;
        float duration = S_RepairSeconds(balance);
        float time_ratio = data->level[0].data[1].number;
        float hp_rate;

        if (duration <= 0.0f || time_ratio <= 0.0f) {
            repair_stop_reason(ent, "invalid_repair_rates");
            return;
        }
        /* Retail Rep2 (DataB, Repair Time Ratio) scales total repair duration
         * (reptm * time_ratio), not repair speed. Previously multiplied by
         * time_ratio, making stock 1.5x repairs 2.25x faster than retail. */
        float total_time = duration * time_ratio;
        hp_rate = hp->max_value / total_time;
        G_AddHealth(building, hp_rate * seconds);
        repairPay_t const pay = S_RepairPay(ent, building, seconds);
        if (pay == REPAIR_SHORT) {
            repair_stop_reason(ent, "unaffordable");
            return;
        }
        whole = pay == REPAIR_WHOLE;
    }
    if (whole) {
        G_SetHealth(building, hp->max_value);
        /* Repair completes the worker's order; the target may still be training, researching, or attacking. */
        repair_stop_reason(ent, "repair_complete");
    }
}

static void ai_repair_legacy(edict_t *ent) {
    edict_t *building = ent ? ent->build : NULL;
    edictStat_s *hp;

    if (!building || !building->inuse || (M_IsDead(building) && building->build != building) ||
        building->data.UnitBalance->buildTime <= 0) {
        if (ent) ent->stand(ent);
        return;
    }
    hp = &building->health;
    if (G_PlayerInstantBuild(building->s.player))
        G_SetHealth(building, hp->max_value);
    else
        G_AddHealth(building, hp->max_value * (float)FRAMETIME * G_PlayerWorkRate(building->s.player) /
                    ((float)building->data.UnitBalance->buildTime * 1000.0f)); /* warpten: 16 times */
    if (hp->value >= hp->max_value) {
        G_SetHealth(building, hp->max_value);
        if (WC3_TUTORIAL_DEBUG_ENABLED()) {
            fprintf(stderr,
                    "WC3_QUEST_BUILD legacy-complete worker=%ld id=%.4s building=%ld id=%.4s health=%.1f/%.1f worker_build=%ld building_build=%ld\n",
                    (long)(ent - globals.edicts), (cstring_t)&ent->class_id,
                    (long)(building - globals.edicts), (cstring_t)&building->class_id,
                    hp->value, hp->max_value,
                    ent->build ? (long)(ent->build - globals.edicts) : -1L,
                    building->build ? (long)(building->build - globals.edicts) : -1L);
        }
        /* Legacy race construction used to stop here without ever publishing
         * EVENT_PLAYER_UNIT_CONSTRUCT_FINISH.  Route the self-linked build
         * sentinel through the shared completion lifecycle so campaign
         * triggers (for example Prologue02's Orc Burrow objective) fire. */
        uint32_t const worker_serial = ent->serial, building_serial = building->serial;
        umove_t const *work_move = ent->currentmove;
        G_CompleteConstruction(building);
        if (!G_ConstructionUnitCurrent(ent, worker_serial) ||
            ent->currentmove != work_move || ent->build != building) return;
        if (building->serial != building_serial) ent->goalentity = NULL;
        ent->stand(ent);
        if (WC3_TUTORIAL_DEBUG_ENABLED() && building->serial == building_serial) {
            fprintf(stderr,
                    "WC3_QUEST_BUILD legacy-release worker=%ld id=%.4s building=%ld id=%.4s worker_build=%ld goal=%ld building_build=%ld\n",
                    (long)(ent - globals.edicts), (cstring_t)&ent->class_id,
                    (long)(building - globals.edicts), (cstring_t)&building->class_id,
                    ent->build ? (long)(ent->build - globals.edicts) : -1L,
                    ent->goalentity ? (long)(ent->goalentity - globals.edicts) : -1L,
                    building->build ? (long)(building->build - globals.edicts) : -1L);
        }
    }
}

static umove_t repair_move_walk = { "walk", ai_repair_walk, NULL, CAbilityRepair, .travel = true };
static umove_t repair_move_work = { "stand work", ai_repair, NULL, CAbilityRepair };
static umove_t repair_generic_move_walk = { "walk", ai_repair_walk, NULL, CAbilityRepairGeneric, .travel = true };
static umove_t repair_generic_move_work = { "stand work", ai_repair, NULL, CAbilityRepairGeneric };
static umove_t repair_legacy_move_work = { "stand work", ai_repair_legacy, NULL, CAbilityRepair };

/* A stun or a pause takes the hammer away (S_WorkStartsOver). The worker's walk finds it in reach and takes it up again. */
void S_RepairStartsOver(edict_t *ent) {
    if (ent->currentmove == &repair_legacy_move_work) return; /* has no walk; its building goes on without a pose */
    repair_loop_sound(ent, false);
    unit_setmove(ent, ent->currentmove == &repair_generic_move_work ? &repair_generic_move_walk : &repair_move_walk);
}

/* Renderer presentation must follow actual Repair work, not an assigned or
 * approaching worker. An unfinished Human building can have several workers;
 * only a live worker executing the work move contributes progress. */
bool S_RepairWorkerAdvancingHumanConstruction(edict_t const *worker, edict_t const *building) {
    buildwork_t *work = G_GetBuildwork(worker);
    return worker && building && worker->inuse && !G_UnitHasFlag(worker, UNIT_FLAG_PAUSED) &&
           G_UnitIsWorldActive(worker) && !(worker->svflags & SVF_DEADMONSTER) &&
           worker->health.value > 0.0f && worker->build == building &&
           work && work->ability &&
           worker->currentmove == &repair_move_work;
}

static bool repair_begin(edict_t *ent, edict_t *building, uint32_t code, bool primary) {
    bool const self_given = repair_self_given;
    repair_self_given = false;
    if (!ent || !building || !code || !repair_target_valid(ent, building, code, primary)) return false;
#ifdef WC3_DEBUG_BUILD
    fprintf(stderr, "WC3_BUILD repair-begin worker=%ld building=%ld id=%.4s primary=%d origin=(%.1f,%.1f)\n",
            (long)(ent - g_edicts), (long)(building - g_edicts), (cstring_t)&building->class_id, primary,
            ent->s.origin2.x, ent->s.origin2.y);
#endif
    S_CancelRepair(ent);
    ent->build = building;
    ent->goalentity = building;
    if (WC3_TUTORIAL_DEBUG_ENABLED()) {
        fprintf(stderr,
                "WC3_QUEST_BUILD legacy-link worker=%ld id=%.4s building=%ld id=%.4s health=%.1f/%.1f\n",
                (long)(ent - globals.edicts), (cstring_t)&ent->class_id,
                (long)(building - globals.edicts), (cstring_t)&building->class_id,
                building->health.value, building->health.max_value);
    }
    buildwork_t *work = G_AddBuildwork(ent);
    *work = (buildwork_t){ .component = work->component, .ability = code, .primary = primary, .self_given = self_given };
    move_reset_progress(ent);
#ifdef WC3_DEBUG_AUTOCAST
    if (G_AutocastDebugLevel() >= 1) {
        char rawcode[5];
        repair_code_string(code, rawcode);
        fprintf(stderr,
                "WC3_AUTOREPAIR begin worker=%ld target=%ld code=%s primary=%d in_range=%d autocast=%d\n",
                g_edicts ? (long)(ent - g_edicts) : -1L,
                g_edicts ? (long)(building - g_edicts) : -1L,
                rawcode, primary ? 1 : 0,
                repair_in_range(ent, building) ? 1 : 0,
                repair_autocast_is_on(ent) ? 1 : 0);
    }
#endif

    if (primary) {
        /* The primary builder stays exactly where the accepted build order
         * ended.  It may legally stand inside the freshly baked site: Repair
         * range is measured against the authored footprint, so the worker is
         * already in range and starts hammering.  Earlier builds relocated the
         * worker to the first ring exit via SP_FindUnitExitPosition(), which
         * produced a visible horizontal jump at construction start.  Steps out
         * of the worker's own site are handled by the generic footprint egress
         * in s_move.c. */
        G_GetConstruction(building)->primary_builder = ent;
    }

    if (repair_in_range(ent, building)) repair_set_work(ent);
    else if (!repair_set_walk(ent)) return false;
    return true;
}

/* Starts the Human builder's Repair on its placed site; false when it has no Repair and stands idle instead. */
bool repair_build_primary(edict_t *ent, edict_t *building) {
    construction_t *site = G_GetConstruction(building);
    uint32_t code = repair_find_code(ent, CAbilityRepair, 0);
    repair_self_given = code != 0;
    if (code && repair_begin(ent, building, code, true)) return true;
    /* A builder without Repair places the foundation and stands idle beside
     * it (order 0 in retail); the site waits for a Repair worker. */
    if (building && site && site->primary_builder == ent)
        site->primary_builder = NULL;
    ent->stand(ent);
    return false;
}

void repair_build_legacy(edict_t *ent, edict_t *building) {
    if (!ent || !building) return;
    /* Legacy construction keeps the worker at the accepted build site; it must
     * not teleport (custom/unknown workers walked here through the build
     * order).  The building's own build clock still advances. */
    ent->build = building;
    ent->goalentity = building;
    /* Mark self-linked legacy construction and clear any pre-existing damage fire before health ramps (#2802). */
    building->build = building;
    S_RefreshAbilityLevel(building, FindAbilityByClassname("Afih"));
    buildwork_t *work = G_AddBuildwork(ent);
    *work = (buildwork_t){ .component = work->component }; /* Legacy construction work has no concrete Repair rawcode. */
    unit_setmove(ent, &repair_legacy_move_work);
}

bool G_UnitHasHumanRepair(edict_t *ent) {
    return repair_find_code(ent, CAbilityRepair, 0) != 0;
}

/* The message for a player who cannot begin the repair, NULL for one who can. */
static cstring_t repair_order_short(edict_t const *ent, edict_t *target, uint32_t code) {
    return S_RepairShort(ent, target, code, G_GetConstruction(target) && !repair_primary_active(target));
}

bool S_OrderRepair(edict_t *ent, edict_t *target, uint32_t preferred) {
    construction_t *site = G_GetConstruction(target);
    abilityProc_t wanted = NULL;
    uint32_t code;
    bool primary = false;

    if (!ent || !target) return false;
    if (preferred) {
        wanted = repair_handler(preferred);
        if (wanted != CAbilityRepair && wanted != CAbilityRepairGeneric) return false;
    }
    code = repair_find_code(ent, wanted, preferred);
    if (!code) return false;

    if (site) {
        /* Friend permits ordinary allied Repair, not construction ownership.
         * Reject before touching primary_builder so an allied Repair click can
         * never detach the owning player's Human builder. */
        if (target->s.player != ent->s.player) return false;
        if (repair_handler(code) != CAbilityRepair) return false;
        if (!repair_primary_active(target)) {
            site->primary_builder = NULL;
            primary = true;
        }
    }
    if (!repair_target_valid(ent, target, code, primary) || repair_held_back(ent, target, code)) return false;
    /* Fix (#3322): ours answered true to a player without money, sent the worker and stopped it later. 1.29.2 answers
     * false without an event, and the order before it goes on. */
    if (repair_order_short(ent, target, code)) return false;

    return repair_begin(ent, target, code, primary);
}

bool S_RepairSmart(edict_t *ent, edict_t *target) {
    return S_OrderRepair(ent, target, 0);
}

/* The order of the worker's own ability: a Peasant's "repair", an Acolyte's "restoration", a Wisp's "renew". */
static cstring_t repair_order(edict_t *ent) {
    uint32_t const code = repair_find_code(ent, NULL, 0);
    cstring_t const order = code ? S_AbilityOrder(ent, code) : NULL;
    return order ? order : "repair";
}

/* Fix (#3201): only "repair" was taken, so a script's IssueTargetOrder(acolyte, "restoration", ziggurat) and a Wisp's
 * "renew" answered false, which 1.29.2 takes. TODO: whether an Acolyte takes "repair" there was not measured. */
bool S_RepairTakesOrder(edict_t *ent, cstring_t order) {
    return !strcmp(order, "repair") || !strcmp(order, repair_order(ent));
}

#define REPAIR_AUTOCAST_MAX_TARGETS 256 // entities; bounded candidates considered by one Auto Repair acquisition scan

static bool repair_autocast_is_on(edict_t *ent) {
    return ent && (ent->aiflags & AI_AUTOCAST_REPAIR) != 0;
}

static void repair_autocast_set(edict_t *ent, bool enabled) {
    if (!ent) return;
    if (enabled) ent->aiflags |= AI_AUTOCAST_REPAIR;
    else ent->aiflags &= ~AI_AUTOCAST_REPAIR;
}

static cstring_t repair_autocast_reject_reason(edict_t *ent, edict_t *target, uint32_t code) {
    construction_t *site = G_GetConstruction(target);
    abilityProc_t handler;
    AbilityData_t const *data;
    bool primary = false;

    if (!ent) return "no_worker";
    if (!target) return "no_target";
    if (!code) return "no_repair_code";
    if (!target->inuse) return "unused";
    if (M_IsDead(target)) return "dead";
    if (!target->data.UnitBalance) return "no_balance";

    handler = repair_handler(code);
    data = G_AbilityData(code);
    if (!repair_target_category_allowed(target, data)) return "target_category";
    if (!repair_target_relation_allowed(ent, target, data)) return "target_relation";
    if (site) {
        if (handler != CAbilityRepair) return "construction_requires_human_repair";
        if (!site->paused) return "construction_not_paused";
        if (!repair_primary_active(target)) primary = true;
        /* Fix (#1606): Auto Repair joined a construction its builder worked on as a Power Build helper (Warsmash's
         * rule), so the computer's Barracks took 55.7 s. 1.29.2's idle autocast Peasant beside it got no order for
         * the whole 60 s (buildlogrep); power building is the player's own Repair order only. */
        if (!primary) return "construction_has_builder";
    } else if (target->health.value >= target->health.max_value) {
        return "full_health";
    }
    if (!repair_target_valid(ent, target, code, primary)) return "repair_target_rules";
    return repair_order_short(ent, target, code); /* 1.29.2's worker gives itself no order either (#3322) */
}

/* Warsmash CUnit.distance() compares unit edges by subtracting both collision
 * sizes, not just center-to-center distance. This matters most for large
 * buildings: a Peasant can be visibly close to the footprint while the
 * building center lies beyond uacq. */
static float repair_autocast_distance(edict_t const *ent, edict_t const *target) {
    float distance;

    if (!ent || !target) return FLT_MAX;
    distance = Vector2_distance(&target->s.origin2, &ent->s.origin2) -
               MAX(0.0f, ent->collision) - MAX(0.0f, target->collision);
    return MAX(0.0f, distance);
}

bool S_SetRepairAutocast(edict_t *ent, bool enabled) {
    if (!ent) return false;
    return G_SetUnitAutocast(ent, repair_find_code(ent, NULL, 0), enabled);
}

static bool repair_autocast_order(edict_t *ent, edict_t *target) {
    repair_self_given = true;
    bool const accepted = G_IssueUnitTargetOrder(ent, repair_order(ent), target, false, ent->s.player);
    repair_self_given = false; /* an order refused before repair_begin leaves it set */
    return accepted;
}

/* Repair uses Warsmash's NEARESTVALID autocast policy: acquisition range only
 * bounds candidate discovery. Once chosen, the ordinary Repair order owns
 * pathing into Repair range and all subsequent validation/cost behavior. */
static bool repair_autocast_acquire(edict_t *ent) {
    edict_t *candidates[REPAIR_AUTOCAST_MAX_TARGETS];
    edict_t *best = NULL;
    float radius;
    float best_distance;
    uint32_t code;
    box2_t area;
    uint32_t count;

    if (!ent) return false;
    if (M_IsDead(ent) || S_GoldMineWorkerIsInside(ent)) {
#ifdef WC3_DEBUG_AUTOCAST
        if (G_AutocastDebugLevel() >= 1) {
            fprintf(stderr,
                    "WC3_AUTOREPAIR scan_skip worker=%ld reason=%s\n",
                    g_edicts ? (long)(ent - g_edicts) : -1L,
                    M_IsDead(ent) ? "worker_dead" : "worker_inside_goldmine");
        }
#endif
        return false;
    }
    code = repair_find_code(ent, NULL, 0);
    radius = G_AcquisitionRange(ent);
    if (!code || radius <= 0.0f) {
#ifdef WC3_DEBUG_AUTOCAST
        if (G_AutocastDebugLevel() >= 1) {
            fprintf(stderr,
                    "WC3_AUTOREPAIR scan_skip worker=%ld reason=%s radius=%.1f abilities=%s\n",
                    g_edicts ? (long)(ent - g_edicts) : -1L,
                    !code ? "no_repair_code" : "zero_acquisition_range", radius,
                    ent->data.UnitAbilities && ent->data.UnitAbilities->abilList ? ent->data.UnitAbilities->abilList : "<none>");
        }
#endif
        return false;
    }

    /* Warsmash expands from the source collision rectangle, then lets
     * NEARESTVALID compare collision-aware distances among enumerated units. */
    area = (box2_t){
        { ent->s.origin2.x - radius - ent->collision,
          ent->s.origin2.y - radius - ent->collision },
        { ent->s.origin2.x + radius + ent->collision,
          ent->s.origin2.y + radius + ent->collision },
    };
    count = gi.BoxEdicts(&area, candidates, REPAIR_AUTOCAST_MAX_TARGETS, NULL);
    best_distance = FLT_MAX;
#ifdef WC3_DEBUG_AUTOCAST
    if (G_AutocastDebugLevel() >= 1) {
        char rawcode[5];
        repair_code_string(code, rawcode);
        fprintf(stderr,
                "WC3_AUTOREPAIR scan worker=%ld code=%s pos=(%.1f,%.1f) radius=%.1f collision=%.1f candidates=%u\n",
                g_edicts ? (long)(ent - g_edicts) : -1L, rawcode,
                ent->s.origin2.x, ent->s.origin2.y, radius, ent->collision, count);
    }
#endif
    FOR_LOOP(i, count) {
        edict_t *target = candidates[i];
        cstring_t reject;
        float distance;

        reject = repair_autocast_reject_reason(ent, target, code);
        if (reject) {
#ifdef WC3_DEBUG_AUTOCAST
            if (G_AutocastDebugLevel() >= 2 && target) {
                fprintf(stderr,
                        "WC3_AUTOREPAIR candidate worker=%ld target=%ld class=%.4s owner=%u hp=%.1f/%.1f reject=%s\n",
                        g_edicts ? (long)(ent - g_edicts) : -1L,
                        g_edicts ? (long)(target - g_edicts) : -1L,
                        (cstring_t)&target->class_id, target->s.player,
                        target->health.value, target->health.max_value, reject);
            }
#endif
            continue;
        }
        distance = repair_autocast_distance(ent, target);
#ifdef WC3_DEBUG_AUTOCAST
        if (G_AutocastDebugLevel() >= 2) {
            fprintf(stderr,
                    "WC3_AUTOREPAIR candidate worker=%ld target=%ld class=%.4s hp=%.1f/%.1f distance=%.1f valid=1\n",
                    g_edicts ? (long)(ent - g_edicts) : -1L,
                    g_edicts ? (long)(target - g_edicts) : -1L,
                    (cstring_t)&target->class_id,
                    target->health.value, target->health.max_value, distance);
        }
#endif
        if (distance < best_distance) {
            best = target;
            best_distance = distance;
        }
    }
    if (!best) {
#ifdef WC3_DEBUG_AUTOCAST
        if (G_AutocastDebugLevel() >= 1) {
            fprintf(stderr, "WC3_AUTOREPAIR no_target worker=%ld\n",
                    g_edicts ? (long)(ent - g_edicts) : -1L);
        }
#endif
        return false;
    }
#ifdef WC3_DEBUG_AUTOCAST
    if (G_AutocastDebugLevel() >= 1) {
        fprintf(stderr,
                "WC3_AUTOREPAIR choose worker=%ld target=%ld class=%.4s distance=%.1f hp=%.1f/%.1f\n",
                g_edicts ? (long)(ent - g_edicts) : -1L,
                g_edicts ? (long)(best - g_edicts) : -1L,
                (cstring_t)&best->class_id, best_distance,
                best->health.value, best->health.max_value);
    }
#endif
    if (!repair_autocast_order(ent, best)) {
#ifdef WC3_DEBUG_AUTOCAST
        if (G_AutocastDebugLevel() >= 1) {
            fprintf(stderr, "WC3_AUTOREPAIR order_failed worker=%ld target=%ld\n",
                    g_edicts ? (long)(ent - g_edicts) : -1L,
                    g_edicts ? (long)(best - g_edicts) : -1L);
        }
#endif
        return false;
    }
    return true;
}

static bool repair_selecttarget(edict_t *clent, edict_t *target) {
    construction_t *site = G_GetConstruction(target);
    uint32_t code;
    abilityProc_t handler;
    bool issued = false;

    if (!clent || !clent->client || !target) return false;
    code = clent->client->menu.ability_code;
    handler = repair_handler(code);
    if (handler != CAbilityRepair && handler != CAbilityRepairGeneric) return false;
    if (!target->inuse || M_IsDead(target) || !target->data.UnitBalance ||
        !repair_target_category_allowed(target, G_AbilityData(code))) {
        return false;
    }

    if (!site && target->health.value >= target->health.max_value) {
        G_ShowCommandErrorKey(clent, "RepairHPmaxed", "Target is not damaged.");
        return false;
    }
    if (site &&
        (handler != CAbilityRepair || !site->paused)) {
        G_ShowCommandErrorKey(clent, "Underconstruction", "That building is currently under construction.");
        return false;
    }

    /* Fix (#3322): nothing named the missing resource. 1.29.2 shows one line for all the workers and keeps the cursor. So
     * it does for one in Purge's pause at a building out of its reach (input-held-clicks.j, #2139). */
    cstring_t missing = NULL;
    FOR_CONTROLLABLE_SELECTED_UNITS(clent->client, ent) {
        if (G_IssueUnitTargetOrder(ent, repair_order(ent), target,
                                   clent->client->menu.order_queued,
                                   clent->client->ps.number)) {
            issued = true;
        } else if (!missing && (code = repair_find_code(ent, NULL, 0)) != 0) {
            missing = repair_order_short(ent, target, code);
            if (!missing && repair_held_back(ent, target, code)) missing = "Notinrange";
        }
    }
    if (!issued && missing) G_ShowCommandErrorKey(clent, missing, NULL);
    return issued;
}

/* A click on the ground or the minimap: 1.29.2 answers with this line and keeps the cursor (minimap-clicks.md). */
static bool repair_point_refused(edict_t *clent, vec2_t const *point) {
    (void)point;
    G_ShowCommandErrorKey(clent, "Targetrepair", "Must target a building or a mechanical unit.");
    return false;
}

static void repair_command(edict_t *clent) {
    UI_AddCancelButton(clent);
    clent->client->menu.on_location_selected = repair_point_refused;
    clent->client->menu.on_entity_selected = repair_selecttarget;
    clent->client->menu.supports_order_queue = true;
}

#define BZ_REPAIR_PROC(NAME) \
    BZ_ABILITY_PROC(C##NAME) { \
        switch (msg) { \
        case A_COMMAND: repair_command(call && call->entity ? call->entity : ent); return true; \
        case A_AUTOCAST_ON: return repair_autocast_is_on(ent); \
        case A_AUTOCAST_SET: repair_autocast_set(ent, call && call->enabled); return true; \
        case A_AUTOCAST_ACQUIRE: return repair_autocast_acquire(ent); \
        default: return false; \
        } \
    }

BZ_REPAIR_PROC(AbilityRepair)
BZ_REPAIR_PROC(AbilityRepairGeneric)
