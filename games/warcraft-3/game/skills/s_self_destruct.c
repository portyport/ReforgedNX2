#include "s_skills.h"
#include "core/g_footprint.h"
#include "units/death_timing.h"

#define KABOOM_POINT_REACH 16.0f // world units; 1.29.2's Sapper blew up 8 from an ordered point and 11 from under a flyer
#define KABOOM_REACH_SLACK 24.0f // world units past the full radius: 1.29.2 blew up a Hero from 117 and a tree from 123
#define KABOOM_WALL_GAP 16.0f    // world units between two collision circles that meet; a Town Hall was blown up from 205

/* How close the caster walks before it goes off: onto a point and under a flyer, else a little over the full radius, or
 * to the wall of a building too wide for that (tools/parity/probes/kaboom-range.j). One that has to go round to another
 * side goes off where it touches the footprint. */
float S_SelfDestructReach(edict_t const *caster, edict_t const *target, float full) {
	if (!target || (!G_IsDestructable(target) && G_UnitTargetType(target) == TARG_AIR)) return KABOOM_POINT_REACH;
	if (G_FootprintTouches(target, &caster->s.origin2, caster->collision)) return FLT_MAX;
	return MAX(full + KABOOM_REACH_SLACK, caster->collision + target->collision + KABOOM_WALL_GAP);
}

/* Destructables use their own damage lifecycle and have no player alliance.
 * Kaboom's stock target list includes debris but omits wall; retail still lets
 * that blast destroy BTsc support columns, whose destructable class is wall. */
static bool self_destruct_allows_destructable(uint32_t code, uint32_t level, edict_t *target) {
    abilityLevel_t const *row;
    cstring_t targets;
    if (!G_IsDestructable(target) || G_GetDestructable(target)->dead || G_UnitHasFlag(target, UNIT_FLAG_INVULNERABLE))
        return false;
    row = G_AbilityLevel(code, level);
    targets = row ? row->targs : NULL;
    if (!targets) return false;
    {
        uint32_t const mask = S_SpellTargetMask(targets);
        switch (target->targtype) {
        case TARG_TREE:       return (mask & BZ_TARG_BIT(TARG_TREE)) != 0;
        case TARG_WALL:       return (mask & (BZ_TARG_BIT(TARG_WALL) | BZ_TARG_BIT(TARG_DEBRIS))) != 0;
        case TARG_DEBRIS:     return (mask & BZ_TARG_BIT(TARG_DEBRIS)) != 0;
        case TARG_BRIDGE:     return (mask & BZ_TARG_BIT(TARG_BRIDGE)) != 0;
        case TARG_DECORATION: return (mask & BZ_TARG_BIT(TARG_DECORATION)) != 0;
        default:              return false;
        }
    }
}

/* Fix (#2915): what the cast walks to and follows. 1.29.2 asks the authored list, so stock Asds, which names no side,
 * takes an own unit and the caster itself and the Clockwerk Goblins' Asdg does not. Fix (#3065): an order at anything
 * else is one at the ground there (G_ScriptTargetOrder): an unlisted side, an invulnerable unit and an unlisted tree
 * were refused, and a flyer was followed as a target (tools/parity/probes/spell-order-rest.j). */
bool S_SelfDestructLists(uint32_t code, edict_t *caster, edict_t *target) {
	if (!target || !target->inuse || G_IsItem(target)) return false;
	if (G_IsDestructable(target))
		return self_destruct_allows_destructable(code, MAX(1u, G_UnitAbilityLevel(caster, code)), target);
	return S_SpellIsAliveTarget(target) && S_SpellAllowsAreaTarget(code, caster, target);
}

/* Which entity a click takes: also a flyer, although no row names air (#2915). */
static bool self_destruct_takes(uint32_t code, edict_t *caster, edict_t *target) {
	return S_SelfDestructLists(code, caster, target) || (target && target->inuse && !G_IsItem(target) &&
		!G_IsDestructable(target) && S_SpellIsAliveTarget(target) &&
		G_UnitTargetType(target) == TARG_AIR && !S_UnitInvulnerable(target));
}

/* Fix (#2915): the blast went past armor. 1.29.2's 250 took 235.8 off a Grunt (armor 1), 223 off a Footman (armor 2),
 * 211.9 off a Spell Breaker (armor 3) and 140 off a Paladin: normal damage of the attack type Spells. */
static void self_destruct_hit(edict_t *target, edict_t *caster, float damage) {
	scriptDamage_t const hit = { .source = caster, .amount = damage, .dtype = 4u /* DAMAGE_TYPE_NORMAL */ };
	T_DamageTyped(target, caster, G_ScriptDamageAmount(target, &hit), false, hit.atk, hit.dtype, 0);
}

