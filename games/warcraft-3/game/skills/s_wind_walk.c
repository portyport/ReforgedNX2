#include "s_skills.h"
#include "skills/attack_lost.h"

#define WW_ID_BOWK MAKEFOURCC('B','O','w','k')
#define WW_ID_BINV MAKEFOURCC('B','i','n','v')

/* Name=Wind Walk
 * Ubertip="Allows the Blademaster to become invisible and move faster until it attacks or uses an ability."
 */
static heroabilitystatus_t *wind_walk_status(edict_t *unit) { return unit_findstatus(unit, WW_ID_BOWK); }

/* DataB ("Movement Speed Increase (%)", 0.1/0.4/0.7) of the alias that applied BOwk, at its level. The speed used to
 * read the stock AOwk row's DataA (0.6, the transition time) times 0.01, a 0.6% bonus at every level. */
float S_WindWalkMoveBonus(edict_t *unit) {
    heroabilitystatus_t const *status = wind_walk_status(unit);
    return status && status->data ? S_SpellData(status->data, status->level, 2) : 0.0f;
}

/* Fix (#2990): 1.29.2's Blademaster fades for DataA ("Transition Time (seconds)", 0.6) and is invisible only at its
 * end; meanwhile BOwk and the speed are his, and enemies see him, aim at him and hit him (wind-walk-fade.j). The cast
 * used to hide him at once. BOwk's next_tick holds the moment he hides: 0 is a hidden one, as in older saves. */
static bool wind_walk_fading(heroabilitystatus_t const *status) {
    return status && status->code == WW_ID_BOWK && status->next_tick;
}

float S_WindWalkProgress(edict_t *unit) {
    heroabilitystatus_t const *status = wind_walk_status(unit);
    if (!status) return 0.0f;
    if (!wind_walk_fading(status)) return 1.0f;
    float const fade = S_SpellData(status->data, status->level, 1) * 1000.0f;
    float const left = (float)MAX(0, (int32_t)(status->next_tick - G_Time()));
    return fade > 0.0f ? MAX(0.0f, 1.0f - left / fade) : 1.0f;
}

/* His own attack from before ends as he hides: a swing is not finished, and sent at an enemy out of reach he only
 * walks up to it. An attack ordered after that strikes with the bonus. */
static void wind_walk_hide(edict_t *unit, heroabilitystatus_t *status) {
    status->next_tick = 0;
    unit->s.renderfx |= RF_HIDDEN;
    S_AttackLetGo(unit);
}

static bool wind_walk_event_status(abilityCall_t const *call) {
    return call && call->status.slot && call->status.slot->level &&
           call->status.slot->code == WW_ID_BOWK;
}

static void wind_walk_cleanup(edict_t *unit, heroabilitystatus_t const *status) {
    if (!unit || !status || !status->level) return;
    if (!status->data) {
        fprintf(stderr, "WC3 Wind Walk: status on unit %u has no applying ability rawcode\n",
                unit->s.number);
        if (!S_UnitHasTemporaryInvisibility(unit, status)) unit->s.renderfx &= ~RF_HIDDEN;
        return;
    }
    if (!S_UnitHasTemporaryInvisibility(unit, status)) unit->s.renderfx &= ~RF_HIDDEN;
    /* Fix (#1378): the end of Wind Walk leaves its cooldown alone; it runs from the cast (spell_commit). 1.29.2's
     * Blademaster read 5.00 s at the cast and 3.00 s 2 s on, broken by an attack or not (build/retail/windwalk.j).
     * The cooldown used to wait for this end and start here. */
    G_InvalidateUnitInfoPanel(unit);
    G_InvalidateUnitCommands(unit);
}

/* Is the Wind Walk that `code` cast still on? Another ability's takes its place and frees it (own-buff-recast.j). */
static bool wind_walk_running(edict_t *unit, uint32_t code) {
    heroabilitystatus_t const *status = wind_walk_status(unit);
    return status && status->data == code;
}

static void wind_walk_end(edict_t *unit) {
    heroabilitystatus_t *status = wind_walk_status(unit);
    if (!status) return;
    unit_removestatus(unit, status, STATUS_REMOVE_SCRIPT);
}

/* DataC ("Backstab Damage"), which a blow out of Wind Walk has on top. One in the fade is an ordinary one (#2990). */
static int wind_walk_bonus(edict_t const *unit, heroabilitystatus_t const *status) {
    if (wind_walk_fading(status)) return 0;
    if (!status->data) {
        fprintf(stderr, "WC3 Wind Walk: status on unit %u has no applying ability rawcode\n", unit->s.number);
        return 0;
    }
    return (int)S_SpellData(status->data, status->level, 3);
}

