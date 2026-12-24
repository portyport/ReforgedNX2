#include <float.h>
#include "g_local.h"
#include "ai/bot_captain.h"
#include "units/acquisition.h"
#include "units/creep_camp.h"
#include "units/script_clip.h"
#include "skills/s_skills.h"
#include "games/warcraft-3/common/w3_pathing.h"


void unit_setanimation(edict_t *self, cstring_t anim) {
    /* Walk is requested every movement tick. Keep the selected numbered walk
     * sequence until a move transition selects a fresh animation. */
    if (self && anim && !strcmp(anim, "walk") && G_AnimationHasPrimary(self->animation, "walk")) return;
    G_SetUnitAnimation(self, anim);
}

static bool unit_is_active_repair_move(edict_t *self) {
    char rawcode[5];
    ability_t const *handler;

    buildwork_t const *work = G_GetBuildwork(self);
    if (!self || !self->currentmove || !work || !work->ability) return false;
    memcpy(rawcode, &work->ability, 4);
    rawcode[4] = '\0';
    handler = FindAbilityForCommand(rawcode);
    return handler && self->currentmove->proc == handler->proc;
}

void unit_setmove(edict_t *self, umove_t *move) {
    G_InitUnitOrders(self);
    G_InitUnitState(self);
    bool was_idle = G_UnitIsIdleWorker(self);
    bool const was_standing = self->currentmove && self->currentmove->think == ai_stand;
    bool const keeps_clip = G_KeepsScriptClip(self, move);

    if (self->currentmove != move) move_cancel_displacement(self);
    G_SetUnitFlag(self, UNIT_FLAG_ANIMATION_OVERRIDE, false);

    /* buildwork.ability is staged before Repair switches from the worker's
     * existing stand/move behavior. Only an OLD Repair move means this
     * transition is actually leaving Repair; otherwise cancelling here erases
     * the new target before the Repair walk can begin. */
    if (self->currentmove && self->currentmove->proc != move->proc &&
        unit_is_active_repair_move(self)) {
        S_CancelRepair(self);
    }
    if (self->currentmove && self->currentmove->proc == CAbilityMilitia &&
        move->proc != CAbilityMilitia) {
        S_CancelMilitiaPairing(self);
    }
    /* Acolyte mine slots belong to the harvesting order and must be released
     * when any other movement ability replaces it. */
    if (self->currentmove && self->currentmove->proc == CAbilityAcolyteHarvest &&
        move->proc != CAbilityAcolyteHarvest) {
        S_AcolyteHarvestRelease(self);
    }
    /* A point-drop keeps the exact carried item separately from its waypoint.
     * Replacing that behavior must abandon the pending drop just like replacing
     * any other unit order; otherwise a stale item pointer would survive while
     * an unrelated move/attack is active. */
    if (self->orders->item_drop && self->currentmove && self->currentmove != move) {
        self->orders->item_drop = NULL;
    }
    /* A replaced pre-spawn Build order used to leave build_project set after
     * Stop/Move, so later code could mistake an idle worker for an active build. */
    if (self->currentmove && self->currentmove->proc == CAbilityBuild &&
        move->proc != CAbilityBuild) {
#ifdef WC3_DEBUG_BUILD
        fprintf(stderr, "WC3_BUILD order-replaced worker=%ld old=%s new=%s project=%.4s goal=%ld preview=%ld origin=(%.1f,%.1f)\n",
                (long)(self - g_edicts),
                self->currentmove->animation ? self->currentmove->animation : "<none>",
                move->animation ? move->animation : "<none>",
                self->orders->build_project ? (cstring_t)&self->orders->build_project : "----",
                self->goalentity ? (long)(self->goalentity - g_edicts) : -1L,
                self->orders->build_preview ? (long)(self->orders->build_preview - g_edicts) : -1L,
                self->s.origin2.x, self->s.origin2.y);
#endif
        G_ClearBuildPreview(self);
        self->orders->build_project = 0;
    }
    if (self->currentmove != move)
        S_UnitAbilityMoveLeave(self, move->proc);
    if (move->travel) G_BeginMovement(self);
    else G_FreeMovement(self);
    self->currentmove = move;
    if (!keeps_clip) {
        self->queued_animation = "";
        G_SetUnitAnimation(self, move->animation);
    }
    if (self->animation) {
        // skip
    } else if (strstr(move->animation, "run")) {
        G_SetUnitAnimation(self, "walk");
    } else if (strstr(move->animation, "stand ")) {
        G_SetUnitAnimation(self, "stand");
    } else if (strstr(move->animation, "attack ")) {
        G_SetUnitAnimation(self, "attack");
    }
    if (was_idle != G_UnitIsIdleWorker(self)) {
        G_InvalidateUnitShortcutsForUnit(self);
    }
    /* Stop's engaged glow is derived from the idle stand move; moves and
     * auto-acquired combat change it without any command-card click. */
    if (was_standing != (move->think == ai_stand)) G_InvalidateUnitCommands(self);
}

/* A wait in seconds one tick on: 0 once it runs out within the tick. Fix (#923): compared in whole milliseconds. The
 * float countdown drifted, so a 0.3 s damage point still had 0.0000000075 s left after its third tick and landed on
 * the fourth, and a 0.6 s recovery took seven ticks: a missile weapon of 1.0 s cooldown shot every 1.1 s. */
float unit_waittick(float wait) {
    return lroundf(wait * 1000.0f) > FRAMETIME ? wait - FRAMETIME / 1000.0f : 0.0f;
}

void unit_runwait(edict_t *self, void (*callback)(edict_t * )) {
    if (self->wait <= 0)
        return;
    if ((self->wait = unit_waittick(self->wait)) <= 0)
        callback(self);
}

void ai_idle(edict_t *self) {
}

void order_attack(edict_t *self, edict_t *target);

#define MAX_SIGHT_ENTITIES 256
#define AI_DEFENSE_FORT 3u // UnitBalance.defType index for Fortified
#define CREEP_STRUCTURE_RANGE 1472.0f // world units, centre to centre; 1.29.2's Neutral Hostile Footman made after
                                      // main() walked at a Town Hall or Farm from 1470, never from 1475, by day and
                                      // at night (#1181); creep_structure_walk's reach

static edict_t *ai_current_entity = NULL;
static edict_t *sight_entities[MAX_SIGHT_ENTITIES];

