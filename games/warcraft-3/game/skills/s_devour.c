/* Devour (Adev/ACdv): physical swallow, off-world victim and digest lifecycle.
 * A save-serialized identity thinker owns exactly one victim. It is independent
 * of ordinary Cargo Hold and of spell channels: the caster may fight and move
 * while digestion continues. */
#include "s_cargo_query.h"

#define DEVOUR_TICK_MS 1000 // milliseconds; Devour Cargo's (Advc) Dev2 is authored in hit points per second
#define ID_DEVOUR MAKEFOURCC('A','d','e','v')
#define ID_CREEP_DEVOUR MAKEFOURCC('A','C','d','v')
#define ID_DEVOUR_CARGO MAKEFOURCC('A','d','v','c')

/* Owner and target generation are captured by S_SpellIdentityThinker. */
static bool devour_link(edict_t const *thinker) {
    edict_t *caster = S_SpellChannelOwner(thinker);
    edict_t *victim = S_SpellChannelTarget(thinker);
    return thinker && thinker->think == devour_think && caster && victim &&
        (caster->aiflags & AI_DEVOURING) && (victim->aiflags & AI_DEVOURED);
}

static edict_t *devour_find(edict_t const *unit, bool by_owner) {
    if (!unit) return NULL;
    FOR_LOOP(i, globals.num_edicts) {
        edict_t *thinker = g_edicts + i;
        if (!thinker->inuse || thinker->think != devour_think || !devour_link(thinker)) continue;
        if (by_owner ? S_SpellChannelOwner(thinker) == unit : S_SpellChannelTarget(thinker) == unit)
            return thinker;
    }
    return NULL;
}

/* Who holds a swallowed unit, NULL for any other. */
static edict_t *devour_holder(edict_t const *victim) {
    edict_t *thinker = victim && (victim->aiflags & AI_DEVOURED) ? devour_find(victim, false) : NULL;
    return thinker ? S_SpellChannelOwner(thinker) : NULL;
}

/* What IsUnitInTransport and IsUnitLoaded see: 1.29.2 counts Devour's stomach as a hold too (load-events.j). */
edict_t *S_UnitHolder(edict_t const *unit) {
    edict_t *transport = S_CargoTransportForUnit(unit);
    return transport ? transport : devour_holder(unit);
}

bool S_DevourHasVictim(edict_t const *caster) {
    return caster && (caster->aiflags & AI_DEVOURING) && devour_find(caster, true);
}

/* The target is still a real edict and keeps owner, health and identity. Free
 * the thinker first so removing or killing either unit cannot release twice. */
static void devour_stop(edict_t *thinker, bool release) {
    edict_t *caster = S_SpellChannelOwner(thinker);
    edict_t *victim = S_SpellChannelTarget(thinker);
    if (caster) caster->aiflags &= ~AI_DEVOURING;
    if (victim) {
        victim->aiflags &= ~AI_DEVOURED;
        G_SetUnitFlag(victim, UNIT_FLAG_PAUSED, false);
        if (release && !M_IsDead(victim)) {
            vec2_t point, position;
            point = caster ? caster->s.origin2 : victim->s.origin2;
            if (!G_FindUnitUnstuckPosition(victim, &point, &position)) position = point;
            victim->s.origin2 = position;
            /* The swallowing caster may fly (dragons); the victim is ground-only. */
            victim->s.origin.z = CM_GetHeightAtPoint(position.x, position.y);
            victim->s.renderfx &= ~RF_HIDDEN;
            victim->svflags &= ~SVF_NOCLIENT;
            victim->s.flags &= ~EF_NOT_SELECTABLE;
            gi.LinkEntity(victim);
            if (victim->s.flags & EF_FOW_BLOCKER) G_FowMarkBlockersDirty();
            /* As S_CargoHolderGone's passengers: 1.29.2's Grunt got a stop from a killed and a removed Kodo. */
            S_CargoPublishStop(victim);
        } else {
            /* A fully digested victim must not leave an invisible, raisable
             * corpse behind after its normal death/event lifecycle. */
            victim->aiflags |= AI_CORPSE_NO_DECAY | AI_CORPSE_UNRAISABLE;
        }
        G_InvalidateUnitShortcutsForUnit(victim);
    }
    if (thinker->inuse) G_FreeEdict(thinker);
    if (caster) G_InvalidateCommands(G_GetPlayerClientByNumber(caster->s.player));
}

/* Called synchronously BEFORE the unit's death/removal mutates its identity.
 * The caster ejects a living victim; an explicitly killed/removed victim just
 * retires its digest thinker (it must never reappear on later caster death). */
