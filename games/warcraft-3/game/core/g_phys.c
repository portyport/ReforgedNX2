/*
 * g_phys.c — Server-side physics and collision resolution.
 *
 * G_RunEntity() is called every game frame for each live entity.  It
 * dispatches on the entity's movetype:
 *   MOVETYPE_STEP        — ground-hugging units; snaps Z to terrain height.
 *   MOVETYPE_FLYMISSILE  — projectiles; moves toward goalentity and deals
 *                          damage on arrival (SV_Physics_Toss).
 *   MOVETYPE_LINK        — entities locked to another entity's position.
 *
 * After all entities have moved, G_SolveCollisions() resolves overlapping
 * entity pairs by pushing them apart.  Moving units share the separation
 * proportionally based on their remaining distance to their goal, which
 * prevents deadlocks when many units converge on the same destination.
 */
#include "g_local.h"
#include "core/script_fields.h"
#include "skills/s_skills.h"
#include "skills/s_hit_clock.h"
#include "units/death_timing.h"
#include "units/effect_draw.h"
#include "units/hero_regeneration.h"
#include "world/unit_tint.h"

/* IS_HOLLOW is shared and lives in g_local.h. */
#define IS_MOVING(ent) (ent->currentmove && ent->currentmove->proc == CAbilityMove)
extern void spell_run_frame(edict_t *ent);

void G_PushEntity(edict_t *ent, float distance, vec2_t const *direction) {
    ent->s.origin2 = Vector2_mad(&ent->s.origin2, distance, direction);
    ent->s.origin.x = ent->s.origin2.x;
    ent->s.origin.y = ent->s.origin2.y;
    if (ent->s.flags & EF_FOW_BLOCKER) G_FowMarkBlockersDirty();
    gi.LinkEntity(ent);
}

void G_PushEntity3(edict_t *ent, float distance, vec3_t const *direction) {
    ent->s.origin = Vector3_mad(&ent->s.origin, distance, direction);
    /* Keep the shared 2D gameplay position in sync with the rendered 3D
     * projectile position. Warcraft spell missiles use origin2 for swept
     * collision and targeting while physics advances origin in 3D. */
    ent->s.origin2 = MAKE(vec2_t, ent->s.origin.x, ent->s.origin.y);
    if (ent->s.flags & EF_FOW_BLOCKER) G_FowMarkBlockersDirty();
    gi.LinkEntity(ent);
}

void SV_Physics_Step(edict_t *ent) {
    M_CheckGround(ent);
}

/* Transient client-snapshot trail for flying projectiles (#2763). Gameplay simulation runs
 * G_LaunchMissile() immediately on the damage-point tick (#1538, #2816), advancing s.origin
 * one step ahead before the first snapshot. Seeding the launch origin hidden on the spawn
 * tick and publishing one-tick-behind positions thereafter lets the client interpolate every
 * flight smoothly from the tower's launch point at display FPS without altering simulation
 * timing, entityState_t wire layout, or save layout. */
typedef struct {
    uint32_t serial;        /* edict_t.serial; invalidates recycled slots and post-load edicts */
    vec3_t prev_origin;     /* prior-tick world origin (launch point on spawn tick) */
    uint32_t prev_frame;    /* prior-tick MDX animation frame while catching up to impact */
    uint32_t seed_frame;    /* level.framenum of the spawn tick when hidden launch seed is sent */
    bool seeded;            /* true while a modeled projectile owns this transient slot */
    bool lagged;            /* true when the projectile stepped on seed_frame (one tick ahead) */
    bool finishing;         /* true after gameplay impact while delivering final segment(s) */
    uint8_t finish_steps;   /* remaining visual snapshots after impact (2: prev_origin, 1: target) */
} projectileVisual_t;

static projectileVisual_t projectile_visuals[MAX_ENTITIES];

static projectileVisual_t *projectile_visual_slot(edict_t const *ent) {
    if (!ent || !ent->serial || ent < g_edicts || ent >= g_edicts + MAX_ENTITIES) return NULL;
    return &projectile_visuals[ent - g_edicts];
}