static bool filter_sight(edict_t const *ent) {
    if (!(ent->svflags & SVF_MONSTER) || !ai_current_entity ||
        ai_current_entity->s.player >= MAX_PLAYERS || ent->s.player >= MAX_PLAYERS ||
        ent->s.player == ai_current_entity->s.player)
        return false;
    /* Friend/enemy is the acquiring player's directional PASSIVE alliance.
     * Shared vision/control/XP alone must never suppress hostile acquisition. */
    if (G_PlayerTreatsPlayerAsAlly(ai_current_entity->s.player, ent->s.player))
        return false;
    if (ent->svflags & SVF_DEADMONSTER)
        return false;
    if (S_UnitIsHiddenFromPlayer(ent, ai_current_entity->s.player))
        return false;
    /* Warsmash excludes invulnerable units from automatic attack acquisition;
     * explicit orders still perform their own target validation. */
    if (G_UnitHasFlag(ent, UNIT_FLAG_INVULNERABLE) || unit_hasstatusstate(ent, WC3_STATUS_STATE_INVULNERABLE))
        return false;
    if (S_UnitAbilityEvent((edict_t *)ent, A_NO_ACQUIRE))
        return false;
    /* Retail creep idle-acquisition exceptions apply only to autonomous
     * Neutral Hostile guarding. Retaliation and explicit scripted orders use
     * the ordinary attack-target checks instead. A grounded (Ensnared) flyer
     * is no longer a flyover. */
    if (ai_current_entity->orders && ai_current_entity->orders->creep_guard_enabled &&
        ai_current_entity->s.player == PLAYER_NEUTRAL_AGGRESSIVE && (ent->aiflags & AI_FLYING))
        return false;
    /* Attack-capable units filter acquisition through the Attack ability's
     * authored target mask.  Structures are ordinary unit targets here; the
     * attack data decides whether they are legal instead of AI excluding every
     * building globally. */
    if (unit_has_attack(ai_current_entity)) {
        if (!S_AttackCanAutoAcquire(ai_current_entity, ent))
            return false;
    } else if (ent->runtime.flags & UNIT_BALANCE_BUILDING) {
        /* Preserve the old non-combat sight behavior: callers without an
         * ordinary weapon do not gain building candidates merely because
         * armed units may now attack structures. */
        return false;
    }
    return true;
}

/* Does this unit have an attack to acquire targets with? */
bool unit_has_attack(edict_t const *self) {
    return S_CargoAttacksEnabled(self) &&
           ((S_UnitAttackSlotEnabled(self, 0) && self->unit_state->attack1.cooldown > 0.0f && (self->unit_state->attack1.damageBase > 0 || self->unit_state->attack1.numberOfDice > 0)) ||
            (S_UnitAttackSlotEnabled(self, 1) && self->unit_state->attack2.cooldown > 0.0f && (self->unit_state->attack2.damageBase > 0 || self->unit_state->attack2.numberOfDice > 0)));
}

/* A unit's acquisition frame. 1.29.2 scanned each unit every 0.50 s at a phase that unit kept: three units scanning
 * the same new Peasants every 1.537 s acquired 0 to 0.50 s after each, each always on its own phase (0.06, 0.21 and
 * 0.34 s into the cycle), and a creep made 0.50 to 0.95 s before the Peasant first scanned anywhere in that half
 * second, not following the offset (#1201). So a Peasant walking out of a camp's range from its edge escaped about
 * one time in four. The phase was a fixed stagger by entity index, every 300 ms: such a Peasant never escaped. Now
 * it is drawn per unit from its entity number and spawn time: the same game plays the same, a LAN guest's and a
 * replay's too, as two 1.29.2 runs of one map gave one trace, and no game random number is spent. */
uint32_t G_AcquirePhase(edict_t const *self) {
    uint32_t phase = (uint32_t)(self - g_edicts) * 0x9e3779b9u ^ self->spawn_time * 0x85ebca6bu;
    /* lowbias32's integer mix: neighbouring entity numbers and spawn times land on unrelated phases */
    phase ^= phase >> 16, phase *= 0x7feb352du, phase ^= phase >> 15, phase *= 0x846ca68bu, phase ^= phase >> 16;
    return phase % (AI_ACQUIRE_INTERVAL / FRAMETIME) * FRAMETIME;
}

/* Whether this frame is the unit's scan; a channeling unit never scans. */
bool G_ShouldAcquireThisFrame(edict_t const *self) {
    return !S_SpellIsChanneling((edict_t *)self) &&
           (level.time + G_AcquirePhase(self)) % AI_ACQUIRE_INTERVAL < (uint32_t)FRAMETIME;
}

/* Armed custom units with an empty acquire cell use their full day sight in 1.29.2. A tower
 * with a longer authored range can use allied sight, so do not cap that range at its own sight. */
float G_DefaultAcquisitionRange(edict_t const *self) {
    UnitWeapons_t const *w = self ? self->data.UnitWeapons : NULL;
    if (!w) return 0;
    if (w->acquisitionRange <= 0 && w->attacksEnabled && self->data.UnitBalance)
        return self->data.UnitBalance->sightRadius;
    return w->acquisitionRange;
}

/* Return the spawn-cached range; repeated SLK walks dominated large acquisition scans. */
float G_AcquisitionRange(edict_t const *self) {
    return self->runtime.acquisition_range;
}

static bool ai_has_siege_attack(edict_t const *self) {
    return self && ((S_UnitAttackSlotEnabled(self, 0) && self->unit_state->attack1.type == ATK_SIEGE) ||
                    (S_UnitAttackSlotEnabled(self, 1) && self->unit_state->attack2.type == ATK_SIEGE));
}

/* Melee AI policy setters affect automatic target acquisition, not explicit player/script
 * attack orders. Target Heroes gives legal Heroes priority over ordinary targets. Smart
 * Artillery gives siege-capable AI units structures priority; distance still chooses within
 * a category. */
/* Retail reports a distinct injured-unit/Hero preference for level 7+
 * creeps. Exact weights are undocumented; rank these two documented traits
 * ahead of distance, without affecting lower-level creeps or bot policy. */
static uint32_t ai_creep_target_priority(edict_t const *self, edict_t const *target) {
    bool injured, hero;
    if (!self || !target || (!self->orders || !self->orders->creep_guard_enabled) ||
        self->s.player != PLAYER_NEUTRAL_AGGRESSIVE || !self->data.UnitBalance ||
        self->data.UnitBalance->level < 7) return 2;
    injured = target->health.max_value > 0 && target->health.value < target->health.max_value;
    hero = G_UnitIsHero(target);
    return injured && hero ? 0 : (injured || hero ? 1 : 2);
}

static uint32_t ai_bot_target_priority(edict_t const *self, edict_t const *target) {
    bot_t const *bot;
    if (!self || !target || self->s.player >= MAX_PLAYERS) return 0;
    bot = &level.bots[self->s.player];
    if (!bot->vm) return 0;
    if ((bot->flags & BOT_SMART_ARTILLERY) && ai_has_siege_attack(self))
        return G_UnitIsBuilding(target->class_id) ? 0 : 1;
    if (bot->flags & BOT_TARGET_HEROES)
        return G_UnitIsHero(target) ? 0 : 1;
    return 0;
}

