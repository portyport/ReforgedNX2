#include "s_skills.h"
#include "units/construction_finish.h"
#include "units/script_order.h"
#include "units/site_clear.h"
#include "units/unit_model.h"

void build_walk(edict_t *ent);
void build_build(edict_t *ent);
void repair_build_legacy(edict_t *ent, edict_t *building);
bool repair_build_primary(edict_t *ent, edict_t *building);

/* True when unit's authored Builds (ubui) lists at least one 4-char rawcode (excluding stock Militia).
 * Retail 1.29.2 attaches the innate build ability from ubui alone, ignoring whitespace-padded tokens (#2786). */
bool S_UnitHasAuthoredBuilds(edict_t const *unit) {
    UnitProfile_t const *profile;
    if (!unit || unit->class_id == MAKEFOURCC('h', 'm', 'i', 'l')) return false;
    profile = G_UnitProfile(unit->class_id);
    if ((!profile || !profile->builds || !*profile->builds) && unit->data.UnitProfile)
        profile = unit->data.UnitProfile;
    if (!profile || !profile->builds || !*profile->builds) return false;
    /* Retail rejects spaces inside ubui (builder-edge.w3x: " h000 " gave N=0, ord=0); walk raw comma tokens. */
    for (cstring_t p = profile->builds; *p;) {
        cstring_t comma = strchr(p, ',');
        size_t len = comma ? (size_t)(comma - p) : strlen(p);
        if (len == 4) return true;
        p = comma ? comma + 1 : p + len;
    }
    return false;
}

static void G_BuildError(edict_t *clent, cstring_t text) {
    if (!clent || !text || !*text) return;
    G_ShowCommandErrorText(clent, text);
}

static void G_BuildPlacementError(edict_t *clent, buildPlacementResult_t placement) {
    if (placement == PLACE_REQUIRES_BLIGHT) {
        G_ShowCommandErrorKey(clent, "Offblight", "Must summon structures upon Blight.");
        return;
    }
    if (placement == PLACE_TOO_CLOSE_TO_GOLD_MINE) {
        G_ShowCommandErrorKey(clent, "Tooclosetomine", NULL);
        return;
    }
    if (placement == PLACE_OUT_OF_BOUNDS) {
        G_ShowCommandErrorKey(clent, "Outofbounds", NULL);
        return;
    }
    G_ShowCommandErrorKey(clent, "Cantplace", NULL);
}

static void G_ClearBuildPlacementCursor(edict_t *clent) {
    entityState_t empty = { 0 };

    if (!clent || !clent->client) return;
    clent->client->menu.build_project = 0;
    gi.Write(PF_BYTE, &(int32_t){svc_cursor});
    gi.Write(PF_ENTITY, &empty);
    gi.unicast(clent);
}

static void ai_build_walk(edict_t *ent) {
    edict_t *goal = ent ? ent->goalentity : NULL;
    float distance, step, approach_range, reach;
    vec2_t approach = { 0, 0 };
    bool direct_approach;

    if (!ent || !ent->orders || !goal || !ent->orders->build_project) {
#ifdef WC3_DEBUG_BUILD
        fprintf(stderr, "WC3_BUILD walk-stop worker=%ld reason=missing-state goal=%ld project=%.4s\n",
                ent ? (long)(ent - g_edicts) : -1L,
                goal && g_edicts ? (long)(goal - g_edicts) : -1L,
                ent && ent->orders && ent->orders->build_project ? (cstring_t)&ent->orders->build_project : "----");
#endif
        if (ent && ent->stand) ent->stand(ent);
        return;
    }

    distance = M_DistanceToGoal(ent);
    step = unit_movedistance(ent);
    if (move_displacement_active(ent) && !move_displacement_reached(ent)) {
        unit_changeangle_towards_point(ent, &goal->s.origin2);
        unit_moveindirection(ent);
        return;
    }
    approach_range = G_BuildApproachDistance(ent->orders->build_project) + ent->collision;
    reach = approach_range + step;
    if (distance <= reach) {
#ifdef WC3_DEBUG_BUILD
        fprintf(stderr, "WC3_BUILD walk-arrive worker=%ld id=%.4s distance=%.1f reach=%.1f origin=(%.1f,%.1f) target=(%.1f,%.1f)\n",
                (long)(ent - g_edicts), (cstring_t)&ent->orders->build_project, distance, reach,
                ent->s.origin2.x, ent->s.origin2.y, goal->s.origin2.x, goal->s.origin2.y);
#endif
        build_build(ent);
        return;
    }

    if (move_is_blocked(ent, distance, step)) {
#ifdef WC3_DEBUG_BUILD
        fprintf(stderr, "WC3_BUILD walk-retry worker=%ld id=%.4s reason=blocked distance=%.1f step=%.1f flow=(%d,%d) origin=(%.1f,%.1f) target=(%.1f,%.1f)\n",
                (long)(ent - g_edicts), (cstring_t)&ent->orders->build_project, distance, step,
                ent->movement->flow_goal_reached, ent->movement->flow_unreachable,
                ent->s.origin2.x, ent->s.origin2.y, goal->s.origin2.x, goal->s.origin2.y);
#endif
        /* A construction footprint makes the raw build center blocked, but
         * the worker may still have a valid route to its approach edge. Do
         * not turn a temporary settle watermark into an order cancellation;
         * clear it and let the build-specific route/fallback below retry. */
        move_reset_progress(ent);
    }

    /* SetUnitPathing(u, false) builders walk straight across surrounding structures
     * to reach the build site in 1.29.2 instead of failing on static pathing (issue #2759). */
    if (G_UnitHasFlag(ent, UNIT_FLAG_NO_PATHING)) {
        unit_changeangle_towards_point(ent, &goal->s.origin2);
        unit_moveindirection(ent);
        return;
    }

    /* CM_FindDirectApproachPointForRadius checks ground UNWALKABLE only; non-ground
     * builders (flyers, naval, amphibious) route through unit_changeangle_for_radius
     * which carries M_UnitStaticPathingFlags(ent). */
    direct_approach = M_UnitStaticPathingFlags(ent) == CM_PATHING_UNWALKABLE &&
        CM_FindDirectApproachPointForRadius(
            &ent->s.origin2, &goal->s.origin2, approach_range, ent->collision, &approach);
    if (direct_approach)
        unit_changeangle_towards_point(ent, &approach);
    else
        unit_changeangle_for_radius(ent, ent->collision);

    if (ent->movement->flow_unreachable) {
        /* A real construction footprint is now static pathing, so its center
         * is intentionally unreachable. Build must continue to the closest
         * legal approach cell instead of treating the worker's point order as
         * cancelled; build_build() still validates and uses the original
         * waypoint when the approach range is reached. */
        if (CM_ClosestReachablePointForRadiusFlags(&ent->s.origin2, &goal->s.origin2,
                                                   ent->collision, M_UnitStaticPathingFlags(ent), &approach)) {
#ifdef WC3_DEBUG_BUILD
            fprintf(stderr, "WC3_BUILD walk-approach worker=%ld id=%.4s origin=(%.1f,%.1f) approach=(%.1f,%.1f) target=(%.1f,%.1f)\n",
                    (long)(ent - g_edicts), (cstring_t)&ent->orders->build_project,
                    ent->s.origin2.x, ent->s.origin2.y, approach.x, approach.y,
                    goal->s.origin2.x, goal->s.origin2.y);
#endif
            unit_changeangle_towards_point(ent, &approach);
            if (!ent->movement->flow_unreachable) {
                unit_moveindirection(ent);
                return;
            }
        }
#ifdef WC3_DEBUG_BUILD
        fprintf(stderr, "WC3_BUILD walk-stop worker=%ld id=%.4s reason=unreachable distance=%.1f origin=(%.1f,%.1f) target=(%.1f,%.1f)\n",
                (long)(ent - g_edicts), (cstring_t)&ent->orders->build_project, distance,
                ent->s.origin2.x, ent->s.origin2.y, goal->s.origin2.x, goal->s.origin2.y);
#endif
        G_BuildError(G_GetPlayerEntityByNumber(ent->s.player), "Unable to reach build site.");
        ent->stand(ent);
        return;
    }
    unit_moveindirection(ent);
}