static projectileVisual_t *projectile_visual_active(edict_t const *ent) {
    projectileVisual_t *vis = projectile_visual_slot(ent);
    if (!vis || !vis->seeded || vis->serial != ent->serial) return NULL;
    if ((ent->movetype != MOVETYPE_FLYMISSILE && !(ent->aiflags & AI_PROJECTILE_DEATH_PRESENTATION)) ||
        level.framenum < vis->seed_frame) return NULL;
    return vis;
}

/* UnitUI scaleBull ('uscb'): when enabled, attack and spell missiles launched by this unit inherit its
 * live model scale (authored modelScale or runtime SetUnitScale). Measured in 1.29.2 for scaled towers,
 * archers, and Storm Bolt (#2763). */
float G_UnitProjectileScale(edict_t const *owner) {
    if (!owner || !owner->data.UnitUI || !owner->data.UnitUI->scaleProjectiles) return 1.0f;
    return isfinite(owner->s.scale) && owner->s.scale > 0.0f ? owner->s.scale : 1.0f;
}

void G_ClearProjectilePresentation(edict_t const *ent) {
    projectileVisual_t *vis = projectile_visual_slot(ent);
    if (vis && vis->serial == ent->serial) memset(vis, 0, sizeof(*vis));
}

void G_ResetProjectilePresentations(void) { memset(projectile_visuals, 0, sizeof(projectile_visuals)); }

static void projectile_init_animation(edict_t *ent) {
    animation_t const *anim;
    if (!ent || !ent->s.model) return;
    anim = G_GetAnimation(ent->s.model, "Birth");
    if (!anim) anim = G_GetAnimation(ent->s.model, "Stand");
    ent->animation = anim;
    if (anim) ent->s.frame = anim->interval[0];
}

/* Missile entities use the same snapshot/model path as ordinary units, but
 * they do not run monster_think() and therefore never select/advance an MDX
 * sequence on their own. Start with authored Birth launch art when available,
 * then transition to the Stand travel loop. Keeping this state on the server
 * means the existing entity snapshot contract remains sufficient for every
 * client renderer. */
void G_StartProjectilePresentation(edict_t *ent) {
    projectileVisual_t *vis;

    if (!ent) return;
    ent->s.flags |= EF_NOT_SELECTABLE;
    ent->s.renderfx |= RF_NO_SHADOW;
    if (!ent->s.model) return;

    projectile_init_animation(ent);
    vis = projectile_visual_slot(ent);
    if (vis) {
        *vis = (projectileVisual_t){
            .serial = ent->serial,
            .prev_origin = ent->s.origin,
            .prev_frame = ent->s.frame,
            .seed_frame = level.framenum,
            .seeded = true,
        };
    }
}

void G_CustomizeProjectileSnapshot(edict_t const *ent, entityState_t *state) {
    projectileVisual_t const *vis = projectile_visual_active(ent);
    if (!vis || !state) return;
    if (level.framenum == vis->seed_frame) {
        state->origin = vis->prev_origin;
        state->origin2 = MAKE(vec2_t, vis->prev_origin.x, vis->prev_origin.y);
        state->frame = vis->prev_frame;
        state->renderfx |= RF_HIDDEN;
        return;
    }
    if (!vis->lagged) return;
    if (!vis->finishing || vis->finish_steps >= 2) {
        state->origin = vis->prev_origin;
        state->origin2 = MAKE(vec2_t, vis->prev_origin.x, vis->prev_origin.y);
        state->frame = vis->prev_frame;
    } else if (vis->finish_steps == 1) {
        state->frame = vis->prev_frame;
    }
}

/* Preserve an authored impact sequence after a projectile resolves. Some WC3
 * missile models (including FrostBoltMissile) use Death for their hit burst
 * and impact sound. Gameplay damage is already resolved; this is only the
 * short-lived networked visual that lets clients cross those MDX event keys. */
bool G_StartProjectileDeathPresentation(edict_t *ent) {
    animation_t const *anim;

    if (!ent || !ent->s.model) return false;
    anim = G_GetAnimation(ent->s.model, "Death");
    if (!anim || anim->interval[1] <= anim->interval[0]) return false;

    ent->animation = anim;
    ent->s.frame = anim->interval[0];
    ent->goalentity = NULL;
    ent->movetype = MOVETYPE_NONE;
    ent->currentmove = NULL;
    ent->aiflags |= AI_PROJECTILE_DEATH_PRESENTATION;
    ent->freetime = G_Time() + (anim->interval[1] - anim->interval[0]);
    return true;
}

