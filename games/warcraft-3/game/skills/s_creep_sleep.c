/*
 * s_creep_sleep.c — Warcraft III natural neutral-creep sleep.
 *
 * Natural creep sleep is separate from the Dreadlord Sleep spell (AUsl/BUsL).
 * UnitData.canSleep supplies the authored night-sleep capability; the runtime
 * flag may be changed by UnitAddSleep.  Only Neutral Hostile automatically
 * enters natural sleep at night.  Sleeping units use their authored Sleep MDX
 * sequence and wake at dawn, on positive damage, or through UnitWakeUp.
 */
#include "s_skills.h"

#define BZ_CREEP_SLEEP MAKEFOURCC('A','C','s','p') // rawcode; TFT natural sleep; used by JASS dispatch
#define BZ_CREEP_SLEEP_ART \
    "Abilities\\Spells\\Other\\CreepSleep\\CreepSleepTarget.mdx"

/* common.j declares PLAYER_STATE_NO_CREEP_SLEEP as playerstate 25.  The
 * WC3-local constant lives in g_local.h instead of widening common/shared.h. */
static void creep_sleep_think(edict_t *self);
static umove_t creep_sleep_move = { .animation = "sleep", .think = creep_sleep_think, .proc = CAbilityCreepSleep };

/* Match only the overlay owned by this unit, leaving unrelated target effects untouched. */
static bool is_creep_sleep_overlay(edict_t const *effect, edict_t const *unit) {
    return effect && effect->inuse && effect->owner == unit && effect->goalentity == unit &&
           effect->summon_ability == BZ_CREEP_SLEEP;
}

/* Destroy every natural-sleep overlay before the unit leaves its sleep move. */
static void remove_creep_sleep_overlay(edict_t *unit) {
    FOR_LOOP(i, globals.num_edicts) {
        edict_t *effect = g_edicts + i;
        if (is_creep_sleep_overlay(effect, unit))
            G_DestroyEffect(effect);
    }
}

/* Spawn ACsp's target art at overhead. Some retail data sets do not expose
 * the hidden ability's TargetArt through the loaded Func metadata, so preserve
 * data/map overrides first and otherwise use Warcraft's canonical sleep art. */
static void add_creep_sleep_overlay(edict_t *unit, uint32_t code) {
    cstring_t art = G_AbilityEffectArt(code, WC3_EFFECT_TARGET, 0);
    edict_t *effect;

    if (art && *art) {
        effect = G_SpawnAbilityEffectTarget(code, WC3_EFFECT_TARGET, 0, unit, "overhead", false);
    } else {
        effect = G_SpawnModelEffect(BZ_CREEP_SLEEP_ART, NULL, unit, "overhead", false);
    }
    if (!effect) {
        fprintf(stderr, "WC3 CreepSleep: failed to spawn %.4s overlay for unit %u\n", (cstring_t)&code, unit->s.number);
        return;
    }
    effect->owner = unit;
    effect->summon_ability = BZ_CREEP_SLEEP;
    /* 1.29.2 snores the ability's Effectsoundlooped (CreepSleepSnoreLoop) while the creep sleeps (#756, measured);
     * the overlay was silent. G_DestroyEffect ends it with the sleep. */
    if ((effect->s.sound = (uint16_t)G_AbilityEffectSoundIndex(code, true)))
        effect->s.flags |= G_AbilityLoopSoundFlags(code);
}

/* Restrict automatic sleep to authored neutral-creep candidates. */
static bool unit_is_neutral_sleep_candidate(edict_t const *unit) {
    return unit && unit->s.player >= PLAYER_NEUTRAL_AGGRESSIVE &&
           unit->s.player < MAX_PLAYERS;
}

/* Read the authoritative player-state switch that disables natural sleep. */
static bool neutral_hostile_sleep_disabled(void) {
    if (!game.clients || PLAYER_NEUTRAL_AGGRESSIVE >= game.max_clients)
        return false;
    return game.clients[PLAYER_NEUTRAL_AGGRESSIVE].jass.no_creep_sleep != 0;
}

/* Report whether a unit retains the runtime permission to enter natural sleep. */
bool G_UnitCanSleep(edict_t const *unit) {
    sleep_t const *sleep = G_GetSleep(unit);
    return unit_is_neutral_sleep_candidate(unit) && sleep && sleep->can_sleep;
}

/* Distinguish the authored creep sleep move from other animation moves. */
bool G_UnitIsSleeping(edict_t const *unit) {
    sleep_t const *sleep = G_GetSleep(unit);
    return sleep && sleep->sleeping && unit->currentmove == &creep_sleep_move;
}

/* Clear natural sleep and remove its persistent target presentation effect. */
static void creep_sleep_leave(edict_t *unit) {
    sleep_t *sleep = G_GetSleep(unit);
    if (!sleep || !sleep->sleeping)
        return;
    sleep->sleeping = false;
    remove_creep_sleep_overlay(unit);
}

/* Leave natural sleep and restore the normal stand move when the unit is alive. */
static void creep_sleep_wake(edict_t *unit) {
    if (!G_UnitIsSleeping(unit))
        return;
    creep_sleep_leave(unit);
    if (!M_IsDead(unit))
        unit_stand(unit);
}

