#include "s_skills.h"
#include "units/script_order.h"

#define ID_MANA_FLARE MAKEFOURCC('A', 'm', 'f', 'l') // rawcode; Faerie Dragon Mana Flare
#define ID_BMFL MAKEFOURCC('B', 'm', 'f', 'l') // rawcode; Mana Flare caster buff

static heroabilitystatus_t *mana_flare_status(edict_t *unit) {
	FOR_LOOP(i, unit && unit->unit_state ? MAX_UNIT_STATUSES : 0)
		if (unit->unit_state->statuses[i].level && unit->unit_state->statuses[i].code == ID_BMFL)
			return unit->unit_state->statuses + i;
	return NULL;
}

/* The status's own end takes the tag and the armor back (A_STATUS_REMOVE). A trigger of that end may light a new flare,
 * which stays. */
static void mana_flare_strip(edict_t *unit, status_remove_reason_t reason) {
	heroabilitystatus_t *status = mana_flare_status(unit);
	if (status) unit_removestatus(unit, status, reason);
}

bool S_ManaFlareActive(edict_t const *unit) {
	return unit && G_UnitStatusLevel(unit, ID_BMFL) > 0;
}

/* A flaring dragon takes only its toggle's orders and, fix (#3293), `stop`: 1.29.2's ended the flare's order and left the
 * flare burning, and `move`, `holdposition` and Phase Shift were refused before and after it (spell-end-moments.j). */
bool S_ManaFlareAllowsOrder(edict_t const *unit, cstring_t order) {
	if (!S_ManaFlareActive(unit)) return true;
	return order && ((!strncmp(order, "Amfl", 4) && (!order[4] || order[4] == ':')) || !strcmp(order, "stop") ||
		!strcmp(order, "amfl") || !strcmp(order, "manaflareon") || !strcmp(order, "manaflareoff"));
}

/* Turns a running flare off, by its off `order` or for none; refused without a flare and for the on order. 1.29.2 cuts
 * the flare's order (ENDCAST), issues the off order and ends the flare under it with FINISH (S_ManaFlareEnded). */
bool S_ManaFlareOff(edict_t *unit, uint32_t code, cstring_t order) {
	if (!S_ManaFlareActive(unit) || !S_SpellIsAliveTarget(unit) || (order && S_ToggleOrderState(code, order))) return false;
	if (order) {
		if (!G_CutChannelForOrder(unit)) return false;
		G_PublishIssuedImmediateOrder(unit, G_OrderId(order), unit->s.player, order);
	}
	mana_flare_strip(unit, STATUS_REMOVE_SCRIPT);
	return true;
}

/* A buff that ability `code` gave `unit` is gone, and Mana Flare's is the end of its cast. Fix (#3293): the cast ended
 * right after its effect, so ENDCAST came 30 s early and nothing at the flare's end. 1.29.2 raises FINISH and ENDCAST as
 * the buff runs out, both under `manaflareon`; FINISH alone where a stop or the off order has cut that order before. A
 * dying dragon's runs with its death, behind ENDCAST and with no order; a removed one raises none (spell-end-moments.j). */
void S_ManaFlareEnded(edict_t *unit, uint32_t code, status_remove_reason_t reason) {
	ability_t const *spell = code ? S_SpellAbilityForCode(code) : NULL;
	uint32_t const order = G_GetCurrentOrderId(unit), serial = unit->serial;
	if (!spell || spell->proc != CAbilityManaFlare || reason == STATUS_REMOVE_REPLACED || reason == STATUS_REMOVE_SOURCE_LOST)
		return;
	S_SpellPublishFinish(unit, code);
	if (reason == STATUS_REMOVE_DEATH) return;
	G_RunEventsNow(); /* a trigger that gave the dragon another order, killed or removed it, owns it from there */
	if (unit->inuse && unit->serial == serial && !G_IsDeferredFree(unit) && S_SpellIsAliveTarget(unit) &&
		!S_SpellIsChanneling(unit) && order && G_GetCurrentOrderId(unit) == order && unit->currentmove &&
		unit->currentmove->think == ai_stand) unit_stand(unit);
}

static void mana_flare_present(edict_t *unit, bool active) {
	G_AddUnitAnimationProperties(unit, "channel", active);
}

/* Preflight the exact first BuffID token used by execute. A full status list
 * must reject the cast before spell_commit spends mana or starts cooldown. */
static bool mana_flare_can_apply(edict_t *unit, uint32_t code) {
	uint32_t level;
	cstring_t buff;
	wc3_status_apply_check_t result;
	if (!unit) return false;
	unit_updatestatuses(unit);
	if (mana_flare_status(unit)) return true; /* a burning flare has its slot */
	level = S_SpellLevel(unit, code);
	buff = S_SpellBuffId(code, level);
	if (!buff || strlen(buff) < 4) buff = "Bmfl";
	result = unit_status_checkapplication(unit, &(status_application_t){
		.buff = buff, .level = level
	});
	return result == WC3_STATUS_APPLY_FREE_SLOT || result == WC3_STATUS_APPLY_REUSE;
}

static bool mana_flare_can_splash(edict_t *flare, edict_t *primary, edict_t *target, float splash_r, bool mana_only) {
	if (!target || target == primary || target == flare || !S_SpellIsAliveTarget(target)) return false;
	if (!S_SpellIsEnemy(flare, target)) return false;
	if (Vector2_distance(&target->s.origin2, &primary->s.origin2) > splash_r) return false;
	if (mana_only && target->mana.max_value <= 0.0f) return false;
	return S_SpellAllowsTarget(ID_MANA_FLARE, flare, target);
}

