#include "s_skills.h"
#include "../core/g_footprint.h"
#include "ai/bot_units.h"
#include "audio/race_warning.h"
#include "script/handle_ids.h"
#include "games/warcraft-3/common/w3_pathing.h"
#include "units/death_timing.h"
#include "units/income.h"

extern float HARVEST_GOLD_CAPACITY;

#define WC3_MINE_OVERLAY_MATCH_RADIUS 8.0f // world units; map placement tolerance for pairing an overlay with its parent mine
#define HAUNTED_MINE_LOSS 50.0f // life; what 1.29.2 takes from an emptied Haunted Mine each second (mine-last-life.j)
#define GOLD_TRIP_LEG_MS 2000.0f // ms; 1.29.2 walks every gold leg from a worker's second trip on in 2.000 s (#1674)
#define GOLD_TRIP_PACE_CAP 1.2f // factor; 1.29.2's fastest paced worker, 227.9 for a Peasant's 190 on 610-unit legs

void harvestgold_walkback(edict_t *ent);
void harvestgold_walk(edict_t *ent);
void harvestgold_wait(edict_t *ent);
void harvestgold_minegold(edict_t *ent);
static umove_t harvestgold_move_wait;
/* The edicts carrying a Haunted or Entangled mine record, gathered once by S_GoldMinesFor so each Gold Mine is checked
 * against them instead of against every edict (#1267). Static, as the game runs on one thread at a time. */
static edict_t *goldmine_overlays[MAX_ENTITIES];

static int goldmine_path_debug_level(void) {
    cstring_t value;
    value = gi.CvarString("wc3_harvest_path_debug", "0");
    return value ? atoi(value) : 0;
}

static void goldmine_debug_dump_geometry(edict_t const *mine) {
    pathTex_t const *pathtex;
    UnitUI_t const *ui;
    UnitData_t const *data;
    uint32_t blocked = 0;
    int min_x = INT_MAX, min_y = INT_MAX, max_x = -1, max_y = -1;
    int const debug = goldmine_path_debug_level();

    if (debug < 2 || !mine)
        return;

    pathtex = mine->pathtex;
    ui = mine->data.UnitUI;
    data = mine->data.UnitData;
    if (pathtex) {
        FOR_LOOP(y, pathtex->height) {
            FOR_LOOP(x, pathtex->width) {
                if (!pathtex->map[x + y * pathtex->width].b)
                    continue;
                blocked++;
                min_x = MIN(min_x, (int)x);
                min_y = MIN(min_y, (int)y);
                max_x = MAX(max_x, (int)x);
                max_y = MAX(max_y, (int)y);
            }
        }
    }

    {
        float const cell = CM_PathCellWorldSize();
        float const local_min_x = blocked ? ((float)min_x - pathtex->width * 0.5f) * cell : 0.0f;
        float const local_min_y = blocked ? ((float)min_y - pathtex->height * 0.5f) * cell : 0.0f;
        float const local_max_x = blocked ? ((float)(max_x + 1) - pathtex->width * 0.5f) * cell : 0.0f;
        float const local_max_y = blocked ? ((float)(max_y + 1) - pathtex->height * 0.5f) * cell : 0.0f;

        fprintf(stderr,
                "WC3_GOLD_GEOMETRY mine=%d rawcode=%.4s origin=(%.1f,%.1f,%.1f) angle=%.1f "
                "model=\"%s\" scale=%.3f selection_radius=%.1f collision=%.1f "
                "pathing=\"%s\" path=%ux%u blocked=%u blocked_bbox=[%d,%d]-[%d,%d] "
                "blocked_local=[%.1f,%.1f]-[%.1f,%.1f] capacity=%u resources=%u\n",
                mine->s.number, (cstring_t)&mine->s.class_id,
                mine->s.origin.x, mine->s.origin.y, mine->s.origin.z, mine->facing,
                ui && ui->modelFile ? ui->modelFile : "", mine->s.scale, mine->s.radius,
                mine->collision, data && data->pathingTexture ? data->pathingTexture : "",
                pathtex ? pathtex->width : 0, pathtex ? pathtex->height : 0, blocked,
                blocked ? min_x : -1, blocked ? min_y : -1,
                blocked ? max_x : -1, blocked ? max_y : -1,
                local_min_x, local_min_y, local_max_x, local_max_y,
                S_GoldMineCapacity(mine), mine->resources);
    }

    if (debug < 3 || !pathtex)
        return;
    if (pathtex->width > 120) {
        fprintf(stderr,
                "WC3_GOLD_FOOTPRINT mine=%d rawcode=%.4s omitted reason=width width=%u\n",
                mine->s.number, (cstring_t)&mine->s.class_id, pathtex->width);
        return;
    }
    FOR_LOOP(y, pathtex->height) {
        char row[121];
        FOR_LOOP(x, pathtex->width)
            row[x] = pathtex->map[x + y * pathtex->width].b ? '#' : '.';
        row[pathtex->width] = '\0';
        fprintf(stderr,
                "WC3_GOLD_FOOTPRINT mine=%d row=%02u %s\n",
                mine->s.number, (unsigned)y, row);
    }
}

static void goldmine_debug_log_approach(edict_t *ent, edict_t *mine,
                                        float dist, float footprint_dist,
                                        float contact, float step) {
    static uint32_t last_log[MAX_ENTITIES];
    uint32_t number;
    uint32_t now;

    if (goldmine_path_debug_level() < 2 || !ent || !mine)
        return;
    number = ent->s.number;
    if (number >= MAX_ENTITIES)
        return;
    now = G_Time();
    if (last_log[number] && (uint32_t)(now - last_log[number]) < 250)
        return;
    last_log[number] = now;

    fprintf(stderr,
            "WC3_GOLD_PATH approach worker=%d rawcode=%.4s pos=(%.1f,%.1f) collision=%.1f "
            "mine=%d mine_rawcode=%.4s mine_pos=(%.1f,%.1f) mine_angle=%.1f mine_collision=%.1f "
            "distance=%.1f contact=%.1f step=%.1f footprint=%.1f "
            "heading=%.1f direct=%d path_valid=%d waypoint=(%.1f,%.1f) "
            "flow=%u flow_goal=%d unreachable=%d\n",
            ent->s.number, (cstring_t)&ent->s.class_id, ent->s.origin.x, ent->s.origin.y, ent->collision,
            mine->s.number, (cstring_t)&mine->s.class_id, mine->s.origin.x, mine->s.origin.y,
            mine->facing, mine->collision, dist, contact, step, footprint_dist,
            ent->movement->heading, ent->movement->flow_direct, ent->movement->path.valid,
            ent->movement->path.waypoint.x, ent->movement->path.waypoint.y,
            ent->movement->flow_generation, ent->movement->flow_goal_reached,
            ent->movement->flow_unreachable);
}

/* A resumable route miss leaves direct, accelerator, and flow states clear.
 * Gold movement must hold then: using the previous facing would send workers
 * in an unrelated direction while the shared route is still being built. */
static bool gold_route_pending(edict_t const *worker) {
    return worker && worker->movement && !worker->movement->flow_direct &&
           !worker->movement->path.valid &&
           worker->movement->flow_generation == 0;
}

/* What gold_walk_to_footprint did this tick. */
typedef enum { FOOTPRINT_LEG_NONE, FOOTPRINT_LEG_WALKING, FOOTPRINT_LEG_ARRIVED } footprintLeg_t;

/* #2024. Follow a clear diagonal to its last free cell. Ranking by footprint distance alone
 * discards the corner touching both faces, turning a worker aside on the way into the mine. */
static void gold_diagonal_cell(edict_t *worker, edict_t *target, vec2_t *at) {
    vec2_t const *from = &worker->s.origin2;
    vec2_t const dir = Vector2_sub(&target->s.origin2, from), delta = Vector2_sub(at, from);
    float const cell = CM_PathCellWorldSize();
    float const dx = dir.x < 0 ? -delta.x : delta.x, dy = dir.y < 0 ? -delta.y : delta.y;
    if (MAX(dx, dy) + cell * 0.5f >= MIN(fabsf(dir.x), fabsf(dir.y))) return;
    /* Round the offset once. Rounding each coordinate independently changes
     * lanes when the worker crosses the two grid lines at different times. */
    vec2_t const step = { copysignf(cell, dir.x), copysignf(cell, dir.y) };
    vec2_t end = *at;
    if (dx > dy) end.y += roundf((dx - dy) / cell) * step.y;
    else end.x += roundf((dy - dx) / cell) * step.x;
    if (CM_DistanceToPathingFootprint(target, &end) <= worker->collision)
        end = Vector2_sub(&end, &step);
    vec2_t const next = Vector2_add(&end, &step);
    if (CM_DistanceToPathingFootprint(target, &next) <= worker->collision &&
        CM_LineIsWalkableForRadius(from, &end, worker->collision)) *at = end;
}

/* #2024. An occupied diagonal can leave one of its two sides open. Steer through that
 * cell while the lane clears. This is a waypoint, never a mine or deposit handoff. */
static bool gold_open_side(edict_t *worker, vec2_t *at) {
    vec2_t const *from = &worker->s.origin2;
    float const cell = CM_PathCellWorldSize();
    vec2_t const dir = Vector2_sub(at, from);
    if (worker->movement->worker_avoid_active) {
        vec2_t const start = worker->movement->worker_avoid_origin;
        float const angle = worker->movement->worker_avoid_heading;
        vec2_t const side = { start.x + cell * cosf(angle), start.y + cell * sinf(angle) };
        if ((Vector2_distance(from, &side) > cell * 0.5f || S_MoveWorkerCrossing(worker, at)) &&
            Vector2_distance(from, &start) < cell &&
            G_CanRepositionUnitAt(worker, &side)) {
            *at = side;
            return true;
        }
        worker->movement->worker_avoid_active = false;
    }
    if (G_UnitHasFlag(worker, UNIT_FLAG_NO_PATHING) || !S_MoveWorkerCrossing(worker, at)) return false;
    box2_t const box = G_FootprintBox(from, 0);
    vec2_t const here = Box2_center(&box);
    vec2_t const next = { here.x + copysignf(cell, dir.x), here.y + copysignf(cell, dir.y) };
    if (!CM_PointIsPathableForRadius(&next, worker->collision)) return false;
    vec2_t const x = { next.x, here.y }, y = { here.x, next.y };
    bool const east = G_CanRepositionUnitAt(worker, &x), north = G_CanRepositionUnitAt(worker, &y);
    if (!east && !north) return false;
    *at = east && (!north || fabsf(dir.x) >= fabsf(dir.y)) ? x : y;
    worker->movement->worker_avoid_origin = here;
    worker->movement->worker_avoid_heading = atan2f(at->y - here.y, at->x - here.x);
    worker->movement->worker_avoid_active = true;
    return true;
}

/* A rasterized endpoint may lie outside the continuous contact threshold. Keep the
 * reachable inner ring for obstructed lanes and the shared route for distant goals. */
static footprintLeg_t gold_walk_to_footprint(edict_t *worker, edict_t *target) {
    float const band = worker->collision + CM_PathCellWorldSize() * 1.41421356237f;
    vec2_t at;

    /* Flyers and SetUnitPathing(u, false) workers skip ground-only inner footprint slots (#2814). */
    if (!target->pathtex || G_UnitHasFlag(worker, UNIT_FLAG_NO_PATHING) || (worker->aiflags & AI_FLYING) ||
        !CM_FindInnerApproachPointToFootprintForRadius(target, &worker->s.origin2, band,
                                                       worker->collision, &at))
        return FOOTPRINT_LEG_NONE;
    bool const side = gold_open_side(worker, &at);
    if (!side) gold_diagonal_cell(worker, target, &at);
    float const before = worker->facing;
    if (!unit_changeangle_towards_point_ignore_units(worker, &at))
        return FOOTPRINT_LEG_NONE;
    if (S_MoveWorkerArrival(worker, &at, before))
        return side ? FOOTPRINT_LEG_WALKING : FOOTPRINT_LEG_ARRIVED;
    S_MoveWorkerStep(worker, before, true);
    return FOOTPRINT_LEG_WALKING;
}