static umove_t build_move_walk = { "walk", ai_build_walk, NULL, CAbilityBuild, .travel = true };
/* Undead builders remain visible for the short summon animation while the
 * structure has already begun autonomous construction. The building-owned
 * construction timer releases this worker after 1.0 s, as in 1.29.2 (#3273). */
static umove_t build_move_summon = { "stand work", NULL, NULL, CAbilityBuild };

/* Gives back the cost a pending build order took at the order. 1.29.2 returns all of it when the worker stops, is
 * ordered elsewhere or dies before the site starts (#1704); G_ClearBuildPreview calls this on each of those ways
 * out, and at arrival, where build_build takes the cost again in the same frame once the site can start. */
void S_BuildOrderRefund(edict_t *builder) {
    if (!builder || !builder->orders || !builder->orders->build_paid) return;
    builder->orders->build_paid = false;
    G_RefundBuilding(G_GetPlayerClientByNumber(builder->s.player), builder->orders->build_project);
}

/* 1.29.2 takes the cost when the order is given, not when the worker reaches the site (#1704): retail's purse drops in
 * the frame of the order. The command state proved it affordable as the order was taken. A trigger that emptied the purse
 * since leaves the order unpaid, which build_build then refuses at the site; one that gave the worker something else to
 * do, or another site, which paid for itself, leaves nothing to pay here. */
static void build_order_pay(edict_t *builder, uint32_t building_id) {
    unitOrders_t *const orders = builder->inuse ? builder->orders : NULL;
    if (orders && orders->build_preview && orders->build_project == building_id && !orders->build_paid)
        orders->build_paid = G_ChargeBuilding(G_GetPlayerClientByNumber(builder->s.player), building_id);
}

/* The order's event, then its cost. Fix (#3360): the engine took the cost first, so a trigger that looked at the purse
 * found it gone; 1.29.2 still had 1000/1000 inside the event and 920/980 as the native returned (build-from-mine.j).
 * Warcraft reports an accepted construction placement as a point order: build orders expose the building rawcode as
 * GetIssuedOrderId(), which is how campaign GUI triggers distinguish the structure that was placed. */
static void build_order_issued(edict_t *builder, uint32_t building_id, vec2_t const *site, uint32_t issuer) {
    G_PublishIssuedPointOrder(builder, building_id, site, issuer, "build");
    G_RunEventsNow();
    build_order_pay(builder, building_id);
}

/* Shared callers submit only validated legal orders, and take the cost with build_order_pay; build_build gives it back
 * and revalidates and charges again at arrival, so a site whose requirements or placement changed is refused there.
 * Fix (#2139): a builder under a net or roots took the order and its cost; 1.29.2 refuses it (net-new-orders.j). */