void S_DevourUnitExit(edict_t *unit) {
    edict_t *thinker;
    if (!unit || !(unit->aiflags & (AI_DEVOURING | AI_DEVOURED))) return;
    if ((unit->aiflags & AI_DEVOURING) && (thinker = devour_find(unit, true)))
        devour_stop(thinker, true);
    if ((unit->aiflags & AI_DEVOURED) && (thinker = devour_find(unit, false)))
        devour_stop(thinker, false);
}

/* Damage is a universal digestion drain, not an attack or another cast. The
 * ordinary attack/ability damage path intentionally cannot reach off-world
 * victims; apply Dev2 directly and issue normal unit death attribution when
 * their life reaches zero.
 * Fix (#3181): the drain took the life unheard. 1.29.2 raises the victim's damage
 * event each second, 5.0 by the Kodo (buff-splash.j), and a trigger on it can
 * end the digestion or change the amount. */
void devour_think(edict_t *thinker) {
    edict_t *caster, *victim;
    float damage;
    uint32_t const now = G_Time();

    if (!thinker || !thinker->inuse) return;
    caster = S_SpellChannelOwner(thinker);
    victim = S_SpellChannelTarget(thinker);
    if (!devour_link(thinker) || M_IsDead(caster)) {
        devour_stop(thinker, victim && !M_IsDead(victim));
        return;
    }
    if ((int32_t)(now - thinker->freetime) < 0) return;
    /* Preserve the interval under late scheduling without catching up with
     * thousands of ticks in one frame after a pause or time jump. */
    thinker->freetime = now + DEVOUR_TICK_MS;
    damage = MAX(0.0f, thinker->wait); /* Advc Dev2, stored on thinker for save/load */
    if (damage <= 0.0f) return;
    uint32_t const serial = thinker->serial;
    damage = G_DispatchDamageEvent(&MAKE(jassDamageEvent_t, .target = victim, .source = caster, .damage = damage), false, false);
    if (damage <= 0.0f || thinker->serial != serial || !devour_link(thinker) || G_IsDeferredFree(victim)) return;
    if (victim->health.value > damage) {
        G_AddHealth(victim, -damage);
        return;
    }
    G_SetHealth(victim, 0.0f);
    /* The death hook retires this thinker and keeps the victim concealed. */
    unit_die(victim, caster);
}

/* The caster's Devour Cargo, or a map's alias of it; 0 without one. */
static uint32_t devour_cargo(edict_t const *caster) {
    uint32_t code = 0;
    if (caster->data.UnitAbilities && caster->data.UnitAbilities->abilList) {
        PARSE_LIST(caster->data.UnitAbilities->abilList, token, parse_segment) {
            code = 0;
            if (strlen(token) == 4) memcpy(&code, token, 4);
            if (code && G_AbilityCode(code) == ID_DEVOUR_CARGO) return code;
        }
    }
    FOR_LOOP(i, caster->unit_state ? ARRAY_COUNT(caster->unit_state->overrides.added) : 0)
        if ((code = caster->unit_state->overrides.added[i]) && G_AbilityCode(code) == ID_DEVOUR_CARGO) return code;
    return 0;
}

/* Whether Dev1, the "max creep level", counts for the unit: one of none of the four playable races, whoever owns it. */
static bool devour_level_counts(edict_t const *victim) {
    unitRace_t const race = WC3_RaceFromString(victim->data.UnitData ? victim->data.UnitData->race : NULL);
    return race != RACE_HUMAN && race != RACE_ORC && race != RACE_UNDEAD && race != RACE_NIGHTELF;
}

/* Fix (#3065): Dev1 counted for Neutral Hostile's units alone, and a caster without Devour Cargo swallowed a unit it had
 * no room for. 1.29.2 refuses level 6 creeps, naga and demons of any owner and takes a level 6 Mountain Giant of any
 * owner (devour-levels.j), and refuses every order of a Paladin given Devour alone (spell-order-targets.j). Its side
 * is the list's, `enemy,neutral`: a Neutral Passive Footman was refused and is swallowed there (spell-order-rest.j).
 * A unit a script has paused is taken like any other (load-events.j).
 * Fix (#3181): a Kodo given a cargo hold as well (Abun) still ate, and 1.29.2's refuses every order (buff-splash.j). */