/* acquire-fortified.j (#1834): a disarmed Siege Engine loses to a farther disarmed Footman, but wins with
 * large armor. An armed tower beats a disarmed or paused Footman, yet loses to an active one. */
static uint32_t ai_acquire_priority(edict_t const *self, edict_t const *target) {
    bool const fortified = G_UnitIsStructure(target) ||
        (target->unit_state && target->unit_state->defense_type == AI_DEFENSE_FORT);
    if (!unit_has_attack(target) || G_UnitHasFlag(target, UNIT_FLAG_PAUSED))
        return fortified ? 2 : 1;
    return fortified || !S_AttackCanTarget(target, self) ? 1 : 0;
}

#define AI_RETARGET_MARGIN 100.0f // world units; BZ_COMPAT_GUESS: how much closer a new target must be than the chase's

/* The nearest enemy, or with skip the nearest that skip leaves: it is asked only of a candidate that would beat the
 * best so far, so an expensive test (G_FindOpenEnemy's) runs a few times, not once per enemy in range. */
static edict_t *ai_find_enemy(edict_t *self, float radius, float limit, bool (*skip)(edict_t *, edict_t *)) {
    /* A standing unit in 1.29.2 acquires on contact between the two collision edges (#1114).
     * BoxEdicts already includes the target's bounds. The old centre test missed passing workers. Fix: only a camp's
     * creep took the edges; a player's standing Footman measured centres, 491 at most where 1.29.2's took Peasants
     * walking in up to 536 away (acquire-walk-in-player.j), so a crowd's back rank stood out of the fight
     * (crowd-melee.md). */
    bool const guard = self->currentmove && self->currentmove->think == ai_stand && radius > 0;
    /* Attack-move used distance alone. Its first picks match all 25 standing pairs in acquire-fortified.j.
     * Keep the standing collision reach separate and leave an ongoing chase to its own retarget rules. */
    bool const acquiring = guard || S_AttackMoveWalking(self);
    /* A camp alert can send a guard past a building it can already attack (#1916). The chase used
     * the smaller of two centre distances and missed the Barracks even with its edge in scan range.
     * Keep the required improvement over the old target separate from the acquisition radius. */
    bool const buildings = limit < FLT_MAX && radius > 0;
    float const reach = guard || buildings ? radius + self->collision : radius;
    ai_current_entity = self;
    box2_t const sightbox = {
        { self->s.origin2.x - reach, self->s.origin2.y - reach },
        { self->s.origin2.x + reach, self->s.origin2.y + reach },
    };
    uint32_t numents = gi.BoxEdicts(&sightbox, sight_entities, MAX_SIGHT_ENTITIES, filter_sight);
    edict_t *best = NULL;
    float best_dist = FLT_MAX;
    uint32_t best_priority = UINT32_MAX;
    FOR_LOOP(i, numents) {
        edict_t *ent = sight_entities[i];
        /* Retry a failed automatic chase later; explicit target Attack never
         * consults this acquisition path and remains allowed immediately. */
        if (self->orders && self->orders->failed_chase_target == ent &&
            self->orders->failed_chase_target_spawn == ent->spawn_time &&
            (int32_t)(self->orders->failed_chase_retry_at - level.time) > 0)
            continue;
        float const d = Vector2_distance(&ent->s.origin2, &self->s.origin2);
        bool const edges = guard || (buildings && G_UnitIsStructure(ent));
        if (edges ? d > reach + ent->collision : d >= radius) continue;
        if (buildings && d >= (edges ? limit : limit - AI_RETARGET_MARGIN)) continue;
        /* A long-range tower can use its player's shared sight, but checking invisibility alone let it fire
         * into fog. Neutral owners have no sight grid (G_FowTerrainViewers). */
        if (self->s.player < PLAYER_NEUTRAL_AGGRESSIVE && !G_FowPlayerCanHoverEntity(self->s.player, ent)) continue;
        uint32_t priority = self->orders && self->orders->creep_guard_enabled &&
            self->s.player == PLAYER_NEUTRAL_AGGRESSIVE ?
            ai_creep_target_priority(self, ent) : ai_bot_target_priority(self, ent);
        if (acquiring) priority = priority * 3 + ai_acquire_priority(self, ent);
        if ((priority < best_priority || (priority == best_priority && d < best_dist)) && !(skip && skip(self, ent))) {
            best_priority = priority;
            best_dist = d;
            best = ent;
        }
    }
    return best;
}

/* Fix (#2990): nobody for a unit that acquires no enemy itself. A Blademaster attack-moving under Wind Walk turned on the
 * enemies on his way and broke it; 1.29.2's walked past a Footman to the order's end (wind-walk-fade.j). */
edict_t *G_FindNearestEnemy(edict_t *self, float radius) {
    return S_UnitAbilityEvent(self, A_NO_SELF_ACQUIRE) ? NULL : ai_find_enemy(self, radius, FLT_MAX, NULL);
}

/* Not the chase's own target, and not one whose way is shut by standing bodies. */
static bool ai_enemy_shut(edict_t *self, edict_t *ent) { return ent == self->goalentity || M_ChaseCrowded(self, ent); }

/* The nearest enemy in range other than the current target whose straight way is not shut by standing bodies: where
 * a chaser stalled behind the crowd round its target turns (attack_retarget_in_crowd, crowd-melee.md). */
edict_t *G_FindOpenEnemy(edict_t *self, float radius) { return ai_find_enemy(self, radius, FLT_MAX, ai_enemy_shut); }

/* The nearest enemy in acquisition range at least AI_RETARGET_MARGIN closer than the chase's target, or NULL: the
 * margin keeps two enemies at about the same distance from swapping the chase on every acquisition interval. A
 * creep's chase (creep_guard_retarget) and an attack-move's (attack_retarget_nearer, crowd-melee.md) take it. */
edict_t *G_FindNearerEnemy(edict_t *self, float limit) {
    limit = MIN(G_AcquisitionRange(self), limit - AI_RETARGET_MARGIN);
    return limit > 0.0f ? G_FindNearestEnemy(self, limit) : NULL;
}

void ai_stand(edict_t *self) {
    if (!self || (self->svflags & SVF_DEADMONSTER) || !(self->svflags & SVF_MONSTER))
        return;
    /* Upgrading structures keep their world entity but their ordinary
     * abilities/orders are construction-disabled in Warcraft/Warsmash. */
    if (G_BuildingUpgradeActive(self) || G_GetConstruction(self))
        return;
    if (G_UnitQueuedOrderCount(self) && G_UnitStartNextQueuedOrder(self))
        return;
    if (S_UnitAbilityEvent(self, A_IDLE))
        return;
    /* Retail returning creeps ignore enemies until they are home. */
    if (self->orders && self->orders->creep_guard_phase == CREEP_GUARD_RETURNING)
        return;
    /* Neutral creeps sleep until an enemy enters acquisition range, then wake
     * permanently and fight normally.  Campaign defenders that were made hostile
     * by script have already had AI_SLEEPING cleared and use regular acquisition. */
    if (level.mapinfo->players[self->s.player].playerType == kPlayerTypeNeutral) {
        if (self->aiflags & AI_SLEEPING) {
            if (!G_ShouldAcquireThisFrame(self)) return;
            if (!G_FindNearestEnemy(self, G_AcquisitionRange(self))) return;
            self->aiflags &= ~AI_SLEEPING;
        }
    }
    if (G_TryUnitIdleAutocast(self)) return; /* on its own 3 s scan, not the acquisition slot (#1247) */
    if (!G_ShouldAcquireThisFrame(self))
        return;
    G_UnitAcquire(self);
    G_GuardReturn(self); /* a fight that ended another way than in attack_finish_after_combat */
}