/* Resolve an authored or runtime ability alias while preserving race-specific aliases. */
static uint32_t goldmine_actor_ability_alias(edict_t const *ent, uint32_t base_code) {
    char token_code[5] = {0};

    if (!ent) return 0;
    if (ent->data.UnitAbilities && ent->data.UnitAbilities->abilList) {
        PARSE_LIST(ent->data.UnitAbilities->abilList, token, parse_segment) {
            uint32_t alias = 0;
            if (strlen(token) != 4 || !G_ActorHasSkill(ent, token)) continue;
            memcpy(&alias, token, 4);
            if (G_AbilityCode(alias) == base_code || alias == base_code) return alias;
        }
    }
    FOR_LOOP(i, (ent->unit_state ? ARRAY_COUNT(ent->unit_state->overrides.added) : 0)) {
        uint32_t const alias = ent->unit_state->overrides.added[i];
        if (!alias) continue;
        memcpy(token_code, &alias, 4);
        token_code[4] = '\0';
        if (G_ActorHasSkill(ent, token_code) &&
            (G_AbilityCode(alias) == base_code || alias == base_code)) return alias;
    }
    return 0;
}

/* Classify overlay mines separately so they cannot be harvested as neutral mines. */
static bool goldmine_is_overlay_type(edict_t const *mine) {
    mineOverlay_t *ovl = G_GetMineOverlay(mine);
    return mine && ((ovl && ovl->parent) || G_ActorHasSkill(mine, "Agl2") ||
                    G_ActorHasSkill(mine, "Abgm") || G_ActorHasSkill(mine, "Aegm"));
}

static AbilityData_t const *goldmine_ability_data(edict_t const *mine) {
    cstring_t abilities;

    if (!mine || !mine->data.UnitAbilities || !(abilities = mine->data.UnitAbilities->abilList))
        return NULL;

    PARSE_LIST(abilities, abil, parse_segment) {
        if (G_AbilityCodeName(abil) == MAKEFOURCC('A', 'g', 'l', 'd'))
            return G_AbilityDataName(abil);
    }
    return NULL;
}

bool S_UnitTypeIsGoldMine(uint32_t unit_id) {
    UnitAbilities_t const *unit_abilities = G_UnitAbil(unit_id);

    if (!unit_abilities || !unit_abilities->abilList) return false;
    PARSE_LIST(unit_abilities->abilList, abil, parse_segment) {
        if (G_AbilityCodeName(abil) == MAKEFOURCC('A', 'g', 'l', 'd'))
            return true;
    }
    return false;
}

bool S_GoldMineIsMine(edict_t const *mine) {
    return goldmine_ability_data(mine) != NULL;
}

#ifdef BZ_TESTS
uint32_t g_test_overlay_queries;
#endif

bool S_GoldMineIsOverlay(edict_t const *mine) {
#ifdef BZ_TESTS
    g_test_overlay_queries++;
#endif
    return goldmine_is_overlay_type(mine);
}

uint32_t S_GoldMineMaximumGold(edict_t const *mine) {
    AbilityData_t const *data = goldmine_ability_data(mine);
    if (!data || data->level[0].data[0].number <= 0)
        return 0;
    return (uint32_t)data->level[0].data[0].number;
}

float S_GoldMineMiningDuration(edict_t const *mine) {
    AbilityData_t const *data = goldmine_ability_data(mine);
    return data ? MAX(0.0f, data->level[0].data[1].number) : 0.0f;
}

uint32_t S_GoldMineCapacity(edict_t const *mine) {
    AbilityData_t const *data = goldmine_ability_data(mine);
    if (!data || data->level[0].data[2].number <= 0)
        return 0;
    return (uint32_t)data->level[0].data[2].number;
}

bool S_GoldMineCanHarvest(edict_t const *mine) {
    return mine && mine->inuse && mine->health.value > 0 && S_GoldMineIsMine(mine) &&
           !goldmine_is_overlay_type(mine) && mine->resources > 0;
}

bool S_GoldMineWorkerIsInside(edict_t const *worker) {
    goldMine_t *gmine = G_GetGoldMine(worker);
    return worker && gmine && gmine->mine != NULL;
}

/* The mine a worker harvests, as the Gold Mine Workers label counts it (issue #565): every worker assigned to it, not
 * the occupants (goldMine_t occupants admits one at a time). A Peasant or Peon on its gold cycle (walking, waiting,
 * inside or carrying gold back) and an Acolyte walking to or working a Haunted Gold Mine name it by the mine their
 * order remembers; a Wisp inside an Entangled Gold Mine by its hold, one walking to board it by its order. */
edict_t *S_GoldMineOfWorker(edict_t const *worker) {
    edict_t *mine = worker && worker->inuse && !M_IsDead(worker) ? S_CargoTransportForUnit(worker) : NULL;
    abilityProc_t proc;
    if (mine) return S_GoldMineIsOverlay(mine) ? mine : NULL;
    if (!worker || !worker->inuse || M_IsDead(worker) || !worker->currentmove || !worker->orders) return NULL;
    mine = worker->orders->resource_goal, proc = worker->currentmove->proc;
    if (!mine || !mine->inuse || M_IsDead(mine)) return NULL;
    if (proc == CAbilityGoldMine)
        return S_HarvestRememberedGoalValid(worker, mine) && S_GoldMineIsMine(mine) ? mine : NULL;
    return (proc == CAbilityAcolyteHarvest || proc == CAbilityBattlestations) && S_GoldMineIsOverlay(mine) ? mine : NULL;
}

void S_GoldMineInitUnit(edict_t *mine) {
    uint32_t maximum;

    if (!S_GoldMineIsMine(mine) || goldmine_is_overlay_type(mine))
        return;
    maximum = S_GoldMineMaximumGold(mine);
    if (mine->resources == 0 && maximum > 0)
        mine->resources = maximum;
    goldmine_debug_dump_geometry(mine);
}

static bool goldmine_membership_valid(edict_t const *worker, edict_t const *mine) {
    goldMine_t *gmine = G_GetGoldMine(worker);
    return worker && gmine && mine && gmine->mine == mine && mine->inuse &&
        gmine->mine_spawn_time == mine->spawn_time;
}

/* #2657: the first admission claims an ordinary mine. Approaching workers used to share it regardless
 * of grants. The saved trip start dates the last exit even while the worker is still carrying gold. */
static bool goldmine_can_share(edict_t const *worker, edict_t const *mine) {
    goldMine_t const *membership = G_GetGoldMine(mine);
    if (!membership) return true;
    uint32_t const who = worker->s.player;
    uint32_t owner = who, age = UINT32_MAX;
    FILTER_EDICTS(other, other->inuse && other->orders && other->orders->resource_goal == mine) {
        goldMine_t const *trip = G_GetGoldMine(other);
        if (!trip || !S_HarvestRememberedGoalValid(other, mine)) continue;
        if (goldmine_membership_valid(other, mine)) {
            owner = other->s.player;
            age = 0;
            break;
        }
        if (trip->paced_at && G_Time() - trip->paced_at < age) {
            owner = other->s.player;
            age = G_Time() - trip->paced_at;
        }
    }
    if (owner == who) return true;
    if (!membership->occupants) {
        cstring_t const value = Stb_IniCacheFind(&game.config.misc, "Misc", "GoldMineOwnDuration");
        /* BZ_HARDCODED_DATA_FALLBACK: both editions specify two seconds in Units\MiscData.txt. */
        if (age >= (value ? atof(value) : 2.0) * 1000.0) return true;
    }
    uint32_t const advanced = 1u << ALLIANCE_SHARED_ADVANCED_CONTROL;
    return level.alliances[owner][who] & level.alliances[who][owner] & advanced;
}

static void goldmine_register_miner(edict_t *worker, edict_t *mine) {
    goldMine_t *mine_gmine;
    goldMine_t *gmine = G_AddGoldMine(worker);
    gmine->mine = mine;
    gmine->mine_spawn_time = mine->spawn_time, gmine->entered = G_Time();
    gmine->waiting_since = 0;
    gmine->restore_invulnerable = G_UnitHasFlag(worker, UNIT_FLAG_INVULNERABLE);
    G_SetUnitFlag(worker, UNIT_FLAG_INVULNERABLE, true);
    worker->s.renderfx |= RF_HIDDEN;
    mine_gmine = G_AddGoldMine(mine); /* Admission attaches the mine's record. */
    mine_gmine->occupants++;
    if (mine_gmine->occupants == 1) G_AddUnitAnimationProperties(mine, "work", true);
}

static edict_t *goldmine_unregister_miner(edict_t *worker) {
    goldMine_t *gmine = G_GetGoldMine(worker), *mine_gmine;
    edict_t *mine;

    if (!worker || !gmine || !(mine = gmine->mine))
        return NULL;
    mine_gmine = G_GetGoldMine(mine);
    if (goldmine_membership_valid(worker, mine) && mine_gmine && mine_gmine->occupants > 0) {
        mine_gmine->occupants--;
        if (mine_gmine->occupants == 0) G_AddUnitAnimationProperties(mine, "work", false);
    }
    gmine->mine = NULL;
    gmine->mine_spawn_time = 0;
    G_SetUnitFlag(worker, UNIT_FLAG_INVULNERABLE, gmine->restore_invulnerable);
    gmine->restore_invulnerable = false;
    worker->s.renderfx &= ~RF_HIDDEN;
    return mine;
}

static void goldmine_deplete(edict_t *mine) {
    if (!mine || !mine->inuse || mine->resources > 0 || M_IsDead(mine))
        return;
    G_SetHealth(mine, 0);
    if (mine->die)
        mine->die(mine, NULL);
    else
        mine->svflags |= SVF_DEADMONSTER;
}

static bool goldmine_waits_for(edict_t const *worker, edict_t const *mine) {
    return worker->currentmove == &harvestgold_move_wait && worker->goalentity == mine &&
        S_HarvestRememberedGoalValid(worker, mine);
}

static void goldmine_wake_waiters(edict_t *mine) {
    goldMine_t const *membership;
    uint32_t capacity;
    /* Called immediately after goldmine_deplete; checks mine->inuse so a
     * synchronous G_FreeEdict in die() does not iterate freed memory. */
    if (!mine || !mine->inuse)
        return;

    capacity = S_GoldMineCanHarvest(mine) ? S_GoldMineCapacity(mine) : 0;
    if (!capacity) {
        FILTER_EDICTS(worker, goldmine_waits_for(worker, mine))
            harvestgold_minegold(worker); /* The mine is unavailable. Send each waiter back to stand. */
        return;
    }

    membership = G_GetGoldMine(mine);
    while (!membership || membership->occupants < capacity) {
        edict_t *oldest = NULL;
        uint32_t oldest_age = 0;
        FILTER_EDICTS(worker, goldmine_waits_for(worker, mine) && S_UnitCanTranslate(worker)) { /* else ai_waittoenter */
            goldMine_t const *waiting = G_GetGoldMine(worker);
            if (!waiting) continue;
            uint32_t const age = G_Time() - waiting->waiting_since;
            if (!oldest || age > oldest_age) {
                oldest = worker;
                oldest_age = age;
            }
        }
        if (!oldest) return;
        harvestgold_minegold(oldest);
        membership = G_GetGoldMine(mine);
    }
}

void S_GoldMineReleaseWorker(edict_t *worker) {
    edict_t *mine;

    if (!S_GoldMineWorkerIsInside(worker))
        return;
    mine = goldmine_unregister_miner(worker);
    goldmine_wake_waiters(mine);
}