static bool devour_valid(edict_t *caster, edict_t *victim, uint32_t code) {
    float max_level;
    uint32_t level;
    if (!caster || !victim || caster == victim || !S_SpellIsAliveTarget(caster) ||
        !S_SpellIsAliveTarget(victim) || G_UnitIsHero(victim) ||
        G_UnitIsStructure(victim) || G_UnitTargetType(victim) != TARG_GROUND ||
        victim->targtype == TARG_MECHANICAL || G_UnitHasFlag(victim, UNIT_FLAG_INVULNERABLE) ||
        unit_hasstatusstate(victim, WC3_STATUS_STATE_INVULNERABLE) ||
        (victim->s.renderfx & RF_HIDDEN) ||
        (victim->aiflags & (AI_DEVOURED | AI_SOUL_TRAPPED)) ||
        S_CargoTransportForUnit(victim) ||
        S_DevourHasVictim(caster) || (caster->aiflags & AI_DEVOURING) || !devour_cargo(caster) || S_CargoHoldAlias(caster) ||
        G_UnitAbilityLevel(victim, ID_DEVOUR) || G_UnitAbilityLevel(victim, ID_CREEP_DEVOUR) ||
        !S_SpellAllowsTarget(code, caster, victim)) return false;
    level = S_SpellLevel(caster, code);
    max_level = S_SpellData(code, level, 1); /* Dev1 */
    return max_level <= 0.0f || !devour_level_counts(victim) || (victim->data.UnitBalance && victim->data.UnitBalance->level <= max_level);
}

/* Fix (#1753): 1.29.2 digests by the caster's Devour Cargo (Advc, or an alias of it) DataB, not by Devour's own row,
 * which authors only Dev1: Advc Dev2 set to 2 drained a Ghoul 2/s, Adev Dev1 set to 2 left it at 5 (devour-digest.j).
 * This read Adev's absent DataB, so a stock Kodo never hurt what it swallowed. Every stock devourer carries Advc. */
static float devour_drain(edict_t const *caster) {
    uint32_t const code = devour_cargo(caster);
    if (code) return S_SpellData(code, S_SpellLevel(caster, code), 2);
    fprintf(stderr, "Devour: %s has no Devour Cargo (Advc); its victim is not digested\n", GetClassName(caster->class_id));
    return 0.0f;
}

static bool devour_start(edict_t *caster, edict_t *victim, uint32_t code) {
    edict_t *thinker;
    if (!devour_valid(caster, victim, code) ||
        !S_SpellTargetInRange(caster, victim, S_SpellRange(code, S_SpellLevel(caster, code)))) return false;
    thinker = S_SpellIdentityThinker(caster, code, victim);
    if (!thinker) return false;
    thinker->think = devour_think;
    /* Fix (#1753): 1.29.2 drains at the swallow, then each second (a Ghoul 340 to 330 within 2 s of the order,
     * devour-digest.j); this waited a tick first and stayed 5 life behind. */
    thinker->freetime = G_Time();
    thinker->wait = MAX(0.0f, devour_drain(caster)); /* Advc Dev2: HP/s */
    S_SpellCancelChannel(victim);
    G_ClearActiveUnitOrder(victim);
    G_ClearUnitOrderQueue(victim);
    victim->goalentity = victim->combatentity = NULL;
    if (victim->orders) victim->orders->resource_goal = NULL;
    unit_stand(victim);
    caster->aiflags |= AI_DEVOURING;
    victim->aiflags |= AI_DEVOURED;
    G_SetUnitFlag(victim, UNIT_FLAG_PAUSED, true);
    victim->s.renderfx |= RF_HIDDEN;
    victim->svflags |= SVF_NOCLIENT;
    victim->s.flags |= EF_NOT_SELECTABLE;
    if (victim->s.flags & EF_FOW_BLOCKER) G_FowMarkBlockersDirty();
    gi.UnlinkEntity(victim);
    FOR_LOOP(i, game.max_clients) {
        gameClient_t *client = game.clients + i;
        if (!client->connected || !(victim->selected & G_ClientSelectionMask(client))) continue;
        G_DeselectEntity(client, victim);
        G_SyncClientSelection(client);
    }
    victim->selected = 0;
    G_InvalidateUnitShortcutsForUnit(victim);
    G_InvalidateCommands(G_GetPlayerClientByNumber(caster->s.player));
    S_CargoPublishLoaded(victim, caster);
    return true;
}

BZ_ABILITY_PROC(CAbilityDevour) {
    if (!call || !call->item) return false;
    switch (msg) {
    case A_VALIDATE:
        return call->target && call->target->type == SPELL_TARGET_UNIT &&
            devour_valid(ent, call->target->entity, call->item->code);
    case A_EXECUTE:
        return call->target && call->target->type == SPELL_TARGET_UNIT &&
            devour_start(ent, call->target->entity, call->item->code);
    default:
        return CAbilitySimpleSpell(ent, msg, call);
    }
}