static int mana_flare_damage(edict_t *flare, edict_t *victim, float cost) {
	uint32_t level = MAX(1u, G_UnitAbilityLevel(flare, ID_MANA_FLARE));
	bool hero = G_UnitIsHero(victim);
	float per = S_SpellData(ID_MANA_FLARE, level, hero ? 2 : 1);
	float cap = S_SpellData(ID_MANA_FLARE, level, hero ? 4 : 3);
	return (int)MIN(cap, cost * per);
}

/* Name=Mana Flare
 * Timed Bmfl status on caster, DataE armor, flare enemies that spend mana in Area. A channel by its order and events,
 * though cutting it leaves the status (A_CANCEL).
 */
BZ_ABILITY_PROC(CAbilityManaFlare) {
	uint32_t code = call && call->item && call->item->code ? call->item->code : ID_MANA_FLARE;
	uint32_t level;
	cstring_t buff;
	switch (msg) {
	case A_VALIDATE:
		return mana_flare_can_apply(ent, code);
	case A_TOGGLE_ON:
		return mana_flare_status(ent) != NULL;
	case A_ORDER:
		return false; /* both orders go to the shared cast, which hands the off order to S_ManaFlareOff (#3293) */
	case A_STATUS_REMOVE:
		if (call && call->status.slot && call->status.slot->code == ID_BMFL) {
			mana_flare_present(ent, false);
			G_InvalidateUnitCommands(ent);
		}
		return false;
	case A_EXECUTE:
		level = S_SpellLevel(ent, code);
		buff = S_SpellBuffId(code, level);
		if (!buff || strlen(buff) < 4) buff = "Bmfl";
		{
			heroabilitystatus_t *status = S_SpellApplyTimedStatusFromAbility(
				ent, code, level, buff, S_SpellHeroDuration(code, level, ent));
			if (!status) return false; /* Defensive: a failed application is never success. */
			status->buff_flags |= WC3_STATUS_BUFF_POSITIVE | WC3_STATUS_BUFF_MAGICAL |
				WC3_STATUS_BUFF_TARGET_ART;
			unit_status_enabletargetart(ent, status, "overhead");
			mana_flare_present(ent, true);
			G_InvalidateUnitCommands(ent);
		}
		return true;
	case A_UPDATE:
		if (ent) {
			bool active = mana_flare_status(ent) != NULL;
			mana_flare_present(ent, active);
		}
		return true;
	case A_CANCEL:
		return true; /* the order is over, the flare burns on (#3293) */
	case A_DISABLE:
	case A_UNIT_REMOVE:
		if (G_UnitStatusLevel(ent, ID_BMFL)) mana_flare_strip(ent, msg == A_DISABLE ? STATUS_REMOVE_SCRIPT : STATUS_REMOVE_SOURCE_LOST);
		return true;
	default:
		return CAbilitySimpleSpell(ent, msg, call);
	}
}

/* DataE armor while Bmfl is active; ubertip binds armor to DataE. */
float S_ManaFlareArmorBonus(edict_t const *unit) {
	uint32_t level = G_UnitStatusLevel(unit, ID_BMFL);
	return level ? S_SpellData(ID_MANA_FLARE, level, 5) : 0.0f;
}

/* After a successful spell_commit: each enemy Amfl in Area may flare the caster. */
void S_ManaFlareOnCast(edict_t *caster, uint32_t spell_code, uint32_t spell_level) {
	float cost;
	if (!caster || !spell_code || !S_SpellIsAliveTarget(caster)) return;
	cost = S_SpellUnitCost(caster, spell_code, MAX(1u, spell_level));
	if (cost <= 0.0f) return;

	FILTER_EDICTS(flare, S_SpellIsAliveTarget(flare) && G_UnitStatusLevel(flare, ID_BMFL) &&
				  S_SpellIsEnemy(flare, caster)) {
		heroabilitystatus_t *st;
		uint32_t level, now, gate;
		float area, splash_r;
		bool mana_only;
		int damage;

		level = MAX(1u, G_UnitAbilityLevel(flare, ID_MANA_FLARE));
		area = S_SpellNumber(ID_MANA_FLARE, ABILITY_NUMBER_AREA, level);
		if (area > 0.0f && Vector2_distance(&flare->s.origin2, &caster->s.origin2) > area) continue;
		if (!S_SpellAllowsTarget(ID_MANA_FLARE, flare, caster)) continue;

		st = mana_flare_status(flare);
		now = G_Time();
		gate = (uint32_t)(S_SpellNumber(ID_MANA_FLARE, ABILITY_NUMBER_CAST, level) * 1000.0f);
		/* next_tick is a deadline, not a last-fire timestamp: time zero and
		 * save/load both preserve the full initial cooldown. */
		if (st && st->next_tick && now < st->next_tick) continue;
		if (st) st->next_tick = gate ? now + gate : 0;

		/* Fix (#3165): the flare struck unseen. 1.29.2 draws Bmfl's LightningEffect (MFPB) from the dragon to the
		 * caster, fading over a second (input-lightning-spells.j). */
		(void)G_SpawnAbilityLightning(&(abilityLightningParams_t){
			.ability_id = ID_BMFL, .source = flare, .target = caster,
			.duration_ms = LIGHTNING_FADE_MS, .fade_ms = LIGHTNING_FADE_MS,
		});
		damage = mana_flare_damage(flare, caster, cost);
		if (damage > 0) S_SpellDamage(caster, flare, damage);

		splash_r = S_SpellNumber(ID_MANA_FLARE, ABILITY_NUMBER_RANGE, level);
		mana_only = S_SpellData(ID_MANA_FLARE, level, 6) > 0.0f;
		if (splash_r <= 0.0f || damage <= 0) continue;
		FILTER_EDICTS(splash, mana_flare_can_splash(flare, caster, splash, splash_r, mana_only))
			S_SpellDamage(splash, flare, mana_flare_damage(flare, splash, cost));
	}
}