/* Fix (#1181): 1.29.2's Neutral Hostile units made after main() (camp_tier 0), with nobody to acquire, attack-moved at
 * the nearest enemy structure within CREEP_STRUCTURE_RANGE on their acquisition scan, never at a unit that far; a creep
 * made inside main() never did (build/probe attacknhA to attacknhF). Only this walk excludes camps. Filtering
 * buildings out of sight also stopped a Lost Temple guard taking a Barracks inside acquisition range (#1916). */
static bool creep_structure_walk(edict_t *self) {
    edict_t *best = NULL;
    float best_dist = CREEP_STRUCTURE_RANGE;
    if (self->s.player != PLAYER_NEUTRAL_AGGRESSIVE || self->camp_tier) return false;
    ai_current_entity = self;
    box2_t const box = {
        { self->s.origin2.x - CREEP_STRUCTURE_RANGE, self->s.origin2.y - CREEP_STRUCTURE_RANGE },
        { self->s.origin2.x + CREEP_STRUCTURE_RANGE, self->s.origin2.y + CREEP_STRUCTURE_RANGE },
    };
    uint32_t const count = gi.BoxEdicts(&box, sight_entities, MAX_SIGHT_ENTITIES, filter_sight);
    FOR_LOOP(i, count) {
        edict_t *ent = sight_entities[i];
        float const d = Vector2_distance(&ent->s.origin2, &self->s.origin2);
        if ((ent->runtime.flags & UNIT_BALANCE_BUILDING) && d < best_dist) best = ent, best_dist = d;
    }
    return best && unit_issueorder(self, "attack", &best->s.origin2);
}

/* An idle unit's acquisition turn: autocast, else the nearest enemy within acquisition range, else an idle cast.
 * ai_stand takes it at the staggered cadence; a cast's end takes it at once, as 1.29.2 acquired 2 to 10 ms after a
 * cast's order ended (spell_cast_end, #1247). */
void G_UnitAcquire(edict_t *self) {
    if (!self || (self->svflags & SVF_DEADMONSTER)) return;
    /* A_NO_ACQUIRE applies both to this unit as an acquisition candidate and
     * to its own voluntary acquisition. Explicit Hide must hold fire after the
     * stop order leaves the unit in its ordinary idle stand behavior.
     * A_NO_SELF_ACQUIRE only to the latter (Wind Walk, #875). */
    if (G_GetConstruction(self) || S_UnitAbilityEvent(self, A_NO_ACQUIRE) || S_UnitAbilityEvent(self, A_NO_SELF_ACQUIRE))
        return;

    /* Autocast gets the first acquisition opportunity. Its ability owns target
     * policy and emits an ordinary order; only if no autocast action starts do
     * we fall through to the existing automatic attack scan. */
    if (G_TryUnitIdleAutocast(self))
        return;

    /* Armed workers used to chase passing enemies. In 1.29.2 they stay idle until ordered to attack.
     * Leave sight, autocasts and the quieter AI healing turn available to them. */
    bool const fight = unit_has_attack(self) && !G_UnitIsWorker(self);
    edict_t *best = fight ? G_FindNearestEnemy(self, G_AcquisitionRange(self)) : NULL;
    if (!best) {
        if (fight && creep_structure_walk(self)) return;
        if (S_TryUnitAIIdleCast(self)) G_BotIdleCast(self);
        return;
    }
    S_UnitAbilityEvent(self, A_AUTO_COMBAT_START);
    S_AttackIdle(self, best);
    if (self->goalentity == best && self->currentmove && self->currentmove->proc == CAbilityAttack) {
        G_CreepGuardAutoCombat(self);
        G_CreepSawEnemy(self, best);
    }
    /* Fix (#912): a computer's or a creep's first cast turn of a fight came once its own first swing had hit, after
     * the enemy's first hit as often as not. 1.29.2's creep healers ordered their first heal 0.04 to 0.45 s into the
     * fight, before anyone was hit: the fight's first turn is the one that takes the enemy on. */
    S_TryUnitAICast(self);
    /* Fix (#1338): ACQUIRED_TARGET reached its triggers on the next frame's event pass, 0.1 s after the scan, so a
     * Peasant made on a scanner's scan frame read as acquired 0.6 s after it was made. 1.29.2 ran them at the scan:
     * 0.008 to 0.500 s (tools/parity/probes/acquire-scan-phase.j). */
    G_RunEventsNow();
}

void ai_birth(edict_t *self) {
}

void ai_pain(edict_t *self) {
}

/* Stage A: only automatically acquired/retaliatory Neutral Hostile attacks
 * participate. Scripted commands are authoritative and suspend the policy. */
float G_CreepGuardMisc(cstring_t key, float fallback) {
    cstring_t value = Stb_IniCacheFind(&game.config.misc, "Misc", key);
    char *end;
    double parsed;
    if (!value || !*value) return fallback;
    parsed = strtod(value, &end);
    return end == value || *end || !isfinite(parsed) || parsed < 0.0 || parsed > FLT_MAX ? fallback : (float)parsed;
}

void G_CreepGuardInit(edict_t *unit) {
    if (!unit) return;
    bool const creep = unit->s.player == PLAYER_NEUTRAL_AGGRESSIVE;
    G_InitUnitOrders(unit);
    unit->orders->creep_guard_enabled = creep && !(unit->runtime.flags & UNIT_BALANCE_BUILDING);
    unit->orders->creep_guard_origin = unit->s.origin2;
    unit->orders->creep_guard_last_hit_ms = level.time;
    unit->orders->creep_guard_outside_ms = 0;
    unit->orders->creep_guard_return_retries = 0;
    unit->orders->creep_guard_retry_at_ms = 0;
    unit->orders->creep_guard_phase = CREEP_GUARD_IDLE;
    if (creep) G_CreepCampJoin(unit);
}

/* Script controls the auto-guard policy, never the player's Stop anchor.
 * Existing explicit orders remain in place. Re-enabling keeps the creep's
 * original anchor; only G_CreepGuardInit (spawn, ownership change) sets it. */
