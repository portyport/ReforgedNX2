#include "s_skills.h"

/* Whether caster and target of a hit are still the units they were: a trigger on it can remove either or reuse its
 * slot before the spell resumes (#1788). */
static bool touch_pair_stands(edict_t *target, uint32_t target_serial, edict_t *caster, uint32_t source_serial) {
    return caster->inuse && caster->serial == source_serial && !G_IsDeferredFree(caster) &&
           target->serial == target_serial && !G_IsDeferredFree(target) && S_SpellIsAliveTarget(target);
}

/* The zero-damage event alone, with no damage to mitigate, no alert and no answer: what a buff raises as it ends and
 * what some raise once they lie (#1788). False when the spell cannot go on (touch_pair_stands). */
bool S_DisableEvent(edict_t *target, edict_t *caster) {
    uint32_t const source_serial = caster->serial, target_serial = target->serial;
    jassDamageEvent_t event = { .target = target, .source = caster, .damage_type = 14u /* DAMAGE_TYPE_MAGIC */ };
    (void)G_DispatchDamageEvent(&event, false, false);
    return touch_pair_stands(target, target_serial, caster, source_serial);
}

/* Fix (#3103, #3120): a spell aimed at a unit whose owner does not share spells with the caster first hits it for
 * nothing in 1.29.2 (buff-events.j, buff-splash.j): the owner is alerted, EVENT_UNIT_DAMAGED reads 0 by the caster
 * before the buff is on and before the spell's own damage, and the unit and its friends go for the caster. Ours raised
 * the event for five spells alone, and no buff alerted anyone or was answered. A player who is only passive to the
 * caster's gets the event too, so a Heal there raises one; an ally's and one's own units get nothing.
 * False when the spell cannot go on (touch_pair_stands). */
bool S_SpellTouch(edict_t *target, edict_t *caster) {
    uint32_t const source_serial = caster->serial, target_serial = target->serial;
    if (!target->unit_state || M_IsDead(target) || S_SharesSpells(caster, target)) return true;
    S_ScriptDamageTarget(target, &MAKE(scriptDamage_t, .source = caster, .dtype = 14u /* DAMAGE_TYPE_MAGIC */), 0);
    return touch_pair_stands(target, target_serial, caster, source_serial);
}

/* The alert and the zero of S_SpellTouch for a spell that holds its target where it is, a net, Entangling Roots or a
 * Purge. S_SpellHoldAnswer follows once the hold lies. Fix (#2139): the unit answered before it. A worker was given
 * `move` as the net fell and ran from the caster when it was free, and a fighter kept its eyes on a caster it could not
 * reach. 1.29.2's do neither (input-held-cards.j, input-held-clicks.j, net-acquire.j). */
bool S_SpellHoldTouch(edict_t *target, edict_t *caster) {
    if (!target->unit_state || M_IsDead(target) || S_SharesSpells(caster, target)) return true;
    G_WC3_AttackAlert(target, caster);
    return S_DisableEvent(target, caster);
}

void S_SpellHoldAnswer(edict_t *target, edict_t *caster) {
    if (S_SpellIsAliveTarget(target) && !G_IsDeferredFree(target) && caster->inuse && !G_IsDeferredFree(caster) &&
        !S_SharesSpells(caster, target)) S_SpellHitAnswer(target, caster);
}

static bool touch_holds(ability_t const *spell) {
    return spell->proc == CAbilityEntanglingRoots || spell->proc == CAbilityPurge;
}

/* S_SpellTouch as a spell aimed at a unit takes effect, but for the spells whose handler asks for it where the spell
 * lands, the arrows, whose cast is an attack, and Chain Lightning and the two waves, which raise no zero
 * (buff-events.j, buff-splash.j). Channel raises it too, so a map's dummy spell does. S_SpellCastAnswer follows the
 * effect. */
bool S_SpellCastTouch(ability_t const *spell, edict_t *target, edict_t *caster) {
    static abilityProc_t const own[] = {
        CAbilityThunderBolt, CAbilityFireBolt, CAbilityStormBoltCampaign, CAbilityDeathCoil, CAbilityAcidBomb,
        CAbilityTransmute, CAbilityShadowStrike, CAbilityDrunkenHaze, CAbilityDrunkenHazeCampaign, CAbilityEnsnare,
        CAbilityWeb, CAbilityPossession, CAbilityFrostNova, CAbilityChainLightning, CAbilityShockwave,
        CAbilityCarrionSwarm,
    };
    static abilityProc_t const twice[] = { CAbilityAntiMagicShell, CAbilityParasiteCampaign, CAbilityPurge };
    FOR_LOOP(i, sizeof(own) / sizeof(*own)) if (spell->proc == own[i]) return true;
    if (spell->flags & AB_TOGGLE) return true;
    bool const foe = S_SpellIsEnemy(caster, target);
    if (!(touch_holds(spell) ? S_SpellHoldTouch(target, caster) : S_SpellTouch(target, caster))) return false;
    /* These three raise a second zero at a foe, still without the buff; at a unit of an only passive player one. */
    FOR_LOOP(i, foe ? sizeof(twice) / sizeof(*twice) : 0)
        if (spell->proc == twice[i]) return S_DisableEvent(target, caster);
    return true;
}

void S_SpellCastAnswer(ability_t const *spell, edict_t *target, edict_t *caster) {
    if (touch_holds(spell)) S_SpellHoldAnswer(target, caster);
}

void S_DisableSource(heroabilitystatus_t *status, edict_t *caster, uint32_t ability) {
    if (!status) return;
    status->source = caster;
    status->source_spawn_time = caster->spawn_time;
    status->source_ability = ability;
}

/* The caster whose zero closes a buff that runs out by itself, NULL for a buff that ends silently. Fix (#3103): the
 * spells that take the unit out of the fight have one in 1.29.2 (buff-expiry.j), every form of them; ours knew the
 * stock Storm Bolt, War Stomp, Banish and Hex alone. Slow, Curse, Cripple, Faerie Fire, Ensnare, Unholy Frenzy,
 * Lightning Shield, Anti-magic Shell, Parasite, Frost Nova, Howl of Terror, Silence, Soul Burn, Shadow Strike, Acid
 * Bomb and Drunken Haze end without. */
edict_t *S_StatusExpirySource(heroabilitystatus_t const *status) {
    static abilityProc_t const closing[] = {
        CAbilityThunderBolt, CAbilityFireBolt, CAbilityStormBoltCampaign, CAbilityStomp, CAbilityWarStompCampaign,
        CAbilityBanish, CAbilityHex, CAbilitySleep, CAbilityEntanglingRoots, CAbilityCyclone, CAbilityPurge,
    };
    if (!status->source_ability) return NULL;
    if (status->source_ability == MAKEFOURCC('A','U','i','m'))
        return G_IsDeferredFree(status->source) ? NULL : S_SpellStatusSource(status);
    ability_t const *ability = S_SpellAbilityForCode(status->source_ability);
    FOR_LOOP(i, ability ? sizeof(closing) / sizeof(*closing) : 0)
        if (ability->proc == closing[i]) return S_SpellStatusSource(status);
    return NULL;
}

/* The closing zero itself; a Cyclone ends with two in 1.29.2 (buff-expiry.j). */
void S_StatusClosingEvent(edict_t *ent, edict_t *source, uint32_t ability) {
    ability_t const *spell = S_SpellAbilityForCode(ability);
    if (S_DisableEvent(ent, source) && spell && spell->proc == CAbilityCyclone) S_DisableEvent(ent, source);
}