void G_AdvanceProjectilePresentation(edict_t *ent) {
    animation_t const *anim = ent->animation;
    uint32_t step;
    uint32_t next;

    /* Save/load does not need a new pointer contract: reacquire the sequence
     * from the already-networked model when a live missile has no cached
     * animation pointer. */
    if (!anim && ent->s.model) {
        projectile_init_animation(ent);
        anim = ent->animation;
    }
    if (!anim || anim->interval[1] <= anim->interval[0]) return;

    step = (uint32_t)MAX(1.0f, FRAMETIME);
    next = ent->s.frame + step;
    if (next >= anim->interval[1]) {
        /* An authored projectile Birth plays once before its Stand travel
         * loop. Ordinary missiles still start directly in Stand. */
        if (G_AnimationHasPrimary(anim, "birth")) {
            animation_t const *stand = G_GetAnimation(ent->s.model, "Stand");
            if (stand) {
                ent->animation = stand;
                ent->s.frame = stand->interval[0];
                return;
            }
        }
        if (anim->flags & 1)
            next = anim->interval[1] - 1;
        else
            next = anim->interval[0] + (next - anim->interval[0]) %
                   (anim->interval[1] - anim->interval[0]);
    }
    ent->s.frame = next;
}

/* Finish a basic-attack projectile after impact damage has resolved. Lagged flights
 * that stepped on their spawn tick keep two visual snapshots (last mid-flight step, then
 * target) before freeing or starting Death, so fast projectiles glide all the way into
 * the target instead of vanishing a tick early (#2763). */
static void projectile_finish_impact(edict_t *ent, vec3_t const *pre_origin, uint32_t pre_frame) {
    bool const has_death = G_StartProjectileDeathPresentation(ent);
    projectileVisual_t *vis = projectile_visual_active(ent);

    if (vis && vis->lagged) {
        if (level.framenum == vis->seed_frame) {
            memset(vis, 0, sizeof(*vis));
            if (!has_death) G_FreeEdict(ent);
            return;
        }
        vis->prev_origin = *pre_origin;
        vis->prev_frame = pre_frame;
        vis->finishing = true;
        vis->finish_steps = 2;
        if (has_death) {
            ent->freetime += (uint32_t)FRAMETIME * 2u;
        } else {
            ent->goalentity = NULL;
            ent->movetype = MOVETYPE_NONE;
            ent->currentmove = NULL;
            ent->aiflags |= AI_PROJECTILE_DEATH_PRESENTATION;
            ent->freetime = G_Time() + (uint32_t)FRAMETIME * 2u;
        }
        return;
    }
    if (!has_death) G_FreeEdict(ent);
}

/* Advance a projectile that already resolved gameplay impact: count down any pending
 * visual-arrival snapshots before advancing its Death sequence or freeing. Returns true
 * if the entity was freed. */
static bool projectile_tick_death_presentation(edict_t *ent) {
    projectileVisual_t *vis = projectile_visual_active(ent);
    if (G_Time() >= ent->freetime) {
        G_FreeEdict(ent);
        return true;
    }
    if (vis && vis->finishing) {
        if (vis->finish_steps > 0) vis->finish_steps--;
        if (vis->finish_steps == 0) vis->finishing = false, vis->lagged = false;
        return false;
    }
    if (ent->animation && ent->animation->interval[1] > ent->animation->interval[0]) {
        ent->s.frame = MIN(ent->s.frame + (uint32_t)MAX(1.0f, FRAMETIME),
                           ent->animation->interval[1] - 1);
    }
    return false;
}

/* Fix (#2990): a homing missile that reaches a target its player no longer sees does nothing. 1.29.2's Storm Bolts and
 * arrows in flight as Wind Walk or Ghost hid their target flew on to it and took no life (wind-walk-fade.j); they used
 * to hit. True when that ended the missile. */
bool G_MissileTargetHidden(edict_t *missile) {
    edict_t const *at = missile->goalentity;
    vec3_t const from = missile->s.origin;
    if (!S_UnitIsInvisibleToPlayer(at, missile->s.player)) return false;
    missile->s.origin = at->s.origin, missile->s.origin2 = at->s.origin2;
    missile->s.origin.z += G_UnitImpactZ(at->class_id);
    projectile_finish_impact(missile, &from, missile->s.frame);
    return true;
}