void G_CreepGuardSetEnabled(edict_t *unit, bool enabled) {
    if (!unit) return;
    G_InitUnitOrders(unit);
    enabled = enabled && unit->s.player == PLAYER_NEUTRAL_AGGRESSIVE &&
        !(unit->runtime.flags & UNIT_BALANCE_BUILDING);
    if (!enabled) {
        /* The return Move is owned by creep AI. Disabling that policy must
         * cancel its active order, but leave any explicitly issued Move and
         * a player unit's guard position alone. */
        bool const returning = unit->orders->creep_guard_phase == CREEP_GUARD_RETURNING;
        unit->orders->creep_guard_enabled = false;
        G_CreepGuardExplicitOrder(unit);
        if (returning && unit->currentmove && unit->currentmove->proc == CAbilityMove)
            order_stop_cleanup(unit);
        return;
    }
    if ((!unit->orders || !unit->orders->creep_guard_enabled)) {
        unit->orders->creep_guard_last_hit_ms = level.time;
        unit->orders->creep_guard_outside_ms = 0;
        unit->orders->creep_guard_phase = CREEP_GUARD_IDLE;
        unit->orders->creep_guard_return_retries = 0;
        unit->orders->creep_guard_retry_at_ms = 0;
    }
    unit->orders->creep_guard_enabled = true;
}

void G_CreepGuardAutoCombat(edict_t *unit) {
    if (!unit || !unit->inuse || M_IsDead(unit) || (!unit->orders || !unit->orders->creep_guard_enabled) ||
        unit->s.player != PLAYER_NEUTRAL_AGGRESSIVE ||
        unit->orders->creep_guard_phase == CREEP_GUARD_RETURNING) return;
    if (unit->orders->creep_guard_phase != CREEP_GUARD_COMBAT)
        unit->orders->creep_guard_last_hit_ms = level.time;
    unit->orders->creep_guard_phase = CREEP_GUARD_COMBAT;
}

void G_CreepGuardDamaged(edict_t *unit) {
    if (unit && unit->inuse && !M_IsDead(unit) &&
        unit->orders && unit->orders->creep_guard_enabled &&
        unit->s.player == PLAYER_NEUTRAL_AGGRESSIVE)
        unit->orders->creep_guard_last_hit_ms = level.time;
}

/* Does a hit from `attacker` end this creep's walk home? Units\MiscGame.txt sends a creep home after GuardReturnTime
 * "without getting attacked by anyone", and "regardless of who's attacking it" only beyond MaxGuardDistance; inside
 * it, an attack keeps the creep in combat. Fix: a returning creep ignored every hit until it was home, so each leash
 * gave the player free hits for the whole walk back. The attacker must stand inside MaxGuardDistance too (the
 * engine's reading, no data says it): chasing one beyond it crosses the hard leash, so the creep would turn home, be
 * hit again and turn back, stuttering at the edge. Only a hit turns it: ai_stand still skips a returning creep. */
bool G_CreepGuardReturnHit(edict_t const *unit, edict_t const *attacker) {
    float const max = game.constants.maxGuardDistance;
    return attacker && unit->orders && unit->orders->creep_guard_enabled &&
           unit->orders->creep_guard_phase == CREEP_GUARD_RETURNING &&
           Vector2_distance(&unit->s.origin2, &unit->orders->creep_guard_origin) <= max &&
           Vector2_distance(&attacker->s.origin2, &unit->orders->creep_guard_origin) <= max;
}

/* One provoked guard, in the order every camp notice shares (call for help, sale, construction): spell sleep keeps it
 * down, natural sleep is woken before the abilities are asked, because natural sleep itself answers A_NO_ACQUIRE,
 * then it attacks `target`. Fix: the construction notice asked first, so a camp asleep at night ignored a building
 * started beside it; and Sleep cast as a spell (BUsl, a disable only damage ends) took the attack order. */
void G_CreepGuardProvoke(edict_t *creep, edict_t *target) {
    if (unit_hasstatusstate(creep, WC3_STATUS_STATE_SLEEPING)) return;
    if (G_UnitIsSleeping(creep)) G_UnitWakeUp(creep);
    if (S_UnitAbilityEvent(creep, A_NO_RETALIATE) || S_UnitAbilityEvent(creep, A_NO_ACQUIRE)) return;
    S_UnitAbilityEvent(creep, A_AUTO_COMBAT_START);
    order_attack(creep, target);
    if (creep->goalentity == target && creep->currentmove && creep->currentmove->proc == CAbilityAttack)
        G_CreepGuardAutoCombat(creep);
}

/* The players' call for help: Units\MiscGame.txt has CallForHelp ("Combat - Call For Help Range", 600 in 1.29.2)
 * beside the creeps' CreepCallForHelp. Fix: nothing read it, so a unit shot from beyond its neighbours' acquisition
 * range fought alone while they stood idle beside it. A hit by an enemy on a unit of a non-neutral player now gives
 * that player's idle units within the radius the attack their own idle scan would give them, the way back
 * included. Standing under ai_stand is what idle means: Hold Position, any running or queued order, a fight and a
 * gathering or building worker all have another move and are left alone. One fan-out per hit, never recursive.
 * Measured in 1.29.2 (docs/games/warcraft-3/guard-position.md): an ally's units answer too when the victim's owner
 * asks that ally for help and the ally answers it (call_for_help_answers); an idle worker (UNIT_TYPE_PEON) never
 * answers; a unit whose acquisition range a script set to 0 answers. The engine had called the victim's own units
 * only, workers included, and none with acquisition range 0. A computer's attack captain answers for its whole group
 * (G_BotCaptainHit, #2139): nobody in the victim's does by itself. */
static bool call_for_help_answers(uint32_t owner, uint32_t helper) {
    return helper == owner || (helper < MAX_PLAYERS && (level.alliances[owner][helper] & (1u << ALLIANCE_HELP_REQUEST)) && (level.alliances[helper][owner] & (1u << ALLIANCE_HELP_RESPONSE)));
}