static void ai_walkmine(edict_t *ent) {
    edict_t *mine = ent ? ent->goalentity : NULL;
    goldMine_t *gmine = G_GetGoldMine(mine);
    float dist, contact, step, footprint_dist;
    bool footprint_entry, circle_entry;
    int const debug = goldmine_path_debug_level();

    if (!S_GoldMineCanHarvest(mine)) {
        if (debug >= 1 && ent) {
            fprintf(stderr,
                    "WC3_GOLD_PATH stop worker=%d mine=%d reason=not_harvestable resources=%u\n",
                    ent->s.number, mine ? mine->s.number : -1,
                    mine ? mine->resources : 0);
        }
        ent->stand(ent);
        return;
    }

    dist = M_DistanceToGoal(ent);
    contact = ent->collision + mine->collision;
    step = unit_movedistance(ent);
    footprint_dist = CM_DistanceToPathingFootprint(mine, &ent->s.origin2);
    footprint_entry = footprint_dist < FLT_MAX && footprint_dist <= ent->collision + step;
    circle_entry = dist <= contact + step;
    if (S_WalkWaits(ent)) return; /* 1.29.2's netted worker stays outside, also at the mouth (net-on-workers.j, #2139) */

    /* Mine entry is an interaction with the authored building footprint, not
     * necessarily its centre collision circle.  A worker approaching a square
     * mine at a corner can be stopped by pathing while its centre-to-centre
     * distance is still larger than collision+step.  Complete the interaction
     * when the next step would touch the mine's own no-walk footprint.  Keep
     * the historical collision-circle rule as a fallback for mines with no
     * path texture. */
    if (footprint_entry || circle_entry) {
        if (debug >= 1) {
            fprintf(stderr,
                    "WC3_GOLD_PATH enter_range worker=%d mine=%d distance=%.1f contact=%.1f step=%.1f footprint=%.1f via=%s peons=%u capacity=%u resources=%u\n",
                    ent->s.number, mine->s.number, dist, contact, step,
                    footprint_dist, footprint_entry ? "footprint" : "circle",
                    (gmine ? gmine->occupants : 0), S_GoldMineCapacity(mine), mine->resources);
        }
        harvestgold_minegold(ent);
    } else {
        /* Mine entry ends at the footprint ring as the return leg does. It used to follow the centre-rooted route
         * only, which ends one cell out: on (2)Booty Bay a Peasant beside that cell's edge, 36.7 units from the
         * footprint, stepped up and down across it for good, the blended route direction pointing back each time. */
        footprintLeg_t const leg = gold_walk_to_footprint(ent, mine);
        if (leg == FOOTPRINT_LEG_ARRIVED) {
            if (debug >= 1)
                fprintf(stderr, "WC3_GOLD_PATH enter_range worker=%d mine=%d footprint=%.1f via=ring\n",
                        ent->s.number, mine->s.number, CM_DistanceToPathingFootprint(mine, &ent->s.origin2));
            harvestgold_minegold(ent);
            return;
        }
        if (leg == FOOTPRINT_LEG_WALKING)
            return;
        /* Warsmash's CBehaviorHarvest disables live-unit collision when its
         * target is a unit. Gold Mines are units, so retain authored/static
         * pathing while allowing miners to share the same approach space. */
        float const before = ent->facing;
        unit_changeangle_interaction_ignore_units(ent);
        goldmine_debug_log_approach(ent, mine, dist, footprint_dist, contact, step);
        if (gold_route_pending(ent))
            return;
        S_MoveWorkerStep(ent, before, true);
    }
}

static void goldmine_finish_deposit(edict_t *ent, edict_t *dropoff, int debug) {
    player_t *player;
    uint32_t const owner_spawn = ent->spawn_time;
    umove_t const *const return_move = ent->currentmove;

    G_PublishMessage(ent, GAME_MSG_HARVEST_DEPOSIT_GOLD, dropoff);
    if (!ent->inuse || ent->spawn_time != owner_spawn) return;
    /* Keep resource goal unchanged until the one-shot/queue decision below. */
    player = G_GetPlayerByNumber(ent->s.player);
    if (player) {
        G_CreditResourceIncome(player, ent, PLAYERSTATE_RESOURCE_GOLD,
                               (int32_t)(ent->harvest ? ent->harvest->gold : 0));
    }
    if (debug >= 1)
        fprintf(stderr,
                "WC3_GOLD_RETURN deposit worker=%d dropoff=%d resume_mine=%d gold=%u\n",
                ent->s.number, dropoff->s.number,
                ent->orders->resource_goal ? ent->orders->resource_goal->s.number : -1,
                (ent->harvest ? ent->harvest->gold : 0));
    if (!ent->inuse || ent->spawn_time != owner_spawn) return;
    S_SetCarriedResource(ent, RETURN_RESOURCE_GOLD, 0);
    /* Accepted orders issued by a synchronous event/callback outrank the
     * resource owner's obsolete post-deposit continuation. */
    if (ent->currentmove != return_move) return;
    bool const one_shot = ent->orders->resource_return_explicit;
    ent->orders->resource_return_explicit = false;
    if (S_HarvestYieldQueuedOrder(ent)) return;
    if (one_shot) {
        ent->stand(ent);
        return;
    }
    edict_t *mine = ent->orders->resource_goal;
    ent->goalentity = S_HarvestRememberedGoalValid(ent, mine) ? mine : NULL;
    if (S_GoldMineCanHarvest(ent->goalentity)) {
        G_PublishMessage(ent, GAME_MSG_HARVEST_RESUME_GOLD, ent->goalentity);
        if (ent->inuse && ent->spawn_time == owner_spawn && ent->currentmove == return_move) {
            /* Fix (#1721): 1.29.2 gave the worker the target order harvest on its mine again at the deposit. */
            G_PublishIssuedTargetOrder(ent, G_OrderId("harvest"), ent->goalentity, ent->s.player, "harvest");
            harvestgold_walk(ent);
        }
    } else {
        ent->stand(ent);
    }
}

static void ai_goldmine_walkback(edict_t *ent) {
    edict_t *dropoff;
    float dist, contact, step, footprint_dist;
    bool footprint_deposit, circle_deposit;
    int const debug = goldmine_path_debug_level();

    if (!S_CanReturnResourceAt(ent, ent->goalentity, RETURN_RESOURCE_GOLD)) {
        dropoff = S_FindNearestResourceDropoff(ent, RETURN_RESOURCE_GOLD);
        if (!dropoff) {
            if (debug >= 1)
                fprintf(stderr,
                        "WC3_GOLD_RETURN stop worker=%d reason=no_dropoff gold=%u\n",
                        ent->s.number, (ent->harvest ? ent->harvest->gold : 0));
            ent->stand(ent);
            return;
        }
        G_PublishMessage(ent, GAME_MSG_HARVEST_RETURN_GOLD, dropoff);
        ent->goalentity = dropoff;
        move_reset_progress(ent);
        if (debug >= 1)
            fprintf(stderr,
                    "WC3_GOLD_RETURN retarget worker=%d dropoff=%d gold=%u\n",
                    ent->s.number, dropoff->s.number, (ent->harvest ? ent->harvest->gold : 0));
    }

    dropoff = ent->goalentity;
    dist = M_DistanceToGoal(ent);
    contact = ent->collision + dropoff->collision;
    step = unit_movedistance(ent);
    footprint_dist = CM_DistanceToPathingFootprint(dropoff, &ent->s.origin2);
    footprint_deposit = footprint_dist < FLT_MAX &&
                        footprint_dist <= ent->collision + step;
    circle_deposit = dist <= contact + step;

    /* Return-resource range is footprint-aware for the same reason mine entry
     * is: a Town Hall's authored no-walk cells can stop the worker before a
     * centre-circle approximation reaches contact.  Deposit when the worker's
     * radius plus one simulation step reaches the actual building footprint.
     * Keep collision+step as the fallback for buildings with no path texture. */
    if (footprint_deposit || circle_deposit) {
        if (debug >= 1)
            fprintf(stderr,
                    "WC3_GOLD_RETURN deposit_range worker=%d dropoff=%d distance=%.1f contact=%.1f step=%.1f footprint=%.1f via=%s gold=%u\n",
                    ent->s.number, dropoff->s.number, dist, contact, step,
                    footprint_dist, footprint_deposit ? "footprint" : "circle",
                    (ent->harvest ? ent->harvest->gold : 0));
        goldmine_finish_deposit(ent, dropoff, debug);
    } else {
        /* Return Resources targets the building interaction boundary, not an
         * arbitrary legal cell around its blocked centre. */
        footprintLeg_t const leg = gold_walk_to_footprint(ent, dropoff);
        if (leg == FOOTPRINT_LEG_ARRIVED)
            goldmine_finish_deposit(ent, dropoff, debug);
        if (leg != FOOTPRINT_LEG_NONE)
            return;

        /* Longer detours retain the shared collision-sized fallback while
         * live units remain non-blocking on resource-return legs. */
        unit_changeangle_interaction_ignore_units(ent);
        if (gold_route_pending(ent))
            return;
        unit_moveindirection_ignore_units(ent);
    }
}

/* Fix (#1900): a worker leaves Agld's mining duration after it entered, by level time. A countdown of ent->wait lost
 * 100 ms whenever the leaving worker let in a waiter that came later in the frame's edict order, which then ticked
 * in the frame it entered: Peons left a full mine every 0.92 s where 1.29.2's left it once a second. */
static void ai_minegold(edict_t *ent) {
    goldMine_t const *gmine = G_GetGoldMine(ent);
    uint32_t const ms = gmine && gmine->mine ? (uint32_t)lroundf(S_GoldMineMiningDuration(gmine->mine) * 1000.0f) : 0;
    if (!gmine || G_Time() - gmine->entered >= ms) harvestgold_walkback(ent);
}

/* The worker that leaves calls the oldest waiter in (goldmine_wake_waiters). One that was held in that moment goes in by
 * itself once it is free, if there is room. 1.29.2's stood there for good (net-on-workers.j), which is not copied. */
static void ai_waittoenter(edict_t *ent) {
    edict_t *mine = ent->goalentity;
    goldMine_t const *gmine = G_GetGoldMine(mine);
    if (S_UnitCanTranslate(ent) && S_GoldMineCanHarvest(mine) && goldmine_waits_for(ent, mine) &&
        (gmine ? gmine->occupants : 0) < S_GoldMineCapacity(mine)) harvestgold_minegold(ent);
}

static umove_t harvestgold_move_walk = { "walk", ai_walkmine, NULL, CAbilityGoldMine, .travel = true };
static umove_t harvestgold_move_walkback = { "walk", ai_goldmine_walkback, NULL, CAbilityGoldMine, .travel = true };
static umove_t harvestgold_move_minegold = { "attack", ai_minegold, NULL, CAbilityGoldMine };
static umove_t harvestgold_move_wait = { "stand", ai_waittoenter, NULL, CAbilityGoldMine };

/* The factor Move puts on a worker's speed: its gold-trip pace on its walks to the mine and back, else 1. */
float S_GoldTripPace(edict_t const *ent) {
    goldMine_t const *gmine = ent->currentmove == &harvestgold_move_walk ||
        ent->currentmove == &harvestgold_move_walkback ? G_GetGoldMine(ent) : NULL;
    return gmine && gmine->pace > 0.0f ? gmine->pace : 1.0f;
}

bool harvest_gold_return_to(edict_t *ent, edict_t *dropoff) {
    if (!ent || !dropoff || !(ent->harvest ? ent->harvest->gold : 0) ||
        !S_CanReturnResourceAt(ent, dropoff, RETURN_RESOURCE_GOLD)) {
        return false;
    }

    G_PublishMessage(ent, GAME_MSG_HARVEST_RETURN_GOLD, dropoff);
    ent->goalentity = dropoff;
    move_reset_progress(ent);
    unit_setmove(ent, &harvestgold_move_walkback);
    return true;
}