/* Move a projectile (MOVETYPE_FLYMISSILE) one frame toward its target.
 * If the distance remaining is less than the per-frame travel distance the
 * projectile hits, deals damage via T_Damage(), and is freed. */
void SV_Physics_Toss(edict_t *ent) {
    float distance;
    vec3_t target, dir;
    bool const fixed_target = (ent->aiflags & AI_PROJECTILE_FIXED_TARGET) != 0;
    /* Fixed shots store a destination. Reflected and swarm shots record the homing target's identity. */
    channel_t const *cast = fixed_target ? G_GetChannel(ent) : NULL;

    if (!fixed_target && (!ent->goalentity || !ent->goalentity->inuse)) { G_FreeEdict(ent); return; }
    distance = ent->velocity * FRAMETIME;
    if (fixed_target) {
        assert(cast);
        target = MAKE(vec3_t, cast->origin.x, cast->origin.y,
                      CM_GetHeightAtPoint(cast->origin.x, cast->origin.y));
    } else {
        target = ent->goalentity->s.origin;
        /* s.origin already contains support surface + current FlyHeight.  ImpactZ
         * is the model-local target point on top of that airborne/ground origin. */
        target.z += G_UnitImpactZ(ent->goalentity->class_id);
    }
    dir = Vector3_sub(&target, &ent->s.origin);
    /* Fixed-target artillery/aline/non-homing splash fly 2D map distance at Missilespeed in 1.29.2 (#2816):
     * 3D distance added launchZ (160 on Cannon Tower) and made shots arrive 35-110 ms late behind runners. */
    bool const planar_fixed = fixed_target && G_GetArtillery(ent);
    bool const planar = planar_fixed || S_IsTimedBolt(ent);
    float const length = planar_fixed ? hypotf(dir.x, dir.y)
                       : planar ? Vector2_distance(&ent->s.origin2, &ent->goalentity->s.origin2)
                       : Vector3_len(&dir);
    if (length < distance || (planar && length == distance)) {
        if (!fixed_target && G_MissileTargetHidden(ent)) return;
        if (ent->currentmove && ent->currentmove->endfunc) {
            ent->currentmove->endfunc(ent);
        } else {
            /* Reject recycled attackers before Defend can reflect the shot or
             * apply partial damage, and before artillery resolves its blast. */
            edict_t *attacker = ent->owner;
            if (!attacker || !attacker->inuse || !attacker->unit_state ||
                !ent->missile || attacker->spawn_time != ent->missile->owner_spawn_time) {
                G_FreeEdict(ent);
                return;
            }
            if (!fixed_target && G_GetChannel(ent) &&
                (ent->goalentity->spawn_time != G_GetChannel(ent)->target_spawn_time ||
                 G_IsDeferredFree(attacker) || G_IsDeferredFree(ent->goalentity))) {
                G_FreeEdict(ent);
                return;
            }
            /* Abilities own projectile-impact reactions before the normal hit path. */
            if (!fixed_target && S_UnitProjectileHit(ent)) return;
            /* Basic attack missiles carry the launch-time raw roll. Resolve
             * target defense/armor on impact, matching Warsmash and allowing
             * in-flight armor/defense changes to affect the hit. Spell
             * missiles install currentmove/endfunc and bypass this branch. */
            vec3_t const pre_origin = ent->s.origin;
            uint32_t const pre_frame = ent->s.frame;
            if (fixed_target || G_GetArtillery(ent)) {
                vec2_t impact = fixed_target ? cast->origin : ent->goalentity->s.origin2;
                edict_t *primary = ent->goalentity;
                if (fixed_target && primary &&
                    (!primary->inuse || primary->spawn_time != cast->target_spawn_time)) primary = NULL;
                S_ResolveSplashProjectile(ent, primary, &impact, ent->spawn_time == G_Time() ? 1 : length / distance);
            } else {
                attackHit_t const hit = { .raw = ent->damage, .atk = ent->missile->attack_type,
                                          .arrow_code = ent->missile->arrow_ability,
                                          .arrow_level = ent->missile->arrow_level };
                S_ResolveAttackHitTyped(attacker, ent->goalentity, hit);
            }
            ent->s.origin = target;
            ent->s.origin2 = MAKE(vec2_t, target.x, target.y);
            projectile_finish_impact(ent, &pre_origin, pre_frame);
        }
    } else {
        projectileVisual_t *vis = projectile_visual_active(ent);
        if (vis) {
            vis->prev_origin = ent->s.origin;
            vis->prev_frame = ent->s.frame;
            if (level.framenum == vis->seed_frame) vis->lagged = true;
        }
        /* Interpolate height over the same map distance the impact clock uses (#2337). */
        if (planar) distance *= Vector3_len(&dir) / length;
        Vector3_normalize(&dir);
        /* Homing projectiles must visually follow their changing trajectory;
         * the previous implementation kept only the launch-time yaw. */
        ent->facing = atan2f(dir.y, dir.x);
        G_AdvanceProjectilePresentation(ent);
        G_PushEntity3(ent, distance, &dir);
    }
}