void G_UnitCallForHelp(edict_t *victim, edict_t *attacker) {
    float radius;
    if (!victim || !attacker || !attacker->inuse || M_IsDead(attacker) || M_IsDead(victim) ||
        !(victim->svflags & SVF_MONSTER) || victim->s.player >= MAX_PLAYERS ||
        level.mapinfo->players[victim->s.player].playerType == kPlayerTypeNeutral ||
        !S_SpellIsEnemy(victim, attacker)) return;
    radius = G_CreepGuardMisc("CallForHelp", 600.0f);
    if (radius <= 0.0f) return;
    botCaptain_t const *captain = G_BotCaptainOf(victim);
    FOR_LOOP(i, globals.num_edicts) {
        edict_t *ally = g_edicts + i;
        if (ally == victim || !ally->inuse || !call_for_help_answers(victim->s.player, ally->s.player) ||
            !ally->currentmove || ally->currentmove->think != ai_stand || !(ally->svflags & SVF_MONSTER) ||
            M_IsDead(ally) || (ally->aiflags & AI_IMMOBILE) || G_UnitQueuedOrderCount(ally) || !unit_has_attack(ally) ||
            G_UnitHasClassification(ally, WC3_UNIT_TYPE_PEON) ||
            Vector2_distance(&ally->s.origin2, &victim->s.origin2) > radius ||
            (captain && G_BotCaptainOf(ally) == captain) ||
            S_UnitAbilityEvent(ally, A_NO_ACQUIRE) || S_UnitAbilityEvent(ally, A_NO_RETALIATE) ||
            S_UnitAbilityEvent(ally, A_NO_SELF_ACQUIRE)) continue;
        /* Fix (#1378): a unit that picks no target itself (Wind Walk) answers no call either. 1.29.2's wind-walking
         * Blademaster left his Footmen's fight alone for 8 s (build/retail/windwalk3.j); he used to join it. */
        /* The attacker must be a target this unit's own idle scan would take: filter_sight asks for `ally`. */
        ai_current_entity = ally;
        if (!filter_sight(attacker)) continue;
        S_UnitAbilityEvent(ally, A_AUTO_COMBAT_START);
        order_attack(ally, attacker);
    }
}

/* A sale at a neutral building provokes the creeps guarding it: Units\MiscGame.txt gives one radius per kind of sale
 * ("Gameplay - Unit Sale Creep Aggro Range"), measured here from the shop to the creep's anchor and position. The
 * fallbacks are 1.29.2's stock values, so only a unit sale provokes unless the map says otherwise. The data does not
 * say whom the guards attack; they take the buyer (docs/games/warcraft-3/neutral-creep-guard.md). */
void G_CreepGuardSale(edict_t *shop, edict_t *buyer, creepSale_t kind) {
    static struct { cstring_t key; float stock; } const ranges[] = {
        [CREEP_SALE_ITEM] = { "ItemSaleAggroRange", 0.0f },
        [CREEP_SALE_UNIT] = { "UnitSaleAggroRange", 600.0f },
        [CREEP_SALE_ABILITY] = { "AbilSaleAggroRange", 0.0f },
    };
    float radius;
    if (!shop || !shop->inuse || !buyer || !buyer->inuse || M_IsDead(buyer)) return;
    radius = G_CreepGuardMisc(ranges[kind].key, ranges[kind].stock);
    if (radius <= 0.0f) return;
    FOR_LOOP(i, globals.num_edicts) {
        edict_t *creep = g_edicts + i;
        if (!creep->inuse || !creep->orders || !creep->orders->creep_guard_enabled ||
            creep->s.player != PLAYER_NEUTRAL_AGGRESSIVE || M_IsDead(creep) ||
            (creep->aiflags & AI_IMMOBILE) ||
            creep->orders->creep_guard_phase == CREEP_GUARD_RETURNING || G_UnitQueuedOrderCount(creep) ||
            !creep->currentmove ||
            (creep->currentmove->think != ai_stand && !G_UnitIsSleeping(creep)) ||
            !unit_has_attack(creep) ||
            Vector2_distance(&creep->orders->creep_guard_origin, &shop->s.origin2) > radius ||
            Vector2_distance(&creep->s.origin2, &shop->s.origin2) > radius ||
            !S_SpellIsEnemy(creep, buyer) || !S_AttackCanTarget(creep, buyer)) continue;
        G_CreepGuardProvoke(creep, buyer);
    }
}

/* Construction is a discrete provocation, not a perpetual building
 * acquisition target. Only actual starts (never placement previews or progress
 * ticks) notify guarding creeps. Keep the anchored camp bounded and do not
 * override a script-owned or queued order. */
void G_CreepGuardConstructionStarted(edict_t *building) {
    float radius;
    if (!building || !building->inuse ||
        !(building->runtime.flags & UNIT_BALANCE_BUILDING)) return;
    radius = G_CreepGuardMisc("BuildingPlacementNotifyRadius", 600.0f);
    if (radius <= 0.0f) return;
    FOR_LOOP(i, globals.num_edicts) {
        edict_t *creep = g_edicts + i;
        if (!creep->inuse || (!creep->orders || !creep->orders->creep_guard_enabled) ||
            creep->s.player != PLAYER_NEUTRAL_AGGRESSIVE || M_IsDead(creep) ||
            (creep->aiflags & AI_IMMOBILE) ||
            creep->orders->creep_guard_phase == CREEP_GUARD_RETURNING || G_UnitQueuedOrderCount(creep) ||
            !creep->currentmove ||
            (creep->currentmove->think != ai_stand && !G_UnitIsSleeping(creep)) ||
            !unit_has_attack(creep) ||
            Vector2_distance(&creep->orders->creep_guard_origin, &building->s.origin2) > radius ||
            Vector2_distance(&creep->s.origin2, &building->s.origin2) > radius ||
            !S_SpellIsEnemy(creep, building) ||
            !S_AttackCanTarget(creep, building)) continue;
        G_CreepGuardProvoke(creep, building);
    }
}

/* A Monster Lure ward that has gone off draws the idle Neutral Hostile guards within `radius` of it into combat
 * with the ward. The radius is the ability's Area (1750 in the stock AImo row), passed by the ability; it used to
 * be read from [Misc] CreepLureRadius, a key no Warcraft III archive has, so it was always the 600 fallback. Keep
 * ordinary script and queued orders authoritative, as with camp assistance. */
void G_CreepGuardLure(edict_t *lure, float radius) {
    if (!lure || !lure->inuse || M_IsDead(lure) || radius <= 0.0f) return;
    FOR_LOOP(i, globals.num_edicts) {
        edict_t *creep = g_edicts + i;
        if (!creep->inuse || !creep->orders || !creep->orders->creep_guard_enabled ||
            creep->s.player != PLAYER_NEUTRAL_AGGRESSIVE || M_IsDead(creep) ||
            creep->orders->creep_guard_phase == CREEP_GUARD_RETURNING ||
            (creep->aiflags & AI_IMMOBILE) || G_UnitQueuedOrderCount(creep) ||
            !creep->currentmove ||
            (creep->currentmove->think != ai_stand && !G_UnitIsSleeping(creep)) ||
            !unit_has_attack(creep) ||
            Vector2_distance(&creep->s.origin2, &lure->s.origin2) > radius ||
            !S_SpellIsEnemy(creep, lure) || !S_AttackCanTarget(creep, lure)) continue;
        /* 1.29.2's lure woke a camp asleep at night and drew it; this asked A_NO_ACQUIRE first, which natural sleep
         * answers, so sleepers stayed. The camp notices' helper wakes before it asks. */
        G_CreepGuardProvoke(creep, lure);
    }
}