bool G_ExecuteBuildOrder(edict_t *builder, uint32_t building_id, vec2_t const *location) {
    gameClient_t *client;
    vec2_t snapped;
    edict_t *waypoint;

    if (!builder || !location || !S_AncientCanReceiveOrder(builder) || S_BindBarsWork(builder) ||
        !(client = G_GetPlayerClientByNumber(builder->s.player))) {
#ifdef WC3_DEBUG_BUILD
        fprintf(stderr, "WC3_BUILD issue rejected worker=%ld id=%.4s reason=invalid-input\n",
                builder ? (long)(builder - g_edicts) : -1L, (cstring_t)&building_id);
#endif
#ifdef WC3_DEBUG_MINING
        fprintf(stderr, "WC3_MINING issue-build rejected reason=invalid-input builder=%ld building=%.4s\n",
                builder ? (long)(builder - globals.edicts) : -1L, (cstring_t)&building_id);
#endif
        return false;
    }
    if (G_GetBuildCommandState(client, builder, building_id, NULL, 0) != BUILD_COMMAND_AVAILABLE) {
#ifdef WC3_DEBUG_BUILD
        fprintf(stderr, "WC3_BUILD issue rejected worker=%ld id=%.4s reason=command-state\n",
                (long)(builder - g_edicts), (cstring_t)&building_id);
#endif
#ifdef WC3_DEBUG_MINING
        fprintf(stderr, "WC3_MINING issue-build rejected reason=command-state builder=%ld building=%.4s\n",
                (long)(builder - globals.edicts), (cstring_t)&building_id);
#endif
        return false;
    }
    if (G_EvaluateBuildPlacement(builder, building_id, location, &snapped) != PLACE_OK) {
#ifdef WC3_DEBUG_BUILD
        fprintf(stderr, "WC3_BUILD issue rejected worker=%ld id=%.4s reason=placement requested=(%.1f,%.1f)\n",
                (long)(builder - g_edicts), (cstring_t)&building_id, location->x, location->y);
#endif
#ifdef WC3_DEBUG_MINING
        fprintf(stderr, "WC3_MINING issue-build rejected reason=placement builder=%ld building=%.4s requested=(%.1f,%.1f)\n",
                (long)(builder - globals.edicts), (cstring_t)&building_id, location->x, location->y);
#endif
        return false;
    }
    waypoint = Waypoint_add(&snapped);
    if (!waypoint) {
#ifdef WC3_DEBUG_BUILD
        fprintf(stderr, "WC3_BUILD issue rejected worker=%ld id=%.4s reason=waypoint\n",
                (long)(builder - g_edicts), (cstring_t)&building_id);
#endif
#ifdef WC3_DEBUG_MINING
        fprintf(stderr, "WC3_MINING issue-build rejected reason=waypoint builder=%ld building=%.4s point=(%.1f,%.1f)\n",
                (long)(builder - globals.edicts), (cstring_t)&building_id, snapped.x, snapped.y);
#endif
        return false;
    }
#ifdef WC3_DEBUG_BUILD
    fprintf(stderr, "WC3_BUILD issue accepted worker=%ld id=%.4s point=(%.1f,%.1f) origin=(%.1f,%.1f)\n",
            (long)(builder - g_edicts), (cstring_t)&building_id, snapped.x, snapped.y,
            builder->s.origin2.x, builder->s.origin2.y);
#endif
#ifdef WC3_DEBUG_MINING
    fprintf(stderr, "WC3_MINING issue-build accepted builder=%ld building=%.4s point=(%.1f,%.1f)\n",
            (long)(builder - globals.edicts), (cstring_t)&building_id, snapped.x, snapped.y);
#endif
    G_InitUnitOrders(builder);
    G_ClearBuildPreview(builder); /* a build order replacing a pending one gives the first one's cost back */
    builder->orders->build_preview = G_CreateBuildPreview(builder, building_id, &snapped);
#ifdef WC3_DEBUG_BUILD
    fprintf(stderr, "WC3_BUILD issue preview worker=%ld id=%.4s preview=%ld\n",
            (long)(builder - g_edicts), (cstring_t)&building_id,
            builder->orders->build_preview ? (long)(builder->orders->build_preview - g_edicts) : -1L);
#endif
    if (!builder->orders->build_preview) {
        G_FreeEdict(waypoint);
        return false;
    }
    builder->goalentity = waypoint;
    builder->orders->build_project = building_id;
    move_reset_progress(builder);
    unit_setmove(builder, &build_move_walk);
    /* Every build entry (player, JASS, queued) retires a previous guard position. */
    S_UnitAbilityOrderAccepted(builder, "build");
    G_ClearSite(builder, building_id, &snapped); /* own units stood there until the worker came (#3210) */
#ifdef WC3_SC2API
    G_SetActiveUnitOrder(builder, &MAKE(unitOrder_t, .order = "build", .order_id = building_id,
        .target_type = UNIT_ORDER_TARGET_BUILD, .point = snapped, .issuer_player = builder->s.player));
#endif
    return true;
}

/* Queues a site behind the builder's other orders and takes its cost at once, as 1.29.2 does at a Shift-click (#1704):
 * the second Farm's 80/20 went while the Peasant still walked to the first. CAbilityBuild gives it back when the entry
 * starts or is cancelled, and fires the issued-order event as it starts (#1988). With `unpaid` a site the player has no
 * money for is queued as well: its entry has no indicator, which tells CAbilityBuild that nothing was paid. */
static bool build_queue_site(edict_t *builder, uint32_t building_id, vec2_t const *site, uint32_t issuer, bool unpaid) {
    gameClient_t *client = G_GetPlayerClientByNumber(builder->s.player);
    edict_t *preview;

    if (G_UnitQueuedOrderCount(builder) >= MAX_UNIT_ORDER_QUEUE) return false;
    if (!G_ChargeBuilding(client, building_id))
        return unpaid && G_QueueUnitOrder(builder, "build", UNIT_ORDER_TARGET_BUILD, site, NULL, issuer, 0.0f, building_id);
    preview = G_CreateBuildPreview(builder, building_id, site);
    if (preview && G_QueueUnitOrder(builder, "build", UNIT_ORDER_TARGET_BUILD, site, preview, issuer, 0.0f, building_id))
        return true;
    if (preview) G_FreeEdict(preview);
    G_RefundBuilding(client, building_id);
    return false;
}

/* Fix (#3328): a building ordered while the worker is inside a Gold Mine. Ours refused a player's click, and a script's
 * order pulled the worker out at once, without its gold. 1.29.2 takes the cost at once, lets the worker finish its
 * second and issues the order as it comes out; a later order inside gives the cost back. It takes a script's order
 * without the money too, which comes to nothing outside (build-from-mine.j, input-mine-select.j stage 24). */
static bool build_order_in_mine(edict_t *builder, uint32_t building_id, vec2_t const *location, bool queue,
                                uint32_t issuer, bool script) {
    gameClient_t *client = G_GetPlayerClientByNumber(builder->s.player);
    buildCommandState_t const state = G_GetBuildCommandState(client, builder, building_id, NULL, 0);
    vec2_t site;

    if (state != BUILD_COMMAND_AVAILABLE && !(script && state == BUILD_COMMAND_UNAFFORDABLE)) return false;
    if (G_EvaluateBuildPlacement(builder, building_id, location, &site) != PLACE_OK) return false;
    if (!queue) G_ClearUnitOrderQueue(builder);
    return build_queue_site(builder, building_id, &site, issuer, script);
}

bool G_IssueBuildOrder(edict_t *builder, uint32_t building_id, vec2_t const *location) {
    vec2_t snapped;

    if (!S_AncientCanReceiveOrder(builder)) return false;
    if (location && S_GoldMineWorkerIsInside(builder))
        return build_order_in_mine(builder, building_id, location, false, builder->s.player, true);
    if (!G_ExecuteBuildOrder(builder, building_id, location)) return false;
    snapped = *location;
    G_SnapBuildingPoint(building_id, &snapped);
    build_order_issued(builder, building_id, &snapped, builder->s.player);
    return true;
}