/* An attack's homing missile takes its first step at its shooter's damage point, in fire_rocket (#1538). 1.29.2 hit a
 * target within a tenth of a second's flight of the launch point at the damage point (a Firelord's 1200 missile 100
 * from a Footman, an Archer's 900 one 88 from it; tools/parity/probes/missile-flight-near.j). G_RunEntities stepped a
 * new missile on its launch frame or the next, as its edict came after its shooter's or before: such a hit came a
 * frame late or not, and every flight varied by a frame. spawn_time marks the frame the step was taken. */
void G_LaunchMissile(edict_t *ent) { ent->spawn_time = G_Time(), SV_Physics_Toss(ent); }
/* #2292: a homing spell can also take its first step in G_LaunchMissile.
 * A reused slot later in this frame's entity pass must not move twice. */
static bool G_MissileLaunchedNow(edict_t const *ent) {
    if ((!ent->missile && !ent->spawn_time) || ent->spawn_time != G_Time()) return false;
    if (!(ent->aiflags & AI_PROJECTILE_FIXED_TARGET)) return true;
    /* Fixed-target attack projectiles (artillery, aline, Attack Ground, non-homing splash)
     * take their first step at release in fire_rocket, like homing attack missiles (#2816). */
    return G_GetArtillery(ent) != NULL;
}

void SV_Physics_Link(edict_t *ent) {
    vec3_t const old = ent->s.origin;
    edict_t const *wearer = G_EffectWearer(ent);
    ent->s.origin = wearer->s.origin;
    if (ent->status_effect_code != WC3_EFFECT_SHOP_PATRON_ARROW)
        ent->facing = wearer->s.angle;
    if ((ent->s.flags & EF_FOW_BLOCKER) && memcmp(&old, &ent->s.origin, sizeof(old))) G_FowMarkBlockersDirty();
}

/* Whether a unit's hit points regenerate right now, per its WC3 regenType
 * ("uhrt": always / night / blight / none).  Unknown/missing defaults to
 * always, which is the most common case. */
static bool G_UnitRegeneratesHP(edict_t const *ent) {
    cstring_t const type = ent->data.UnitBalance->healthRegenType;
    if (!type || !*type) {
        return true;
    }
    if (!strcmp(type, "none")) {
        return false;
    }
    if (!strcmp(type, "night")) {
        return G_IsNight();
    }
    if (!strcmp(type, "blight")) {
        return G_IsPointBlighted(&ent->s.origin2);
    }
    return true; /* "always" */
}

/* Hit-point regeneration (WC3 'uhpr', HP/second), plus a hero's Strength
 * regen bonus (MiscGame StrRegenBonus = 0.05 HP/sec per Strength). Only base
 * healthRegen ('uhpr') is gated by 'uhrt' regenType.
 * Fix (#1612): a unit in a training queue is skipped. Its life is its training progress (skills/s_train.c), so
 * regeneration, auras and the regeneration grid finished it early: the Paladin in 49.4 s against 1.29.2's 55.
 * Fix (#3342): nor does a Blademaster regenerate life or mana while Mirror Image hides it (mirror-hidden.j). */