void harvestgold_walk(edict_t *ent) {
    move_reset_progress(ent);
    unit_setmove(ent, &harvestgold_move_walk);
}

/* A worker entering the mine from a timed trip paces its next one (#1674). 1.29.2 holds each worker to a 5.0 s trip
 * from its second trip on: the mine's 1.0 s and two 2.0 s legs, up to 1.2 times the worker's speed. Scaling the pace
 * by the time from leaving the mine to entering it again over 4.0 s gets there in a trip or two. A wait at the
 * one-worker mine counts, so workers sharing it slow into their own 1.0 s slots (1.29.2: two Peasants enter 1.0 to
 * 1.2 s apart, each every 5.0 s). 1.29.2 gets there over a few trips (139.1, then 133.3 on its 45-degree site); that
 * law is not known. */
static void goldmine_pace_trip(edict_t *ent) {
    goldMine_t *gmine = G_GetGoldMine(ent);
    if (!gmine || !gmine->paced_at)
        return;
    gmine->pace = MIN(GOLD_TRIP_PACE_CAP, (gmine->pace > 0.0f ? gmine->pace : 1.0f) * (G_Time() - gmine->paced_at) /
                      (2.0f * GOLD_TRIP_LEG_MS));
    gmine->paced_at = 0;
}

void harvestgold_minegold(edict_t *ent) {
    edict_t *mine = ent ? ent->goalentity : NULL;
    goldMine_t *gmine = G_GetGoldMine(mine);
    edict_t *dropoff;
    uint32_t capacity;

    if (!ent || !S_GoldMineCanHarvest(mine)) {
        if (ent) ent->stand(ent);
        return;
    }
    if (S_GoldMineWorkerIsInside(ent))
        return;

    /* Retail honors the clicked mine first even when the worker is already
     * carrying gold.  Once the worker reaches the mine interaction boundary,
     * do not mine another load: return the existing gold to the nearest valid
     * drop-off, then resume this clicked mine after the deposit completes. */
    if ((ent->harvest ? ent->harvest->gold : 0) > 0) {
        if (S_HarvestYieldQueuedOrder(ent)) return;
        dropoff = S_FindNearestResourceDropoff(ent, RETURN_RESOURCE_GOLD);
        if (!dropoff || !harvest_gold_return_to(ent, dropoff)) {
            ent->stand(ent);
        }
        return;
    }

    /* Two orders issued before entry can both start. Check again before joining the queue. */
    if (!goldmine_can_share(ent, mine)) {
        ent->stand(ent);
        return;
    }
    capacity = S_GoldMineCapacity(mine);
    if (capacity == 0) {
        if (goldmine_path_debug_level() >= 1)
            fprintf(stderr, "WC3_GOLD_PATH stop worker=%d mine=%d reason=zero_capacity\n",
                    ent->s.number, mine->s.number);
        ent->stand(ent);
        return;
    }
    if ((gmine ? gmine->occupants : 0) < capacity) {
        if (goldmine_path_debug_level() >= 1)
            fprintf(stderr,
                    "WC3_GOLD_PATH enter worker=%d mine=%d peons=%u capacity=%u duration=%.3f resources=%u\n",
                    ent->s.number, mine->s.number, (gmine ? gmine->occupants : 0), capacity,
                    S_GoldMineMiningDuration(mine), mine->resources);
        G_PublishMessage(ent, GAME_MSG_HARVEST_ENTER_MINE, mine);
        goldmine_pace_trip(ent);
        unit_setmove(ent, &harvestgold_move_minegold);
        goldmine_register_miner(ent, mine);
    } else {
        if (goldmine_path_debug_level() >= 1)
            fprintf(stderr,
                    "WC3_GOLD_PATH wait worker=%d mine=%d peons=%u capacity=%u resources=%u\n",
                    ent->s.number, mine->s.number, (gmine ? gmine->occupants : 0), capacity, mine->resources);
        harvestgold_wait(ent);
    }
}

void harvestgold_walkback(edict_t *ent) {
    goldMine_t *gmine = G_GetGoldMine(ent);
    edict_t *mine;
    uint32_t amount = 0;
    uint32_t carry_capacity;

    if (!ent || !gmine || !(mine = gmine->mine)) {
        if (ent) ent->stand(ent);
        return;
    }

    if (goldmine_membership_valid(ent, mine) && !M_IsDead(mine) && S_GoldMineIsMine(mine)) {
        /* Read per-worker Ahar DataC1 (Gold Capacity) when authored, falling back
         * to the global stock capacity for sparse test/custom rows. */
        uint32_t const har = goldmine_actor_ability_alias(ent, MAKEFOURCC('A','h','a','r'));
        float const authored = har ? G_AbilityLevel(har, 1)->data[2].number : 0.0f;
        carry_capacity = authored > 0.0f ? (uint32_t)authored
            : (HARVEST_GOLD_CAPACITY > 0 ? (uint32_t)HARVEST_GOLD_CAPACITY : 0);
        uint32_t const previous = mine->resources;
        amount = MIN(previous, carry_capacity);
        mine->resources -= amount;
        G_PlayMineHarvestWarning(ent->s.player, previous, mine->resources);
    }

    /* Date the exit before waking the queue, even when there is no Town Hall to walk to. */
    if (amount) gmine->paced_at = G_Time();
    goldmine_unregister_miner(ent);
    if (mine->inuse && mine->resources == 0)
        goldmine_deplete(mine);
    goldmine_wake_waiters(mine);

    if (amount == 0) {
        ent->stand(ent);
        return;
    }

    S_SetCarriedResource(ent, RETURN_RESOURCE_GOLD, (ent->harvest ? ent->harvest->gold : 0) + amount);
    /* A player's deferred mine-time command wins over this automatic return.
     * Activate only after membership, hidden state and extraction settle. */
    if (S_HarvestYieldQueuedOrder(ent)) return;
    edict_t *dropoff = S_FindNearestResourceDropoff(ent, RETURN_RESOURCE_GOLD);
    if (dropoff) {
        if (goldmine_path_debug_level() >= 1)
            fprintf(stderr,
                    "WC3_GOLD_RETURN start worker=%d mine=%d dropoff=%d gold=%u\n",
                    ent->s.number, mine->s.number, dropoff->s.number,
                    (ent->harvest ? ent->harvest->gold : 0));
        G_PublishMessage(ent, GAME_MSG_HARVEST_RETURN_GOLD, dropoff);
        ent->goalentity = dropoff;
        move_reset_progress(ent);
        unit_setmove(ent, &harvestgold_move_walkback);
        /* Fix (#1721): 1.29.2's worker leaving the mine takes the target order resumeharvesting (852017) on its
         * drop-off, where it kept harvest here; scripts checking the current order on the way back saw no return. */
        G_PublishIssuedTargetOrder(ent, G_OrderId("resumeharvesting"), dropoff, ent->s.player, "resumeharvesting");
    } else {
        ent->stand(ent);
    }
}

void harvestgold_wait(edict_t *ent) {
    if (ent->currentmove == &harvestgold_move_wait) return;
    unit_setmove(ent, &harvestgold_move_wait);
    G_AddGoldMine(ent)->waiting_since = G_Time();
}

void harvest_gold_start(edict_t *self, edict_t *target) {
    goldMine_t *gmine;

    if (goldmine_path_debug_level() >= 1) {
        fprintf(stderr,
                "WC3_GOLD_PATH start worker=%d rawcode=%.4s pos=(%.1f,%.1f) "
                "mine=%d mine_rawcode=%.4s mine_pos=(%.1f,%.1f) mine_angle=%.1f\n",
                self->s.number, (cstring_t)&self->s.class_id, self->s.origin.x, self->s.origin.y,
                target ? target->s.number : -1, target ? (cstring_t)&target->s.class_id : "----",
                target ? target->s.origin.x : 0.0f, target ? target->s.origin.y : 0.0f,
                target ? target->facing : 0.0f);
    }
    self->goalentity = target;
    S_HarvestRememberGoal(self, target);
    if ((gmine = G_GetGoldMine(self)))
        gmine->pace = 0.0f, gmine->paced_at = 0; /* a new gather order walks its first trip at the unit's speed */
    self->orders->resource_return_explicit = false;
    G_PublishMessage(self, GAME_MSG_HARVEST_MOVE_GOLD, target);
    harvestgold_walk(self);
}

bool harvest_gold_order(edict_t *self, edict_t *target) {
    if (!self || !target || !S_GoldMineCanHarvest(target) || !goldmine_can_share(self, target))
        return false;

    /* Keep the clicked mine as the immediate goal regardless of carried
     * resources.  Gold already in hand is handled only after the worker
     * reaches this mine, matching retail's visible order transition. */
    harvest_gold_start(self, target);
    return true;
}

BZ_ABILITY_PROC(CAbilityGoldMine) {
    return CAbilityNoop(ent, msg, call);
}

/* ---- Racial Gold Mine overlays ------------------------------------------ */

static void haunted_mine_remove_effects(edict_t *mine);
static void haunted_mine_dome(edict_t *mine, bool on);
static void entangle_remove_caster_effects(edict_t *overlay);

/* The Gold Mine an overlay covers, for its end; NULL once that mine is gone. */
static edict_t *mineoverlay_release_parent(edict_t *overlay) {
    mineOverlay_t *ovl = G_GetMineOverlay(overlay);
    edict_t *parent;

    if (!overlay || !ovl || !(parent = ovl->parent) || !parent->inuse || M_IsDead(parent) ||
        parent->spawn_time != ovl->parent_spawn_time) return NULL;
    return parent;
}

/* Check whether another overlay already owns the candidate parent mine. Fix (#3306): one that RemoveUnit has queued
 * counted too, so CreateBlightedGoldmine in the same frame found no mine for the next overlay and answered null. */
static bool mineoverlay_parent_in_use(edict_t *parent, edict_t *except) {
    if (!parent) return false;
    FILTER_EDICTS(ent, ent != except && ent->inuse && !G_IsDeferredFree(ent)) {
        mineOverlay_t const *ovl = G_GetMineOverlay(ent);
        if (ovl && ovl->parent == parent && ovl->parent_spawn_time == parent->spawn_time) return true;
    }
    return false;
}

/* A rooted Tree owns the lifetime of its Entangled Mine. Root/Uproot and unit
 * removal share this path so the overlay's normal death cleanup restores the
 * original mine and releases its cargo consistently. */
void S_ReleaseEntangledMineForTree(edict_t *tree) {
    if (!tree) return;
    FOR_LOOP(i, globals.num_edicts) {
        edict_t *overlay = globals.edicts + i;
        mineOverlay_t *ovl = G_GetMineOverlay(overlay);
        if (!overlay->inuse || !ovl || overlay == tree || ovl->entangle_tree != tree ||
            ovl->entangle_tree_spawn_time != tree->spawn_time) continue;
        unit_die(overlay, NULL);
    }
}

/* Covers a Gold Mine with an overlay, which starts with that mine's gold as its own count: 1.29.2's income and resource
 * natives work on the overlay's alone until it ends (S_MineOverlayRelease). Fix (#3338): the covered mine held the gold
 * for both, so a script that changed or killed it changed the mine that Acolytes and Wisps work. */