/* A building's rawcode as a point order. At a blocked site 1.29.2 raises the event of a building the worker has and the
 * worker does nothing; IssueBuildOrderById there raises none (neutral-orders.j, #3097). Not measured: a building the
 * player can't pay for, which raises it here too. */
bool G_IssuePointBuildOrder(edict_t *builder, uint32_t building_id, vec2_t const *location) {
    bool const placed = G_IssueBuildOrder(builder, building_id, location);
    if (!placed && !M_IsDead(builder) && G_WorkerCanBuild(builder, building_id))
        G_PublishPointOrderEvents(builder, building_id, location);
    return placed;
}

static bool build_can_receive_order(edict_t const *builder) {
    return builder && !M_IsDead(builder) && S_AncientCanReceiveOrder(builder) &&
        !G_BuildingUpgradeActive(builder);
}

bool G_IssueUnitBuildOrder(edict_t *builder, uint32_t building_id, vec2_t const *location,
                           bool queue, uint32_t issuer_player) {
    vec2_t snapped;

    if (!building_id || !location || !build_can_receive_order(builder) ||
        (!queue && G_UnitIsBuildingInside(builder))) return false;
    if (S_GoldMineWorkerIsInside(builder))
        return build_order_in_mine(builder, building_id, location, queue, issuer_player, false);
    snapped = *location;
    G_SnapBuildingPoint(building_id, &snapped);

    if (queue && G_UnitHasActiveOrder(builder))
        return build_queue_site(builder, building_id, &snapped, issuer_player, false);
    if (!queue) G_ClearUnitOrderQueue(builder);
    if (!G_ExecuteBuildOrder(builder, building_id, &snapped)) return false;
    build_order_issued(builder, building_id, &snapped, issuer_player);
    return true;
}

static void build_clear_queued_indicator(unitOrder_t const *queued) {
    edict_t *preview;

    if (!queued || queued->target_type != UNIT_ORDER_TARGET_BUILD ||
        !queued->target_number || queued->target_number >= globals.num_edicts) return;
    preview = globals.edicts + queued->target_number;
    if (preview->inuse && preview->spawn_time == queued->target_spawn_time)
        G_FreeEdict(preview);
}

/* Fix (#1762): 1.29.2 runs CONSTRUCT_START's triggers while the new structure still has its full life and gives it
 * the construction's start life right after them, in the same frame (construct-life.j: a Farm read 500 of 500 inside
 * the trigger and 50 from a 0 s timer started there). The race's construction set the start life first, so the
 * triggers read 10%. They run now, under the full life, and the start life comes back unless they removed the site. */
static void build_publish_construct_start(edict_t *building) {
    float const start = building->health.value;
    uint32_t const spawn = building->spawn_time;
    G_SetHealth(building, building->health.max_value);
    G_UnitEnteredWorld(building);
    G_PublishEvent(building, EVENT_PLAYER_UNIT_CONSTRUCT_START);
    G_RunEventsNow();
    if (building->inuse && building->spawn_time == spawn) G_SetHealth(building, start);
}

/* The client's terrain lacks baked buildings. The movement radius missed their corners and
 * the walkable no-build rim, so publish the live footprint in the existing snapshot dimensions.
 * What a walking building left is drawn as a building's ground is, but the game counts no building there (#3245). */
void S_BuildFootprint(edict_t const *building, entityState_t *state) {
    if (building->think == left_footprint_think) {
        state->flags |= EF_BUILDING;
        if (building->owner->s.renderfx & RF_HIDDEN) state->renderfx |= RF_HIDDEN;
    }
    if ((building->svflags & SVF_DEADMONSTER) || (state->renderfx & RF_HIDDEN) || entity_is_pathing_ignored(building)) {
        state->collision = 0;
        return;
    }
    if (!building->pathtex) return;
    state->pathing_width = building->pathtex->width;
    state->pathing_height = building->pathtex->height;
}

void FillUnitData(entityState_t *ent, uint32_t unit_id, cstring_t anim) {
    UnitUI_t const *ui = G_UnitUI(unit_id);
    if (!ui->modelFile) return;
    memset(ent, 0, sizeof(entityState_t));
    ent->class_id = unit_id;
    ent->model = G_UnitModel(ui);
    ent->scale = ui->modelScale;
    ent->angle = -M_PI / 2;
    if (S_UnitTypeIsGoldMine(unit_id)) ent->flags |= EF_RESOURCE_SOURCE;
    if (S_UnitTypeReturnsGold(unit_id)) ent->flags |= EF_RESOURCE_RETURN;
    {
        UnitData_t const *data = G_UnitData(unit_id);
        pathTex_t *pathtex = M_LoadPathTex(data->pathingTexture);
        if (pathtex) {
            ent->pathing_width = (uint16_t)MIN(pathtex->width, USHRT_MAX);
            ent->pathing_height = (uint16_t)MIN(pathtex->height, USHRT_MAX);
        }
        /* A structure built on another sends no predicates: the client then asks
         * which structure is under the pointer, not what the ground allows. */
        if (!data->isBuildOn) {
            uint8_t prevented = 0, required = 0;
            G_GetBuildPlacementPathingFlags(unit_id, &prevented, &required);
            ent->pathing_preview = EntityPathingPreviewPack(0, prevented, required);
        }
    }
    animation_t const *animation = G_GetAnimationForProperties(ent->model, anim, G_UnitProfile(unit_id)->animProps);
    if (animation) {
        ent->frame = animation->interval[0];
    }
}

void G_ShowRootPlacementCursor(edict_t *clent, edict_t *unit) {
    entityState_t cursor;
    gameClient_t *owner;
    uint8_t prevented = 0, required = 0;
    if (!clent || !clent->client || !unit) return;
    owner = G_GetPlayerClientByNumber(unit->s.player);
    if (!owner) return;
    FillUnitData(&cursor, unit->class_id, "stand");
    cursor.player = unit->s.player;
    G_SetEntityTeamColor(&cursor, owner->ps.color);
    G_GetBuildPlacementPathingFlags(unit->class_id, &prevented, &required);
    cursor.pathing_preview = EntityPathingPreviewPack(unit->s.number, prevented, required);
    UI_AddCancelButton(clent);
    gi.Write(PF_BYTE, &(int32_t){svc_cursor});
    gi.Write(PF_ENTITY, &cursor);
    gi.unicast(clent);
}