float G_HealthRegenRate(edict_t *ent) {
    /* Retail 1.29.2 also suppresses HP regeneration during building construction (#2785, probe-construct.txt). */
    if (ent->data.UnitBalance && ent->health.max_value > 0 && ent->health.value > 0 &&
        !G_UnitHasFlag(ent, UNIT_FLAG_TRAINING) && !G_GetConstruction(ent) && !S_MirrorImageHides(ent) &&
        (ent->health.value < ent->health.max_value ||
         (G_UnitRegeneratesHP(ent) && ent->data.UnitBalance->healthRegen < 0.0f))) {
        float const aura = S_RegenerationHealthAura(ent);
        float rate = aura + G_HeroStrengthRegeneration(ent) +
                     S_UnholyHealthRegen(ent) + (ent->unit_state ? ent->unit_state->health_regen_bonus : 0.0f) +
                     S_UnitAbilityLifeRegen(ent) + S_TranquilityRegen(ent);
        if (G_UnitRegeneratesHP(ent)) rate += ent->data.UnitBalance->healthRegen;
        return rate;
    }
    return 0;
}

static void G_RunHealthRegen(edict_t *ent) {
    if (S_FrameRegenPaid(ent)) return;
    float const rate = G_HealthRegenRate(ent);
    if (rate != 0.0f) {
        G_AddHealth(ent, rate * (FRAMETIME / 1000.0f));
        /* Negative authored regen (Phoenix: -25 HP/sec) must be lethal;
         * G_AddHealth intentionally has no generic death side effects. */
        if (ent->health.value <= 0.0f && ent->die && !(ent->svflags & SVF_DEADMONSTER))
            ent->die(ent, NULL);
    }
}

/* Per-entity update called every game frame.  Runs physics based on movetype,
 * then calls the entity's think function, and finally compresses health/mana
 * into the 8-bit stat fields that are sent to clients. */
static void run_entity(edict_t *ent) {
    if (!ent->inuse) return; /* defensive: freed edicts carry no simulation state */
    if ((ent->aiflags & AI_PROJECTILE_DEATH_PRESENTATION) && projectile_tick_death_presentation(ent)) return;
    /* Swallowed units retain their handle and HP but do not move, cast,
     * expire statuses or run ordinary world simulation.
     * Fix (#1753): they regenerate. A 1.29.2 Footman (uhpr 0.25) nets 4.75/s against Devour's 5, a Ghoul, regenerating
     * only on Blight, exactly 5 (devour-digest.j); this returned before regeneration. */
    if (ent->aiflags & AI_DEVOURED) {
        G_RunHealthRegen(ent);
        return;
    }
    bool const world_active = G_UnitIsWorldActive(ent);
    spell_run_frame(ent);
    S_ArrowCastFrame(ent);
    S_HoldPausedBuffs(ent);
    /* A validated empty timed-status index cannot expire or tick anything.
     * Keep the unindexed case: newly spawned/restored or explicitly edited
     * status arrays must still be rebuilt by unit_updatestatuses(). */
    if (ent->unit_state &&
        ent->unit_state->timed_status_update_mask != (1u << MAX_UNIT_STATUSES))
        unit_updatestatuses(ent);
    S_AttackRateChanged(ent); /* an aura, an upgrade, an item or a buff that ended (#3280) */
    G_SettleUnitTint(ent);
    if (world_active) {
        SAFE_CALL(ent->prethink, ent);
        switch (ent->movetype) {
            case MOVETYPE_STEP: SV_Physics_Step(ent); break;
            case MOVETYPE_FLYMISSILE: if (!G_MissileLaunchedNow(ent)) SV_Physics_Toss(ent); break;
            case MOVETYPE_LINK: SV_Physics_Link(ent); break;
            default:
//            gi.error("SV_Physics: bad movetype %d", edict->movetype);
                break;
        }
    }
    G_RunConstructionFrame(ent);
    G_RunBuildingUpgradeFrame(ent);
    if (world_active) SAFE_CALL(ent->think, ent);
    /* Victim lift must advance even while stunned (monster_think returns
     * before its usual movement/ground-height refresh). */
    if (ent->inuse && G_GetImpaleLift(ent) && (world_active || M_IsDead(ent)))
        S_ImpaleLiftUpdate(ent);
    if (world_active) G_RunDestructableAnimation(ent);
    if (world_active && !S_ManaRegenDeferred(ent)) G_RunManaRegen(ent, FRAMETIME / 1000.0f);
    G_RunHealthRegen(ent);
    /* Soul Burn deals DataA lethal spell damage per second credited to its caster. */
    if (world_active && !M_IsDead(ent)) S_SoulBurnTick(ent);
    ent->s.stats[ENT_HEALTH] = compress_stat(&ent->health);
    ent->s.stats[ENT_MANA] = compress_stat(&ent->mana);
    if (ent->currentmove) {
        ent->s.ability = GetAbilityIndex(ent->currentmove->proc);
    } else {
        ent->s.ability = 255;
    }
    ent->s.class_id = ent->class_id;
}