bool S_MineOverlayBind(edict_t *overlay, edict_t *parent) {
    mineOverlay_t *ovl = G_GetMineOverlay(overlay);
    if (!overlay || !parent || overlay == parent || !overlay->inuse || !parent->inuse ||
        M_IsDead(overlay) || M_IsDead(parent) || !S_GoldMineIsMine(parent) ||
        goldmine_is_overlay_type(parent) || mineoverlay_parent_in_use(parent, overlay)) {
#ifdef WC3_DEBUG_MINING
        fprintf(stderr, "WC3_MINING bind-rejected overlay=%ld parent=%ld overlay_ok=%d parent_ok=%d "
                "overlay_dead=%d parent_dead=%d parent_goldmine=%d parent_overlay=%d parent_bound=%d\n",
                overlay ? (long)(overlay - globals.edicts) : -1L,
                parent ? (long)(parent - globals.edicts) : -1L,
                overlay && overlay->inuse, parent && parent->inuse,
                overlay && M_IsDead(overlay), parent && M_IsDead(parent),
                parent && S_GoldMineIsMine(parent), parent && goldmine_is_overlay_type(parent),
                parent && mineoverlay_parent_in_use(parent, overlay));
#endif
        return false;
    }

    ovl = G_AddMineOverlay(overlay);
    if (ovl->parent) S_MineOverlayRelease(overlay);
    ovl->parent = parent;
    ovl->parent_spawn_time = parent->spawn_time;
    ovl->income_time = 0;
    ovl->active_interval_index = 0;
    overlay->resources = parent->resources;
    parent->s.renderfx |= RF_HIDDEN;
    G_SetUnitFlag(parent, UNIT_FLAG_PAUSED, true);
    G_InvalidateUnitShortcutsForUnit(parent);
    if (parent->s.flags & EF_FOW_BLOCKER) G_FowMarkBlockersDirty();
    gi.LinkEntity(parent);
#ifdef WC3_DEBUG_MINING
    fprintf(stderr, "WC3_MINING bound overlay=%ld id=%.4s parent=%ld id=%.4s spawn=%u "
            "parent_spawn=%u hidden=%d paused=%d noclient=%d model=%d gold=%u\n",
            (long)(overlay - globals.edicts), (cstring_t)&overlay->class_id,
            (long)(parent - globals.edicts), (cstring_t)&parent->class_id,
            (unsigned)overlay->spawn_time, (unsigned)parent->spawn_time,
            !!(parent->s.renderfx & RF_HIDDEN), G_UnitHasFlag(parent, UNIT_FLAG_PAUSED),
            !!(parent->svflags & SVF_NOCLIENT), !!parent->s.model, (unsigned)parent->resources);
#endif
    return true;
}

static bool mineoverlay_stands(edict_t *ent) {
    return goldmine_is_overlay_type(ent) && !M_IsDead(ent) && !G_IsDeferredFree(ent);
}

/* Puts a new, full Gold Mine under an overlay made without one. It stands at once instead of being born, takes no script
 * number of its own (1.29.2's CreateBlightedGoldmine takes one) and enters the world first (enter-ways.j). */
static bool mineoverlay_cover_new(edict_t *overlay) {
    edict_t *mine = SP_SpawnAtLocationNoBirth(MAKEFOURCC('n','g','o','l'), PLAYER_NEUTRAL_PASSIVE, &overlay->s.origin2);
    if (!mine) return false;
    G_ReturnNewestJassObjectId(&mine->script_id);
    G_UnitEnteredWorld(mine);
    return S_MineOverlayBind(overlay, mine);
}

/* Pair map-placed overlay units with the neutral mine loaded at the same
 * location; construction performs this binding itself, but map units have no
 * builder callback to establish the relationship. */
void S_MineOverlayBindPreplaced(void) {
    FOR_LOOP(i, globals.num_edicts) {
        edict_t *overlay = &globals.edicts[i];
        mineOverlay_t *ovl = G_GetMineOverlay(overlay);
        edict_t *best = NULL;
        float best_distance = FLT_MAX;

        if (!overlay->inuse || !mineoverlay_stands(overlay) || (ovl && ovl->parent)) continue;
        FOR_LOOP(j, globals.num_edicts) {
            edict_t *parent = &globals.edicts[j];
            float distance;
            if (parent == overlay || !parent->inuse || !S_GoldMineIsMine(parent) || goldmine_is_overlay_type(parent) ||
                parent->s.player != PLAYER_NEUTRAL_PASSIVE) continue;
            distance = Vector2_distance(&overlay->s.origin2, &parent->s.origin2);
            if (distance > WC3_MINE_OVERLAY_MATCH_RADIUS || distance >= best_distance) continue;
            best = parent;
            best_distance = distance;
        }
        uint32_t const own = overlay->resources; /* the map's amount for the overlay itself stays its count */
        if (best) S_MineOverlayBind(overlay, best);
        else mineoverlay_cover_new(overlay);
        if (own) overlay->resources = own;
    }
}

/* CreateBlightedGoldmine: a Haunted Mine with a Gold Mine of its own under it, both full, where CreateUnit puts a
 * structure. Fix (#3214, #3338): it stood exactly at the asked point, covered a Gold Mine that stood there and answered
 * with the player's overlay there. 1.29.2 touches neither and goes beside them (mine-own-gold.j, mine-in-place.j).
 * BlightGoldMineForPlayer removes the Gold Mine first, so the melee start's keeps its place. */
edict_t *S_CreateBlightedGoldmine(uint32_t player, vec2_t const *origin, float facing) {
    edict_t *overlay = unit_place(player, MAKEFOURCC('u','g','o','l'), origin, facing);
    if (!overlay) return NULL;
    if (!mineoverlay_cover_new(overlay)) {
        G_FreeEdict(overlay);
        return NULL;
    }
    G_UnitEnteredWorld(overlay);
    return overlay;
}

/* The gold a player can gather at this unit, which is how the computer player's town and harvest natives see mines:
 * a free Gold Mine's own gold, and that of a Haunted or Entangled mine the player owns. Zero for another player's
 * overlay and for the Gold Mine hidden under any overlay, which S_GoldMineCanHarvest passes because it has gold. */
static bool mineoverlay_parent_listed(edict_t const *parent, uint32_t overlays) {
    FOR_LOOP(i, overlays) {
        mineOverlay_t const *ovl = G_GetMineOverlay(goldmine_overlays[i]);
        if (ovl->parent == parent && ovl->parent_spawn_time == parent->spawn_time) return true;
    }
    return false;
}

/* overlays < 0 scans every edict for an overlay holding the mine; otherwise goldmine_overlays holds that many. */
static uint32_t goldmine_gold_for(uint32_t player, edict_t *mine, int32_t overlays) {
    /* No gold, none to give: spares the ability lists of the map's other units the three reads below (#1267). */
    if (!mine || !mine->inuse || M_IsDead(mine) || !mine->resources) return 0;
    if (goldmine_is_overlay_type(mine)) return mine->s.player == player ? mine->resources : 0;
    return S_GoldMineCanHarvest(mine) && !(overlays < 0 ? mineoverlay_parent_in_use(mine, NULL) :
        mineoverlay_parent_listed(mine, (uint32_t)overlays)) ? mine->resources : 0;
}

uint32_t S_GoldMineGoldFor(uint32_t player, edict_t *mine) { return goldmine_gold_for(player, mine, -1); }

/* Every unit S_GoldMineGoldFor gives the player gold at, in edict order, written to mines; returns how many. The
 * computer's town natives asked S_GoldMineGoldFor of every edict, and each Gold Mine then scanned every edict for an
 * overlay holding it (#1267); the overlays are listed once here. */
uint32_t S_GoldMinesFor(uint32_t player, edict_t **mines) {
    uint32_t count = 0, overlays = 0;
    FILTER_BOT_UNITS(ent, ent->inuse && G_GetMineOverlay(ent)) goldmine_overlays[overlays++] = ent;
    FILTER_BOT_UNITS(ent, goldmine_gold_for(player, ent, (int32_t)overlays) > 0) mines[count++] = ent;
    return count;
}

bool S_AcolyteHarvestIsActive(edict_t const *worker) {
    acolyteMine_t *amine = G_GetAcolyteMine(worker);
    edict_t const *mine;
    if (!worker || !amine || !(mine = amine->mine)) return false;
    return mine->inuse && mine->spawn_time == amine->mine_spawn_time &&
           amine->slot >= 0;
}

void S_AcolyteHarvestRelease(edict_t *worker) {
    acolyteMine_t *amine = G_GetAcolyteMine(worker);
    edict_t *mine;
    if (!worker) return;
    if (!amine) return;
    mine = amine->mine;
    amine->mine = NULL;
    amine->mine_spawn_time = 0;
    amine->slot = -1;
    if (worker->goalentity == mine) worker->goalentity = NULL;
    if (worker->orders->resource_goal == mine) worker->orders->resource_goal = NULL;
}

/* Sends a Haunted Mine's Acolytes away: their slots must be free before its edict can be used again. */
static void haunted_mine_release_workers(edict_t *mine) {
    FILTER_EDICTS(worker, worker->inuse) {
        acolyteMine_t const *amine = G_GetAcolyteMine(worker);
        if (!amine || amine->mine != mine || amine->mine_spawn_time != mine->spawn_time) continue;
        S_AcolyteHarvestRelease(worker);
        if (worker->currentmove && worker->currentmove->proc == CAbilityAcolyteHarvest) unit_stand(worker);
    }
}

void S_MineOverlayRelease(edict_t *overlay) {
    mineOverlay_t *ovl = G_GetMineOverlay(overlay);
    edict_t *parent;

    if (!overlay) return;
    haunted_mine_dome(overlay, false); /* the dome loop ends with the Acolytes released below, at death too */
    if (!ovl) return; /* a mine a script made on open ground, without a Gold Mine under it */
    entangle_remove_caster_effects(overlay);
    haunted_mine_release_workers(overlay);
    parent = mineoverlay_release_parent(overlay);
#ifdef WC3_DEBUG_MINING
    fprintf(stderr, "WC3_MINING release overlay=%ld id=%.4s parent=%ld result=%ld "
            "parent_spawn=%u/%u\n", (long)(overlay - globals.edicts), (cstring_t)&overlay->class_id,
            ovl->parent ? (long)(ovl->parent - globals.edicts) : -1L,
            parent ? (long)(parent - globals.edicts) : -1L,
            parent ? (unsigned)parent->spawn_time : 0u,
            (unsigned)ovl->parent_spawn_time);
#endif
    ovl->parent = NULL;
    ovl->parent_spawn_time = 0;
    ovl->income_time = 0;
    ovl->active_interval_index = 0;
    if (!parent || mineoverlay_parent_in_use(parent, overlay)) return; /* the next overlay covers it already */
    /* 1.29.2 hands the overlay's gold back with the mine. One without gold takes it along: the covered mine dies as it
     * is, hidden and with its own number (mine-hand-back.j, mine-in-place.j). */
    G_SetUnitFlag(parent, UNIT_FLAG_PAUSED, false);
    if (!overlay->resources) {
        unit_die(parent, NULL);
        return;
    }
    parent->resources = overlay->resources;
    parent->s.renderfx &= ~RF_HIDDEN;
    G_InvalidateUnitShortcutsForUnit(parent);
    if (parent->s.flags & EF_FOW_BLOCKER) G_FowMarkBlockersDirty();
    gi.LinkEntity(parent);
#ifdef WC3_DEBUG_MINING
    fprintf(stderr, "WC3_MINING restored parent=%ld id=%.4s hidden=%d paused=%d noclient=%d "
            "model=%d dead=%d gold=%u\n", (long)(parent - globals.edicts), (cstring_t)&parent->class_id,
            !!(parent->s.renderfx & RF_HIDDEN), G_UnitHasFlag(parent, UNIT_FLAG_PAUSED),
            !!(parent->svflags & SVF_NOCLIENT), !!parent->s.model, M_IsDead(parent),
            (unsigned)parent->resources);
#endif
}

/* Agl2 owns only the shared overlay relationship. The racial mine abilities
 * below own their worker and income state. */
/* ---- Haunted Gold Mine / Acolyte Harvest -------------------------------- */

/* Return the authored Haunted Mine ability alias active on this unit. */
static uint32_t haunted_mine_alias(edict_t *mine) {
    return goldmine_actor_ability_alias(mine, MAKEFOURCC('A','b','g','m'));
}