/* Enter natural sleep only for idle Neutral Hostile units during nighttime. */
static bool creep_sleep_enter(edict_t *unit, uint32_t code) {
    if (!unit || unit->s.player != PLAYER_NEUTRAL_AGGRESSIVE ||
        !G_UnitCanSleep(unit) || G_UnitIsSleeping(unit) || M_IsDead(unit) ||
        unit_affectingcombat(unit) || !G_IsNight() || neutral_hostile_sleep_disabled()) {
        return false;
    }
    /* Fix (#1328): an enemy in acquisition range keeps the creep awake to take it on, as in 1.29.2, where a troll made
     * at midnight beside a paused Peasant 140 or 450 away attacked it and slept 0.2 s after the kill
     * (creep-sleep-enemy.j). It fell asleep here on its first idle think whatever stood beside it. A creep already
     * asleep does not look: one appearing beside it later leaves it asleep in both games. */
    if (unit_has_attack(unit) && G_FindNearestEnemy(unit, G_AcquisitionRange(unit)))
        return false;

    unit_setmove(unit, &creep_sleep_move);
    G_GetSleep(unit)->sleeping = true; /* G_UnitCanSleep established the record above. */
    add_creep_sleep_overlay(unit, code);
    return true;
}

/* Wake sleeping creeps as soon as the simulation reaches daytime. */
static void creep_sleep_think(edict_t *self) {
    if (!G_IsNight())
        creep_sleep_wake(self);
}

/* The TFT parent owns shared sleep exit paths. Asla's independent activation policies
 * (Sleep Once/Allow On Any Player Slot) remain unresolved and are not registered. */
BZ_ABILITY_PROC(CAbilitySleepAlways) {
    switch (msg) {
    case A_MOVE_LEAVE:
    case A_UNIT_REMOVE: creep_sleep_leave(ent); return true;
    case A_DAMAGED:
    case A_CANCEL: creep_sleep_wake(ent); return true;
    case A_NO_ACQUIRE: return G_UnitIsSleeping(ent);
    default: return false;
    }
}

/* ACsp is implicit in UnitData.canSleep; it consumes lifecycle messages even when
 * the unit has no explicit ACsp command-card entry. The clock remains game-owned. */
BZ_ABILITY_PROC(CAbilityCreepSleep) {
    sleep_t *ent_sleep = G_GetSleep(ent);
    sleep_t *sleep;
    switch (msg) {
    case A_UNIT_INIT:
        if (!ent_sleep && !ent->data.UnitData->canSleep) return true;
        sleep = G_AddSleep(ent);
        sleep->can_sleep = ent->data.UnitData->canSleep;
        if (!sleep->can_sleep || !G_UnitIsSleeping(ent)) creep_sleep_leave(ent);
        return true;
    case A_IDLE: return call && call->item && creep_sleep_enter(ent, call->item->code);
    case A_ENABLE:
    case A_DISABLE:
        if (!unit_is_neutral_sleep_candidate(ent)) return false;
        if (!ent_sleep && msg == A_DISABLE) return true;
        sleep = G_AddSleep(ent);
        sleep->can_sleep = msg == A_ENABLE;
        if (!sleep->can_sleep) creep_sleep_wake(ent);
        return true;
    default: return CAbilitySleepAlways(ent, msg, call);
    }
}

/* Script natives use the same concrete registration as unit lifecycle dispatch. */
static void creep_sleep_message(edict_t *unit, abilityMsg_t msg) {
    abilityitem_t item = S_AbilityItem(BZ_CREEP_SLEEP);
    abilityCall_t call = MAKE(abilityCall_t, .item = &item);
    S_AbilityMessage(unit, msg, &call);
}

void G_UnitSetCanSleep(edict_t *unit, bool enabled) { creep_sleep_message(unit, enabled ? A_ENABLE : A_DISABLE); }
void G_UnitWakeUp(edict_t *unit) { creep_sleep_message(unit, A_CANCEL); }

/* Fix (#1406): CreateUnit runs this once the new unit stands. In 1.29.2 a creep made at night is asleep when
 * CreateUnit returns, so the camps a melee map makes in main() at 0:00 sleep (91 of Lost Temple's 101 units,
 * creep-sleep-init.j). Here it fell asleep on its first idle think, 0.2 s later. Only creation calls this: waking
 * stands the creep too, and the stand hook must not put it straight back to sleep. */
void G_UnitSleepIfNight(edict_t *unit) { creep_sleep_message(unit, A_IDLE); }

/* Fix (#1406): setting the clock to day wakes every sleeping creep inside the call, as 1.29.2's melee setup did:
 * right after MeleeStartingVisibility set 8:00, none of the camps main() had put to sleep slept. Here they woke on
 * their next think, a tick later. */
void G_WakeCreepsIfDay(void) {
    if (G_IsNight())
        return;
    FOR_LOOP(i, globals.num_edicts)
        if (g_edicts[i].inuse)
            creep_sleep_wake(g_edicts + i);
}