void G_ClearRootPlacementCursor(edict_t *clent) {
    entityState_t empty = {0};
    if (!clent || !clent->client) return;
    gi.Write(PF_BYTE, &(int32_t){svc_cursor});
    gi.Write(PF_ENTITY, &empty);
    gi.unicast(clent);
}

void build_build(edict_t *ent) {
    gameClient_t *client;
    vec2_t snapped;
    buildPlacementResult_t placement;
    buildCommandState_t state;
    edict_t *building;
    edict_t *build_on = NULL;
    uint32_t building_id;
    char reason[128];
    bool construction_started = false, repairing = false;
    unitRace_t race;

    if (!ent || !ent->orders || !ent->goalentity || !ent->orders->build_project) {
        if (ent) ent->stand(ent);
        return;
    }
    building_id = ent->orders->build_project;
#ifdef WC3_DEBUG_BUILD
    fprintf(stderr, "WC3_BUILD arrival worker=%ld id=%.4s origin=(%.1f,%.1f) goal=%ld preview=%ld\n",
            (long)(ent - g_edicts), (cstring_t)&building_id, ent->s.origin2.x, ent->s.origin2.y,
            ent->goalentity ? (long)(ent->goalentity - g_edicts) : -1L,
            ent->orders->build_preview ? (long)(ent->orders->build_preview - g_edicts) : -1L);
#endif
    /* The Birth placeholder is non-blocking and exists only until this
     * worker wins the arrival-time placement check. Clearing it gives back
     * the cost the order took; G_ChargeBuilding takes it again below in the
     * same frame, and a refused arrival leaves it refunded. */
    G_ClearBuildPreview(ent);
    client = G_GetPlayerClientByNumber(ent->s.player);
    placement = G_EvaluateBuildPlacement(ent, ent->orders->build_project, &ent->goalentity->s.origin2, &snapped);
    state = G_GetBuildCommandState(client, ent, ent->orders->build_project, reason, sizeof(reason));
    if (placement != PLACE_OK) {
#ifdef WC3_DEBUG_BUILD
        fprintf(stderr, "WC3_BUILD arrival-rejected worker=%ld id=%.4s reason=placement result=%d point=(%.1f,%.1f)\n",
                (long)(ent - g_edicts), (cstring_t)&building_id, placement,
                ent->goalentity->s.origin2.x, ent->goalentity->s.origin2.y);
#endif
#ifdef WC3_DEBUG_AI
        fprintf(stderr, "WC3_DEBUG_AI build arrival rejected worker=%ld id=%.4s placement=%d\n",
            (long)(ent - g_edicts), (cstring_t)&ent->orders->build_project, placement);
#endif
        G_BuildPlacementError(G_GetPlayerEntityByNumber(ent->s.player), placement);
        ent->orders->build_project = 0;
        ent->stand(ent);
        return;
    }
    if (state != BUILD_COMMAND_AVAILABLE) {
#ifdef WC3_DEBUG_BUILD
        fprintf(stderr, "WC3_BUILD arrival-rejected worker=%ld id=%.4s reason=state state=%d\n",
                (long)(ent - g_edicts), (cstring_t)&building_id, state);
#endif
#ifdef WC3_DEBUG_AI
        fprintf(stderr, "WC3_DEBUG_AI build arrival rejected worker=%ld id=%.4s state=%d\n",
            (long)(ent - g_edicts), (cstring_t)&ent->orders->build_project, state);
#endif
        if (reason[0])
            G_ShowBuildCommandError(G_GetPlayerEntityByNumber(ent->s.player), state, reason);
        else
            G_BuildError(G_GetPlayerEntityByNumber(ent->s.player), "Unable to build: requirements changed.");
        ent->orders->build_project = 0;
        ent->stand(ent);
        return;
    }
    if (!G_ChargeBuilding(client, ent->orders->build_project)) {
#ifdef WC3_DEBUG_BUILD
        fprintf(stderr, "WC3_BUILD arrival-rejected worker=%ld id=%.4s reason=payment\n",
                (long)(ent - g_edicts), (cstring_t)&building_id);
#endif
#ifdef WC3_DEBUG_AI
        fprintf(stderr, "WC3_DEBUG_AI build arrival rejected worker=%ld id=%.4s payment\n",
            (long)(ent - g_edicts), (cstring_t)&ent->orders->build_project);
#endif
        G_BuildError(G_GetPlayerEntityByNumber(ent->s.player), "Not enough resources.");
        ent->orders->build_project = 0;
        ent->stand(ent);
        return;
    }

    building = SP_SpawnAtLocation(ent->orders->build_project, ent->s.player, &snapped);
    if (!building) {
#ifdef WC3_DEBUG_BUILD
        fprintf(stderr, "WC3_BUILD arrival-rejected worker=%ld id=%.4s reason=spawn\n",
                (long)(ent - g_edicts), (cstring_t)&building_id);
#endif
        G_RefundBuilding(client, building_id);
        ent->orders->build_project = 0;
        ent->stand(ent);
        return;
    }
    G_BOT_TRACE(building->s.player, NULL, "building_started",
               "worker=%ld building=%ld type=%.4s point=(%.1f,%.1f)",
               (long)(ent - g_edicts), (long)(building - g_edicts),
               (cstring_t)&building_id, snapped.x, snapped.y);
#ifdef WC3_DEBUG_AI
    fprintf(stderr, "WC3_DEBUG_AI build started worker=%ld building=%ld id=%.4s\n",
        (long)(ent - g_edicts), (long)(building - g_edicts), (cstring_t)&ent->orders->build_project);
#endif
#ifdef WC3_DEBUG_BUILD
    fprintf(stderr, "WC3_BUILD spawned worker=%ld building=%ld id=%.4s point=(%.1f,%.1f)\n",
            (long)(ent - g_edicts), (long)(building - g_edicts), (cstring_t)&building_id,
            building->s.origin2.x, building->s.origin2.y);
#endif
    /* G_ChargeBuilding validates food before spawn. Once the structure exists,
     * make the entity own that accounted Food Used so death/removal can release
     * exactly the same contribution. The build-all override intentionally keeps
     * its historical no-resource-cost behavior. */
    if (!G_BuildAllEnabled()) G_SetUnitFoodUsed(building, building->data.UnitBalance->foodUsed);
    ent->orders->build_project = 0;

    /* Build-on-mine structures retain the original Agld entity as the shared
     * finite resource reservoir. Placement already proved the parent exists;
     * bind before baking pathing so the hidden parent drops out as the overlay
     * footprint becomes authoritative. */
    if (!G_FindBuildOnTarget(building_id, &snapped, &build_on) ||
        (build_on && (G_ActorHasSkill(building, "Agl2") || G_ActorHasSkill(building, "Abgm") ||
                      G_ActorHasSkill(building, "Aegm")) &&
         !S_MineOverlayBind(building, build_on))) {
        G_FreeEdict(building);
        G_RefundBuilding(client, building_id);
        ent->stand(ent);
        return;
    }

    /* Retail's Birth construction site reserves placement but remains
     * walk-through.  Displacement uses the authored footprint directly; the
     * static obstacle is baked only after Birth completes. */
    if (!G_DisplaceBuildOccupants(ent, building)) {
#ifdef WC3_DEBUG_BUILD
        fprintf(stderr, "WC3_BUILD spawned-displace-incomplete worker=%ld building=%ld id=%.4s\n",
                (long)(ent - g_edicts), (long)(building - g_edicts), (cstring_t)&building_id);
#endif
    }
    race = WC3_RaceFromString(ent->data.UnitData ? ent->data.UnitData->race : NULL);
    /* Fix (#2786): retail 1.29.2 picks construction style solely from UnitData.race, never from uabi
     * (human + AGbu still builds Human-style; creeps/other/commoner/demon/naga/critters all build
     * worker-inside autonomously without consuming the worker even on Ancients). Previously AGbu
     * overrode race and non-melee races fell through to repair_build_legacy with 0 HP and no site. */
    switch (race) {
    case RACE_HUMAN: construction_started = G_StartHumanConstruction(ent, building); break;
    case RACE_ORC: construction_started = G_StartOrcConstruction(ent, building); break;
    case RACE_UNDEAD: construction_started = G_StartUndeadConstruction(ent, building); break;
    case RACE_NIGHTELF: construction_started = G_StartNightElfConstruction(ent, building); break;
    default: construction_started = G_StartNagaConstruction(ent, building); break;
    }
    if (construction_started) {
        construction_t *building_site = G_GetConstruction(building); /* The strategy attached the record. */
#ifdef WC3_DEBUG_BUILD
        fprintf(stderr, "WC3_BUILD construction-start worker=%ld building=%ld id=%.4s type=%d health=%.1f/%.1f\n",
                (long)(ent - g_edicts), (long)(building - g_edicts), (cstring_t)&building_id,
                building_site->type, building->health.value, building->health.max_value);
#endif
        /* Cancellation refunds the exact base construction payment, not later
         * power-build Repair spending. Record that transaction on the spawned
         * structure while the paying client and authored cost are still known. */
        building_site->payer = client->ps.number;
        if (!G_BuildAllEnabled()) {
            building_site->paid = true;
            building_site->gold = MAX(0, building->data.UnitBalance->goldCost);
            building_site->lumber = MAX(0, building->data.UnitBalance->lumberCost);
        }
        if (building_site->type == CONSTRUCTION_HUMAN)
            repairing = repair_build_primary(ent, building);
        else if (building_site->type == CONSTRUCTION_UNDEAD)
            unit_setmove(ent, &build_move_summon);
    } else {
        /* Preserve the old generic fallback for custom/unknown workers. */
        repair_build_legacy(ent, building);
        G_SetHealth(building, 0);
    }
    building->build = building;
    if (!construction_started) G_SetConstructionLoopSound(building, true);
    if (WC3_TUTORIAL_DEBUG_ENABLED()) {
        fprintf(stderr,
                "WC3_QUEST_BUILD start worker=%ld worker_id=%.4s building=%ld id=%.4s player=%u build_time=%d health=%.1f/%.1f worker_build=%ld building_build=%ld\n",
                (long)(ent - globals.edicts), (cstring_t)&ent->class_id,
                (long)(building - globals.edicts), (cstring_t)&building->class_id,
                (unsigned)building->s.player, building->data.UnitBalance->buildTime,
                building->health.value, building->health.max_value,
                ent->build ? (long)(ent->build - globals.edicts) : -1L,
                building->build ? (long)(building->build - globals.edicts) : -1L);
    }
    G_CreepGuardConstructionStarted(building);
    build_publish_construct_start(building);
    /* Fix (#1706): 1.29.2's Peasant took the target order repair on its placed site right after construct-start, with
     * the issued-order events, and read it until the building was done; here it read 0, as if idle
     * (econ-build-order.j). */
    if (repairing)
        G_PublishIssuedTargetOrder(ent, G_OrderId("repair"), building, ent->s.player, "repair");
    G_RefreshResourceBar(G_GetPlayerEntityByNumber(ent->s.player));
    Get_Portrait_f(G_GetPlayerEntityByNumber(ent->s.player));
    if (repairing) S_WorkStartNow(ent); /* Repair's spell events follow the order (#3201); last, as triggers run in it */
}