/* Read the authored maximum number of Acolytes supported by the Haunted Mine. */
static uint32_t haunted_mine_max_miners(edict_t *mine) {
    uint32_t alias = haunted_mine_alias(mine);
    float value = alias ? G_AbilityLevel(alias, 1)->data[2].number : 0.0f;
    if (value <= 0.0f) return 0;
    return (uint32_t)value;
}

/* Read the authored radius used to position the Acolyte mining ring. */
static float haunted_mine_ring_radius(edict_t *mine) {
    uint32_t alias = haunted_mine_alias(mine);
    return alias ? MAX(0.0f, G_AbilityLevel(alias, 1)->data[3].number) : 0.0f;
}

/* Where the rune circle of a fixed mining-ring slot lies: round the mine's own origin.
 * Fix (#3087): the circles took the Acolytes' offset of #2495 too and lay 16 up and right of 1.29.2's
 * (input-mine-circles.j). */
static void haunted_mine_circle_position(edict_t *mine, uint32_t slot, uint32_t capacity, vec2_t *out) {
    double const angle = ((M_PI * 2.0) / (double)capacity) * (double)slot + (M_PI / 2.0);
    float const radius = haunted_mine_ring_radius(mine);
    out->x = mine->s.origin2.x + (float)cos(angle) * radius;
    out->y = mine->s.origin2.y + (float)sin(angle) * radius;
}

/* Convert a fixed mining-ring slot into the world position used by the worker: half a pathing cell northeast of its
 * circle (#2495). The claim range still uses the mine itself. */
static void haunted_mine_slot_position(edict_t *mine, uint32_t slot, uint32_t capacity, vec2_t *out) {
    if (!out || !mine || !capacity) return;
    haunted_mine_circle_position(mine, slot, capacity, out);
    out->x += W3_PATH_CELL * 0.5f;
    out->y += W3_PATH_CELL * 0.5f;
}

/* CAbilityBlightedGoldMine.onAdd() creates one persistent EFFECT render
 * component at every authored Acolyte ring slot and faces it radially. Point
 * effects are ordinary edicts in Open Work Work, so tag them with their owning mine,
 * ability alias, and one-based slot number. That gives teardown/save-load a
 * stable identity without adding another serialized pointer array. */
static bool haunted_ring_effect_matches(edict_t const *effect, edict_t const *mine, uint32_t alias, uint32_t slot) {
    return effect && effect->inuse && effect->owner == mine &&
           effect->summon_ability == alias && effect->resources == slot + 1 &&
           (effect->s.flags & EF_NOT_SELECTABLE);
}

static edict_t *haunted_ring_effect(edict_t *mine, uint32_t alias, uint32_t slot) {
    FILTER_EDICTS(effect, haunted_ring_effect_matches(effect, mine, alias, slot)) {
        return effect;
    }
    return NULL;
}

static void haunted_mine_ensure_effects(edict_t *mine) {
    uint32_t alias, capacity;

    if (!mine || !mine->inuse || M_IsDead(mine) ||
        !(alias = haunted_mine_alias(mine)) ||
        !(capacity = haunted_mine_max_miners(mine))) return;

    FOR_LOOP(i, capacity) {
        vec2_t point;
        edict_t *effect;
        double angle;

        if (haunted_ring_effect(mine, alias, i)) continue;
        haunted_mine_circle_position(mine, i, capacity, &point);
        effect = G_SpawnOwnedAbilityEffectAtPoint(mine, alias, WC3_EFFECT_EFFECT, 0, &point);
        if (!effect) continue;

        angle = ((M_PI * 2.0) / (double)capacity) * (double)i + (M_PI / 2.0);
        effect->summon_ability = alias;
        effect->resources = i + 1;
        /* Entity angles are radians; the old degree conversion rotated each
         * authored ring effect away from the Acolyte's radial slot. */
        effect->facing = (float)angle;
        gi.LinkEntity(effect);
    }
}

static void haunted_mine_remove_effects(edict_t *mine) {
    uint32_t const base = MAKEFOURCC('A','b','g','m');

    if (!mine) return;
    FOR_LOOP(i, globals.num_edicts) {
        edict_t *effect = g_edicts + i;
        if (effect->inuse && effect->owner == mine && effect->summon_ability &&
            (effect->summon_ability == base || G_AbilityCode(effect->summon_ability) == base) &&
            effect->resources > 0 && (effect->s.flags & EF_NOT_SELECTABLE)) {
            /* A render component may keep playing its Death sequence after the
             * mine edict is released; do not leave a serialized owner pointer
             * aimed at an edict slot that can be reused meanwhile. */
            effect->owner = NULL;
            effect->summon_ability = 0;
            effect->resources = 0;
            G_DestroyEffect(effect);
        }
    }
}

/* 1.29.2 sounds Abgm's Effectsoundlooped (MineDomeLoop) from the mine while Acolytes work it and not while it stands
 * alone (#756, measured); nothing played it before. The slot is the building's, which its construction loop also
 * uses, so only the dome's own index is taken or cleared. */
static void haunted_mine_dome(edict_t *mine, bool on) {
    uint16_t loop;
    if (on ? mine->s.sound != 0 : !mine->s.sound) return;
    loop = (uint16_t)G_AbilityEffectSoundIndex(haunted_mine_alias(mine), true);
    if (on) mine->s.sound = loop;
    else if (mine->s.sound == loop) mine->s.sound = 0;
}

/* Test whether an Acolyte already owns a particular mining-ring slot. */
static bool haunted_slot_occupied(edict_t *mine, int32_t slot) {
    FILTER_EDICTS(worker, worker->inuse) {
        acolyteMine_t const *amine = G_GetAcolyteMine(worker);
        if (amine && amine->mine == mine && amine->mine_spawn_time == mine->spawn_time && amine->slot == slot)
            return true;
    }
    return false;
}

/* Count live Acolytes currently assigned to this Haunted Mine. */
static uint32_t haunted_active_miners(edict_t *mine) {
    uint32_t count = 0;
    if (!mine) return 0;
    FILTER_EDICTS(worker, worker->inuse) {
        acolyteMine_t const *amine = G_GetAcolyteMine(worker);
        if (amine && amine->mine == mine && amine->mine_spawn_time == mine->spawn_time && amine->slot >= 0)
            count++;
    }
    return count;
}

/* Whether this Acolyte may stand at this mine: the player's own and finished. One at work stays without gold until its
 * next load is due (haunted_mine_crumble). */
static bool haunted_mine_open_to(edict_t *worker, edict_t *mine) {
    return worker && mine && mine->inuse && !M_IsDead(mine) && !G_GetConstruction(mine) &&
        worker->s.player == mine->s.player && haunted_mine_alias(mine);
}

/* Whether an Acolyte can be sent to this mine. One a script makes on open ground works too, once it is given gold. */
static bool haunted_mine_valid_for(edict_t *worker, edict_t *mine) {
    return haunted_mine_open_to(worker, mine) && mine->resources > 0;
}

/* In 1.29.2 an Acolyte claims its slot from 264 units away and walks first at 268, on an axis or diagonal (#1817).
 * Aaha's range (200) plus the worker and mine's authored collision (16 and 50) gives the measured reach. */
static float acolyte_harvest_reach(edict_t *worker, edict_t *mine) {
    uint32_t const alias = goldmine_actor_ability_alias(worker, MAKEFOURCC('A','a','h','a'));
    float const range = alias ? MAX(0.0f, G_AbilityLevel(alias, 1)->range) : 0.0f;
    float const mine_collision = G_UnitRowsCollision(mine->data.UnitBalance, mine->data.UnitData);
    return worker->collision + MAX(0.0f, mine_collision) + range;
}

/* Claim the nearest unoccupied authored ring slot for an Acolyte. */
static bool acolyte_claim_slot(edict_t *worker, edict_t *mine) {
    uint32_t const capacity = haunted_mine_max_miners(mine);
    bool empty = true;
    int32_t best = -1;
    float best_distance = FLT_MAX;

    if (!capacity) return false;
    FOR_LOOP(i, capacity) {
        vec2_t point;
        float dx, dy, distance;
        if (haunted_slot_occupied(mine, (int32_t)i)) {
            empty = false;
            continue;
        }
        haunted_mine_slot_position(mine, i, capacity, &point);
        dx = point.x - worker->s.origin2.x;
        dy = point.y - worker->s.origin2.y;
        distance = dx * dx + dy * dy;
        if (distance < best_distance) {
            best_distance = distance;
            best = (int32_t)i;
        }
    }
    if (best < 0) return false;

    /* Start the first interval on arrival. Using the last idle mine think
     * credited a frame early when the worker ran first (#1680, #1817). */
    if (empty) G_AddMineOverlay(mine)->income_time = G_Time(); /* a mine on open ground has no record yet */
    acolyteMine_t *amine = G_AddAcolyteMine(worker);
    amine->mine = mine;
    amine->mine_spawn_time = mine->spawn_time;
    amine->slot = best;
    return true;
}

/* Snap an active Acolyte to its persistent ring slot and terrain height. */
static void acolyte_snap_to_slot(edict_t *worker) {
    acolyteMine_t *amine = G_GetAcolyteMine(worker);
    edict_t *mine;
    uint32_t capacity;
    vec2_t point;
    if (!S_AcolyteHarvestIsActive(worker) || !(mine = amine->mine)) return;
    capacity = haunted_mine_max_miners(mine);
    if (!capacity || amine->slot < 0 || (uint32_t)amine->slot >= capacity) return;
    haunted_mine_slot_position(mine, (uint32_t)amine->slot, capacity, &point);
    worker->s.origin2 = point;
    worker->s.origin.x = point.x;
    worker->s.origin.y = point.y;
    worker->s.origin.z = CM_GetHeightAtPoint(point.x, point.y);
    gi.LinkEntity(worker);
}

static void ai_acolyte_harvest_walk(edict_t *worker);
static void ai_acolyte_harvest_work(edict_t *worker);
static umove_t acolyte_harvest_move_walk = { "walk", ai_acolyte_harvest_walk, NULL, CAbilityAcolyteHarvest, .travel = true };
static umove_t acolyte_harvest_move_work = { "stand work", ai_acolyte_harvest_work, NULL, CAbilityAcolyteHarvest };

/* Advance an Acolyte toward its assigned Haunted Mine and claim its slot on arrival. */
static void ai_acolyte_harvest_walk(edict_t *worker) {
    edict_t *mine = worker ? worker->goalentity : NULL;
    if (!haunted_mine_valid_for(worker, mine)) {
        if (worker) unit_stand(worker);
        return;
    }
    float const reach = acolyte_harvest_reach(worker, mine);
    float const distance = M_DistanceToGoal(worker);
    if (distance > reach) {
        bool const departing = Vector2_distance(&worker->movement->last_origin, &worker->s.origin2) == 0;
        if (move_is_blocked(worker, distance, unit_movedistance(worker))) {
            unit_stand(worker);
            return;
        }
        /* Like a sale, the approach ends at a circle outside a blocked building.
         * Spend only the movement updates left after turning toward that circle. */
        S_MoveToPawnRange(worker, reach);
        if (worker->movement->flow_unreachable) {
            unit_stand(worker);
            return;
        }
        /* At 268 the first step is visible before the snap. On a longer
         * approach take the slot on arrival, without another idle frame. */
        if (departing || M_DistanceToGoal(worker) > reach) return;
    }
    if (!acolyte_claim_slot(worker, mine)) {
        edict_t *clent = G_GetPlayerEntityByNumber(worker->s.player);
        if (clent && clent->client)
            G_ShowCommandErrorKey(clent, "Blightringfull",
                                  "That gold mine can't support any more Acolytes.");
        unit_stand(worker);
        return;
    }
    acolyte_snap_to_slot(worker);
    /* 1.29.2 plays Gather's Effectsound (AcolyteMining) once as the Acolyte takes its place (#756, measured);
     * nothing played it before, as Gather is never cast. */
    G_PlayAbilityEffectSound(goldmine_actor_ability_alias(worker, MAKEFOURCC('A','a','h','a')), &worker->s.origin2);
    unit_setmove(worker, &acolyte_harvest_move_work);
}