/* True while the unit's attack target is a living Monster Lure ward. The ward is what drew the creep out of its
 * camp, from up to the ability's Area away, so the camp leash must not undo the pull while the ward stands. */
static bool creep_guard_lured(edict_t const *unit) {
    edict_t const *lure = unit->goalentity;
    ability_t const *made = lure && lure->inuse && !M_IsDead(lure) ? S_AbilityItem(lure->summon_ability).ability : NULL;
    return made && made->proc == CAbilityMonsterLure;
}

void G_CreepGuardExplicitOrder(edict_t *unit) {
    if (!unit || !unit->orders) return;
    unit->orders->creep_guard_phase = CREEP_GUARD_IDLE;
    unit->orders->creep_guard_outside_ms = 0;
    unit->orders->creep_guard_return_retries = 0;
    unit->orders->creep_guard_retry_at_ms = 0;
}

/* Retry a failed homeward Move at most three times, once per simulation
 * second. Never force-teleport a blocked creep or override script orders. */
#define CREEP_GUARD_RETURN_RETRIES 3u
#define CREEP_GUARD_RETRY_DELAY_MS 1000u

static bool creep_guard_begin_return(edict_t *unit) {
    edict_t *point;
    if (unit->aiflags & AI_IMMOBILE) return false;
    /* A Shift-queued order outranks the walk home: the leash ends the
     * automatic attack by starting that order, which clears guard ownership. */
    if (G_UnitQueuedOrderCount(unit)) return G_UnitStartNextQueuedOrder(unit);
    unit->orders->creep_guard_outside_ms = 0;
    unit->orders->creep_guard_phase = CREEP_GUARD_RETURNING;
    unit->orders->creep_guard_return_retries = 0;
    unit->orders->creep_guard_retry_at_ms = 0;
    unit_leavecombat(unit);
    unit->goalentity = NULL;
    unit->unit_state->attack_target_spawn_time = 0;
    point = Waypoint_add(&unit->orders->creep_guard_origin);
    if (point) order_move(unit, point);
    /* order_move can reject movement (root, Cyclone, etc). Keep the return
     * policy active and let the tick retry when movement is possible. */
    if (!point || !unit->currentmove || unit->currentmove->proc != CAbilityMove) {
        unit->orders->creep_guard_retry_at_ms = level.time + CREEP_GUARD_RETRY_DELAY_MS;
        if (unit->stand) unit->stand(unit);
    }
    return true;
}

/* Is `ent` an enemy with a live Attack order on `unit` or on a creep whose hits call it (units/creep_camp.c)? */
static bool creep_guard_is_assailant(edict_t const *unit, edict_t const *ent) {
    edict_t const *victim = ent->goalentity;
    if (!ent->inuse || M_IsDead((edict_t *)ent) || !victim || !ent->currentmove ||
        ent->currentmove->proc != CAbilityAttack) return false;
    if (victim != unit && (!victim->inuse || M_IsDead((edict_t *)victim) || !G_CreepsStandTogether(unit, victim)))
        return false;
    /* Hold can acquire or answer a hit with an Attack it cannot reach. That transient goal made the
     * camp chase a stationary Peasant beyond acquisition range just after Hurl Boulder (#1247). */
    if (ent->orders->holding_position && !S_AttackCanReachFrom(ent, &ent->s.origin2)) return false;
    return S_SpellIsEnemy((edict_t *)unit, (edict_t *)ent) && S_AttackCanTarget(unit, ent);
}

/* The end of one attack is not the end of the fight. Retail sends a creep home for distance and time only ([Misc]
 * GuardDistance, MaxGuardDistance, GuardReturnTime: it returns after chasing "without getting attacked by anyone"),
 * so a creep whose target died or was lost first takes the next enemy: the nearest one its own acquisition scan
 * finds, else the nearest enemy still attacking it or its camp. The second group is who retaliation and the call
 * for help would send it against at the next hit; neither reaches a creep that is already walking home. An idle
 * enemy beyond the acquisition range stays ignored, and the leash timers are not reset, so the tick still ends a
 * chase. Immobile creeps keep the throttled idle scan: an out-of-reach target would restart their attack each tick. */
static bool creep_guard_reacquire(edict_t *unit) {
    float dist, best_dist = FLT_MAX;
    edict_t *best;
    /* A creep under Wind Walk (A_NO_SELF_ACQUIRE) took the attack up again here as its cast ended it; 1.29.2's stood
     * invisible beside the Footman it had fought (#875). Whether it hits back at an enemy that sees it is unmeasured. */
    if ((unit->aiflags & AI_IMMOBILE) || G_UnitQueuedOrderCount(unit) || !unit_has_attack(unit) ||
        S_UnitAbilityEvent(unit, A_NO_ACQUIRE) || S_UnitAbilityEvent(unit, A_NO_SELF_ACQUIRE)) return false;
    best = G_FindNearestEnemy(unit, G_AcquisitionRange(unit));
    FOR_LOOP(i, best || S_UnitAbilityEvent(unit, A_NO_RETALIATE) ? 0 : globals.num_edicts) {
        if (!creep_guard_is_assailant(unit, g_edicts + i)) continue;
        dist = Vector2_distance(&g_edicts[i].s.origin2, &unit->s.origin2);
        if (dist >= best_dist) continue;
        best_dist = dist;
        best = g_edicts + i;
    }
    if (best) order_attack(unit, best);
    return best && unit->goalentity == best && unit->currentmove && unit->currentmove->proc == CAbilityAttack;
}

/* Fix: a creep's automatic attack only ever chased its first target (retaliation never retargets a unit that is
 * already attacking), so one unit kept out of reach held a melee creep while the rest of the army hit it. Pulling a
 * unit back makes a retail creep take the next one; [Misc] says only when it gives up and goes home. On its
 * acquisition interval a creep chasing a target out of its reach now takes, from the groups creep_guard_reacquire
 * uses, the nearest enemy attacking it or its camp, else the nearest one its acquisition scan finds, if that enemy
 * is clearly closer than the target. Never mid-swing (only the chase move travels), never for a lure or a queued
 * order; an explicit order leaves the combat phase, so the tick never gets here. The leash timers stay as they are.
 * BZ_COMPAT_GUESS: the rule and its margin are not in any data file; they keep two enemies at about the same
 * distance from swapping the chase on every acquisition interval. */