/* The focused unit supplies the menu and payer. Sending every click to it used to replace
 * or queue its first job while the other Peasants stood idle. In 1.29.2 the nearest free
 * worker takes the site, with or without Shift. Use the orders themselves to track work. */
static edict_t *build_selected_worker(gameClient_t *client, uint32_t owner, vec2_t const *site) {
    edict_t *best = NULL;
    uint32_t fewest = 0;
    float nearest = 0;
    FOR_CONTROLLABLE_SELECTED_UNITS(client, worker) {
        bool const inside = G_UnitIsBuildingInside(worker);
        if (worker->s.player != owner || !G_WorkerCanBuild(worker, client->menu.build_project) ||
            !build_can_receive_order(worker)) continue;
        /* Fix (#2768): workers hidden inside non-consuming construction carry UNIT_FLAG_PAUSED
         * while building, but 1.29.2 still accepts Shift-queued buildings on them. */
        if (inside ? (!client->menu.order_queued || G_UnitHasFlag(worker, UNIT_FLAG_SCRIPT_PAUSED))
                   : G_UnitHasFlag(worker, UNIT_FLAG_PAUSED)) continue;
        uint32_t jobs = G_UnitQueuedOrderCount(worker);
        if (client->menu.order_queued && jobs >= MAX_UNIT_ORDER_QUEUE) continue;
        if (G_UnitHasActiveOrder(worker)) jobs++;
        /* An ordinary order replaces a walk or harvest before it replaces another site. */
        if (!client->menu.order_queued && (worker->build || (worker->orders && worker->orders->build_project))) jobs++;
        float distance = Vector2_distance(&worker->s.origin2, site);
        if (!best || jobs < fewest || (jobs == fewest && distance < nearest)) {
            best = worker;
            fewest = jobs;
            nearest = distance;
        }
    }
    return best;
}