/* Maintain the Acolyte's position while it is working in the Haunted Mine ring. */
static void ai_acolyte_harvest_work(edict_t *worker) {
    acolyteMine_t *amine = G_GetAcolyteMine(worker);
    edict_t *mine = worker && amine ? amine->mine : NULL;
    if (!haunted_mine_open_to(worker, mine) || !S_AcolyteHarvestIsActive(worker)) {
        if (worker) unit_stand(worker);
        return;
    }
    acolyte_snap_to_slot(worker);
}

bool S_AcolyteHarvestOrder(edict_t *worker, edict_t *mine) {
    if (!worker || !mine || !goldmine_actor_ability_alias(worker, MAKEFOURCC('A','a','h','a')) ||
        !haunted_mine_valid_for(worker, mine)) {
        return false;
    }
    if (S_GoldMineWorkerIsInside(worker) || S_CargoTransportForUnit(worker)) {
        return false;
    }

    /* 1.29.2 rejects Harvest on the same occupied mine. Releasing the
     * slot here restarted the walk and interrupted the income clock. */
    if (S_AcolyteHarvestIsActive(worker) && G_GetAcolyteMine(worker)->mine == mine)
        return false;
    G_ClearUnitOrderQueue(worker);
    S_AcolyteHarvestRelease(worker);
    worker->orders->follow_target = NULL;
    worker->orders->attackmove_waypoint = NULL;
    worker->orders->patrol_a = NULL;
    worker->orders->patrol_b = NULL;
    worker->orders->patrol_target = NULL;
    worker->orders->holding_position = false;
    worker->goalentity = mine;
    worker->orders->resource_goal = mine;
    move_reset_progress(worker);
    unit_setmove(worker, &acolyte_harvest_move_walk);
    return true;
}

/* The stock autoharvestgold order used by Undead campaign setup has no target.
 * Resolve it to the nearest live Haunted Mine owned by this Acolyte. */
bool S_AcolyteHarvestAutoStart(edict_t *worker) {
    edict_t *best = NULL;
    float best_dist = FLT_MAX;

    if (!worker || (worker->aiflags & AI_IMMOBILE) ||
        !goldmine_actor_ability_alias(worker, MAKEFOURCC('A','a','h','a'))) return false;
    FILTER_EDICTS(mine, haunted_mine_valid_for(worker, mine)) {
        float const distance = Vector2_distance(&worker->s.origin2, &mine->s.origin2);
        if (distance < best_dist && S_HarvestAutoFinds(worker, mine)) {
            best = mine;
            best_dist = distance;
        }
    }
    return best && S_AcolyteHarvestOrder(worker, best);
}

/* A Haunted Mine whose gold is gone when a load is due. 1.29.2 sends its Acolytes away and takes 50 life from it, then
 * and every DataB after, so that a whole one dies 18 s later (mine-last-life.j). It died at once here. One that nobody
 * works stands on without gold. */
static void haunted_mine_crumble(edict_t *mine, mineOverlay_t *ovl, float interval_ms) {
    if (ovl->spent && G_Time() < ovl->income_time + (uint32_t)interval_ms) return;
    if (!ovl->spent) haunted_mine_release_workers(mine), haunted_mine_dome(mine, false);
    ovl->spent = true, ovl->income_time = G_Time();
    if (mine->health.value > HAUNTED_MINE_LOSS) G_SetHealth(mine, mine->health.value - HAUNTED_MINE_LOSS);
    else unit_die(mine, NULL);
}

void blight_mine_think(edict_t *mine) {
    mineOverlay_t *ovl = G_GetMineOverlay(mine);
    uint32_t alias, maximum, active, interval_ms, now;
    int32_t gold_per_interval, gold;
    player_t *player;
    float base_ms;
    bool const dying = G_UnitHasAuthoredDeath(mine);

    monster_think(mine);
    if (!mine->inuse) return;
    /* A dead mine keeps its circles until UnitData.death has passed (3 s for ugol) and its ruin begins, in 1.29.2 for
     * a mine on a Gold Mine and for one on open ground alike (input-mine-circles.j, stage s8). */
    if (dying && !G_UnitHasAuthoredDeath(mine)) haunted_mine_remove_effects(mine);
    if (M_IsDead(mine)) return;
    /* Warsmash creates the Abgm ring render components in onAdd(), so they are
     * visible during construction as well as after completion. Lazy ensure on
     * the authoritative mine thinker gives preplaced, constructed, and loaded
     * mines the same presentation without a second unit-lifecycle hook. */
    haunted_mine_ensure_effects(mine);
    active = haunted_active_miners(mine);
    haunted_mine_dome(mine, active > 0);
    if (G_GetConstruction(mine) || !(alias = haunted_mine_alias(mine))) return;
    base_ms = MAX(0.0f, G_AbilityLevel(alias, 1)->data[1].number) * 1000.0f;
    if (ovl && ovl->spent && !mine->resources) {
        haunted_mine_crumble(mine, ovl, base_ms);
        return;
    }
    player = G_GetPlayerByNumber(mine->s.player);
    maximum = haunted_mine_max_miners(mine);
    if (!player || !maximum || !active) return;

    /* Retail 1.29.2 Haunted Gold Mine scales linearly with active Acolytes
     * (2/4/6/8/10 g/s for 1-5 Acolytes): interval = DataB * (max / active).
     * Previously integer division (maximum / active) made 3 and 4 Acolytes mine
     * at the full 5-Acolyte rate. */
    active = MIN(active, maximum);
    interval_ms = MAX(1u, (uint32_t)lroundf(base_ms * ((float)maximum / (float)active)));
    now = G_Time();
    if (now < ovl->income_time + interval_ms) return;

    gold_per_interval = (int32_t)MAX(0.0f, G_AbilityLevel(alias, 1)->data[0].number);
    gold = MIN((int32_t)mine->resources, gold_per_interval);
    ovl->income_time = now, ovl->spent = false;
    if (gold > 0) {
        uint32_t const previous = mine->resources;
        mine->resources -= (uint32_t)gold;
        G_PlayMineHarvestWarningForRace(mine->s.player, STR_UNDEAD, previous, mine->resources);
        G_CreditResourceIncome(player, mine, PLAYERSTATE_RESOURCE_GOLD, gold);
    }
    if (!mine->resources && mine->inuse && !M_IsDead(mine)) haunted_mine_crumble(mine, ovl, base_ms);
}

/* Fix (#3087): the circles went only with a mine bound to a Gold Mine, so those of a mine a script made on open ground
 * stayed in the world after RemoveUnit and after its death. The ability now owns them: 1.29.2 takes them with the unit
 * and with the ability, and gives them to a Farm that UnitAddAbility gives Abgm. */
BZ_ABILITY_PROC(CAbilityBlightedGoldMine) {
    switch (msg) {
    case A_ENABLE:
        if (ent->think == monster_think) ent->think = blight_mine_think;
        return true;
    case A_DISABLE:
        if (ent->think == blight_mine_think) ent->think = monster_think;
        haunted_mine_remove_effects(ent);
        return true;
    case A_UNIT_REMOVE:
        haunted_mine_remove_effects(ent);
        return true;
    default: return CAbilityPassive(ent, msg, call);
    }
}

/* ---- Entangle Gold Mine / Entangled Mine -------------------------------- */

/* Warsmash keeps Aent CasterArt on the Tree of Life, hides the command icon,
 * and marks the ability permanent while its entangled overlay exists. Keep
 * that relationship on the overlay itself so custom Aent abilities without
 * CasterArt still get the same gameplay/UI lifecycle and save/load behavior. */
static edict_t *entangle_overlay_caster(edict_t *overlay) {
    mineOverlay_t *ovl = G_GetMineOverlay(overlay);
    edict_t *caster;
    if (!overlay || !ovl || !(caster = ovl->caster)) return NULL;
    if (!caster->inuse || caster->spawn_time != ovl->caster_spawn_time) {
        ovl->caster = NULL;
        ovl->caster_spawn_time = 0;
        ovl->entangle_ability = 0;
        return NULL;
    }
    return caster;
}

static bool entangle_overlay_has_caster(edict_t const *overlay, edict_t const *caster,
                                        uint32_t alias, edict_t const *except) {
    mineOverlay_t const *ovl = G_GetMineOverlay(overlay);
    return overlay && overlay != except && overlay->inuse && ovl && !M_IsDead(overlay) &&
           ovl->caster == caster &&
           ovl->caster_spawn_time == caster->spawn_time &&
           ovl->entangle_ability == alias;
}

/* A Tree can maintain one mine link. Overlay ownership is generation-guarded
 * and already persisted, so it is the authoritative relationship until Root
 * gains its full rooted/uprroot lifecycle state. */
static edict_t *entangle_tree_overlay(edict_t const *caster) {
    if (!caster || !caster->inuse) return NULL;
    FOR_LOOP(i, globals.num_edicts) {
        edict_t *overlay = globals.edicts + i;
        mineOverlay_t *ovl = G_GetMineOverlay(overlay);
        if (ovl && entangle_overlay_has_caster(overlay, caster,
                                        ovl->entangle_ability, NULL))
            return overlay;
    }
    return NULL;
}

static bool entangle_existing_permanent_state(edict_t const *caster, uint32_t alias,
                                              bool *permanent_before) {
    if (!caster || !alias || !permanent_before) return false;
    FOR_LOOP(i, globals.num_edicts) {
        edict_t const *overlay = globals.edicts + i;
        if (!entangle_overlay_has_caster(overlay, caster, alias, NULL)) continue;
        *permanent_before = G_GetMineOverlay(overlay)->entangle_permanent_before;
        return true;
    }
    return false;
}

static void entangle_remove_caster_effects(edict_t *overlay) {
    mineOverlay_t *ovl = G_GetMineOverlay(overlay);
    uint32_t const base = MAKEFOURCC('A','e','n','t');
    uint32_t const alias = overlay && ovl ? ovl->entangle_ability : 0;
    edict_t *caster = entangle_overlay_caster(overlay);

    if (!overlay || !ovl) return;
    if (caster && alias) {
        bool other_overlay_active = false;
        FOR_LOOP(i, globals.num_edicts) {
            if (entangle_overlay_has_caster(globals.edicts + i, caster, alias, overlay)) {
                other_overlay_active = true;
                break;
            }
        }
        if (!other_overlay_active)
            G_ActorSetSkillPermanent(caster, alias, ovl->entangle_permanent_before);
        gameClient_t *client = G_GetPlayerClientByNumber(caster->s.player);
        if (client) G_InvalidateCommands(client);
    }
    FOR_LOOP(i, globals.num_edicts) {
        edict_t *effect = globals.edicts + i;
        if (!effect->inuse || effect->owner != overlay || !effect->summon_ability ||
            (effect->summon_ability != base && G_AbilityCode(effect->summon_ability) != base) ||
            !(effect->s.flags & EF_NOT_SELECTABLE)) continue;
        effect->owner = NULL;
        effect->summon_ability = 0;
        G_DestroyEffect(effect);
    }
    ovl->caster = NULL;
    ovl->caster_spawn_time = 0;
    ovl->entangle_tree = NULL;
    ovl->entangle_tree_spawn_time = 0;
    ovl->entangle_ability = 0;
    ovl->entangle_permanent_before = false;
}