/* The blow ends the Wind Walk. 1.29.2 shows the bonus over him in the critical strike's style (its CBuffWindWalk reads
 * the CriticalStrikeText keys; "40!" in input-gain-place.j's s11, #2139). It showed nothing. */
static void wind_walk_struck(edict_t *unit, abilityCall_t const *call) {
    if (call->entity) {
        char text[16];
        snprintf(text, sizeof(text), "%d!", wind_walk_bonus(unit, call->status.slot));
        G_CombatFloatingText(unit, "CriticalStrike", text);
    }
    wind_walk_end(unit);
}

static bool wind_walk_validate(edict_t *unit, abilityCall_t const *call) {
    bool has_slot = wind_walk_status(unit) != NULL;
    uint32_t level;

    if (!unit || !call || !call->item) return false;
    /* Fix (#2990): 1.29.2 refused the order 8 s into a Wind Walk, its cooldown over; it used to start afresh here.
     * Fix (#3315): another ability's Wind Walk refused it too. */
    if (wind_walk_running(unit, call->item->code)) return false;
    FOR_LOOP(i, unit->unit_state ? MAX_UNIT_STATUSES : 0)
        if (!unit->unit_state->statuses[i].level) { has_slot = true; break; }
    /* Retail 1.29.2 (#2787): Dur=0 means permanent until broken (used by custom maps for instant Sell abilities). */
    level = S_SpellLevel(unit, call->item->code);
    if (!has_slot || S_SpellDuration(call->item->code, level, true) < 0.0f) return false;
    return CAbilitySimpleSpell(unit, A_VALIDATE, call) != 0;
}

static void wind_walk_execute(edict_t *unit, abilityitem_t const *spell) {
    uint32_t level = S_SpellLevel(unit, spell->code);
    float const fade = S_SpellData(spell->code, level, 1);
    heroabilitystatus_t *status;

    status = S_SpellApplyTimedStatus(unit, "BOwk", level,
                                     S_SpellDuration(spell->code, level, true));
    if (!status) {
        fprintf(stderr, "WC3 Wind Walk: failed to create status for unit %u\n", unit->s.number);
        return;
    }
    status->data = spell->code;
    G_InvalidateUnitCommands(unit);
    if (fade > 0.0f) {
        status->next_tick = G_Time() + (uint32_t)(fade * 1000.0f + 0.5f);
        unit_status_invalidate_update_mask(unit); /* a lasting BOwk (Dur 0) has no other deadline */
    } else {
        wind_walk_hide(unit, status);
    }
    /* Fix: the cast ends the caster's attack. A computer's or a creep's cast (S_SpellInterrupt) used to take the
     * attack up again and end the Wind Walk at the first hit; 1.29.2's Blademaster had no order after it (#875). */
    if (unit->currentmove && unit->currentmove->proc == CAbilityAttack) unit_stand(unit);
}

BZ_ABILITY_PROC(CAbilityWindWalk) {
    heroabilitystatus_t *status;

    switch (msg) {
    case A_VALIDATE:
        return wind_walk_validate(ent, call);
    case A_SPELL_RUNNING:
        return call && call->item && wind_walk_running(ent, call->item->code);
    case A_EXECUTE:
        if (!ent || !call || !call->item) return false;
        wind_walk_execute(ent, call->item);
        return true;
    case A_STATUS_REMOVE:
        if (!wind_walk_event_status(call)) return false;
        wind_walk_cleanup(ent, call->status.slot);
        return true;
    case A_STATUS_TICK: /* each frame, so the deadline is asked for */
        if (!wind_walk_event_status(call)) return false;
        status = call->status.slot;
        if (wind_walk_fading(status) && (int32_t)(G_Time() - status->next_tick) >= 0) wind_walk_hide(ent, status);
        return true;
    case A_MOVE_COLLISION_QUERY:
        return wind_walk_event_status(call);
    case A_NO_SELF_ACQUIRE:
        /* Under it the Blademaster leaves the enemies in reach alone: 1.29.2's left a creep Footman 150 from him for
         * 18 s. An enemy that sees him (true sight) may still attack him, so not A_NO_ACQUIRE (#875). */
        return wind_walk_status(ent) != NULL;
    case A_ATTACK_DAMAGE_BONUS:
        return wind_walk_event_status(call) ? wind_walk_bonus(ent, call->status.slot) : 0;
    case A_ATTACK_LANDED:
        if (wind_walk_event_status(call) && !wind_walk_fading(call->status.slot)) wind_walk_struck(ent, call);
        return true;
    case A_SPELL_COMMIT:
        if (!wind_walk_event_status(call)) return false;
        if (call && call->item && call->item->ability && call->item->ability->proc == CAbilityWindWalk) return true;
        wind_walk_end(ent);
        return true;
    default:
        return CAbilitySimpleSpell(ent, msg, call);
    }
}