bool build_menu_send_builder(edict_t *clent, vec2_t const *location) {
    edict_t *builder;
    gameClient_t *owner;
    vec2_t snapped;
    buildPlacementResult_t placement;
    buildCommandState_t state;
    char reason[128];

    if (!clent || !clent->client || !location || !clent->client->menu.build_project) {
#ifdef WC3_DEBUG_MINING
        fprintf(stderr, "WC3_MINING build-click rejected reason=invalid-placement-state client=%ld\n",
                clent ? (long)(clent - globals.edicts) : -1L);
#endif
        return false;
    }
    builder = G_GetMainSelectedUnit(clent->client);
    if (!G_UnitCanSpendResources(clent->client, builder)) return false;
    owner = builder ? G_GetPlayerClientByNumber(builder->s.player) : NULL;
    if (!owner || owner->ps.number != builder->s.player) {
#ifdef WC3_DEBUG_MINING
        fprintf(stderr, "WC3_MINING build-click rejected reason=invalid-owner client=%ld builder=%ld building=%.4s\n",
                (long)(clent - globals.edicts), builder ? (long)(builder - globals.edicts) : -1L,
                (cstring_t)&clent->client->menu.build_project);
#endif
        return false;
    }

    state = G_GetBuildCommandState(owner, builder, clent->client->menu.build_project, reason, sizeof(reason));
    if (state != BUILD_COMMAND_AVAILABLE) {
#ifdef WC3_DEBUG_MINING
        fprintf(stderr, "WC3_MINING build-click rejected reason=command-state client=%ld builder=%ld building=%.4s state=%d text=%s\n",
                (long)(clent - globals.edicts), (long)(builder - globals.edicts), (cstring_t)&clent->client->menu.build_project,
                state, reason[0] ? reason : "(none)");
#endif
        if (reason[0])
            G_ShowBuildCommandError(clent, state, reason);
        else
            G_BuildError(clent, "Unable to build that structure.");
        return false;
    }
    /* Fix (#1972): 1.29.2 refuses a player's placement whose centre the player never explored, "Must explore there
     * first." (Cantsee), before ordering or paying; explored ground in fog is fine (explore-place.j). JASS build
     * orders do not ask (build-explore.j). The engine took the site, and since #1704 its cost. */
    snapped = *location;
    G_SnapBuildingPoint(clent->client->menu.build_project, &snapped);
    if (G_FowPointState(clent->client->ps.number, &snapped) == WC3_FOG_STATE_MASKED) {
        G_ShowCommandErrorKey(clent, "Cantsee", NULL);
        return false;
    }
    builder = build_selected_worker(clent->client, owner->ps.number, &snapped);
    if (!builder) return false;
    placement = G_EvaluateBuildPlacement(builder, clent->client->menu.build_project, location, &snapped);
    if (placement != PLACE_OK) {
#ifdef WC3_DEBUG_MINING
        fprintf(stderr, "WC3_MINING build-click rejected reason=placement client=%ld builder=%ld building=%.4s result=%d point=(%.1f,%.1f)\n",
                (long)(clent - globals.edicts), (long)(builder - globals.edicts), (cstring_t)&clent->client->menu.build_project,
                placement, location->x, location->y);
#endif
        G_BuildPlacementError(clent, placement);
        return false;
    }

    if (!G_IssueUnitBuildOrder(builder, clent->client->menu.build_project, &snapped,
                               clent->client->menu.order_queued,
                               clent->client->ps.number)) {
#ifdef WC3_DEBUG_MINING
        fprintf(stderr, "WC3_MINING build-click rejected reason=issue-order client=%ld builder=%ld building=%.4s\n",
                (long)(clent - globals.edicts), (long)(builder - globals.edicts), (cstring_t)&clent->client->menu.build_project);
#endif
        return false;
    }
    G_PlayUISoundForPlayer(clent, "PlaceBuildingDefault");
    if (clent->client->menu.order_queued) {
        /* Shift construction is sticky only after a successful queued click.
         * The client notifies the server when the final Shift key is released. */
        clent->client->menu.order_queue_chained = true;
        return true;
    }

    /* A successful non-Shift point click consumes placement mode. */
    G_ClearBuildPlacementMode(clent);
    return true;
}

bool G_ClearBuildPlacementMode(edict_t *clent) {
    if (!clent || !clent->client ||
        clent->client->menu.on_location_selected != build_menu_send_builder) {
        return false;
    }

    clent->client->menu.on_location_selected = NULL;
    clent->client->menu.supports_order_queue = false;
    clent->client->menu.order_queued = false;
    clent->client->menu.order_queue_chained = false;
    G_ClearBuildPlacementCursor(clent);
    return true;
}

bool G_CancelBuildPlacement(edict_t *clent) {
    if (!G_ClearBuildPlacementMode(clent)) return false;
    Get_Commands_f(clent);
    return true;
}