/* A missile or an effect reads the abilities of the one it is from. */
void G_RunEntity(edict_t *ent) {
    edict_t const *const reader = G_ReadAbilitiesAs((ent->s.flags & EF_UNIT) || !ent->owner ? ent : ent->owner);
    run_entity(ent);
    G_ReadAbilitiesAs(reader);
}

void G_RunManaRegen(edict_t *ent, float seconds) {
    /* Mana regeneration (WC3 'umpr', mana/second), plus a hero's Intelligence
     * regen bonus (MiscGame IntRegenBonus = 0.05 mana/sec per Intelligence;
     * hero.intel is 0 for non-heroes). Living active units only. */
    if (M_IsDead(ent) || ent->mana.max_value <= 0 || S_MirrorImageHides(ent)) return;
    if (ent->mana.value > ent->mana.max_value) {
        /* Excess from Siphon Mana decays until the ordinary maximum, but the
         * active Siphon channel temporarily suspends that decay. */
        float const rate = S_ManaExcessDecayRate(ent);
        ent->mana.value = MAX(ent->mana.max_value, ent->mana.value - rate * seconds);
    /* Retail 1.29.2 (probe-hero-ticks.w3x / probe-hero-ticks2.w3x, #2791): neither Permanent Immolation
     * (ANpi/Apig) nor active toggled Immolation (AEim) blocks mana regeneration; BEim previously froze
     * all mana regeneration here. */
    } else if (ent->mana.value < ent->mana.max_value ||
               (ent->data.UnitBalance && ent->data.UnitBalance->manaRegen < 0.0f)) {
        /* "Normal" regeneration is what AIrm's DataA ("Mana Regeneration Bonus (as fraction of normal)") scales:
         * the unit's own umpr and its Intelligence term, not other bonuses or auras. */
        float const normal = G_UnitNaturalManaRegeneration(ent);
        float const rate = normal * (1.0f + unit_status_modifier_total(ent, WC3_STATUS_MOD_MANA_REGEN_PERCENT))
                 + (ent->unit_state ? ent->unit_state->mana_regen_bonus : 0) + S_BrillianceManaRegen(ent)
                 + S_RegenerationManaAura(ent);
        /* Destroyer 'umpr' drains at full mana and stops at zero (1.29.2, #1755). */
        ent->mana.value = MAX(0.0f, MIN(ent->mana.max_value, ent->mana.value + rate * seconds));
    }
}

/* Collision is now enforced at move time: unit_trymove() (skills/s_move.c) only commits
 * a step into a position free of terrain and other units, so units never end up
 * overlapping through normal movement and there is nothing left to push apart
 * here.  The old penalty solver shoved idle bystanders out of the way — which
 * never happens in WC3 — so it is retired.  G_SolveCollisions is kept as a
 * documented no-op so the frame loop (g_main.c) and the test suite retain a
 * stable symbol; spawn/teleport overlaps are resolved at the source by
 * nearest-free-space placement (G_FindUnitUnstuckPosition) and by the
 * "don't deepen penetration" rule in move_is_valid().
 *
 * The query helpers it used are retired with it; left commented in case a
 * future global de-overlap pass is ever needed.  (Linux -Wall would warn that
 * these are unused.)
 *
 * The one push 1.29.2 does make is UnitBalance's repulse: idle flyers of one
 * player drift apart (issue #752).  Move owns it (S_MoveRepulse); this step
 * only runs it once every unit has moved. */
// static edict_t const *phys_current_entity = NULL;
// static bool FilterColliders(edict_t const *ent) {
//     return ent != phys_current_entity && !IS_HOLLOW(ent);
// }
// #define MAX_COLLIDERS 256
// static edict_t *sv_colliders[MAX_COLLIDERS];

void G_SolveCollisions(void) { S_MoveRepulse(); }