static void creep_guard_retarget(edict_t *unit) {
    edict_t *cur = unit->goalentity, *best = NULL;
    float dist, limit;
    if (!cur || !unit->currentmove->travel || !G_ShouldAcquireThisFrame(unit) || (unit->aiflags & AI_IMMOBILE) ||
        G_UnitQueuedOrderCount(unit) || creep_guard_lured(unit) || !S_AttackTargetOutOfRange(unit) ||
        S_UnitAbilityEvent(unit, A_NO_ACQUIRE)) return;
    float const distance = Vector2_distance(&cur->s.origin2, &unit->s.origin2);
    limit = distance - AI_RETARGET_MARGIN;
    FOR_LOOP(i, S_UnitAbilityEvent(unit, A_NO_RETALIATE) ? 0 : globals.num_edicts) {
        if (g_edicts + i == cur || !creep_guard_is_assailant(unit, g_edicts + i)) continue;
        dist = Vector2_distance(&g_edicts[i].s.origin2, &unit->s.origin2);
        if (dist >= limit) continue;
        limit = dist;
        best = g_edicts + i;
    }
    /* The southern Berserker changes buildings with less than 100 between their distances.
     * Stationary buildings cannot trade places as two moving chase targets can. */
    if (!best && G_UnitIsStructure(cur))
        best = ai_find_enemy(unit, G_AcquisitionRange(unit), distance, NULL);
    else if (!best && limit > 0.0f)
        best = G_FindNearestEnemy(unit, MIN(G_AcquisitionRange(unit), limit));
    if (best) order_attack(unit, best);
}

bool G_CreepGuardCombatEnd(edict_t *unit) {
    if (!unit || (!unit->orders || !unit->orders->creep_guard_enabled) ||
        unit->orders->creep_guard_phase != CREEP_GUARD_COMBAT ||
        unit->s.player != PLAYER_NEUTRAL_AGGRESSIVE) return false;
    /* Fix: every kill or lost target used to start the walk home, during which the creep ignores the enemies
     * still in range and hitting it. It now returns only when nobody is left to fight. */
    if (creep_guard_reacquire(unit)) return true;
    if (Vector2_distance(&unit->s.origin2, &unit->orders->creep_guard_origin) <= move_settle_distance(unit)) {
        unit->orders->creep_guard_phase = CREEP_GUARD_IDLE;
        return false;
    }
    return creep_guard_begin_return(unit);
}

void G_CreepGuardTick(edict_t *unit) {
    float distance;
    uint32_t now;
    if (!unit || !unit->inuse || (!unit->orders || !unit->orders->creep_guard_enabled) ||
        unit->s.player != PLAYER_NEUTRAL_AGGRESSIVE || M_IsDead(unit)) return;
    distance = Vector2_distance(&unit->s.origin2, &unit->orders->creep_guard_origin);
    /* Returning creeps never acquire, so a live Attack that still reaches one
     * (Taunt, bot AI) is leashed combat, not a failed return Move whose
     * exhausted retry budget would strand an unleashed fight. */
    if (unit->orders->creep_guard_phase == CREEP_GUARD_RETURNING &&
        unit->currentmove && unit->currentmove->proc == CAbilityAttack) {
        G_CreepGuardExplicitOrder(unit);
        G_CreepGuardAutoCombat(unit);
    }
    if (unit->orders->creep_guard_phase == CREEP_GUARD_RETURNING) {
        /* Home is the Move's own near-goal band: a creep parked beside an
         * anchor another camp member occupies has arrived. */
        if (distance <= move_settle_distance(unit)) {
            unit->orders->creep_guard_phase = CREEP_GUARD_IDLE;
            unit->orders->creep_guard_outside_ms = 0;
            unit->orders->creep_guard_return_retries = 0;
            unit->orders->creep_guard_retry_at_ms = 0;
            return;
        }
        /* Retry only when the return Move has stopped (idle stand or the
         * terminal blocked hold). A blocked or rooted unit cannot consume
         * infinite waypoints each frame. */
        if (unit->currentmove && unit->currentmove->proc == CAbilityMove &&
            unit->currentmove->think != ai_stand && !move_is_terminal_hold(unit))
            return;
        if (unit->orders->creep_guard_return_retries >= CREEP_GUARD_RETURN_RETRIES) {
            if (unit->orders->creep_guard_phase == CREEP_GUARD_RETURNING) unit->orders->creep_guard_phase = CREEP_GUARD_IDLE;
            return;
        }
        if ((!unit->orders || !unit->orders->creep_guard_retry_at_ms)) {
            unit->orders->creep_guard_retry_at_ms = level.time + CREEP_GUARD_RETRY_DELAY_MS;
            return;
        }
        if ((int32_t)(level.time - unit->orders->creep_guard_retry_at_ms) < 0)
            return;
        /* Temporary disables postpone the attempt, but do not spend its
         * bounded failure budget. A three-second root is not three path
         * failures. Use the simulation clock for the next eligible check. */
        if ((unit->aiflags & AI_IMMOBILE) || G_UnitHasFlag(unit, UNIT_FLAG_PAUSED) || unit_hasstatusstate(unit, WC3_STATUS_STATE_STUNNED) ||
            S_UnitIsCycloned(unit) || unit_hasstatusstate(unit, WC3_STATUS_STATE_ROOTED) ||
            S_PurgeIsImmobilized(unit)) {
            unit->orders->creep_guard_retry_at_ms = level.time + CREEP_GUARD_RETRY_DELAY_MS;
            return;
        }
        unit->orders->creep_guard_return_retries++;
        unit->orders->creep_guard_retry_at_ms = level.time + CREEP_GUARD_RETRY_DELAY_MS;
        edict_t *point = Waypoint_add(&unit->orders->creep_guard_origin);
        if (point) order_move(unit, point);
        return;
    }
    /* A creep channelling its Blizzard stands, but its fight goes on: ending the combat here walked it home and broke
     * the channel. The leash waits for the channel, which ends by itself. */
    if (unit->orders->creep_guard_phase != CREEP_GUARD_COMBAT || S_SpellIsChanneling(unit)) return;
    /* An automatically acquired attack can be terminated by an ability or
     * target removal without passing the normal attack-end callback. Recover
     * from an idle transition, but never override another active movement. */
    if (!unit->currentmove || unit->currentmove->think == ai_stand) {
        G_CreepGuardCombatEnd(unit);
        return;
    }
    if (unit->currentmove->proc != CAbilityAttack) return;
    creep_guard_retarget(unit);
    now = level.time;
    if (distance <= game.constants.guardDistance) {
        unit->orders->creep_guard_outside_ms = 0;
        return;
    }
    /* A lured creep is past MaxGuardDistance before it reaches the ward and nothing hits it on the way: both
     * leashes below sent it straight home. They wait while the ward is its target. */
    if (creep_guard_lured(unit)) {
        unit->orders->creep_guard_outside_ms = 0;
        return;
    }
    if ((!unit->orders || !unit->orders->creep_guard_outside_ms))
        unit->orders->creep_guard_outside_ms = now ? now : 1;
    if (distance > game.constants.maxGuardDistance ||
        (now - unit->orders->creep_guard_outside_ms >= game.constants.guardReturnMs &&
         now - unit->orders->creep_guard_last_hit_ms >= game.constants.guardReturnMs))
        creep_guard_begin_return(unit);
}