static void self_destruct_explode(edict_t *ent, uint32_t code) {
	uint32_t level = MAX(1u, G_UnitAbilityLevel(ent, code));
	float full_r = S_SpellData(code, level, 1), full_d = S_SpellData(code, level, 2);
	float part_r = S_SpellData(code, level, 3), part_d = S_SpellData(code, level, 4);
	float build = S_SpellData(code, level, 5);
	vec2_t origin = ent->s.origin2;
	if (full_d <= 0.0f && part_d <= 0.0f) return;
	if (part_r < full_r) part_r = full_r;
	FILTER_EDICTS(target, target != ent && target->inuse && S_SpellInArea(target, &origin, part_r) &&
	              S_SpellIsAliveTarget(target) && S_SpellAllowsAreaTarget(code, ent, target)) {
		float damage = S_SpellInArea(target, &origin, full_r) ? full_d : part_d;
		if (damage <= 0.0f) continue;
		if (build != 1.0f && G_UnitIsStructure(target)) damage *= build;
		self_destruct_hit(target, ent, damage);
	}
	FILTER_EDICTS(target, self_destruct_allows_destructable(code, level, target)) {
		/* Fix (#2915): one it walked to takes the full damage, as 1.29.2's gate did: its centre lies past the radius. */
		float const dist = Vector2_distance(&target->s.origin2, &origin);
		bool const full = dist <= full_r + KABOOM_REACH_SLACK || G_FootprintTouches(target, &origin, ent->collision);
		if (!full && dist > part_r) continue;
		float const damage = full ? full_d : part_d;
		if (damage > 0.0f) G_DestructableApplyDamage(target, ent, damage);
	}
}

/* Guards A_DEATH while intentional cast kills the caster (DataF aliases would double-blast). */
static bool kaboom_cast;

/* Intentional Kaboom always blasts, then kills the caster; DataF does not gate this path. */
static void self_destruct_kaboom(edict_t *ent, uint32_t code) {
	if (!ent || !code || M_IsDead(ent)) return;
	self_destruct_explode(ent, code);
	kaboom_cast = true;
	G_SetHealth(ent, 0);
	if (ent->die) ent->die(ent, ent);
	else unit_die(ent, ent);
	kaboom_cast = false;
	G_PlayDeathSpell(ent);
}

/* Autocast: the nearest enemy on the ground the caster notices, walked to as under an order. 1.29.2 left an own, a
 * neutral and a flying unit beside the Sapper alone and went for a Grunt 400 away and a Town Hall's edge within its
 * acquisition range, not for a Grunt 600 away (kaboom-range.j). It used to go off beside any unit of the list. */
static bool self_destruct_autocast_acquire(edict_t *caster, uint32_t code) {
	float const range = G_AcquisitionRange(caster);
	float best = FLT_MAX;
	edict_t *aim = NULL;
	FILTER_EDICTS(target, target->inuse && S_SpellInArea(target, &caster->s.origin2, range) &&
	              S_SpellIsEnemy(caster, target) && S_SpellIsAliveTarget(target) &&
	              S_SpellAllowsAreaTarget(code, caster, target) && S_SpellCasterSees(caster, target)) {
		float const dist = Vector2_distance(&target->s.origin2, &caster->s.origin2);
		if (dist < best) best = dist, aim = target;
	}
	return aim && S_IssueUnitTargetSpell(caster, code, aim);
}

/* Name=Kaboom! / Self Destruct
 * DataA/B full radius/damage, DataC/D partial radius/damage, DataE building factor,
 * DataF explodes-on-death. Point-target click always blasts; death path needs DataF.
 */
BZ_ABILITY_PROC(CAbilitySelfDestruct) {
	uint32_t code = call && call->item ? call->item->code : 0;
	uint32_t level;
	switch (msg) {
    case A_COMMAND:
        if (!call || !call->entity) return false;
        spell_cmd(call->entity);
        return true;
    case A_SPELL_APPROACH_RANGE:
        if (code && call) ((abilityCall_t *)call)->spell_approach_range = MAX(0.0f,
            S_SpellData(code, MAX(1u, S_SpellLevel(ent, code)), 1));
        return true;
    case A_SPELL_TARGET_MODE:
        if (call) ((abilityCall_t *)call)->spell_entity_target_mode = true;
        return true;
    case A_VALIDATE:
        if (!call || !call->target) return false;
        if (call->target->type == SPELL_TARGET_POINT) return true;
        return call->target->type == SPELL_TARGET_UNIT && self_destruct_takes(code, ent, call->target->entity);
	case A_EXECUTE:
		if (!ent || !code) return false;
		self_destruct_kaboom(ent, code);
		return true;
	case A_DEATH:
		if (!code || !ent || kaboom_cast) return false;
		level = MAX(1u, G_UnitAbilityLevel(ent, code));
		if (S_SpellData(code, level, 6) <= 0.0f) return false;
		self_destruct_explode(ent, code);
		return true;
	case A_MOVE_ARRIVE:
		return code && S_SpellApproachArrived(ent, code);
	case A_AUTOCAST_ON:
		return ent && code && ent->unit_state->autocast == code;
	case A_AUTOCAST_SET:
		return true;
	case A_AUTOCAST_ACQUIRE:
		return code && self_destruct_autocast_acquire(ent, code);
	default:
		return CAbilitySimpleSpell(ent, msg, call);
	}
}