bool S_EntangleCommandHidden(edict_t const *caster, uint32_t ability_code) {
    uint32_t const base = MAKEFOURCC('A','e','n','t');

    if (!caster || !caster->inuse) return false;
    FOR_LOOP(i, globals.num_edicts) {
        edict_t const *overlay = globals.edicts + i;
        mineOverlay_t *ovl = G_GetMineOverlay(overlay);
        uint32_t alias;
        if (!overlay->inuse || !ovl || M_IsDead(overlay) || ovl->caster != caster ||
            ovl->caster_spawn_time != caster->spawn_time ||
            !(alias = ovl->entangle_ability)) continue;
        if (alias != ability_code && G_AbilityCode(alias) != base) continue;
        if (ovl->parent && ovl->parent->inuse &&
            ovl->parent->spawn_time == ovl->parent_spawn_time)
            return true;
    }
    return false;
}

static bool entangle_target_valid(edict_t *target) {
    return target && target->inuse && !M_IsDead(target) && S_GoldMineIsMine(target) &&
        !goldmine_is_overlay_type(target) && !(target->s.renderfx & RF_HIDDEN) &&
        !mineoverlay_parent_in_use(target, NULL);
}

static bool entangle_target_in_range(edict_t *caster, edict_t *target, float range) {
    float footprint;

    if (!caster || !target) return false;
    range = MAX(0.0f, range);
    if (G_UnitIsStructure(target) && target->pathtex) {
        footprint = CM_DistanceToPathingFootprint(target, &caster->s.origin2);
        if (footprint < FLT_MAX) return footprint <= MAX(0.0f, caster->collision) + range;
    }
    return Vector2_distance(&caster->s.origin2, &target->s.origin2) <=
        range + MAX(0.0f, caster->collision) + MAX(0.0f, target->collision);
}

static void entangle_error(edict_t *clent, cstring_t key, cstring_t fallback) {
    if (clent) G_ShowCommandErrorKey(clent, key, fallback);
}

static uint32_t entangle_overlay_type(AbilityData_t const *data, bool expansion) {
    if (!data) return 0;
    if (data->level[0].unitID) return data->level[0].unitID;
#if BZ_COMPAT_WORKAROUNDS
    return expansion ? 0 : MAKEFOURCC('e','g','o','l');
#else
    (void)expansion;
    return 0;
#endif
}

#ifdef BZ_TESTS
uint32_t G_TestEntangleOverlayType(AbilityData_t const *data, bool expansion) {
    return entangle_overlay_type(data, expansion);
}
#endif

static bool entangle_goldmine_start(edict_t *caster, edict_t *target, bool instant, edict_t *clent) {
    edict_t *entangled;
    uint32_t alias, resulting_type;
    bool bound, started;

    if (!entangle_target_valid(target)) {
        entangle_error(clent, "Targetgoldmine", "Must target a Gold Mine.");
        return false;
    }
    if (!caster || !caster->inuse || M_IsDead(caster)) return false;
    if (!S_AncientIsRooted(caster)) {
        entangle_error(clent, "Mustroottoentangle", "Must be rooted to entangle a Gold Mine.");
        return false;
    }
    if (!(alias = goldmine_actor_ability_alias(caster, MAKEFOURCC('A','e','n','t')))) return false;
    {
        AbilityData_t const *data = G_AbilityData(alias);
        if (data->id != alias) {
            fprintf(stderr, "WC3 Entangle: AbilityData %08x missing UnitID\n", alias);
            entangle_error(clent, "EntangleUnavailable", "Entangle is unavailable because its unit data is missing.");
            return false;
        }
        resulting_type = entangle_overlay_type(data, atoi(gi.CvarString("fs_expansion", "0")) != 0);
        if (!resulting_type) {
            fprintf(stderr, "WC3 Entangle: AbilityData %08x missing UnitID\n", alias);
            entangle_error(clent, "EntangleUnavailable", "Entangle is unavailable because its unit data is missing.");
            return false;
        }
    }
    if (entangle_tree_overlay(caster)) {
        entangle_error(clent, "AlreadyEntangled", "This Tree already entangles a Gold Mine.");
        return false;
    }
    if (!entangle_target_in_range(caster, target, G_AbilityLevel(alias, 1)->range)) {
        entangle_error(clent, "Mustbeclosertomine", "Must be closer to the Gold Mine.");
        return false;
    }
    /* entangleinstant (the melee start) has no construction, so its mine is finished at once: spawning it with Birth
     * played egol's 60 s Birth, the plain Gold Mine growing its roots, and the start's mine looked unentangled. */
    entangled = (instant ? SP_SpawnAtLocationNoBirth : SP_SpawnAtLocation)(resulting_type, caster->s.player, &target->s.origin2);
    if (!entangled) return false;
    bound = S_MineOverlayBind(entangled, target);
    started = bound && (instant || G_StartNightElfOverlayConstruction(caster, entangled));
    if (!started) {
        S_MineOverlayRelease(entangled);
        G_FreeEdict(entangled);
        return false;
    }
    mineOverlay_t *ovl = G_GetMineOverlay(entangled); /* Binding attached the overlay record. */
    G_SetUnitFoodUsed(entangled, entangled->data.UnitBalance ? entangled->data.UnitBalance->foodUsed : 0);
    if (!instant) entangled->build = entangled;
    {
        bool permanent_before;
        if (!entangle_existing_permanent_state(caster, alias, &permanent_before))
            permanent_before = G_ActorSkillPermanent(caster, alias);
        ovl->entangle_permanent_before = permanent_before;
    }
    ovl->caster = caster;
    ovl->caster_spawn_time = caster->spawn_time;
    ovl->entangle_tree = caster;
    ovl->entangle_tree_spawn_time = caster->spawn_time;
    ovl->entangle_ability = alias;
    G_ActorSetSkillPermanent(caster, alias, true);
    {
        gameClient_t *client = G_GetPlayerClientByNumber(caster->s.player);
        if (client) G_InvalidateCommands(client);
    }
    CM_BakeStaticObstacles();
    G_UnitEnteredWorld(entangled);
    if (!instant) G_PublishEvent(entangled, EVENT_PLAYER_UNIT_CONSTRUCT_START);
    {
        edict_t *effect = G_SpawnOwnedAbilityEffectTarget(entangled, alias, WC3_EFFECT_CASTER, 0, caster, NULL);
        if (effect) {
            effect->summon_ability = alias;
        }
    }
    return true;
}

static bool entangle_goldmine_selecttarget(edict_t *clent, edict_t *target) {
    edict_t *caster;

    if (!clent || !clent->client || !(caster = G_GetMainSelectedUnit(clent->client))) return false;
    return entangle_goldmine_start(caster, target, false, clent);
}

static void entangle_goldmine_command(edict_t *clent) {
    UI_AddCancelButton(clent);
    clent->client->menu.on_entity_selected = entangle_goldmine_selecttarget;
}

/* A computer's Tree of Life entangles its town's Gold Mine (G_BotHarvest): elf.ai expands with SetExpansion(peon,
 * TREE_LIFE) and gathers there with HarvestGold, and asks for no Entangled Gold Mine. The checks are the player's
 * order's (rooted, in range, one mine per tree); false and silent for a hall without Entangle. */
bool S_EntangleGoldMine(edict_t *caster, edict_t *mine) { return entangle_goldmine_start(caster, mine, false, NULL); }

bool S_AutoEntangleNearby(edict_t *caster, bool instant) {
    edict_t *best = NULL;
    uint32_t alias;
    float best_distance = FLT_MAX;

    if (!caster || !caster->inuse || M_IsDead(caster) || !S_AncientIsRooted(caster) ||
        entangle_tree_overlay(caster) ||
        !(alias = goldmine_actor_ability_alias(caster, MAKEFOURCC('A','e','n','t')))) return false;

    FILTER_EDICTS(target, entangle_target_valid(target)) {
        float distance;
        if (!entangle_target_in_range(caster, target, G_AbilityLevel(alias, 1)->range)) continue;
        distance = Vector2_distance(&caster->s.origin2, &target->s.origin2);
        if (!best || distance < best_distance) {
            best = target;
            best_distance = distance;
        }
    }
    return best && entangle_goldmine_start(caster, best, instant, NULL);
}

BZ_ABILITY_PROC(CAbilityEntangle) {
    if (msg == A_ISSUED_TARGET_ORDER && call && call->order) {
        cstring_t order = call->order;
        bool instant;
        if (strcmp(order, "entangle") && strcmp(order, "entangleinstant") &&
            strcmp(order, "autoentangle") && strcmp(order, "autoentangleinstant"))
            return ABILITY_ORDER_UNHANDLED;
        instant = !strcmp(order, "entangleinstant") || !strcmp(order, "autoentangleinstant");
        return entangle_goldmine_start(ent, call->entity, instant, NULL) ?
            ABILITY_ORDER_ACCEPTED : ABILITY_ORDER_REJECTED;
    }
    switch (msg) {
    case A_COMMAND: entangle_goldmine_command(call && call->entity ? call->entity : ent); return true;
    /* The mine must retire at Tree death, before the corpse's later removal. */
    case A_DEATH:
    case A_UNIT_REMOVE: S_ReleaseEntangledMineForTree(ent); return true;
    default: return CAbilityPower(ent, msg, call);
    }
}

static uint32_t entangled_interval(uint32_t alias) {
    float const seconds = G_AbilityLevel(alias, 1)->data[1].number;
    return MAX(1u, (uint32_t)(MAX(0.0f, seconds) * 1000.0f));
}

/* #1680: the first Wisp waits a full rotation from boarding. Inheriting the
 * empty mine's next tick paid up to one interval early (wisp-first-gold.j). In a mine without gold the clock never
 * starts: 1.29.2 lets the Wisp in and the mine stands, also with gold from a script later (mine-wisp-empty.j). */
void S_EntangledMineStartIncome(edict_t *mine) {
    mineOverlay_t *ovl = G_AddMineOverlay(mine); /* a mine a script made on open ground has no record yet */
    uint32_t const alias = goldmine_actor_ability_alias(mine, MAKEFOURCC('A','e','g','m'));
    ovl->active_interval_index = 0;
    ovl->income_time = mine->resources ? G_Time() + entangled_interval(alias) : UINT32_MAX;
}

static void entangled_mine_update(edict_t *mine) {
    cargo_t *hold = G_GetCargo(mine);
    mineOverlay_t *ovl = G_GetMineOverlay(mine);
    uint32_t alias, capacity, now, index;
    int32_t gold_per_interval, gold;
    player_t *player;

    if (!mine || !mine->inuse || !ovl || M_IsDead(mine) || G_GetConstruction(mine) ||
        !(alias = goldmine_actor_ability_alias(mine, MAKEFOURCC('A','e','g','m')))) return;
    player = G_GetPlayerByNumber(mine->s.player);
    capacity = S_CargoCapacity(mine);
    if (!player || !capacity) return;

    now = G_Time();
    if (now < ovl->income_time) return;
    ovl->income_time = now + entangled_interval(alias);
    if (!hold || !hold->count) return;
    index = (ovl->active_interval_index + 1) % capacity;
    ovl->active_interval_index = index;
    if (index >= hold->count) return;

    gold_per_interval = (int32_t)MAX(0.0f, G_AbilityLevel(alias, 1)->data[0].number);
    gold = MIN((int32_t)mine->resources, gold_per_interval);
    if (gold > 0) {
        uint32_t const previous = mine->resources;
        mine->resources -= (uint32_t)gold;
        G_PlayMineHarvestWarningForRace(mine->s.player, STR_NIGHTELF, previous, mine->resources);
        G_CreditResourceIncome(player, mine, PLAYERSTATE_RESOURCE_GOLD, gold);
    }
    /* Emptied, this one dies with its last load, unlike a Haunted Mine (mine-runs-out.j). */
    if (!mine->resources && mine->inuse && !M_IsDead(mine)) unit_die(mine, NULL);
}

/* The ordinary unit ability scheduler owns mining, independent of its current order. */
BZ_ABILITY_PROC(CAbilityEntangledGoldMine) {
    if (msg != A_UPDATE) return false;
    entangled_mine_update(ent);
    return true;
}
