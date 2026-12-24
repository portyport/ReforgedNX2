/*
 * s_arrow_cast.c - the spell events of an arrow ordered at a unit (#1380).
 *
 * An arrow's target order (Searing Arrows' "flamingarrowstarg", "blackarrow", "coldarrowstarg", "incineratearrow")
 * arms one shot of the attacker's weapon (S_AttackArmOneShot). 1.29.2 casts the arrow through that attack
 * (tools/parity/probes/arrow-spell-events.j): SPELL_CHANNEL and SPELL_CAST naming the target when the swing starts,
 * SPELL_EFFECT at its damage point, as the arrow leaves, and SPELL_FINISH and SPELL_ENDCAST naming no target when
 * the swing's weapon cooldown runs out (a Priestess of the Moon with 0.3 s damage point and 2.33 s cooldown at 38 %
 * attack speed: 0.22 s and 1.69 s). The order is done then; the idle hero attacks on only through acquisition.
 * unitState_t.arrow_cast holds the begun cast from the swing to the end of its cooldown; spell-cast-phases.md has the
 * timeline.
 */

#include "s_skills.h"

/* The one-shot status `self` has armed (WC3_STATUS_BUFF_ONE_SHOT_ATTACK), NULL when none is. */
static heroabilitystatus_t const *arrow_cast_status(edict_t const *self) {
    FOR_LOOP(i, MAX_UNIT_STATUSES) {
        heroabilitystatus_t const *status = self->unit_state->statuses + i;
        if (status->level && (status->buff_flags & WC3_STATUS_BUFF_ONE_SHOT_ATTACK) &&
            (!status->timestamp || status->timestamp > G_Time()))
            return status;
    }
    return NULL;
}

/* Whether an arrow's one shot (S_AttackArmOneShot) waits for `self`'s Attack order. */
bool S_ArrowArmed(edict_t const *self) { return self->unit_state && arrow_cast_status(self); }

/* The ability of the one shot `self` has armed, 0 when none is. */
static uint32_t arrow_cast_armed(edict_t const *self) {
    heroabilitystatus_t const *status = arrow_cast_status(self);
    return !status ? 0 : status->source_ability ? status->source_ability : status->code;
}

static void arrow_cast_publish(edict_t *self, EVENTTYPE type, edict_t *target) {
    S_SpellPublish(MAKE(gameEventPointParams_t, .edict = self, .source = target,
                        .value = (int32_t)self->unit_state->arrow_cast), type);
}

/* A swing starts (attack_melee, attack_ranged): one that carries an armed arrow begins its cast. A swing begun again
 * after the first was cut keeps the cast it began. */
void S_ArrowCastSwing(edict_t *self) {
    unitState_t *st = self->unit_state;
    if (st->arrow_cast || !(st->arrow_cast = arrow_cast_armed(self))) return;
    st->arrow_launched = 0, st->arrow_order = G_GetCurrentOrderId(self);
    arrow_cast_publish(self, EVENT_PLAYER_UNIT_SPELL_CHANNEL, self->goalentity);
    arrow_cast_publish(self, EVENT_PLAYER_UNIT_SPELL_CAST, self->goalentity);
}

/* The swing reaches its damage point (damage_target, throw_missile), before the arrow is paid for and leaves. Its
 * EFFECT triggers run at once, as every spell's (spell_effect_due), so they see the mana Black Arrow spends next. */
void S_ArrowCastLaunch(edict_t *self) {
    unitState_t *st = self->unit_state;
    if (!st->arrow_cast || st->arrow_launched || arrow_cast_armed(self) != st->arrow_cast) return;
    st->arrow_launched = 1;
    arrow_cast_publish(self, EVENT_PLAYER_UNIT_SPELL_EFFECT, self->goalentity);
    G_RunEventsNow();
}

/* Each frame (G_RunEntity): a begun cast ends when its swing's weapon cooldown has run out, whatever the attacker does
 * by then. One whose arrow left fires FINISH and ENDCAST naming no target. Fix (#1457): the arrow's order ends there
 * too, while the hero still holds it, and the idle hero takes its acquisition turn at once, as a cast's end does
 * (spell_cast_end). 1.29.2 read order 0 after FINISH and its hero stood where it shot from, or hit on through
 * acquisition (tools/parity/probes/arrow-cast-range.j); the engine attacked on under the arrow's order. */
void S_ArrowCastFrame(edict_t *ent) {
    unitState_t *st = ent->unit_state;
    if (!st || !st->arrow_cast || (int32_t)(st->attack_cooldown_end_time - G_Time()) > 0) return;
    uint32_t const order = st->arrow_order;
    bool holds = order && G_GetCurrentOrderId(ent) == order;
    /* TODO: a swing cut before its damage point (the target out of range, a new order) was not measured; it ends
     * with ENDCAST alone, as a cut spell cast does in 1.29.2 (spell_publish_end). */
    if (st->arrow_launched) arrow_cast_publish(ent, EVENT_PLAYER_UNIT_SPELL_FINISH, NULL);
    arrow_cast_publish(ent, EVENT_PLAYER_UNIT_SPELL_ENDCAST, NULL);
    st->arrow_cast = st->arrow_launched = st->arrow_order = 0;
    /* Their triggers still see the arrow's order, as 1.29.2's read 852173 at FINISH; the order ends after them, unless
     * one of them gave the hero another. */
    if (holds) G_RunEventsNow(), holds = ent->inuse && G_GetCurrentOrderId(ent) == order;
    if (holds && !M_IsDead(ent) && (unit_stand(ent), ent->currentmove && ent->currentmove->think == ai_stand))
        G_UnitAcquire(ent);
}

/* The range an armed arrow is shot from: its ability's Rng at the armed rank, 0 with none armed. 1.29.2 casts it from
 * there, not from the weapon's range (tools/parity/probes/arrow-cast-range.j, #1445): a Priestess of the Moon with
 * Searing Arrows level 2 (Rng2 700, weapon range 600) shot a Footman 715 away without a step, and a Dark Ranger with
 * Black Arrow level 2 stopped 761 away. Every stock arrow's Rng is at least its hero's weapon range; whether a smaller
 * Rng would shorten the weapon's reach is not measured, so the caller takes the larger of the two. The range holds
 * after the arrow left, until the cast ends at FINISH (#1457): the Priestess stood 715 away all through her cooldown,
 * where the bare weapon range walked the engine's archer in between two shots. */
float S_ArrowCastRange(edict_t const *self) {
    heroabilitystatus_t const *status = self->unit_state ? arrow_cast_status(self) : NULL;
    if (status) return S_SpellRange(arrow_cast_armed(self), status->rank ? status->rank : status->level);
    return self->unit_state && self->unit_state->arrow_cast ? S_SpellRange(self->unit_state->arrow_cast, G_UnitAbilityLevel(self, self->unit_state->arrow_cast)) : 0.0f;
}