void build_menu_selectlocation(edict_t *ent, uint32_t building_id) {
    entityState_t cursor;
    edict_t *worker;
    gameClient_t *owner;
    buildCommandState_t state;
    char reason[128];

    if (!ent || !ent->client) return;
    worker = G_GetMainSelectedUnit(ent->client);
    if (!G_UnitCanSpendResources(ent->client, worker)) return;
    owner = worker ? G_GetPlayerClientByNumber(worker->s.player) : NULL;
    if (!owner || owner->ps.number != worker->s.player || !G_WorkerCanBuild(worker, building_id)) return;
    state = G_GetBuildCommandState(owner, worker, building_id, reason, sizeof(reason));
    if (state != BUILD_COMMAND_AVAILABLE) {
        if (reason[0])
            G_ShowBuildCommandError(ent, state, reason);
        else
            G_BuildError(ent, "Unable to build that structure.");
        return;
    }

    FillUnitData(&cursor, building_id, "stand");
    cursor.player = worker->s.player;
    G_SetEntityTeamColor(&cursor, owner->ps.color);
    cursor.pathing_preview = EntityPathingPreviewPack(
        worker->s.number,
        EntityPathingPreviewPrevented(cursor.pathing_preview),
        EntityPathingPreviewRequired(cursor.pathing_preview));
    UI_AddCancelButton(ent);
    gi.Write(PF_BYTE, &(int32_t){svc_cursor});
    gi.Write(PF_ENTITY, &cursor);
    gi.unicast(ent);
    ent->client->menu.on_location_selected = build_menu_send_builder;
    ent->client->menu.supports_order_queue = true;
    ent->client->menu.order_queue_chained = false;
    ent->client->menu.build_project = building_id;
}

/* A builder's build menu: a button for each structure in its Builds list that is not absent or hidden, a disabled one
 * carrying its reason. Buttons that share a cell are spread as the card spreads trained units, and Cancel's cell,
 * which the menu adds after them, is never given away. */
uint8_t G_BuildMenuButtons(gameClient_t *owner, edict_t *ent, gameCommandButton_t *buttons, uint8_t max_buttons) {
    gameCommandButton_t cancel;
    uint32_t taken = 0;
    uint8_t count = 0;

    if (G_ActorSkillRemoved(ent, BZ_NEUTRAL_BUILD)) return 0;
    PARSE_LIST(G_UnitProfile(ent->class_id)->builds, build, parse_segment) {
        uint32_t building_id = 0;
        buildCommandState_t state;
        char reason[128];

        if (strlen(build) != 4 || count >= max_buttons) continue;
        memcpy(&building_id, build, sizeof(building_id));
        state = G_GetBuildCommandState(owner, ent, building_id, reason, sizeof(reason));
        if (state == BUILD_COMMAND_ABSENT || state == BUILD_COMMAND_HIDDEN) continue;
        if (!G_BuildCommandButton(ent, build, false, 0, &buttons[count])) continue;
        /* Fix: the reason used to be appended to the ubertip, so it was hidden with Enhanced Tooltips off and named
         * only the first missing building; the card's buttons list them all (issue #779). */
        if (state == BUILD_COMMAND_DISABLED) G_DisableCommandButton(&buttons[count], owner, reason);
        count++;
    }
    if (G_BuildCommandButton(ent, STR_CmdCancel, false, 0, &cancel)) taken = G_CommandButtonCellBit(&cancel);
    return G_ResolveCommandButtonCollisions(buttons, count, taken);
}

void ui_builds(gameClient_t *client) {
    edict_t *ent = G_GetMainSelectedUnit(client);
    gameClient_t *owner = ent ? G_GetPlayerClientByNumber(ent->s.player) : NULL;
    gameCommandButton_t buttons[COMMAND_CARD_CELLS];
    uint8_t count;

    if (!G_UnitCanSpendResources(client, ent) || !owner ||
        owner->ps.number != ent->s.player || !G_UnitHasBuildMenu(ent))
        return;
    count = G_BuildMenuButtons(owner, ent, buttons, COMMAND_CARD_CELLS);
    UI_SetGamepadBuildMenu(true);
    FOR_LOOP(i, count) UI_WriteCommandButtonFrame(&buttons[i]);
    UI_SetGamepadBuildMenu(false);
    UI_AddCommandButton(STR_CmdCancel);
    UI_WriteTooltipFrame();
}

static void AbilityBuild_Command(edict_t *clent);

BZ_ABILITY_PROC(CAbilityBuild) {
    unitOrder_t const *queued = call ? call->queued_order : NULL;

    if (msg == A_COMMAND) {
        AbilityBuild_Command(call && call->entity ? call->entity : ent);
        return true;
    }
    if ((msg == A_QUEUE_ORDER_START || msg == A_QUEUE_ORDER_CANCEL) && queued &&
        queued->target_type == UNIT_ORDER_TARGET_BUILD) {
        /* The entry was paid at the click. Cancelled, the cost comes back; started, build_order_pay takes it again in
         * this frame, so a start that is refused ends refunded. An entry without an indicator was not paid
         * (build_queue_site). */
        bool const paid = queued->target_number != 0;
        build_clear_queued_indicator(queued);
        if (paid) G_RefundBuilding(G_GetPlayerClientByNumber(ent->s.player), queued->order_id);
        if (msg == A_QUEUE_ORDER_CANCEL) return true;
        if (!call->item || !call->item->code) return false;
        if (!G_ExecuteBuildOrder(ent, call->item->code, &queued->point)) {
            if (paid) return false;
            /* 1.29.2 raised the event of a Farm nobody could pay as the Peasant left the mine, which then stood there
             * without an order (build-from-mine.j, #3328). */
            order_stop_queued(ent);
            G_EndCurrentOrder(ent);
            G_PublishPointOrderEvents(ent, queued->order_id, &queued->point);
            return true;
        }
        /* 1.29.2 fired a Shift-queued build's point-order event as the entry started, not at the click (#1988). Its
         * triggers find the cost taken since then, so it is taken again ahead of them. */
        build_order_pay(ent, queued->order_id);
        G_PublishIssuedPointOrder(ent, queued->order_id, &queued->point, queued->issuer_player, "build");
        return true;
    }
    return false;
}

static void AbilityBuild_Command(edict_t *clent) {
    gameClient_t *client;

    if (!clent || !clent->client) return;
    client = clent->client;
    client->menu.cmdbutton = build_menu_selectlocation;
    client->menu.refresh = AbilityBuild_Command;

    /* The menu callbacks are gameplay state.  The command-bar payload is
     * presentation and cannot be serialized before ClientBegin. */
    if (client->connected) UI_WRITE_LAYER(clent, ui_builds, LAYER_COMMANDBAR);
}
