#include "s_skills.h"
#include "units/spent_unit.h"
#include <float.h>

/* Hippogryph couple: Acoa/Acoh merge two living same-owner units into UnitID;
 * Adec splits the rider into DataA+DataB. Not Defend, not cargo, not Raven Form.
 * The stock Archer and Hippogryph have Couple Instant (Acoi, s_couple_instant.c). */

static bool couple_validate(edict_t *caster, spellTarget_t st, abilityitem_t const *spell) {
	edict_t *target = st.entity;
	uint32_t level, partner, rider;

	if (!caster || !spell || !target || target == caster ||
	    !G_UnitAbilityResearchAvailable(caster, spell->code)) return false;
	if (!S_SpellIsAliveTarget(target) || !S_SpellIsFriend(caster, target)) return false;
	level = S_SpellLevel(caster, spell->code);
	partner = S_SpellDataId(spell->code, level, 1);
	rider = S_SpellUnitId(spell->code, level);
	if (!partner || !rider || target->class_id != partner) return false;
	return true;
}

/* Couple abilities are command-card actions: execute directly on the nearest
 * valid partner rather than entering target mode. */
bool S_CastNearestCouplePartner(edict_t *caster, uint32_t code) {
	ability_t const *ability = S_SpellAbilityForCode(code);
	edict_t *best = NULL;
	float best_distance = FLT_MAX;
	uint32_t level, partner;
	float range;

	/* Keyed on the base class, so a map's own copy of Acoa/Acoh (its `code`) works; this accepted only the two
	 * stock rawcodes. */
	if (!caster || !ability ||
	    (ability->proc != CAbilityCoupleHippogryph && ability->proc != CAbilityCoupleArcher)) return false;
	if (!G_UnitAbilityLevel(caster, code) || !G_UnitAbilityResearchAvailable(caster, code)) return false;
	level = S_SpellLevel(caster, code);
	partner = S_SpellDataId(code, level, 1);
	range = S_SpellRange(code, level);
	if (!partner || !range) return false;
	FILTER_EDICTS(target, S_SpellIsAliveTarget(target) &&
	              target != caster && target->class_id == partner &&
	              S_SpellIsFriend(caster, target)) {
		float const distance = Vector2_distance(&caster->s.origin2, &target->s.origin2);
		if (distance > range || !S_SpellAllowsTarget(code, caster, target)) continue;
		if (distance >= best_distance) continue;
		best = target;
		best_distance = distance;
	}
	return best && S_CastUnitTargetSpell(caster, code, best);
}

/* Spawn the authored rider first, then use up both inputs. They die without a killer, as Couple Instant's pairs do in
 * 1.29.2 (#3079); no stock unit has these two. Both were freed without a word to scripts. */
static void couple_execute(edict_t *caster, spellTarget_t st, abilityitem_t const *spell) {
	edict_t *target = st.entity, *rider;
	uint32_t level, result;
	vec2_t origin;

	if (!caster || !spell || !target || !couple_validate(caster, st, spell)) return;
	level = S_SpellLevel(caster, spell->code);
	result = S_SpellUnitId(spell->code, level);
	origin = caster->s.origin2;
	rider = SP_SpawnAtLocationNoBirth(result, caster->s.player, &origin);
	if (!rider) {
		fprintf(stderr, "WC3_COUPLE: failed to spawn rider %.4s from %.4s\n",
		        (cstring_t)&result, (cstring_t)&spell->code);
		return;
	}
	rider->s.angle = rider->facing = caster->facing;
	G_ActivateUnitFood(rider);
	if (rider->stand) rider->stand(rider);
	G_SpendUnit(target, NULL);
	G_SpendUnit(caster, NULL);
}

static bool decouple_validate(edict_t *caster, spellTarget_t st, abilityitem_t const *spell) {
	uint32_t level, a, b;

	(void)st;
	if (!caster || !spell || !S_SpellIsAliveTarget(caster)) return false;
	level = S_SpellLevel(caster, spell->code);
	a = S_SpellDataId(spell->code, level, 1);
	b = S_SpellDataId(spell->code, level, 2);
	return a && b;
}

/* The AI's MergeUnits chooses both units of a pair, as the coupletarget order 1.29.2 authors for Aco2 names its
 * partner: this is the couple button's order onto that partner instead of the nearest one. Research, cooldown, cost
 * and reach (Area, or Rng for the targeted Acoa/Acoh shape, which has no approach) hold as they do for the button. */
bool S_CastCoupleWith(edict_t *caster, uint32_t code, edict_t *partner) {
	ability_t const *ability = S_SpellAbilityForCode(code);
	abilityProc_t const proc = ability ? ability->proc : NULL;
	if (!caster || !partner || !G_UnitAbilityLevel(caster, code)) return false;
	if (proc == CAbilityCoupleArcher || proc == CAbilityCoupleHippogryph)
		return S_CastUnitTargetSpell(caster, code, partner);
	return proc == CAbilityCoupleInstant && S_CoupleOrder(caster, code, partner);
}

static edict_t *decouple_spawn(edict_t *rider, uint32_t unit_id) {
	edict_t *ent = SP_SpawnAtLocationNoBirth(unit_id, rider->s.player, &rider->s.origin2);
	if (!ent) {
		fprintf(stderr, "WC3_COUPLE: failed to spawn companion %.4s on dismount\n", (cstring_t)&unit_id);
		return NULL;
	}
	ent->s.angle = ent->facing = rider->facing;
	G_ActivateUnitFood(ent);
	if (ent->stand) ent->stand(ent);
	return ent;
}

/* The two come out at the Rider's own place with its facing, the Archer reported to its regions first (enter-ways.j),
 * and the Rider dies without a killer, hidden, inside the order (#3079, couple-orders.j). Ours put the Archer 64 to the
 * east, also on free ground, and freed the Rider in silence. */
static void decouple_execute(edict_t *caster, spellTarget_t st, abilityitem_t const *spell) {
	uint32_t const level = S_SpellLevel(caster, spell->code);
	edict_t *mount, *archer;
	vec2_t position;

	if (!decouple_validate(caster, st, spell)) return;
	mount = decouple_spawn(caster, S_SpellDataId(spell->code, level, 2));
	archer = decouple_spawn(caster, S_SpellDataId(spell->code, level, 1));
	if (!archer || !mount) {
		if (archer) G_FreeEdict(archer);
		if (mount) G_FreeEdict(mount);
		return;
	}
	/* Where nobody can stand under the Rider, the free place nearest to it, as CreateUnit takes one. */
	if (G_FindUnitUnstuckPosition(archer, &caster->s.origin2, &position)) {
		archer->s.origin2 = position;
		gi.LinkEntity(archer);
	}
	G_UnitEnteredWorld(archer), G_UnitEnteredWorld(mount);
	G_SpendUnit(caster, NULL);
}

BZ_VALIDATED_SPELL_PROC(AbilityCoupleArcher, couple_validate, couple_execute)
BZ_VALIDATED_SPELL_PROC(AbilityCoupleHippogryph, couple_validate, couple_execute)
BZ_VALIDATED_SPELL_PROC(AbilityDecouple, decouple_validate, decouple_execute)
