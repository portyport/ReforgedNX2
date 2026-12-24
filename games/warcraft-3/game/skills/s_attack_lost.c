/*
 * s_attack_lost.c -- an Attack order whose target dies or is removed before its attacker reaches it (#1737). The
 * measurements are in docs/games/warcraft-3/attack-target-lost.md.
 */
#include "skills/attack_lost.h"
#include "skills/s_skills.h"

#define LOST_MARGIN 16.0f // world units; 1.29.2's Footmen stopped 161 to 168 from the body, 152 being in reach of it

bool S_AttackWalksOn(edict_t const *ent, edict_t const *target) {
    return target && target->inuse && (target->s.flags & EF_UNIT) && ent->orders->attack_ordered &&
        ent->currentmove && ent->currentmove->proc == CAbilityAttack && ent->goalentity == target &&
        ent->unit_state->attack_target_spawn_time == target->spawn_time && !ent->orders->holding_position &&
        !(ent->aiflags & AI_IMMOBILE) && S_UnitCanTranslate((edict_t *)ent) && S_AttackReachGap(ent, target) > LOST_MARGIN;
}

/* The order used to end where the attacker stood when its target died. 1.29.2's keeps it and walks on until it could
 * have hit the target where that fell, looking at no other enemy on the way; there the order ends as any walk does. */
bool S_AttackWalkOn(edict_t *ent, edict_t const *target) {
    if (!S_AttackWalksOn(ent, target)) return false;
    float const reach = Vector2_distance(&target->s.origin2, &ent->s.origin2) - S_AttackReachGap(ent, target) + LOST_MARGIN;
    edict_t *goal = Waypoint_addShared(&target->s.origin2); /* a crowd on one target must not use up the ring */
    if (goal->collision > 0 && fabsf(goal->collision - reach) > 1) goal = Waypoint_add(&target->s.origin2);
    goal->collision = reach; /* where ai_move_walk ends this walk */
    bool const walking = ent->currentmove->travel && ent->movement;
    vec2_t const last = walking ? ent->movement->last_origin : ent->s.origin2;
    unit_leavecombat(ent);
    ent->orders->explicit_allied_attack = false;
    order_move(ent, goal);
    if (walking) { /* it is under way already: order_move starts a standing unit, with a pause and the stand pose */
        ent->movement->last_origin = last;
        unit_setanimation(ent, "walk");
    }
    return true;
}

/* 1.29.2's Blademaster as his Wind Walk hides him (#2990): a swing under way broke off, the order of one whose blow had
 * landed ended with the backswing, and one on his way walked on and stood 179 from his target, the reach and 16.
 * Another incarnation of the target is what the attack's own checks let go that way (attack_stop_if_target_invalid). */
void S_AttackLetGo(edict_t *unit) {
    edict_t const *target = unit->goalentity;
    if (!target || !unit->currentmove || unit->currentmove->proc != CAbilityAttack || S_AttackWalkOn(unit, target)) return;
    unit->unit_state->attack_target_spawn_time = ~target->spawn_time;
}

void S_AttackTargetRemoved(edict_t const *target) {
    FILTER_EDICTS(unit, unit->inuse && unit->goalentity == target && unit->orders && !M_IsDead(unit) &&
        G_Time() >= unit->unit_state->attack_backswing_end_time) S_AttackWalkOn(unit, target);
}
