#include "g_local.h"
#include "skills/s_skills.h"
#include "skills/s_channel_end.h"
#include "script/construction_events.h"
#include "script/unit_state_death.h"
#include "units/ability_ranks.h"
#include "units/bare_order.h"
#include "units/buff_states.h"
#include "units/construction_cancel.h"
#include "units/construction_finish.h"
#include "units/corpse_decay.h"
#include "units/death_timing.h"
#include "units/ghost_draw.h"
#include "units/hero_death.h"
#include "units/hero_level.h"
#include "units/hero_morph.h"
#include "units/income.h"
#include "units/moving_building.h"
#include "units/point_order.h"
#include "units/script_order.h"
#include "units/stock.h"
#include "units/unit_form.h"
#include "units/upgrade_effect.h"
#include "units/upgrade_progress.h"
#include "core/g_event_order.h"
#ifdef WC3_SC2API
#include "sc2api/sc2api_server.h"
#endif

void unit_cooldown(edict_t *self);
void unit_stand(edict_t *self);
bool G_UnitIsHero(edict_t const *ent);

#define MODIFIER_FAMILY_SLOTS 128 // power of two; far above the strongest-only families one unit has in one channel
#define WORLD_EDGE_CELL 32.0f // world units; one pathing cell, how far inside the upper world bound 1.29.2 puts a unit
/* Visits the occupied status slots of state (non-NULL) in index order, as a scan of all MAX_UNIT_STATUSES did: most
 * units carry no status, and their per-tick lookups (Soul Burn, armor, modifiers) were a tenth of the tick (#2144). */
#define FOR_EACH_STATUS(state, i) \
    for (uint32_t occ_ = unit_status_occupied_mask(state), i = 0; \
         occ_ && (i = (uint32_t)__builtin_ctz(occ_), occ_ &= occ_ - 1, true);)

/* One strongest-only family while unit_status_modifier_total resolves a channel. */
typedef struct {
    uint32_t family, policy;
    float value;
    bool used;
} modifierFamily_t;

void ai_birth2(edict_t *self) {
    unit_runwait(self, unit_stand);
}

static umove_t unit_move_birth = { "birth", ai_birth, unit_stand };
static umove_t unit_move_stand = { "stand", ai_stand, unit_stand };
static umove_t unit_move_stand_ready = { "stand ready", ai_stand, unit_stand };

void unit_entercombat(edict_t *self, edict_t *target) {
    if (!self || !target || target == self || M_IsDead(self) || M_IsDead(target)) {
        return;
    }
    self->combatentity = target;
}

void unit_leavecombat(edict_t *self) {
    if (self) {
        self->combatentity = NULL;
    }
}

bool unit_affectingcombat(edict_t *self) {
    if (!self || M_IsDead(self)) {
        return false;
    }
    if (!self->combatentity ||
        !self->combatentity->inuse ||
        M_IsDead(self->combatentity)) {
        self->combatentity = NULL;
        return false;
    }
    return true;
}

static void unit_prepare_stand(edict_t *self) {
    /* Losing an attack target used to orphan a tower's hidden trainee. */
    if (!G_StructureHasTrainingQueue(self)) self->build = NULL;
    self->s.renderfx &= ~RF_NO_UBERSPLAT;
    self->s.ability = 255;
    G_FreeMovement(self);
}

/* Let a persistent ability claim the stand transition before the generic idle move is installed. */
static void unit_install_stand_move(edict_t *self) {
    if (S_UnitAbilityEvent(self, A_UNIT_STAND)) return;
    /* The stand loop of a channelling caster keeps the channel's order current (unit_stand_channel); the channel's own
     * end stands the caster again with the channel gone (S_SpellEndChannel). A caster that stands inside a morph's hold
     * (its Morph animation ran out) keeps the morph's order too, as 1.29.2 kept it to the end of Dur (#1382); the hold's
     * end ends it (spell_hold_end). */
    if (!S_SpellIsChanneling(self) && !(G_GetCurrentOrderId(self) && S_SpellIsHeld(self))) G_EndCurrentOrder(self);
    /* Fix (#1486): a channelling caster's stand loop keeps the stand it has. Life Drain's first pulse put its caster in
     * combat, so the loop's end swapped stand for stand ready, and that move change (A_MOVE_LEAVE) cut the channel 1.3 s
     * after EFFECT; 1.29.2's Dark Ranger drained on. */
    unit_setmove(self, S_SpellIsChanneling(self) && self->currentmove && self->currentmove->think == ai_stand
                 ? self->currentmove : unit_affectingcombat(self) ? &unit_move_stand_ready : &unit_move_stand);
}

void unit_stand_no_queue(edict_t *self) {
    if (!self || (self->svflags & SVF_DEADMONSTER)) return;
    unit_prepare_stand(self);
    unit_install_stand_move(self);
}

/* A channel's caster stands under the order it carries out (spell_begin_channel): the order stays current and no queued
 * order starts, as 1.29.2's GetUnitCurrentOrder read the channel's order to its end (#1361). */
void unit_stand_channel(edict_t *self) {
    if (!self || (self->svflags & SVF_DEADMONSTER)) return;
    unit_prepare_stand(self);
    unit_setmove(self, unit_affectingcombat(self) ? &unit_move_stand_ready : &unit_move_stand);
}

void unit_stand(edict_t *self) {
    if (!self || (self->svflags & SVF_DEADMONSTER)) return;
    /* Reaching stand is the common completion edge for Move, direct Attack,
     * Repair, Harvest, and several cast behaviors. Retire transient state first,
     * then let a pending Shift order become authoritative before installing the
     * idle/default stand behavior. */
    unit_prepare_stand(self);
    if (G_UnitStartNextQueuedOrder(self)) return;
    if (G_ResumePatrolContinuation(self)) return;
    unit_install_stand_move(self);
}

/* All runtime unit-health changes pass here so intrinsic ability levels transition exactly once. */
void G_SetHealth(edict_t *ent, float value) {
    uint8_t const old = compress_stat(&ent->health);
    float const old_value = ent->health.value;
    uint8_t next;
    ent->health.value = value;
    next = compress_stat(&ent->health);
    if (old_value != value) {
        uint32_t const registry_high_water = G_EventRegistryHighWater();
        for (uint32_t word = 0; word < (registry_high_water + 63) / 64; ++word) {
            uint64_t events = level.events.game_state_event_mask[word];
            while (events) {
                uint32_t const event_index = word * 64 + (uint32_t)__builtin_ctzll(events);
                event_t *evt = &level.events.handlers[event_index];
                events &= events - 1;
                if (G_EventSubjectIsCurrent(evt) && evt->subject == ent && evt->state == WC3_UNIT_STATE_LIFE &&
                    !G_LimitMatches(evt->limitop, old_value, evt->limitval) &&
                    G_LimitMatches(evt->limitop, value, evt->limitval))
                    G_PublishEventResponse(ent, EVENT_GAME_STATE_LIMIT, evt);
            }
        }
    }
    if (G_UnitIsStructure(ent) && (old != next || value <= 0.0f))
        S_RefreshAbilityLevel(ent, FindAbilityByClassname("Afih"));
}

void G_AddHealth(edict_t *ent, float value) { G_SetHealth(ent, MIN(ent->health.max_value, ent->health.value + value)); }

static void unit_apply_health_cap_delta(edict_t *ent, float amount, float *ledger) {
    float old_max, fraction;
    if (!ent || amount == 0.0f) return;
    old_max = MAX(1.0f, ent->health.max_value);
    fraction = ent->health.value / old_max;
    *ledger += amount;
    ent->health.max_value = MAX(1.0f, ent->health.max_value + amount);
    G_SetHealth(ent, ent->health.max_value * fraction);
    G_InvalidateUnitInfoPanel(ent);
}

/* The owner's handicap multiplier on hit points (GlobalStrings HANDICAP_TIP: "Units for this player will have their
 * maximum hit points adjusted by this percentage"). Neutral and unowned units have none. */
float G_UnitHandicap(edict_t const *ent) {
    return ent->s.player < game.max_clients ? game.clients[ent->s.player].jass.handicap : 1.0f;
}

/* The handicap's share of hit points from the unit type, a Hero's strength over its base or an upgrade, rounded to
 * whole hit points as 1.29.2 does when it applies them (835 at 75% is 626, at 50% 418); items and abilities add
 * whole (docs/games/warcraft-3/game-difficulty.md, "Player handicap"). */
float G_HandicapLife(edict_t const *ent, float amount) { return roundf(amount * G_UnitHandicap(ent)); }

/* SetPlayerHandicap: the player's living units take the new share of their type's hit points at once and keep their
 * life fraction; units spawned later get it from SP_SpawnUnit, Heroes from G_RecomputeHeroStats. */
void G_SetPlayerHandicap(gameClient_t *client, float value) {
    float const old = client->jass.handicap;
    float scaled = 0.0f; /* unit_apply_health_cap_delta's ledger; the handicap share is not a bonus */
    client->jass.handicap = value;
    if (value == old)
        return;
    FILTER_EDICTS(ent, ent->inuse && ent->s.player == client->ps.number && (ent->svflags & SVF_MONSTER) &&
                       ent->data.UnitBalance && ent->health.value > 0.0f) {
        if (G_UnitIsHero(ent)) G_RecomputeHeroStats(ent);
        else unit_apply_health_cap_delta(ent, G_HandicapLife(ent, ent->data.UnitBalance->maxHealth) - roundf(ent->data.UnitBalance->maxHealth * old), &scaled);
    }
}

void G_ApplyPermanentMaxHealthBonus(edict_t *ent, float amount) {
    if (ent) unit_apply_health_cap_delta(ent, amount, &ent->unit_state->permanent_health_bonus);
}

void G_ApplyTemporaryMaxHealthBonus(edict_t *ent, float amount) {
    if (ent) unit_apply_health_cap_delta(ent, amount, &ent->unit_state->temporary_health_bonus);
}

void G_ApplyTemporaryMaxManaBonus(edict_t *ent, float amount) {
    float old_max, fraction;
    if (!ent || amount == 0.0f) return;
    old_max = MAX(1.0f, ent->mana.max_value);
    fraction = ent->mana.value / old_max;
    ent->unit_state->temporary_mana_bonus += amount;
    ent->mana.max_value = MAX(0.0f, ent->mana.max_value + amount);
    /* A mana-cap modifier must preserve a Siphon overcharge ratio, rather
     * than converting the excess into a permanent maximum. */
    ent->mana.value = ent->mana.max_value * MIN(WC3_MANA_OVERCHARGE_LIMIT, MAX(0.0f, fraction));
    G_InvalidateUnitInfoPanel(ent);
}

static void unit_apply_armor_delta(edict_t *ent, float amount, float *ledger) {
    if (!ent || amount == 0.0f) return;
    *ledger += amount;
    ent->unit_state->armor_value += amount;
    G_InvalidateUnitInfoPanel(ent);
}

void G_ApplyPermanentArmorBonus(edict_t *ent, float amount) {
    if (ent) unit_apply_armor_delta(ent, amount, &ent->unit_state->permanent_armor_bonus);
}

void G_ApplyTemporaryArmorBonus(edict_t *ent, float amount) {
    if (ent) unit_apply_armor_delta(ent, amount, &ent->unit_state->temporary_armor_bonus);
}

void G_ApplyPermanentAttackDamageBonus(edict_t *ent, float amount) {
    if (!ent || amount == 0.0f) return;
    if (ent->unit_state->attack1.numberOfDice) {
        ent->unit_state->attack1.permanentDamageBonus += amount;
        ent->unit_state->attack1.damageBase = (uint32_t)MAX(0, (int32_t)ent->unit_state->attack1.damageBase + (int32_t)amount);
    }
    if (ent->unit_state->attack2.numberOfDice) {
        ent->unit_state->attack2.permanentDamageBonus += amount;
        ent->unit_state->attack2.damageBase = (uint32_t)MAX(0, (int32_t)ent->unit_state->attack2.damageBase + (int32_t)amount);
    }
    G_InvalidateUnitInfoPanel(ent);
}

void G_ApplyTemporaryAttackDamageBonus(edict_t *ent, float amount) {
    if (!ent || amount == 0.0f) return;
    ent->unit_state->attack1.temporaryDamageBonus += amount;
    ent->unit_state->attack2.temporaryDamageBonus += amount;
    G_InvalidateUnitInfoPanel(ent);
}

static bool unit_is_raisable_corpse(edict_t const *ent, bool stored) {
    UnitData_t const *data;
    if (!ent || !ent->inuse || !(ent->svflags & SVF_MONSTER) ||
        !(ent->svflags & SVF_DEADMONSTER) || !M_IsDead(ent) ||
        (ent->aiflags & (AI_CORPSE_UNRAISABLE | AI_CORPSE_RESERVED))) return false;
    if (!!(ent->aiflags & AI_CORPSE_IN_CARGO) != stored) return false;
    data = ent->data.UnitData ? ent->data.UnitData : G_UnitData(ent->class_id);
    return data && (data->deathType & UNIT_DEATH_TYPE_RAISE) != 0;
}

bool G_UnitIsRaisableCorpse(edict_t const *ent) { return unit_is_raisable_corpse(ent, false); }
bool G_UnitIsRaisableStoredCorpse(edict_t const *ent) { return unit_is_raisable_corpse(ent, true); }
int32_t G_CorpseUnitLevel(edict_t const *ent) {
    UnitBalance_t const *balance = ent ? ent->data.UnitBalance : NULL;
    if (!balance && ent) balance = G_UnitBalance(ent->class_id);
    return balance ? balance->level : 0;
}

/* Corpse revival keeps handle identity while retiring every death-state owner.
 * Permanent revival restores ordinary corpse/food policy; temporary raised
 * summons deliberately remain outside food accounting and cannot create a new
 * raisable corpse when their timed life later ends. */
static void revive_corpse_state(edict_t *ent, float life_fraction, bool temporary_summon) {
    if (!ent) return;
    ent->svflags &= ~SVF_DEADMONSTER; ent->s.flags &= ~EF_NOT_SELECTABLE;
    ent->aiflags &= ~AI_HOLD_FRAME; ent->s.renderfx &= ~(RF_HIDDEN | RF_NO_SHADOW);
    /* The death animation may be held independently of the corpse state. */
    G_SetUnitFlag(ent, UNIT_FLAG_ANIMATION_OVERRIDE, false);
    ent->combatentity = ent->goalentity = ent->orders->resource_goal = NULL;
    ent->wait = 0; G_ClearUnitOrderQueue(ent);
    ent->aiflags &= ~(AI_CORPSE_RESERVED | AI_CORPSE_IN_CARGO);
    if (temporary_summon) ent->aiflags |= AI_CORPSE_UNRAISABLE | AI_CORPSE_NO_DECAY;
    else ent->aiflags &= ~(AI_CORPSE_UNRAISABLE | AI_CORPSE_NO_DECAY);
    G_SetHealth(ent, ent->health.max_value * MAX(0.0f, MIN(1.0f, life_fraction)));
    if (!temporary_summon) G_ActivateUnitFood(ent);
    unit_stand(ent); gi.LinkEntity(ent);
}

void G_ReviveCorpse(edict_t *ent, float life_fraction) {
    revive_corpse_state(ent, life_fraction, false);
}

void G_ReviveCorpseAsSummon(edict_t *ent, float life_fraction) {
    revive_corpse_state(ent, life_fraction, true);
}

/* Roll each authored bounty die independently using the game-side RNG.
 * Invalid dice/sides do not replace the fixed base portion. */
static int32_t G_RollBounty(int32_t base, int32_t dice, int32_t sides) {
    int64_t amount = MAX(0, base);
    if (dice > 0 && sides > 0) {
        /* Cap pathological custom-map values without signed overflow or unbounded work. */
        dice = MIN(dice, 1024);
        FOR_LOOP(i, (uint32_t)dice) {
            amount += 1 + G_Rand() % sides;
            if (amount >= INT32_MAX / 100) return INT32_MAX / 100;
        }
    }
    return (int32_t)MIN(amount, INT32_MAX / 100);
}

/* Rolls the bounty that `victim` pays `killer`, before upkeep. False, with `gold` and `lumber` as they were, if none. */
bool G_KillBounty(edict_t const *victim, edict_t const *killer, int32_t *gold, int32_t *lumber) {
    gameClient_t const *victim_owner, *recipient;

    if (!victim || !killer || killer == victim || !victim->data.UnitBalance ||
        killer->s.player >= MAX_PLAYERS || victim->s.player >= MAX_PLAYERS ||
        killer->s.player == victim->s.player ||
        (victim->aiflags & AI_ILLUSION)) return false;
    if (G_PlayerTreatsPlayerAsAlly(killer->s.player, victim->s.player)) return false;

    victim_owner = G_GetPlayerClientByNumber(victim->s.player);
    recipient = G_GetPlayerClientByNumber(killer->s.player);
    if (!victim_owner || !recipient || victim_owner->ps.number != victim->s.player ||
        recipient->ps.number != killer->s.player ||
        !victim_owner->ps.stats[PLAYERSTATE_GIVES_BOUNTY]) return false;
    if (victim->runtime.flags & UNIT_BALANCE_RESTATED) {
        /* A map script restated this unit's bounty (Reforged unit fields). */
        *gold = G_RollBounty(victim->runtime.bounty[0].base, victim->runtime.bounty[0].dice, victim->runtime.bounty[0].sides);
        *lumber = G_RollBounty(victim->runtime.bounty[1].base, victim->runtime.bounty[1].dice, victim->runtime.bounty[1].sides);
    } else {
        UnitBalance_t const *bal = victim->data.UnitBalance;
        *gold = G_RollBounty(bal->goldBountyBase, bal->goldBountyDice, bal->goldBountySides);
        *lumber = G_RollBounty(bal->lumberBountyBase, bal->lumberBountyDice, bal->lumberBountySides);
    }
    return true;
}

/* Exposed for combat regression coverage. The real death hook calls this
 * once, guarded by unit_die()'s SVF_DEADMONSTER early exit. */
void G_AwardKillBounty(edict_t *victim, edict_t *killer) {
    int32_t gold, lumber;

    if (!G_KillBounty(victim, killer, &gold, &lumber)) return;
    /* Presentation-only coin model, visible only to the beneficiary. 1.29.2 plays it once for any payout, a lumber
     * one too (#2903, bounty-effect.j); only gold spawned it. */
    edict_t *effect = gold <= 0 && lumber <= 0 ? NULL :
        G_SpawnModelEffect("UI\\Feedback\\GoldCredit\\GoldCredit.mdl", &victim->s.origin2, NULL, NULL, true);
    /* #2139: upkeep taxes a bounty in 1.29.2 (60 gold paid 42 at Low and 24 at High Upkeep, upkeep-gains.j), but no
     * counter of gathered gold moves and the text still says "+60" (input-gain-text.j). Ours paid it in full. */
    G_CreditTaxedGain(G_GetPlayerByNumber(killer->s.player), PLAYERSTATE_RESOURCE_GOLD, gold);
    G_CreditTaxedGain(G_GetPlayerByNumber(killer->s.player), PLAYERSTATE_RESOURCE_LUMBER, lumber);
    G_BountyGainEvent(victim, killer->s.player, PLAYERSTATE_RESOURCE_GOLD, gold);
    G_BountyGainEvent(victim, killer->s.player, PLAYERSTATE_RESOURCE_LUMBER, lumber);
    if (effect) {
        effect->s.player = killer->s.player;
        effect->svflags |= SVF_OWNER_ONLY;
    }
}

/* Summoned spirit/beast death uses a magical one-shot effect.
 * Resolve art in the WC3 game module, never through a renderer rawcode table.
 * Prefer the buff's EffectArt and fall back to the summoned unit's SpecialArt,
 * which also covers stock/custom maps with no usable buff effect. */
void G_SpawnSummonMagicalEffect(edict_t *self) {
    AbilityData_t const *ability;
    cstring_t buff, art = NULL;
    UnitProfile_t const *profile;
    edict_t *effect;
    uint32_t id, level;

    if (!self || !self->summon_ability) return;
    level = self->owner && self->owner->inuse
        ? G_UnitAbilityLevel(self->owner, self->summon_ability) : 0;
    if (!level) level = 1;
    buff = G_AbilityLevel(self->summon_ability, level)->buffID;
    ability = G_AbilityData(self->summon_ability);
    if ((!buff || !*buff) && ability->code && ability->code != self->summon_ability)
        buff = G_AbilityLevel(ability->code, level)->buffID;
    if (buff && strlen(buff) >= 4) {
        id = MAKEFOURCC(buff[0], buff[1], buff[2], buff[3]);
        art = G_AbilityEffectArt(id, WC3_EFFECT_EFFECT, 0);
    }
    profile = self->data.UnitProfile ? self->data.UnitProfile : G_UnitProfile(self->class_id);
    if (!art || !*art) art = profile ? profile->specialArt : NULL;
    effect = G_SpawnModelEffect(art, &self->s.origin2, NULL, NULL, true);
    if (effect) {
        /* A point effect should use the summon's true Z (including bridges),
         * not the terrain-sampled ground height at the same XY. */
        effect->s.origin = self->s.origin;
        G_InheritUnitTeamColor(effect, self);
    }
}

/* Explode Unit uses the unit's own SpecialArt, not the summoning ability's
 * BuffID/EffectArt. An absent art field still results in a corpse-free death. */
static void unit_spawn_script_explosion(edict_t *self) {
    UnitProfile_t const *profile = self->data.UnitProfile ? self->data.UnitProfile : G_UnitProfile(self->class_id);
    edict_t *effect;
    if (!profile || !profile->specialArt || !*profile->specialArt) return;
    effect = G_SpawnModelEffect(profile->specialArt, &self->s.origin2, NULL, NULL, true);
    if (effect) {
        effect->s.origin = self->s.origin;
        G_InheritUnitTeamColor(effect, self);
    }
}

void unit_die(edict_t *self, edict_t *attacker) {
    cargo_t *hold = G_GetCargo(self);
    mineOverlay_t *ovl = G_GetMineOverlay(self);
    gameClient_t *owner;
    uint32_t selected_mask;
    bool summon_explodes, script_explodes, phoenix_to_egg;

    if (!self || (self->svflags & SVF_DEADMONSTER)) return;
    S_LocustSwarmCancelForCaster(self);
    S_LavaSpawnRelease(self);
    G_DeathAtSite(self);
#ifdef WC3_SC2API
    WC3_SC2API_RecordDeath(self);
#endif
    S_DevourUnitExit(self);
    G_ClearActiveUnitOrder(self);
    selected_mask = self->selected;
    summon_explodes = (self->aiflags & AI_SUMMON_EXPLODES_ON_DEATH) != 0;
    script_explodes = (self->aiflags & AI_SCRIPT_EXPLODED) && G_UnitBlowsUp(self);
    phoenix_to_egg = !(self->aiflags & AI_SCRIPT_EXPLODED) && self->class_id == MAKEFOURCC('h','p','h','x') &&
                     G_UnitAbilityLevel(self, MAKEFOURCC('A','p','h','x')) != 0;
    S_AvatarExpire(self);
    /* A dead polymorphed unit must not later restore as a living unit when its
     * timed buff expires.  Keep the death presentation chosen at the time of
     * death, but retire the reversible morph contract immediately. */
    G_FreePolymorph(self);
    G_ClearUnitOrderQueue(self);
    G_SetHealth(self, 0.0f);
    S_TinkerOnDeath(self);
    /* Fix (#1989): 1.29.2 read GetUnitCurrentOrder 0 on a killed unit, already inside its death event (dead-order.j);
     * the unit kept the order it died with, so a dead Peasant read its build order's rawcode. */
    channelEnd_t end;
    bool const cut = S_TakeChannelEnd(self, &end);
    if (!cut) G_EndCurrentOrder(self);
    /* Marks belong to their applying abilities, even when another unit lands the killing blow. */
    unit_statusdeath(self);
    /* Construction owns Repair workers and a self-linked HUD queue marker.
     * Tear that state down before generic production/revival death cleanup.
     * A structure upgrade is the same edict rather than a queued child; death
     * abandons it without the player-cancel refund. */
    if (G_BuildingUpgradeActive(self)) G_StopBuildingUpgrade(self, false);
    if (G_GetConstruction(self)) G_StopConstruction(self);
    else if (self->build == self) {
        G_SetConstructionLoopSound(self, false);
        /* Legacy construction uses a self-link as a marker, not a production
         * queue. Clear it before generic death cleanup walks build links. */
        self->build = NULL;
    }
    if ((ovl && ovl->parent) || self->think == blight_mine_think) S_MineOverlayRelease(self);
    if (S_AcolyteHarvestIsActive(self)) S_AcolyteHarvestRelease(self);
    S_CargoReleaseUnit(self);
    if (G_UnitHasFlag(self, UNIT_FLAG_TRAINING)) G_ClearTrainingQueueFood(self);
    else { G_CancelHeroRevives(self); G_CancelTrainingQueue(self, true); }
    G_ClearUnitFood(self);
    if (G_UnitIsHero(self)) { /* Death starts a fresh revival lifecycle on the persistent Hero record. */
        revival_t *revival = G_AddRevival(self);
        *revival = (revival_t){ .component = revival->component };
    }
    unit_leavecombat(self);
    G_UnitDeathClearActiveState(self);
    self->selected = 0;
    self->s.flags |= EF_NOT_SELECTABLE;
    self->s.renderfx |= RF_NO_SHADOW; /* 1.29.2 takes the shadow with the killing blow; a revival gives it back (#2764) */
    self->aiflags &= ~AI_HOLD_FRAME;
    /* Models without a Death clip hide on death while keeping authored corpse lifetime (1.29.2, #2803/#2798). */
    bool const no_death_clip = !summon_explodes && !script_explodes && !phoenix_to_egg && G_UnitLacksDeathClip(self);
    unit_setmove(self, (summon_explodes || script_explodes || phoenix_to_egg) ? &unit_move_decay_remove : &unit_move_death);
    /* Warsmash advances the render Death animation after KillUnit even when
     * the simulation unit is paused by a cinematic. Keep the explicit frame
     * override active until the death move reaches its decay transition. */
    G_SetUnitFlag(self, UNIT_FLAG_ANIMATION_OVERRIDE, true);
    if (self->animation) self->s.frame = self->animation->interval[0];
    if (!summon_explodes && !script_explodes && self->sound && self->sound->death) {
        self->sound->world_pending = self->sound->death;
        self->sound->world_pending_event = EV_DEATH;
    }
    /* Destroying a transport ejects its passengers at the wreck. */
    if (hold && hold->count > 0) S_CargoHolderGone(self);
    /* Inventory abilities own their death policy. Non-Hero Backpack carriers
     * use inv2/Drop Items On Death; Hero inventory normally leaves this off. */
    G_DropInventoryOnDeath(self);
    /* A unit that will reincarnate (Reincarnation or a carried Ankh) does not die for triggers in 1.29.2, only for its
     * widget's (widget-death-rebirth.j): both unit events used to fire here, so BattleShips counted a death and made a
     * ship invulnerable when its Ankh was bringing it back. */
    G_PlayerScoreDeath(self, attacker);
    /* Started here, before the death is published: only a reincarnation that got its timer edict skips the death
     * events (issue #493). It used to be asked read-only here and started after A_DEATH, crashing at the edict cap. */
    bool const will_reincarnate = S_ReincarnationOnDeath(self);
    /* A captain or ENDCAST listener can call KillUnit again. Mark the corpse before dispatching it. */
    self->svflags |= SVF_DEADMONSTER;
    if (cut) {
        uint32_t const killer = attacker ? attacker->serial : 0;
        if (!S_RunChannelEnd(&end) || !(self->svflags & SVF_DEADMONSTER)) return;
        if (attacker && (!attacker->inuse || attacker->serial != killer || G_IsDeferredFree(attacker))) attacker = NULL;
        G_EndCurrentOrder(self);
    }
    if (will_reincarnate) {
        G_PublishEvent(self, EVENT_WIDGET_DEATH);
    } else {
        if (self->currentmove == &unit_move_death) G_StartAuthoredUnitDeath(self);
        G_BotCaptainLost(self, true);
        G_PublishUnitDeath(self, attacker);
    }
    S_UnitAbilityEvent(self, A_DEATH);
    /* When an Avatar of Vengeance dies, its raised Spirits of Vengeance die with it. */
    FILTER_EDICTS(spirit, spirit->inuse && !M_IsDead(spirit) && spirit->owner == self &&
                  spirit->summon_ability &&
                  G_AbilityCode(spirit->summon_ability) == MAKEFOURCC('A','v','n','g')) {
        if (spirit->die) spirit->die(spirit, attacker);
        else unit_die(spirit, attacker);
    }
    /* Static building footprints are baked into pathmap.original. Rebuild after
     * the death flag becomes authoritative so destroyed/cancelled structures
     * stop blocking routes immediately. */
    if (G_UnitIsStructure(self)) CM_BakeStaticObstacles();
    G_InvalidateRallyTarget(self);
    /* A dead producer cannot retain ownership of a revival.  This clears each
     * Hero's reviving flag and refunds what this Altar charged. */
    G_CancelHeroRevives(self);
    if (self->s.flags & EF_FOW_BLOCKER) G_FowMarkBlockersDirty();
    /* Bounty and Hero XP are not awarded when a unit reincarnates via AOre/Ankh. */
    if (!will_reincarnate) {
        if (!(self->aiflags & AI_TRANSMUTE_NO_BOUNTY)) G_AwardKillBounty(self, attacker);
        if (attacker && attacker != self && attacker->s.player != self->s.player)
            G_GrantKillXP(self, attacker);
    }
    /* Corpses stop being selection members immediately. Mirror that server
     * mutation to each connected client that had this unit selected; otherwise
     * the packed multiselect layer and local current-selection cache can retain
     * a dead icon until another explicit selection occurs. */
    FOR_LOOP(i, game.max_clients) {
        gameClient_t *client = game.clients + i;
        if (client->connected && client->ps.number < MAX_PLAYERS &&
            (selected_mask & G_ClientSelectionMask(client))) /* selected on any of its machines (g_views.c) */
            G_SyncClientSelection(client);
    }

    owner = G_GetPlayerClientByNumber(self->s.player);
    if (owner && owner->ps.number == self->s.player &&
        (!owner->connected || owner->ps.number >= MAX_PLAYERS ||
         !(selected_mask & G_ClientSelectionMask(owner))))
        G_InvalidateCommands(owner);

    if (no_death_clip) {
        self->s.renderfx |= RF_HIDDEN;
        self->aiflags |= AI_HOLD_FRAME;
        if (self->currentmove == &unit_move_death) unit_begin_decay(self);
    }
    if (summon_explodes || script_explodes) {
        if (script_explodes) unit_spawn_script_explosion(self);
        else G_SpawnSummonMagicalEffect(self);
        self->s.renderfx |= RF_HIDDEN;
        self->aiflags |= AI_HOLD_FRAME | AI_CORPSE_UNRAISABLE | AI_CORPSE_NO_DECAY;
        self->wait = FRAMETIME / 1000.0f;
    }
    /* Rebuild from the final death state, including any hidden death effect. */
    G_InvalidateUnitShortcutsForUnit(self);
}

void unit_birth(edict_t *self) {
    unit_setmove(self, &unit_move_birth);
    self->wait = self->data.UnitBalance->buildTime;
    self->s.renderfx |= RF_NO_UBERSPLAT;
}

static bool unit_order_name_valid(cstring_t order) {
    return order && *order && strlen(order) < UNIT_ORDER_NAME_SIZE;
}

static uint32_t unit_spell_code_for_base(edict_t const *unit, uint32_t base_code) {
    if (!unit || !base_code) return 0;
    /* A shared order can belong to a concrete campaign alias (for example
     * Rexxar's Arsg inherits AOsf's "spiritwolf" order). Keep that rawcode
     * through dispatch so the alias's authored summon data and handler win. */
    FOR_LOOP(i, unit->unit_state ? MAX_HERO_ABILITIES : 0) {
        heroability_t const *hero_ability = unit->unit_state->ranks + i;
        uint32_t code = hero_ability->level ? S_EngineeringResolve(unit, hero_ability->code) : 0;
        abilityitem_t item;
        if (!code || G_AbilityCode(code) != base_code || S_SpellBookHoldsRank(unit, hero_ability->code)) continue;
        item = S_AbilityItem(code);
        if (item.ability && (item.ability->flags & AB_SPELL)) return code;
    }
    if (unit->data.UnitAbilities && unit->data.UnitAbilities->abilList) {
        PARSE_LIST(unit->data.UnitAbilities->abilList, token, parse_segment) {
            uint32_t code = 0;
            abilityitem_t item;
            if (strlen(token) != 4 || !G_ActorHasSkill(unit, token)) continue;
            memcpy(&code, token, sizeof(code));
            code = S_EngineeringResolve(unit, code);
            if (G_AbilityCode(code) != base_code) continue;
            item = S_AbilityItem(code);
            if (item.ability && (item.ability->flags & AB_SPELL)) return code;
        }
    }
    FOR_LOOP(i, (unit->unit_state ? ARRAY_COUNT(unit->unit_state->overrides.added) : 0)) {
        uint32_t code = S_EngineeringResolve(unit, unit->unit_state->overrides.added[i]);
        abilityitem_t item;
        if (!code || G_AbilityCode(code) != base_code) continue;
        item = S_AbilityItem(code);
        if (item.ability && (item.ability->flags & AB_SPELL)) return code;
    }
    return G_UnitAbilityLevel(unit, base_code) ? base_code : 0;
}

uint32_t G_UnitSpellForOrder(edict_t *unit, cstring_t order) {
    if (!unit || !order) return 0;
    if ((!strcmp(order, "burrow") || !strcmp(order, "unburrow")) &&
        (unit->class_id == MAKEFOURCC('u','c','r','y') || unit->class_id == MAKEFOURCC('u','c','r','m'))) {
        uint32_t const code = MAKEFOURCC('A','b','u','r');
        return G_UnitAbilityResearchAvailable(unit, code) ? code : 0;
    }
    ability_t const *ordered = FindAbilityByOrder(order);
    if (ordered && (ordered->flags & AB_SPELL) && ordered->classname) {
        uint32_t code = 0;
        memcpy(&code, ordered->classname, MIN(sizeof(code), strlen(ordered->classname)));
        if (G_UnitAbilityLevel(unit, code) && S_SpellAbilityForCode(code) && !S_AutocastSwitchOrder(code, order)) return code;
    }
    FOR_LOOP(i, G_OrderDefinitionCount()) {
        uint32_t code = 0;
        cstring_t name = NULL;
        ability_t const *owner;
        G_OrderDefinitionInfo(i, NULL, &name, &code);
        /* A toggle whose registry row names no orders answers its table rows itself: its on and off orders through
         * unit_toggle_order (A_ORDER) and an arrow's target order through A_ISSUED_TARGET_ORDER. A cast here would
         * flip it whatever the order says (Cold Arrows' "coldarrows", "uncoldarrows", "coldarrowstarg"; issue #510).
         * An autocast's on and off rows are no cast either: unit_toggle_order switches it ("creephealoff", #873). */
        if (code && !strcmp(order, name) && (owner = S_SpellAbilityForCode(code)) &&
            (!(owner->flags & AB_TOGGLE) || owner->orders) && S_ToggleOrderState(code, order) < 0) {
            uint32_t const resolved = unit_spell_code_for_base(unit, G_AbilityCode(code));
            if (resolved && S_SpellAbilityForCode(resolved)) return resolved;
        }
    }
    /* Any other spell the unit has answers the order S_AbilityOrder gives it (its profile Order, a Channel's Base
     * Order ID), last, so a stock ability the unit has keeps its order. Before, the order table above was the only
     * answer: "berserk", "slow" and a map's Channel on "berserk" were all refused (issue #462). */
    return S_UnitAbilityForOrder(unit, order, false);
}

static uint32_t issued_order_ids[MAX_ENTITIES];
static uint32_t issued_order_source_spawn_times[MAX_ENTITIES];
static vec2_t issued_order_points[MAX_ENTITIES];
static bool issued_order_point_valid[MAX_ENTITIES];
static uint32_t issued_order_target_numbers[MAX_ENTITIES];
static uint32_t issued_order_target_spawn_times[MAX_ENTITIES];
static bool issued_order_target_valid[MAX_ENTITIES];
/* The issued order above has ended and the unit stands idle: GetUnitCurrentOrder reads 0 (1.29.2 measured, #683)
 * while the unit keeps its last issued order independently of the queued event responses. Set by
 * G_EndCurrentOrder, cleared by every published order. */
static bool issued_order_ended[MAX_ENTITIES];
#define ISSUED_ORDER_ARRAYS(X) X(issued_order_ids) X(issued_order_source_spawn_times) X(issued_order_points) \
    X(issued_order_point_valid) X(issued_order_target_numbers) X(issued_order_target_spawn_times) \
    X(issued_order_target_valid) X(issued_order_ended)
#define ISSUED_ORDER_WRITE(a) && fwrite(a, sizeof(a[0]), count, f) == count
#define ISSUED_ORDER_READ(a) && fread(a, sizeof(a[0]), count, f) == count
#define ISSUED_ORDER_CLEAR(a) memset(a, 0, sizeof(a));

/* Fix (#1567): the arrays above rode no save, so after a load every unit's GetUnitCurrentOrder read 0. 1.29.2 read
 * the same move and patrol after LoadGame as before SaveGame (saveord2). The first COUNT entities' entries are written;
 * a load clears the rest, whose units it does not have. */
bool G_WriteIssuedOrders(FILE *f, uint32_t count) {
    return count <= MAX_ENTITIES && fwrite(&count, sizeof(count), 1, f) == 1 ISSUED_ORDER_ARRAYS(ISSUED_ORDER_WRITE);
}

bool G_ReadIssuedOrders(FILE *f) {
    uint32_t count;
    ISSUED_ORDER_ARRAYS(ISSUED_ORDER_CLEAR)
    return fread(&count, sizeof(count), 1, f) == 1 && count <= MAX_ENTITIES ISSUED_ORDER_ARRAYS(ISSUED_ORDER_READ);
}

/*SC2 Raw Unit.orders describes the command currently being executed, while
 *Warcraft's issued-order event state above intentionally remembers the last
 *command the player issued (including Shift-queued commands). Keep those
 *contracts separate so observing a queue never changes JASS event semantics. */
static uint32_t unit_order_event_id(cstring_t order) {
    return G_OrderId(order);
}

/* An order id that attacks target: "attack", or "smart" on a hostile unit (unit_issuetargetorder_now's choice). */
static bool unit_attack_order(edict_t *self, uint32_t order_id, edict_t *target) {
    return order_id && (order_id == G_OrderId("attack") ||
                        (order_id == G_OrderId("smart") && S_SpellIsEnemy(self, target)));
}

#ifdef WC3_SC2API
static unitOrder_t active_unit_orders[MAX_ENTITIES];
static uint32_t active_order_source_spawn_times[MAX_ENTITIES];

static bool unit_active_order_lifetime_valid(edict_t const *self) {
    return self && self->inuse && self->s.number >= 0 && self->s.number < globals.num_edicts &&
           globals.edicts + self->s.number == self &&
           active_order_source_spawn_times[self->s.number] == self->spawn_time;
}

void G_SetActiveUnitOrder(edict_t *self, unitOrder_t const *order) {
    if (!self || !order || self->s.number >= MAX_ENTITIES) return;
    active_unit_orders[self->s.number] = *order;
    active_order_source_spawn_times[self->s.number] = self->spawn_time;
}

void G_ClearActiveUnitOrder(edict_t *self) {
    uint32_t number;
    if (!self || self->s.number < 0 || self->s.number >= MAX_ENTITIES) return;
    number = (uint32_t)self->s.number;
    memset(&active_unit_orders[number], 0, sizeof(active_unit_orders[number]));
    active_order_source_spawn_times[number] = 0;
}

static void unit_set_active_order(edict_t *self, cstring_t order, unitOrderTargetType_t target_type,
                                  vec2_t const *point, edict_t *target, uint32_t issuer_player,
                                  float group_speed) {
    unitOrder_t *active;
    uint32_t number;
    if (!self || !order || self->s.number < 0 || self->s.number >= MAX_ENTITIES) return;
    number = (uint32_t)self->s.number;
    active = &active_unit_orders[number];
    memset(active, 0, sizeof(*active));
    snprintf(active->order, sizeof(active->order), "%s", order);
    active->target_type = target_type;
    active->issuer_player = issuer_player;
    active->group_speed = group_speed;
    if (point) active->point = *point;
    if (target && target->inuse && target->s.number < globals.num_edicts &&
        globals.edicts + target->s.number == target) {
        active->target_number = target->s.number;
        active->target_spawn_time = target->spawn_time;
    }
    active_order_source_spawn_times[number] = self->spawn_time;
}

bool G_GetActiveUnitOrder(edict_t const *self, unitOrder_t *out) {
    if (out) memset(out, 0, sizeof(*out));
    if (!out || !unit_active_order_lifetime_valid(self) || !active_unit_orders[self->s.number].order[0])
        return false;
    *out = active_unit_orders[self->s.number];
    return true;
}

bool G_GetQueuedUnitOrder(edict_t const *self, uint32_t index, unitOrder_t *out) {
    uint32_t slot;
    if (out) memset(out, 0, sizeof(*out));
    if (!self || !self->orders || !out || index >= self->orders->queue.count || index >= MAX_UNIT_ORDER_QUEUE) return false;
    slot = (self->orders->queue.head + index) % MAX_UNIT_ORDER_QUEUE;
    *out = self->orders->queue.entries[slot];
    return out->order[0] != '\0';
}


#else
void G_ClearActiveUnitOrder(edict_t *self) { (void)self; }
void G_SetActiveUnitOrder(edict_t *self, unitOrder_t const *order) { (void)self; (void)order; }
#define unit_set_active_order(...) ((void)0)
#endif

static bool unit_issued_order_lifetime_valid(edict_t const *self) {
    return self && self->inuse && self->s.number < globals.num_edicts &&
           globals.edicts + self->s.number == self &&
           issued_order_source_spawn_times[self->s.number] == self->spawn_time;
}

/* PauseUnit: the script's own pause, apart from stuns and transformations. A split Brewmaster remains paused until
 * the split itself ends, even if the map unpauses it during the transformation. Fix (#946): a unit let go starts its
 * idle beat again; 1.29.2's creep Paladin paused until 4 s lit its camp mate at 7.008 s, not on the beat from its
 * creation. */
void G_PauseUnit(edict_t *unit, bool flag) {
    bool const was_paused = G_UnitHasFlag(unit, UNIT_FLAG_PAUSED);
    /* A retained selection otherwise keeps the previous command card through pause or resume (#2401). */
    if (G_UnitHasFlag(unit, UNIT_FLAG_SCRIPT_PAUSED) != flag) G_InvalidateUnitCommands(unit);
    if (!flag && G_UnitHasFlag(unit, UNIT_FLAG_SCRIPT_PAUSED) && unit->unit_state) unit->unit_state->unpaused = level.time;
    if (!flag) G_SetUnitFlag(unit, UNIT_FLAG_PAUSED_STRENGTH_REGEN | UNIT_FLAG_PAUSED_INTELLIGENCE_REGEN, false);
    G_SetUnitFlag(unit, UNIT_FLAG_SCRIPT_PAUSED, flag);
    if (flag || !(unit->aiflags & AI_SOUL_TRAPPED))
        G_SetUnitFlag(unit, UNIT_FLAG_PAUSED, flag || (unit->unit_state && unit->unit_state->pause_count) ||
                      S_MirrorImageHides(unit));
    if (G_UnitHasFlag(unit, UNIT_FLAG_PAUSED) != was_paused) G_InvalidateUnitInfoPanel(unit);
}

void G_ClearIssuedOrderState(edict_t *self) {
    uint32_t number;

    if (!self || self->s.number >= MAX_ENTITIES) return;
    number = self->s.number;
    issued_order_ids[number] = 0;
    issued_order_source_spawn_times[number] = 0;
    issued_order_points[number] = (vec2_t){ 0.0f, 0.0f };
    issued_order_point_valid[number] = false;
    issued_order_target_numbers[number] = 0;
    issued_order_target_spawn_times[number] = 0;
    issued_order_target_valid[number] = false;
    issued_order_ended[number] = false;
    G_ClearActiveUnitOrder(self);
}

uint32_t G_GetIssuedOrderId(edict_t const *self) {
    if (!unit_issued_order_lifetime_valid(self)) return 0;
    return issued_order_ids[self->s.number];
}

/* GetUnitCurrentOrder: the issued order while the unit carries it out, 0 once it has ended. */
uint32_t G_GetCurrentOrderId(edict_t const *self) {
    return unit_issued_order_lifetime_valid(self) && !issued_order_ended[self->s.number] ? issued_order_ids[self->s.number] : 0;
}

/* What a script reads as the current order. A point patrol issues 851990 ("patrol") but reads ORDER_ID_PATROLLING
 * while it runs, and a patrol at a unit keeps 851990 (1.29.2, patrol-order-id.j, #1553); the engine read 851990 for
 * both. Only the script's answer changes: the engine compares its own orders with G_OrderId("patrol"). */
uint32_t G_ScriptCurrentOrderId(edict_t const *self) {
    uint32_t const id = G_GetCurrentOrderId(self);
    if (S_LocustAttacking(self)) return G_OrderId("attackonce");
    /* A shop pawn or point drop uses the inventory move without publishing an issued order (#2248, #2020). */
    if (G_DropItemOrderActive(self)) return G_OrderId("dropitem");
    if (id && G_ProductionHasNoScriptOrder(self)) return 0;
    /* A rally order (setrally, or Smart on a rally-capable producer) changes metadata and reads idle in 1.29.2 (#1976, #2875). */
    if ((id == G_OrderId("setrally") || id == G_OrderId("smart")) && G_UnitHasRally(self)) return 0;
    /* A Wisp's boarding move ends in the hold, but Harvest remains current for JASS while it mines (#2195). */
    if (!id && self && (self->s.renderfx & RF_HIDDEN) && !M_IsDead(self) &&
        G_GetIssuedOrderId(self) == G_OrderId("harvest") &&
        S_CargoIsEntangledHarvester(self, G_GetIssuedOrderTarget(self)))
        return G_OrderId("harvest");
    return id == G_OrderId("patrol") && issued_order_point_valid[self->s.number] ? ORDER_ID_PATROLLING : id;
}

/* The unit's order is done and it falls back to idle: no queued order, Patrol leg or ability took the stand over. */
void G_EndCurrentOrder(edict_t *self) {
    if (!unit_issued_order_lifetime_valid(self) || issued_order_ended[self->s.number]) return;
    uint32_t const number = self->s.number;
    issued_order_ended[number] = true;
    G_InvalidateUnitCommands(self); /* the card frames the button of a spell's order (#3310) */
    if (!M_IsDead(self) && !G_IsDeferredFree(self)) /* a walk cut short by death or RemoveUnit sends nobody home */
        G_BotOrderEnded(self, issued_order_ids[number], issued_order_point_valid[number], issued_order_target_valid[number]);
}

/* Stop and Hold Position are done once their issued order event has run (#1624): 1.29.2's GetUnitCurrentOrder read the
 * order inside its trigger and 0 as soon as the order was given, while the held unit went on holding
 * (tools/parity/probes/hold-stop-order.j). The engine kept 851993 for as long as a unit held and 851972 until the stopped
 * unit's next stand, so a map's idle check took them for busy. The event drain calls this after the unit's own event. */
void G_IssuedOrderEventRan(edict_t *self, uint32_t order_id) {
    cstring_t const name = G_GetCurrentOrderId(self) == order_id ? G_OrderId2String(order_id) : NULL;
    abilityitem_t const item = S_AbilityItem(name ? S_UnitAbilityForOrder(self, name, true) : 0);
    /* Fix (#1856, #3323): a toggle's or autocast's on or off order too: 1.29.2's GetUnitCurrentOrder read 0 once
     * IssueImmediateOrder "healoff" or "unflamingattack" returned, for a unit idle, fighting, walking or attacking
     * (toggle-current-order.j, arrow-current-order.j); the engine kept it until the unit stood. */
    bool const toggle = item.ability && (item.ability->flags & (AB_TOGGLE | AB_AUTOCAST));
    if (!name || (order_id != G_OrderId("stop") && order_id != G_OrderId("holdposition") && !toggle)) return;
    /* The stop unit_toggle_order left to this point for a unit that had an order: the hold it set says so. */
    if (toggle && self->orders && self->orders->acquire_held) order_stop(self), self->orders->acquire_held = true;
    G_EndCurrentOrder(self);
}

bool G_GetIssuedOrderPoint(edict_t const *self, vec2_t *point) {
    if (point) *point = (vec2_t){ 0.0f, 0.0f };
    if (!point || !unit_issued_order_lifetime_valid(self) ||
        !issued_order_point_valid[self->s.number]) return false;
    *point = issued_order_points[self->s.number];
    return true;
}

edict_t *G_GetIssuedOrderTarget(edict_t const *self) {
    uint32_t number;
    edict_t *target;

    if (!unit_issued_order_lifetime_valid(self) ||
        !issued_order_target_valid[self->s.number]) return NULL;
    number = issued_order_target_numbers[self->s.number];
    if (number >= globals.num_edicts) return NULL;
    target = globals.edicts + number;
    if (!target->inuse || target->spawn_time != issued_order_target_spawn_times[self->s.number]) {
        return NULL;
    }
    return target;
}

/* A new order restarts the unit's idle autocast scan a frame later: 1.29.2's Priest given healon at 1.00 s ordered its
 * Heal at about 1.14 s, off its 3 s scan (autocast-cadence.j, #1247). The scan ran on regardless before. */
static void unit_record_order(edict_t *self, uint32_t order_id) {
    issued_order_ids[self->s.number] = order_id;
    issued_order_source_spawn_times[self->s.number] = self->spawn_time;
    issued_order_ended[self->s.number] = issued_order_point_valid[self->s.number] = issued_order_target_valid[self->s.number] = false;
    if (self->orders) self->orders->acquire_held = false; /* an ordinary order ends an instant cast's hold (#1521) */
    if (self->unit_state) self->unit_state->autocast_scan = level.time + FRAMETIME;
    G_InvalidateUnitCommands(self);
}

/* The issued point order's two events, apart from the unit's order record. A later order can overwrite the record
 * before dispatch, so the events carry their own copy of the order. */
void G_PublishPointOrderEvents(edict_t *self, uint32_t order_id, vec2_t const *point) {
    gameEventPointParams_t evt = { .edict = self, .type = EVENT_PLAYER_UNIT_ISSUED_POINT_ORDER,
                                   .value = (int32_t)order_id, .point = point };
    G_PublishEventWithPoint(&evt);
    evt.type = EVENT_UNIT_ISSUED_POINT_ORDER;
    G_PublishEventWithPoint(&evt);
}

void G_RecordPointOrder(edict_t *self, uint32_t order_id, vec2_t const *point) {
    unit_record_order(self, order_id);
    issued_order_points[self->s.number] = *point;
    issued_order_point_valid[self->s.number] = true;
}

void G_PublishIssuedPointOrder(edict_t *self, uint32_t order_id, vec2_t const *point,
                               uint32_t issuer_player, cstring_t debug_order) {
    if (!self || self->s.number >= MAX_ENTITIES || !point) return;
    G_RecordPointOrder(self, order_id, point);
    if (WC3_TUTORIAL_DEBUG_ENABLED()) {
        fprintf(stderr,
                "WC3_QUEST_ORDER publish event=POINT player=%u unit=%u id=%.4s order=\"%s\" order_id=%u point=(%.1f,%.1f)\n",
                (unsigned)issuer_player, (unsigned)self->s.number,
                (cstring_t)&self->class_id, debug_order ? debug_order : "",
                (unsigned)order_id, point->x, point->y);
    }
    G_PublishPointOrderEvents(self, order_id, point);
}

/* Store the actual order before either its queued or construction-scoped event sees it. */
void G_RecordNonpointOrder(edict_t *self, uint32_t order_id, edict_t *target) {
    unit_record_order(self, order_id);
    if (target && target->s.number < globals.num_edicts &&
        globals.edicts + target->s.number == target) {
        issued_order_target_numbers[self->s.number] = target->s.number;
        issued_order_target_spawn_times[self->s.number] = target->spawn_time;
        issued_order_target_valid[self->s.number] = true;
    }
}

void G_PublishConstructionExitOrder(edict_t *worker, edict_t *mine) {
    uint32_t const order_id = mine ? G_OrderId("harvest") : ORDER_ID_NAMELESS;
    G_RecordNonpointOrder(worker, order_id, mine);
    G_RunConstructionExitEvents(worker, order_id, mine);
}

void G_PublishIssuedImmediateOrder(edict_t *self, uint32_t order_id,
                                   uint32_t issuer_player, cstring_t debug_order) {
    if (!self || self->s.number >= MAX_ENTITIES) return;
    G_RecordNonpointOrder(self, order_id, NULL);
    G_PublishEventWithValue(self, EVENT_PLAYER_UNIT_ISSUED_ORDER, NULL, (int32_t)order_id);
    G_PublishEventWithValue(self, EVENT_UNIT_ISSUED_ORDER, NULL, (int32_t)order_id);
}

void G_PublishIssuedTargetOrder(edict_t *self, uint32_t order_id, edict_t *target,
                                uint32_t issuer_player, cstring_t order) {
    if (!self || self->s.number >= MAX_ENTITIES) return;
    G_RecordNonpointOrder(self, order_id, target);
    if (WC3_TUTORIAL_DEBUG_ENABLED()) {
        fprintf(stderr,
                "WC3_QUEST_ORDER publish event=TARGET player=%u unit=%u id=%.4s order=\"%s\" order_id=%u target=%u target_id=%.4s\n",
                (unsigned)issuer_player, (unsigned)self->s.number,
                (cstring_t)&self->class_id, order ? order : "",
                (unsigned)order_id, target ? (unsigned)target->s.number : 0u,
                target ? (cstring_t)&target->class_id : "----");
    }
    G_PublishEventWithValue(self, EVENT_PLAYER_UNIT_ISSUED_TARGET_ORDER, target, (int32_t)order_id);
    G_PublishEventWithValue(self, EVENT_UNIT_ISSUED_TARGET_ORDER, target, (int32_t)order_id);
}

static void unit_publish_target_order(edict_t *self, cstring_t order, edict_t *target, uint32_t issuer_player) {
    G_PublishIssuedTargetOrder(self, unit_order_event_id(order), target, issuer_player, order);
}

/* The way back after a fight (s_stop.c) is no order: a Shift order given during it starts at once. */
bool G_UnitHasActiveOrder(edict_t const *self) {
    return self && (G_UnitIsBuildingInside(self) ||
           (self->currentmove && self->currentmove->proc != NULL &&
            !move_is_terminal_hold(self) && !(self->orders && self->orders->guard_state == GUARD_RETURNING)));
}

bool G_QueueUnitOrder(edict_t *self, cstring_t order, unitOrderTargetType_t target_type,
                      vec2_t const *point, edict_t *target, uint32_t issuer_player,
                      float group_speed, uint32_t order_id) {
    unitOrderQueue_t *queue;
    unitOrder_t *queued;
    uint32_t slot;

    if (!self || !unit_order_name_valid(order)) return false;
    G_InitUnitOrders(self);
    queue = &self->orders->queue;
    if (queue->count >= MAX_UNIT_ORDER_QUEUE) return false;
    slot = (queue->head + queue->count) % MAX_UNIT_ORDER_QUEUE;
    queued = &queue->entries[slot];
    memset(queued, 0, sizeof(*queued));
    snprintf(queued->order, sizeof(queued->order), "%s", order);
    queued->target_type = target_type;
    queued->issuer_player = issuer_player;
    queued->order_id = order_id;
    queued->group_speed = group_speed;
    if (point) queued->point = *point;
    if (target) {
        uint32_t const number = target->s.number;
        if (number >= globals.num_edicts || globals.edicts + number != target) return false;
        queued->target_number = number;
        queued->target_spawn_time = target->spawn_time;
    }
    queue->count++;
    return true;
}

static bool unit_queue_pop(edict_t *self, unitOrder_t *out) {
    unitOrderQueue_t *queue;

    if (!self || !self->orders || !out) return false;
    queue = &self->orders->queue;
    if (!queue->count) return false;
    *out = queue->entries[queue->head];
    memset(&queue->entries[queue->head], 0, sizeof(queue->entries[queue->head]));
    queue->head = (queue->head + 1) % MAX_UNIT_ORDER_QUEUE;
    queue->count--;
    if (!queue->count) queue->head = 0;
    return true;
}

void G_ClearUnitOrderQueue(edict_t *self) {
    unitOrderQueue_t *queue;

    if (!self || !self->orders) return;
    /* Called by unqueued replacement/Stop/death, not by FIFO activation. */
    self->orders->patrol_resume_pending = false;
    self->orders->failed_chase_target = NULL;
    self->orders->chase_unreachable_since = 0;
    queue = &self->orders->queue;
    FOR_LOOP(i, queue->count) {
        uint32_t const slot = (queue->head + i) % MAX_UNIT_ORDER_QUEUE;
        S_UnitQueuedOrderEvent(self, &queue->entries[slot], A_QUEUE_ORDER_CANCEL);
    }
    memset(queue, 0, sizeof(*queue));
}

uint32_t G_UnitQueuedOrderCount(edict_t const *self) {
    return self && self->orders ? self->orders->queue.count : 0;
}

static bool unit_issueorder_now(edict_t *self, cstring_t order, pointOrderParams_t const *params);

/* Inside an ordinary mine only. Queue an already validated command instead
 * of switching the worker's uninterruptible mining move or grant timing.
 * Non-Shift replacements remove older successors only after validation.
 * Fix (#3328): the callers issued the event at once, and all but Stop and Hold again as the order started. 1.29.2
 * issues each as the worker comes out (build-from-mine.j); a Stop or Hold with its id in the entry is, too. */
static bool unit_defer_goldmine_order(edict_t *self, cstring_t order,
                                       unitOrderTargetType_t type, vec2_t const *point,
                                       edict_t *target, bool queue, uint32_t issuer,
                                       float speed) {
    if (!self || !self->orders || !S_GoldMineWorkerIsInside(self)) return false;
    if (queue && G_UnitQueuedOrderCount(self) >= MAX_UNIT_ORDER_QUEUE) return false;
    if (!queue) G_ClearUnitOrderQueue(self);
    return G_QueueUnitOrder(self, order, type, point, target, issuer, speed,
                            type == UNIT_ORDER_TARGET_NONE ? G_OrderId(order) : 0);
}

static bool unit_issuetargetorder_now(edict_t *self, cstring_t order, edict_t *target) {
    if (!self || !order || !target) return false;
    if (M_IsDead(self)) return false;
    if (S_GoldMineWorkerIsInside(self)) return false;

    self->orders->holding_position = false;
    if (!strcmp(order, "harvest")) {
        if (S_HarvestCanGold(self) && S_GoldMineCanHarvest(target))
            return harvest_gold_order(self, target);
        /* Fix (#1675): a tree goes to the worker's own gathering, a Wisp's Awha as well as Harvest. Only Harvest's
         * trees were taken, so 1.29.2's IssueTargetOrder(wisp, "harvest", tree) was refused. */
        return target->targtype == TARG_TREE && !M_IsDead(target) && S_HarvestGather(self, target);
    }
    if (S_RepairTakesOrder(self, order)) return S_OrderRepair(self, target, 0);
    if (!strcmp(order, "smart")) {
        if (target == self) return false; /* 1.29.2 refuses it, though not a move at itself (remove-move-morph.j) */
        if (G_IsItem(target)) {
            return G_OrderPickupItem(self, target);
        }
        {
            abilityOrderResult_t const result = S_UnitIssuedTargetOrder(self, order, target);
            if (result != ABILITY_ORDER_UNHANDLED) return result == ABILITY_ORDER_ACCEPTED;
        }
        if (G_ActorHasSkill(self, "Aaha") && G_ActorHasSkill(target, "Abgm")) {
            return S_AcolyteHarvestOrder(self, target);
        }
        if (S_HarvestCanGold(self) && S_GoldMineCanHarvest(target)) {
            return harvest_gold_order(self, target);
        }
        if (S_HarvestCanLumber(self) && target->targtype == TARG_TREE) {
            harvest_start(self, target);
            return true;
        }
        if ((S_HarvestCanLumber(self) || S_HarvestCanGold(self)) &&
            (self->harvest ? self->harvest->lumber : 0) > 0 && harvest_lumber_return_to(self, target))
            return true;
        if ((S_HarvestCanLumber(self) || S_HarvestCanGold(self)) &&
            (self->harvest ? self->harvest->gold : 0) > 0 && harvest_gold_return_to(self, target))
            return true;
        /* Smart/right-click only force-attacks ordinary breakable debris.
         * Other destructable classes require the explicit Attack command, and
         * every destructable must be allowed by the unit weapon target mask. */
        if (G_IsDestructable(target)) {
            if (S_UnitPolymorphed(self) || !G_DestructableAcceptsSmartAttack(self, target)) {
                return false;
            }
            return S_OrderAttackOrFollow(self, target, true);
        }
        /* Target-owned Smart interactions run before relation-based attack/follow
         * fallback. The target ability owns validation and any persistent move. */
        if (S_UnitTargetAbilityOrder(target, self, order)) return true;
        if (S_SpellIsEnemy(self, target)) {
            if (S_UnitPolymorphed(self)) return false;
            return S_OrderAttackOrFollow(self, target, true); /* one it cannot hit is followed (#1602, #3082) */
        }
        /* Fix (#3037): a script's group walks to nothing: it neither follows, boards nor repairs (script-group-orders.md). */
        if (G_ScriptGroupTargetActive()) return false;
        /* Friendly transports, including Orc Burrows, consume Smart as a
         * boarding order when this unit satisfies their cargo restrictions. */
        if (S_CargoOrderBoard(self, target)) {
            return true;
        }
        if (S_RepairSmart(self, target)) {
            return true;
        }
        if ((target->svflags & SVF_MONSTER) && S_SpellIsFriend(self, target)) {
            order_follow(self, target);
            return self->orders->follow_target == target;
        }
        return unit_issueorder_now(self, "move", &MAKE(pointOrderParams_t, .point = &target->s.origin2));
    }
    /* #1553: a patrol at a unit follows it as a move on it does (1.29.2, patrol-unit-walk.j: at a paused Footman 400
     * away both stopped 359 from it, at a walking one both trailed it), under its own order, 851990. It was refused. */
    if ((!strcmp(order, "move") || !strcmp(order, "patrol")) && (target->svflags & SVF_MONSTER)) {
        /* #1626 measured hostile Move only. A script's Patrol at an enemy is a point order (G_ScriptTargetOrder). */
        if (!strcmp(order, "patrol") && S_UnitWeaponsOn(self) && S_SpellIsEnemy(self, target))
            return false;
        order_follow(self, target);
        return self->orders->follow_target == target;
    }
    /* Fix (#3037): a move on a standing tree or crate walks to it under its target order, as 1.29.2's does. */
    if (!strcmp(order, "move") && G_IsDestructable(target) && !M_IsDead(target))
        return unit_issueorder_now(self, "move", &MAKE(pointOrderParams_t, .point = &target->s.origin2));
    if (S_OrderAttacks(order)) { /* #3070: "attackonce" was refused */
        if (S_UnitPolymorphed(self)) return false;
        if (G_IsDestructable(target) && !G_DestructableCanBeAttackedBy(self, target)) {
            return false;
        }
        return S_OrderAttackOrFollow(self, target, false);
    }
    if (!strcmp(order, "militia") || !strcmp(order, "militiaoff")) {
        return S_MilitiaTargetOrder(self, order, target);
    }
    /* Authored unit-target abilities own their concrete order strings. Smart
     * dispatches here earlier so it can precede generic harvesting/following;
     * explicit orders such as Entangle arrive here after built-in commands. */
    {
        abilityOrderResult_t const result = S_UnitIssuedTargetOrder(self, order, target);
        if (result != ABILITY_ORDER_UNHANDLED) return result == ABILITY_ORDER_ACCEPTED;
    }
    return false;
}

static bool unit_issueorder_now(edict_t *self, cstring_t order, pointOrderParams_t const *params) {
    vec2_t const *point = params->point;
    float const group_speed = params->group_speed;
    vec2_t target;
    edict_t *waypoint;

    if (!self || !order || !point) return false;
    if (M_IsDead(self)) return false;
    if (S_GoldMineWorkerIsInside(self)) return false;
    /* Attack Ground is an artillery firing order, not movement. Keep the exact
     * clicked point and allow immobile artillery to accept it. */
    if (!strcmp(order, "attackground")) return S_OrderAttackGround(self, point);
    if (G_UnitStandsFast(self)) return false;
    bool const walk = !strcmp(order, "smart") || !strcmp(order, "move");
    if (walk && !S_UnitTakesWalk(self)) return false; /* a netted unit takes the walk and starts when it is free (#2139) */
    if (S_OrderAttacks(order) && S_UnitPolymorphed(self)) return false;
    if (!walk && !S_OrderAttacks(order) && strcmp(order, "patrol")) return false;
    if (!G_CutChannelForOrder(self)) return false; /* #3201, #3278 */

    target = *point;
    /* #685: a point the unit cannot stand on resolves from where the unit is, as 1.29.2 does, not from a fixed scan */
    if (!G_UnitHasFlag(self, UNIT_FLAG_NO_PATHING))
        M_MoveStandPoint(self, point, &target);
    waypoint = params->shared_route ? Waypoint_add(&target) : Waypoint_addShared(&target);
    if (!waypoint) return false;
    if (params->shared_route) waypoint->route->shared_goal = params->shared_route;
    if (!strcmp(order, "patrol")) {
        order_patrol(self, waypoint);
        return true;
    }
    self->orders->holding_position = false;
    if (walk) {
        order_move(self, waypoint);
        self->movement->group_speed = group_speed;
        return true;
    }
    if (S_OrderAttacks(order)) {
        order_attackmove(self, waypoint);
        self->movement->group_speed = group_speed; /* #792: a group's attack-move keeps formation; it dropped the cap */
        return true;
    }
    return false;
}

static bool unit_is_rally_order(edict_t const *self, cstring_t order) { return !strcmp(order, "setrally") || (!strcmp(order, "smart") && G_UnitHasRally(self)); }

static bool unit_issue_target_order(edict_t *self, cstring_t order, edict_t *target,
                                    bool queue, uint32_t issuer_player) {
    if (!self || !order || !target || !target->inuse || !unit_order_name_valid(order)) return false;
    if (!S_ManaFlareAllowsOrder(self, order) || S_SpellOrdersLocked(self)) return false;
    bool const rally = unit_is_rally_order(self, order);
    /* Fix (#2875): upgrading structures still accept rally orders in 1.29.2, and target-rally fires target-order events. */
    if (M_IsDead(self) || (!rally && G_BuildingUpgradeActive(self)) || !S_AncientCanReceiveOrder(self) ||
        (!queue && G_UnitIsBuildingInside(self)) || S_BindRefusesOrder(self, order, target)) return false;
    if (rally) {
        if (!queue) G_ClearUnitOrderQueue(self);
        bool const accepted = G_SetRallyEntity(self, target);
        if (accepted) unit_publish_target_order(self, order, target, issuer_player);
        return accepted;
    }
    /* So is a revival: an Altar's revive order queues the Hero as its button does (s_train.c). A script's
     * IssueTargetOrderById(altar, 852039, hero) was refused, which 1.29.2 accepts (issue #692). */
    if (!strcmp(order, "revive")) return G_QueueHeroRevive(self, target);
    if (S_GoldMineWorkerIsInside(self)) {
        /* Only known safe movement/resource orders can be admitted while the
         * miner is hidden. Spells, item pickup, construction and arbitrary
         * Smart ability dispatch still require immediate validation. */
        bool const harvest = !strcmp(order, "harvest") || !strcmp(order, "smart");
        bool const resource = (S_HarvestCanGold(self) && S_GoldMineCanHarvest(target)) ||
            (S_HarvestCanLumber(self) && target->targtype == TARG_TREE && !M_IsDead(target));
        bool const follow = !strcmp(order, "move") && (target->svflags & SVF_MONSTER) &&
            S_UnitCanTranslate(self);
        if ((!harvest || !resource) && !follow) return false;
        return unit_defer_goldmine_order(self, order, UNIT_ORDER_TARGET_ENTITY,
                                         NULL, target, queue, issuer_player, 0.0f);
    }
    if (!strcmp(order, "harvest")) {
        /* Shift-Harvest uses the same validated, generation-guarded FIFO as
         * Smart. It must never interrupt a still-active resource phase. */
        bool const valid = (G_ActorHasSkill(self, "Awha") && G_ActorHasSkill(target, "Aegm")) ||
            (G_ActorHasSkill(self, "Aaha") && G_ActorHasSkill(target, "Abgm")) ||
            (S_HarvestCanGold(self) && S_GoldMineCanHarvest(target)) ||
            (S_HarvestGathers(self, RETURN_RESOURCE_LUMBER) && target->targtype == TARG_TREE && !M_IsDead(target));
        if (!valid) return false;
        if (queue && G_UnitHasActiveOrder(self) &&
            (S_HarvestCanGold(self) || S_HarvestCanLumber(self))) {
            return G_QueueUnitOrder(self, order, UNIT_ORDER_TARGET_ENTITY, NULL, target, issuer_player, 0.0f, 0);
        }
        bool accepted = false;
        if (G_ActorHasSkill(self, "Awha") && G_ActorHasSkill(target, "Aegm"))
            accepted = S_CargoOrderBoard(self, target);
        else if (G_ActorHasSkill(self, "Aaha") && G_ActorHasSkill(target, "Abgm"))
            accepted = S_AcolyteHarvestOrder(self, target);
        else if (S_HarvestCanGold(self) && S_GoldMineCanHarvest(target))
            accepted = harvest_gold_order(self, target);
        else if (target->targtype == TARG_TREE && !M_IsDead(target))
            accepted = S_HarvestGather(self, target); /* a Wisp's Awha as well as Harvest (#1675) */
        if (accepted) {
            if (!queue) G_ClearUnitOrderQueue(self);
            G_CreepGuardExplicitOrder(self);
            S_UnitAbilityOrderAccepted(self, order);
            unit_set_active_order(self, order, UNIT_ORDER_TARGET_ENTITY, NULL, target, issuer_player, 0.0f);
            unit_publish_target_order(self, order, target, issuer_player);
        }
        return accepted;
    }
    {
        uint32_t const spell_code = G_UnitSpellForOrder(self, order);
        if (spell_code) {
            bool accepted;
            /* Shift-queued spell casts need a spell-aware queue entry with a
             * stable target snapshot. Leave that unsupported rather than
             * silently enqueueing them as movement orders. */
            if (queue) return false;
            G_ClearUnitOrderQueue(self);
            accepted = S_IssueOrderSpells(&MAKE(spellOrder_t, .caster = self, .code = spell_code, .unit = target, .order = order));
            if (accepted) {
                G_CreepGuardExplicitOrder(self);
                S_UnitAbilityOrderAccepted(self, order);
                unit_set_active_order(self, order, UNIT_ORDER_TARGET_ENTITY, NULL, target, issuer_player, 0.0f);
            }
            return accepted;
        }
    }
    /* 1.29.2 ignores a second attack on the unit this one already attacks: the native returns true and no
     * ISSUED_TARGET_ORDER fires (#1302, probe repeat-order-events.j), by "attack", by its id or by "smart" on a hostile
     * unit. A follow, a move on a unit and every repeated point or immediate order fire again. */
    if (!queue && G_GetIssuedOrderTarget(self) == target && unit_attack_order(self, G_OrderId(order), target) &&
        unit_attack_order(self, G_GetCurrentOrderId(self), target))
        return true;
    if (queue && strcmp(order, "smart") && strcmp(order, "move") && !S_OrderAttacks(order) && strcmp(order, "patrol") &&
        !S_RepairTakesOrder(self, order) && strcmp(order, "harvest") && strcmp(order, "militia") && strcmp(order, "militiaoff")) {
        /* Only orders with an owning ability may enter the FIFO. Generic
         * queued replay can then dispatch their concrete target order. */
        if (!FindAbilityByOrder(order)) return false;
    }

    /* A Shift-queued order fires its issued-order event when it starts (unit_start_next_queued_order, #1988). */
    if (queue && G_UnitHasActiveOrder(self))
        return G_QueueUnitOrder(self, order, UNIT_ORDER_TARGET_ENTITY, NULL, target, issuer_player, 0.0f, 0);
    if (!queue) G_ClearUnitOrderQueue(self);
    {
        bool const accepted = unit_issuetargetorder_now(self, order, target);
        if (accepted) {
            G_CreepGuardExplicitOrder(self);
            S_UnitAbilityOrderAccepted(self, order);
            unit_set_active_order(self, order, UNIT_ORDER_TARGET_ENTITY, NULL, target, issuer_player, 0.0f);
            unit_publish_target_order(self, order, target, issuer_player);
            S_AttackSwingNow(self); /* a ready attacker swings in the order call (#1437) */
            S_WorkStartNow(self); /* and a worker or transport in reach begins its work (#3201) */
            S_BindLosesOrder(self); /* under a net, say (#2139) */
        }
        return accepted;
    }
}

/* Fix (#1602): a unit without a weapon takes an attack on a unit as an attack-move to where that unit stands, with the
 * issued point event (1.29.2, disarm-orders.j: a Footman without Aatk answered true, raised point order 851983 and
 * walked to its enemy); S_OrderAttack refused it. So does an empty Cargo Hold's (Abun, #1719, abun-disarm.j), and a
 * unit at a tree its weapons do not list (#3008) or an item it cannot attack (#3025). */
bool G_IssueUnitTargetOrder(edict_t *self, cstring_t order, edict_t *target, bool queue, uint32_t issuer_player) {
    if (self && order && target && target->inuse && S_OrderAttacks(order) &&
        ((target->svflags & SVF_MONSTER) || G_GetDestructable(target) || G_IsItem(target)) &&
        S_AttackOrderUsesPoint(self, target))
        return G_IssueUnitPointOrder(self, order, &target->s.origin2, queue, issuer_player, 0.0f);
    return unit_issue_target_order(self, order, target, queue, issuer_player);
}

static void unit_set_queued_group_move(edict_t *self, uint32_t group_move_id,
                                       vec2_t const *group_goal) {
    if (!group_goal) return;
    unitOrderQueue_t *fifo = &self->orders->queue;
    unitOrder_t *entry = &fifo->entries[(fifo->head + fifo->count - 1) % MAX_UNIT_ORDER_QUEUE];
    entry->group_move_id = group_move_id;
    entry->group_goal = *group_goal;
}

bool unit_issue_point_order(edict_t *self, cstring_t order, pointOrderParams_t const *params) {
    vec2_t const *point = params->point;
    vec2_t const *group_goal = params->group_goal;
    uint32_t const group_move_id = params->group_move_id;
    uint32_t const issuer_player = params->issuer_player;
    float const group_speed = params->group_speed;
    bool const queue = params->queue;
    /* A group member walks to its own slot, but its issued point is the group's: 1.29.2's GetOrderPointX reads the
     * GroupPointOrder's point for every unit (#682). It read the slot. */
    vec2_t const *issued = group_goal ? group_goal : point;
    if (!self || !order || !point || !unit_order_name_valid(order)) return false;
    if (!S_ManaFlareAllowsOrder(self, order) || S_SpellOrdersLocked(self)) return false;
    bool const rally = unit_is_rally_order(self, order);
    if (M_IsDead(self) || (!rally && G_BuildingUpgradeActive(self)) || !S_AncientCanReceiveOrder(self) ||
        (!queue && G_UnitIsBuildingInside(self))) return false;
    /* Rally-point changes are metadata and apply immediately even while upgrading or Shift is down (#2875). */
    if (rally) {
        bool accepted;
        if (!queue) G_ClearUnitOrderQueue(self);
        accepted = G_SetRallyPoint(self, point);
        if (accepted) {
            G_PublishIssuedPointOrder(self, unit_order_event_id(order), point,
                                      issuer_player, order);
        }
        return accepted;
    }
    if (S_GoldMineWorkerIsInside(self)) {
        /* A point order can be legally admitted while its physical execution
         * is deferred until after the current mine interval. */
        if ((strcmp(order, "move") && strcmp(order, "smart") &&
             strcmp(order, "patrol") && !S_OrderAttacks(order)) ||
            !S_UnitCanTranslate(self) || (self->aiflags & AI_IMMOBILE) ||
            (S_OrderAttacks(order) && S_UnitPolymorphed(self))) return false;
        if (!unit_defer_goldmine_order(self, order, UNIT_ORDER_TARGET_POINT,
                                      point, NULL, queue, issuer_player, group_speed)) return false;
        unit_set_queued_group_move(self, group_move_id, group_goal);
        return true;
    }
    {
        uint32_t const spell_code = G_UnitSpellForOrder(self, order);
        abilityitem_t const owner = MAKE(abilityitem_t, .ability = spell_code || queue ? NULL : FindAbilityByOrder(order));
        intptr_t const owned = owner.ability ? S_AbilityMessage(self, A_POINT_ORDER, &MAKE(abilityCall_t, .item = &owner, .point = point, .order = order)) : ABILITY_ORDER_UNHANDLED; /* an ability's own point order, e.g. Drop's unloadall (#2178) */
        if (spell_code || owned != ABILITY_ORDER_UNHANDLED) {
            bool accepted;
            if (queue) return false;
            G_ClearUnitOrderQueue(self);
            accepted = spell_code ? S_IssueOrderSpells(&MAKE(spellOrder_t, .caster = self, .code = spell_code, .point = point, .order = order)) :
                owned == ABILITY_ORDER_ACCEPTED;
            if (accepted) {
                G_CreepGuardExplicitOrder(self);
                S_UnitAbilityOrderAccepted(self, order);
                unit_set_active_order(self, order, UNIT_ORDER_TARGET_POINT, point, NULL, issuer_player, group_speed);
                if (!spell_code) G_PublishIssuedPointOrder(self, unit_order_event_id(order), point, issuer_player, order);
            }
            return accepted;
        }
    }
    if (G_UnitStandsFast(self) && strcmp(order, "attackground")) return false;
    if (strcmp(order, "smart") && strcmp(order, "move") && !S_OrderAttacks(order) &&
        strcmp(order, "patrol") && strcmp(order, "attackground")) return false;

    /* Fix (#1474): a move given during a morph's hold was carried out at once. 1.29.2 issued a move, smart, attack-move
     * and patrol given then only on the frame of the morph's ENDCAST, the morph's order current until then
     * (tools/parity/probes/morph-order-wait.j): it waits in the queue, which a hold keeps shut
     * (G_UnitStartNextQueuedOrder), and the hold's end issues it (G_UnitIssueHeldOrder). Attack-ground is not measured. */
    if (strcmp(order, "attackground") && S_SpellIsHeld(self)) {
        if (!queue) G_ClearUnitOrderQueue(self);
        if (!G_QueueUnitOrder(self, order, UNIT_ORDER_TARGET_POINT, point, NULL, issuer_player, group_speed, 0))
            return false;
        unit_set_queued_group_move(self, group_move_id, group_goal);
        return true;
    }
    if (queue && G_UnitHasActiveOrder(self)) {
        bool const accepted = G_QueueUnitOrder(self, order, UNIT_ORDER_TARGET_POINT, point, NULL,
                                               issuer_player, group_speed, 0);
        if (accepted) unit_set_queued_group_move(self, group_move_id, group_goal); /* its event fires as it starts */
        return accepted;
    }
    if (!queue) G_ClearUnitOrderQueue(self);
    {
        bool const accepted = unit_issueorder_now(self, order, params);
        if (accepted) {
            G_CreepGuardExplicitOrder(self);
            S_UnitAbilityOrderAccepted(self, order);
            unit_set_active_order(self, order, UNIT_ORDER_TARGET_POINT, point, NULL, issuer_player, group_speed);
            if (self->movement && group_goal) {
                self->movement->group_move_id = group_move_id;
                self->movement->group_goal = *group_goal;
                self->movement->group_speed_checked = false;
            }
            uint32_t const id = params->movement_event_id ? params->movement_event_id : unit_order_event_id(order);
            G_PublishIssuedPointOrder(self, id, issued, issuer_player, order);
            /* A repeated attack-move can reacquire immediately. As for target orders, swing only
             * after publishing the order and installing formation speed, since a swing releases movement. */
            if (S_OrderAttacks(order)) S_AttackSwingNow(self);
            S_BindLosesOrder(self); /* a patrol under a net, say (#2139) */
        }
        return accepted;
    }
}

/* Fix (#1988): a Shift-queued point or target order fires its issued-order event here, as it starts; 1.29.2 fired a
 * queued move's and a queued build's when each began (issue-queue.j), and the engine fired them at the click. */
static bool unit_start_next_queued_order(edict_t *self) {
    unitOrder_t queued;

    if (!self || M_IsDead(self) || !S_AncientCanReceiveOrder(self)) return false;
    while (unit_queue_pop(self, &queued)) {
        if (queued.target_type == UNIT_ORDER_TARGET_POINT) {
            if (unit_issueorder_now(self, queued.order, &MAKE(pointOrderParams_t, .point = &queued.point,
                                                              .group_speed = queued.group_speed))) {
                if (strcmp(queued.order, "patrol") && strcmp(queued.order, "attackground") && self->movement) {
                    self->movement->group_move_id = queued.group_move_id;
                    self->movement->group_goal = queued.group_goal;
                    self->movement->group_speed_checked = false;
                }
                S_UnitAbilityOrderAccepted(self, queued.order);
                unit_set_active_order(self, queued.order, queued.target_type, &queued.point,
                                      queued.target_type == UNIT_ORDER_TARGET_ENTITY ? globals.edicts + queued.target_number : NULL,
                                      queued.issuer_player, queued.group_speed);
                G_PublishIssuedPointOrder(self, unit_order_event_id(queued.order),
                                          queued.group_move_id || Vector2_len(&queued.group_goal) > 0 ?
                                          &queued.group_goal : &queued.point, /* the click, not where it can stand */
                                          queued.issuer_player, queued.order);
                return true;
            }
        } else if (queued.target_type == UNIT_ORDER_TARGET_ENTITY) {
            edict_t *target;
            if (queued.target_number >= globals.num_edicts) continue;
            target = globals.edicts + queued.target_number;
            if (!target->inuse || target->spawn_time != queued.target_spawn_time) continue;
            if (unit_issuetargetorder_now(self, queued.order, target)) {
                S_UnitAbilityOrderAccepted(self, queued.order);
                unit_set_active_order(self, queued.order, queued.target_type, &queued.point,
                                      queued.target_type == UNIT_ORDER_TARGET_ENTITY ? globals.edicts + queued.target_number : NULL,
                                      queued.issuer_player, queued.group_speed);
                unit_publish_target_order(self, queued.order, target, queued.issuer_player);
                return true;
            }
        } else if (queued.target_type == UNIT_ORDER_TARGET_NONE) {
            if (!strcmp(queued.order, "returnresources")) {
                if (S_HarvestIssueReturnResources(self)) {
                    S_UnitAbilityOrderAccepted(self, queued.order);
                    unit_set_active_order(self, queued.order, UNIT_ORDER_TARGET_NONE,
                                          NULL, NULL, queued.issuer_player, 0.0f);
                    return true;
                }
                continue; /* cargo/drop-off no longer permits Return */
            }
            bool const hold = !strcmp(queued.order, "holdposition");
            if (hold || !strcmp(queued.order, "stop")) {
                if (hold && !S_HoldPositionQueued(self)) return false;
                if (!hold) order_stop_queued(self);
                /* One that a morph's hold (S_StopWaits) or a Gold Mine kept waiting is issued now; with Shift it was
                 * at the click. */
                if (queued.order_id) G_PublishIssuedImmediateOrder(self, queued.order_id, queued.issuer_player, queued.order);
                return true;
            }
            if (S_UnitQueuedOrderEvent(self, &queued, A_QUEUE_ORDER_START)) return true;
        } else if (S_UnitQueuedOrderEvent(self, &queued, A_QUEUE_ORDER_START)) return true;
    }
    return false;
}

/* A queued order takes creep-guard ownership when it starts, not when it is
 * accepted: until then the running auto-acquired attack stays leashed. */
bool G_UnitStartNextQueuedOrder(edict_t *self) {
    /* A morph's hold keeps the queue shut: an order given during it waits for the hold's end (#1474). */
    bool const started = !(G_UnitQueuedOrderCount(self) && S_SpellIsHeld(self)) && unit_start_next_queued_order(self);
    if (started) G_CreepGuardExplicitOrder(self);
    else G_ClearActiveUnitOrder(self);
    return started;
}

/* The end of a morph's hold with `waiting` orders queued during it (unit_issue_point_order): the first starts now, on
 * the frame of the morph's ENDCAST, as 1.29.2 issued it (#1474), unless the stand at the hold's end already started
 * it. Starting fires its issued-order event (#1988). A FINISH or ENDCAST trigger that gave its own order owns the unit. */
void G_UnitIssueHeldOrder(edict_t *self, uint32_t waiting) {
    if (!G_GetCurrentOrderId(self) && G_UnitQueuedOrderCount(self) == waiting) G_UnitStartNextQueuedOrder(self);
}

bool unit_issuetargetorder(edict_t *self, cstring_t order, edict_t *target) {
    if (!S_AncientCanReceiveOrder(self)) return false;
    return G_IssueUnitTargetOrder(self, order, target, false, self ? self->s.player : 0);
}

bool unit_issueorder(edict_t *self, cstring_t order, vec2_t const *point) {
    return G_IssueUnitPointOrder(self, order, point, false, self ? self->s.player : 0, 0.0f);
}

/* Rebind an existing edict to another WC3 unit type while retaining its
 * authoritative identity and runtime ownership.  Transformation abilities
 * use this instead of CreateUnit/RemoveUnit so JASS handles, selection, and
 * trigger references keep pointing at the same unit. */
bool G_TransformUnitType(edict_t *unit, uint32_t type) {
    gameClient_t *client;
    float health_ratio, temporary_armor, temporary_health, temporary_mana;
    float temporary_attack1, temporary_attack2;
    heroMorph_t carry;
    bool hero;
    uint32_t old_flags;
    bool source_building, target_building;
    /* SP_SpawnUnit initializes guards for new entities; a morph is not a spawn.
     * Snapshot just the guard-owned fields, not the entire movement state. */
    vec2_t creep_guard_origin;
    uint32_t creep_guard_last_hit_ms, creep_guard_outside_ms;
    uint32_t creep_guard_return_retries, creep_guard_retry_at_ms;
    bool creep_guard_enabled;
    creepGuardPhase_t creep_guard_phase;

    if (!unit || !type || !G_UnitUI(type)->modelFile) return false;
    hero = G_HeroMorphSave(unit, &carry);
    source_building = G_UnitIsBuilding(unit->class_id);
    target_building = G_UnitIsBuilding(type);
    /* Keep pathing/lifecycle ownership coherent: morphs may stay within the
     * mobile-unit family or within the building family, but never cross it. */
    if (source_building != target_building) return false;
    health_ratio = unit->health.max_value > 0.0f ? unit->health.value / unit->health.max_value : 1.0f;
    edictStat_t const mana = unit->mana;
    float const training = hero ? 0.0f : G_UnitUpgradeEffectBonus(unit, ID_UPGRADE_EFFECT_MAX_MANA);
    temporary_armor = unit->unit_state->temporary_armor_bonus;
    temporary_health = unit->unit_state->temporary_health_bonus;
    temporary_mana = unit->unit_state->temporary_mana_bonus;
    temporary_attack1 = unit->unit_state->attack1.temporaryDamageBonus;
    temporary_attack2 = unit->unit_state->attack2.temporaryDamageBonus;
    old_flags = unit->s.flags;
    creep_guard_origin = unit->orders->creep_guard_origin;
    creep_guard_last_hit_ms = unit->orders->creep_guard_last_hit_ms;
    creep_guard_outside_ms = unit->orders->creep_guard_outside_ms;
    creep_guard_return_retries = unit->orders->creep_guard_return_retries;
    creep_guard_retry_at_ms = unit->orders->creep_guard_retry_at_ms;
    creep_guard_enabled = unit->orders->creep_guard_enabled;
    creep_guard_phase = unit->orders->creep_guard_phase;
    /* Fix (#1891): SP_SpawnUnit adds the target type's rhpr research; the source type's stayed, so a Headhunter
     * turned Berserker regenerated 0.25 + 2 x 0.8 a second (retail 1.05). Items and uhpr keep theirs. */
    unit->unit_state->health_regen_bonus -= G_UnitUpgradeEffectBonus(unit, ID_UPGRADE_EFFECT_HEALTH_REGEN);

    G_ClearUnitFood(unit);
    if (source_building) unit->pathtex = NULL;
    if (old_flags & EF_FOW_BLOCKER) G_FowMarkBlockersDirty();
    uint32_t const previous_type = unit->class_id;
    unit->class_id = unit->s.class_id = type;
    unit->skin = 0;
    G_BindEntityData(unit);
    unit->s.flags &= ~(EF_BUILDING | EF_FOW_BLOCKER | EF_FOW_REVEALER);
    unit->aiflags &= ~(AI_FLYING | AI_IMMOBILE);
    unit->s.shadow = 0;
    memset(&unit->unit_state->attack1, 0, sizeof(unit->unit_state->attack1));
    memset(&unit->unit_state->attack2, 0, sizeof(unit->unit_state->attack2));
    unit->unit_state->permanent_armor_bonus = 0.0f;
    unit->unit_state->permanent_health_bonus = 0.0f;
    unit->unit_state->weaps_on = 0; /* the source type's renw research; SP_SpawnUnit applies the target's */
    /* Fix (#1716): only rmnr research writes this, and SP_SpawnUnit adds the target type's; kept, every morph added
     * it again (Bear Form regenerated 0.333 + 2 x 0.65 a second, retail 0.333 + 0.65). */
    unit->unit_state->mana_regen_bonus = 0.0f;
    unit->unit_state->temporary_armor_bonus = 0.0f;
    unit->unit_state->temporary_health_bonus = 0.0f;
    unit->unit_state->temporary_mana_bonus = 0.0f;
    G_SpawnUnitForm(unit, previous_type);
    /* Spawn rebinding initializes the new type's base Hero state; a Hero form keeps the Hero's own (units/hero_morph.c). */
    if (hero) G_HeroMorphTake(unit, &carry);
    /* A transformation retains the same handle, owner, and guard post. Do not
     * silently recapture its current position or re-enable a disabled guard. */
    unit->orders->creep_guard_origin = creep_guard_origin;
    unit->orders->creep_guard_last_hit_ms = creep_guard_last_hit_ms;
    unit->orders->creep_guard_outside_ms = creep_guard_outside_ms;
    unit->orders->creep_guard_return_retries = creep_guard_return_retries;
    unit->orders->creep_guard_retry_at_ms = creep_guard_retry_at_ms;
    unit->orders->creep_guard_enabled = creep_guard_enabled;
    unit->orders->creep_guard_phase = creep_guard_phase;
    G_ApplyTemporaryMaxHealthBonus(unit, temporary_health);
    G_ApplyTemporaryMaxManaBonus(unit, temporary_mana);
    G_SetHealth(unit, MIN(unit->health.max_value, MAX(0.0f, unit->health.max_value * health_ratio)));
    unit->mana.value = G_FormMana(unit, mana, training);
    G_ApplyTemporaryArmorBonus(unit, temporary_armor);
    unit->unit_state->attack1.temporaryDamageBonus = temporary_attack1;
    unit->unit_state->attack2.temporaryDamageBonus = temporary_attack2;
    G_ActivateUnitFood(unit);
    unit->animation = NULL;
    gi.LinkEntity(unit);
    if (target_building) CM_BakeStaticObstacles();
    client = G_GetPlayerClientByNumber(unit->s.player);
    if (client && client->ps.number == unit->s.player) G_InvalidateCommands(client);
    G_InvalidateUnitInfoPanel(unit);
    G_InvalidateUnitPortrait(unit);
    G_InvalidateUnitShortcutsForUnit(unit);
    return true;
}

/* Whether an instant cast or a toggle about to end the unit's order leaves it holding its acquisition (#1521): it had
 * an order to end, or a hold already that the order's publish would clear. 1.29.2's idle Demon Hunters, and one in a
 * fight it had taken on itself, acquired as before after Immolation (tsc8.j, tsc9.j); unimmolation kept a hold
 * (tsc4.j). */
bool G_OrderHoldsAcquire(edict_t const *self) {
    return G_GetCurrentOrderId(self) || (self->orders && self->orders->acquire_held);
}

/* A toggle's on or off order ("immolation", "undefend"), answered by the toggle's own procedure, which turns it that
 * way; the cast of G_UnitSpellForOrder would flip one already on. An autocast spell's on or off order ("raisedeadon",
 * "slowoff") switches its autocast as the command card's right-click does (G_SetUnitAutocast). Either is refused when it
 * is so already: "healon" on a Priest, whose Heal is on from birth, returned false in 1.29.2 (autocast.md#script-orders).
 * Unhandled when the unit has neither with that order. Toggles were refused before issue #480, autocasts before #709. */
static abilityOrderResult_t unit_toggle_order(edict_t *self, cstring_t order) {
    uint32_t const toggle = S_UnitAbilityForOrder(self, order, true);
    abilityitem_t const item = S_AbilityItem(toggle);
    abilityCall_t const call = MAKE(abilityCall_t, .item = &item, .order = order);
    bool const on = S_ToggleOrderState(toggle, order) == 1, hold = G_OrderHoldsAcquire(self);
    if (!toggle) return ABILITY_ORDER_UNHANDLED;
    if (item.ability->flags & AB_TOGGLE ? !S_AbilityMessage(self, A_ORDER, &call) :
        !S_AutocastOrder(self, toggle, on)) return ABILITY_ORDER_REJECTED; /* "innerfireon" unresearched too (#3096) */
    G_PublishIssuedImmediateOrder(self, G_OrderId(order), self->s.player, order);
    /* Fix (#1521): a toggle's order replaces the unit's and ends at once, and acquisition holds as after an instant
     * cast. 1.29.2's Footman given Defend while it attacked stopped, read no current order and stood beside the enemy
     * for 25 s; unimmolation kept the Demon Hunter's hold (tsc3.j, tsc4.j). A walking Footman given Defend or
     * undefend stopped at once (tsc5.j). The engine went on attacking and walking under Defend. A unit with no current
     * order, idle or in a fight it took on itself, keeps acquiring (tsc8.j, tsc9.j). Fix (#1856): an autocast's on or
     * off order ("healoff") does the same; 1.29.2's Priest under Move or an Attack order stopped and held, and one
     * fighting on its own fought on (toggle-current-order.j). The engine walked and attacked on. Fix (#3323): so does an
     * arrow's ("unflamingattack", arrow-current-order.j), which was left out. The stop waits for the order's own event,
     * which read the order in 1.29.2 for every toggle, and ends it there (G_IssuedOrderEventRan). */
    if (!hold) return ABILITY_ORDER_ACCEPTED;
    G_InitUnitOrders(self);
    self->orders->acquire_held = true;
    return ABILITY_ORDER_ACCEPTED;
}

/* An immediate order naming one of the unit's spells: a targetless cast, or one that picks its own target. */
static bool unit_immediate_spell_order(edict_t *self, cstring_t order, uint32_t spell_code) {
    bool accepted, hold = G_OrderHoldsAcquire(self);
    if (WC3_MISHA_DEBUG_ENABLED() && !strcmp(order, "spiritwolf")) {
        fprintf(stderr,
                "WC3_MISHA order unit=%u id=%.4s player=%u order=%s ability=%.4s mana=%.1f/%.1f\n",
                (unsigned)self->s.number, (cstring_t)&self->class_id,
                (unsigned)self->s.player, order, (cstring_t)&spell_code,
                self->mana.value, self->mana.max_value);
    }
    if (S_SpellTargetTypeForCode(S_SpellAbilityForCode(spell_code), spell_code) != SPELL_TARGET_NONE)
        return G_TakeBareSpellOrder(self, spell_code, order);
    accepted = S_CastOrderSpells(self, spell_code, order); /* issues the order as the cast starts (#2184) */
    if (WC3_MISHA_DEBUG_ENABLED() && !strcmp(order, "spiritwolf"))
        fprintf(stderr, "WC3_MISHA order-result unit=%u ability=%.4s accepted=%u mana=%.1f/%.1f\n",
                (unsigned)self->s.number, (cstring_t)&spell_code,
                (unsigned)accepted, self->mana.value, self->mana.max_value);
    if (!accepted) return false;
    /* #3282: a trigger of this cast's events gave the unit another order, which is its own from there. */
    uint32_t const now = G_GetCurrentOrderId(self);
    if (now && now != G_OrderId(order)) return true;
    G_CreepGuardExplicitOrder(self);
    S_UnitAbilityOrderAccepted(self, order);
    unit_set_active_order(self, order, UNIT_ORDER_TARGET_NONE, NULL, NULL, self->s.player, 0.0f);
    /* Fix (#1378): a targetless cast's order ends with it. 1.29.2 read no current order right after Avatar, Wind Walk
     * and Bladestorm, whose ENDCAST fires inside the order; the engine published the order after the cast had ended,
     * and kept it. A cast still in its cast point, backswing or channel keeps its order until that ends. */
    if (S_SpellIsCasting(self) || S_SpellIsChanneling(self)) return true;
    G_EndCurrentOrder(self);
    /* Fix (#1521): a cast that ended inside its order leaves the unit acquiring nothing until its next ordinary
     * order. 1.29.2's Demon Hunter, Naga, Paladin and Troll Berserker stood beside the enemy they had attacked for
     * 25 s after Immolation, Mana Shield, Divine Shield and Berserk (tsc3.j, tsc4.j); the engine acquired it again
     * 0.9 s after. Thunder Clap and War Stomp, with a cast point, end in spell_cast_end and acquire at once. Only an
     * order the cast ended holds: idle Demon Hunters took on Wisps made beside them after Immolation, and one in a
     * fight it took on itself (no current order) went on attacking (tsc8.j, tsc9.j). */
    if (!hold) return true;
    G_InitUnitOrders(self);
    self->orders->acquire_held = true;
    return true;
}

/* The instant toggle (Immolation, Mana Shield) that `order` turns on while it is off, or 0. Fix (#1381): 1.29.2 casts
 * it as an instant spell, CHANNEL to ENDCAST inside the order call with its cost and cooldown, the unit's order
 * replaced and over at once (heroprobe nightelf and neutral). The engine switched it on with no cast: no event, no
 * cooldown, Mana Shield for free, and the order stayed current. Off orders and Defend's stay plain toggles. */
static uint32_t unit_instant_toggle_on(edict_t *self, cstring_t order) {
    uint32_t const code = S_UnitAbilityForOrder(self, order, true);
    abilityitem_t const item = S_AbilityItem(code);
    abilityCall_t const call = MAKE(abilityCall_t, .item = &item);
    return code && item.ability && (item.ability->flags & AB_INSTANT) && S_ToggleOrderState(code, order) == 1 &&
        !S_AbilityMessage(self, A_TOGGLE_ON, &call) ? code : 0;
}

bool unit_issueimmediateorder(edict_t *self, cstring_t order) {
    uint32_t toggle;
//    printf("%.4s %s\n", &self->class_id, order);
    if (!self || !order) {
        return false;
    }
    if (!S_AncientCanReceiveOrder(self)) return false;
    if (!S_ManaFlareAllowsOrder(self, order)) return false;
    /* A Channel with Disable Other Abilities takes a stop that changes nothing and refuses the rest (1.29.2). */
    if (S_SpellOrdersLocked(self)) return !strcmp(order, "stop") && S_MirrorImageTakesStop(self);
    if (G_BuildingUpgradeActive(self)) return false;
    if (M_IsDead(self)) return false;
    if (S_GoldMineWorkerIsInside(self)) {
        if (strcmp(order, "stop") && strcmp(order, "holdposition")) return false;
        return unit_defer_goldmine_order(self, order, UNIT_ORDER_TARGET_NONE,
                                         NULL, NULL, false, self->s.player, 0.0f);
    }
    if (!strcmp(order, "returnresources")) {
        if (!S_HarvestIssueReturnResources(self)) return false;
        G_ClearUnitOrderQueue(self);
        G_CreepGuardExplicitOrder(self);
        S_UnitAbilityOrderAccepted(self, order);
        unit_set_active_order(self, order, UNIT_ORDER_TARGET_NONE, NULL, NULL, self->s.player, 0.0f);
        G_PublishIssuedImmediateOrder(self, G_OrderId(order), self->s.player, order);
        return true;
    }
    if (!strcmp(order, "stop")) {
        if (S_StopWaits(self)) return true;
        if (!G_CutChannelForOrder(self)) return false;
        G_ClearUnitOrderQueue(self);
        order_stop(self);
        G_ClearActiveUnitOrder(self);
        G_CreepGuardExplicitOrder(self);
        S_UnitAbilityOrderAccepted(self, order);
        G_PublishIssuedImmediateOrder(self, G_OrderId(order), self->s.player, order);
        return true;
    }
    if (!strcmp(order, "holdposition")) {
        bool const accepted = S_HoldPosition(self);
        if (accepted) {
            G_CreepGuardExplicitOrder(self);
            S_UnitAbilityOrderAccepted(self, order);
            unit_set_active_order(self, order, UNIT_ORDER_TARGET_NONE, NULL, NULL, self->s.player, 0.0f);
            G_PublishIssuedImmediateOrder(self, G_OrderId(order), self->s.player, order);
        }
        return accepted;
    }
    if ((toggle = unit_instant_toggle_on(self, order))) return unit_immediate_spell_order(self, order, toggle);
    ability_t const *ability = FindAbilityByOrder(order);
    if (ability) {
        uint32_t code = (ability->proc == CAbilityReplenishLife || ability->proc == CAbilityReplenishMana) ?
            G_UnitSpellForOrder(self, order) : 0;
        abilityitem_t item = MAKE(abilityitem_t, .code = code, .ability = ability);
        abilityCall_t call = MAKE(abilityCall_t, .item = &item, .order = order);
        uint32_t const mark = level.events.write; /* where 1.29.2 fires the order's own event: before the ability acts */
        bool const accepted = S_AbilityMessage(self, A_ORDER, &call);
        if (accepted) {
            uint32_t own;
            G_CreepGuardExplicitOrder(self);
            S_UnitAbilityOrderAccepted(self, order);
            unit_set_active_order(self, order, UNIT_ORDER_TARGET_NONE, NULL, NULL, self->s.player, 0.0f);
            own = level.events.write;
            G_PublishIssuedImmediateOrder(self, G_OrderId(order), self->s.player, order);
            G_RaiseQueuedEvents(mark, own); /* ahead of the events the ability queued for others (#2158) */
            return true;
        }
    }
    {
        uint32_t const spell_code = G_UnitSpellForOrder(self, order);
        if (spell_code) {
            abilityitem_t const item = S_AbilityItem(spell_code);
            if (item.ability && item.ability->proc == CAbilityNeutralSpell) {
                abilityCall_t const call = MAKE(abilityCall_t, .item = &item, .order = order);
                return S_AbilityMessage(self, A_ORDER, &call) != 0;
            }
            return unit_immediate_spell_order(self, order, spell_code);
        }
    }
    switch (unit_toggle_order(self, order)) {
    case ABILITY_ORDER_ACCEPTED: return true;
    case ABILITY_ORDER_REJECTED: return false;
    default: break;
    }
    /* 1.29.2 raises the order, then "harvest" at the mine or tree it found, the current order (order-bare.j). Ours
     * raised no harvest and read 852021 or 852022 for as long as the worker gathered. */
    if (!strcmp(order, "autoharvestgold") ? harvest_auto_start_gold(self) :
        !strcmp(order, "autoharvestlumber") && harvest_auto_start_lumber(self)) {
        G_PublishIssuedImmediateOrder(self, G_OrderId(order), self->s.player, order);
        unit_publish_target_order(self, "harvest", S_HarvestAutoGoal(self), self->s.player);
        return true;
    }
    return false;
}

/* Is `order` the cast order of a spell 1.29.2 lets no script order (AB_NO_SCRIPT_ORDER: Raise Dead, Carrion Beetles,
 * Cannibalize)? Its natives returned false in every form, with a corpse in reach, while the button and autocast cast
 * it (raise-dead.md#script-orders). Only the cast order: an autocast's on and off orders are other orders. The three
 * ById entries below are the natives' and nobody else's; a script cast these as the button does before (#656). */
static bool unit_script_order_refused(edict_t *self, cstring_t order) {
    uint32_t const code = G_UnitSpellForOrder(self, order);
    abilityitem_t const item = S_AbilityItem(code);
    cstring_t const own = item.ability && (item.ability->flags & AB_NO_SCRIPT_ORDER) ? S_AbilityOrder(self, code) : NULL;
    return own && G_OrderId(own) == G_OrderId(order);
}

/* The ById order natives, and through G_StringOrderId the string ones. An order-table id runs its named order; any
 * other id is a production order carrying the produced type's rawcode, as on retail's train, upgrade and research
 * buttons, so GetIssuedOrderId() reads 'hfoo' after a Footman is queued. On a shop it is the sale of that rawcode
 * to the shop's owner, as its button sells (Line Tower Wars' send shops); it was refused before. */
bool G_IssueImmediateOrderById(edict_t *self, uint32_t id) {
    cstring_t const order = G_OrderId2String(id);
    bool accepted;

    /* A sleeping neutral creep takes scripted Stop without waking. Other orders are refused (#2255). */
    if (G_UnitIsSleeping(self)) return order && !strcmp(order, "stop");
    if (S_SpellOrderedAgain(self, id, &accepted)) return accepted; /* #3278 */
    if (order) return !unit_script_order_refused(self, order) && (unit_issueimmediateorder(self, order) || G_TakeBareOrder(self, id));
    if (!self || M_IsDead(self)) return false;
    /* The Cancel button's order has an id but no name in 1.29.2's table; a structure takes it as the button (#700,
     * #1677). */
    if (id == ORDER_ID_CANCEL) return G_IssueCancelOrder(self);
    if (S_IssueUnitSpellOrderById(self, id, NULL, NULL)) return true;
    accepted = G_ProducerCanTrain(self, id) ? SP_TrainUnit(self, id) :
        G_ProducerCanUpgrade(self, id) ? G_StartBuildingUpgrade(self, id) :
        G_ProducerCanResearch(self, id) ? G_QueueResearch(self, id) :
        G_ShopSell(G_GetPlayerEntityByNumber(self->s.player), self, id);
    if (accepted) G_PublishIssuedImmediateOrder(self, id, self->s.player, NULL);
    return accepted || G_TakeBareOrder(self, id);
}

/* A building's rawcode is a point order too, the build order of retail's build buttons; it is no entry of the
 * order table, so it takes the construction path rather than the order router. */
bool G_IssuePointOrderById(edict_t *self, uint32_t id, vec2_t const *point) {
    bool again;
    if (!self || !point || G_UnitIsSleeping(self)) return false;
    if (S_SpellOrderedAgain(self, id, &again)) return again; /* #3278 */
    if (G_NamelessPointOrder(self, id, point)) return false;
    if (G_UnitIsBuilding(id) || G_WorkerCanBuild(self, id)) return G_IssuePointBuildOrder(self, id, point);
    cstring_t const order = G_OrderId2String(id);
    if (!order) return S_IssueUnitSpellOrderById(self, id, point, NULL);
    return !unit_script_order_refused(self, order) && unit_issueorder(self, order, point);
}

/* Blizzard.j's IssueBuildOrderByIdLocBJ sends a Haunted Gold Mine as a target order on the gold mine it found: the
 * Acolyte's build-on-mine order, which walks to the mine and binds the overlay on arrival. Other ids are orders. */
bool G_IssueTargetOrderById(edict_t *self, uint32_t id, edict_t *target) {
    bool again;
    if (!self || G_UnitIsSleeping(self)) return false;
    if (S_SpellOrderedAgain(self, id, &again)) return again; /* #3278 */
    if (id == BZ_WC3_UNIT_HAUNTED_GOLD_MINE && target && target->class_id == BZ_WC3_UNIT_GOLD_MINE)
        return G_IssueBuildOrder(self, id, &target->s.origin2);
    bareOrderResult_t const nameless = G_NamelessTargetOrder(self, id, target);
    if (nameless != BARE_ORDER_OTHER) return nameless == BARE_ORDER_TAKEN;
    cstring_t const order = G_OrderId2String(id);
    if (!order) return S_IssueUnitSpellOrderById(self, id, NULL, target);
    return !unit_script_order_refused(self, order) && unit_issuetargetorder(self, order, target);
}

/* Create a new runtime unit; explicit JASS creation must not reuse a nearby
 * entity because ReplaceUnitBJ destroys the returned replacement handle. */
/* 1.29.2 makes a unit that is wanted outside the map at its edge: on the lower bound, or one pathing cell inside the
 * upper one (create-corpse.j, #3074). Ours left it out there, where nothing walks or is seen. */
static vec2_t unit_inside_world(vec2_t at) {
    box2_t const world = CM_GetWorldBounds();
    at.x = MAX(world.min.x, MIN(at.x, world.max.x - WORLD_EDGE_CELL));
    at.y = MAX(world.min.y, MIN(at.y, world.max.y - WORLD_EDGE_CELL));
    return at;
}

/* The spawn CreateUnit and CreateCorpse share: the unit at the free spot retail gives it, facing the asked way. */
edict_t *unit_place(uint32_t player, uint32_t unitid, vec2_t const *location, float facing) {
    /* CreateUnit returns an immediately usable unit. SP_SpawnAtLocation's
     * presentation birth is for callers that own a spawn lifecycle; applying
     * it here left a stale birth wait behind the explicit stand transition. */
    /* A structure snaps to the build grid and moves off blocked ground before it spawns, so its own footprint is not
     * baked under the search; the asked point was kept exactly before #684. */
    vec2_t at = unit_inside_world(*location);
    G_PlaceCreatedStructure(unitid, &at);
    edict_t *unit = SP_SpawnAtLocationNoBirth(unitid, player, &at);
    if (!unit) return NULL;
    /* A Hero created by map JASS on a fresh mission starts ready to play.
     * Transition-carried Heroes use RestoreUnit, which applies their cached
     * health and mana after spawning and therefore keeps the carried values. */
    if (G_UnitIsHero(unit)) {
        unit->health.value = unit->health.max_value;
        unit->mana.value = unit->mana.max_value;
    }
    /* CreateUnit checks the spawned unit against pathing and nudges it to a legal point. When the search finds no
     * free spot, 1.29.2 (0x6be040) keeps the requested point and creates the unit overlapping, without a report. This
     * used to log every such spawn, one line per footman in Footmen Frenzy's crowded bases; log the first per map so
     * the gap stays visible. */
    vec2_t position;
    if (G_FindUnitUnstuckPosition(unit, &at, &position)) {
        unit->s.origin2 = position;
        unit->s.origin.x = position.x;
        unit->s.origin.y = position.y;
        M_CheckGround(unit);
        gi.LinkEntity(unit);
    } else if (++level.spawn_overlaps == 1)
        fprintf(stderr, "WC3 CreateUnit: no legal spawn point for %c%c%c%c player %u at (%.1f, %.1f); placed overlapping "
                "as retail does, later ones on this map are not logged\n", unitid & 255, (unitid >> 8) & 255,
                (unitid >> 16) & 255, (unitid >> 24) & 255, player, location->x, location->y);
    unit->s.angle = facing * M_PI / 180;
    if (!S_AncientIsRooted(unit)) unit->facing = unit->s.angle; // a rooted Ancient turns to its RootAngle from there
    return unit;
}

edict_t *unit_create(uint32_t player, uint32_t unitid, vec2_t const *location, float facing) {
    edict_t *unit = unit_place(player, unitid, location, facing);
    if (!unit) return NULL;
    /* SP_SpawnUnit captured the requested location before the unstuck search.
     * Guard the actual final spawn point, not an obstructed requested point. */
    if (unit->orders->creep_guard_enabled) G_CreepGuardInit(unit);
    if (unit->stand) {
        unit->stand(unit);
    }
    G_UnitSleepIfNight(unit);
    G_ActivateUnitFood(unit);
    G_PlayerScoreUnitTrained(unit); /* immediately entered play, not queued */
    G_BotUnitReady(unit);
    G_FowRevealCreatedUnit(unit);
    /* Maps send heroes from -ar/-st to their base and run UnitIndexer filters with "enters playable area"
     * triggers. Retail evaluates those synchronously inside CreateUnit so GetUnitUserData is populated immediately. */
    if (level.started) G_UnitEnteredWorldNow(unit);
    return unit;
}

edict_t *unit_createorfind(uint32_t player, uint32_t unitid, vec2_t const *location, float facing) {
    FOR_LOOP(i, globals.num_edicts) {
        edict_t *ent = &globals.edicts[i];
        if (ent->inuse && !M_IsDead(ent) && ent->class_id == unitid &&
            Vector2_distance(location, &ent->s.origin2) < 10)
        {
            G_SetUnitPlayer(ent, player);
            ent->s.angle = ent->facing = facing * M_PI / 180;
            G_ActivateUnitFood(ent);
            return ent;
        }
    }
    return unit_create(player, unitid, location, facing);
}

bool unit_additemtoslot(edict_t *edict, edict_t *item, uint32_t i) {
    return G_AddItemToSlot(edict, item, i);
}

bool unit_additem(edict_t *edict, edict_t *item) {
    return G_PickupItem(edict, item);
}

static int unit_timed_status_debug_level(void) {
    cstring_t value;

    value = gi.CvarString("wc3_timed_status_debug", "0");
    return value ? atoi(value) : 0;
}

static void unit_timed_status_log(cstring_t stage, edict_t const *ent, heroabilitystatus_t const *status) {
    char code[5] = { 0 };
    uint32_t now;
    int32_t remaining;

    if (unit_timed_status_debug_level() < 1 || !ent || !status ||
        !unit_statusshowstimedbar(status->code))
    {
        return;
    }
    now = G_Time();
    remaining = status->timestamp > now ? (int32_t)(status->timestamp - now) : 0;
    memcpy(code, &status->code, 4);
    fprintf(stderr,
            "WC3_TIMED_STATUS sim stage=%s unit=%u code=%s level=%u now=%u timestamp=%u duration_ms=%u remaining_ms=%ld fraction=%.4f\n",
            stage ? stage : "?", (unsigned)ent->s.number, code,
            (unsigned)status->level, (unsigned)now, (unsigned)status->timestamp,
            (unsigned)status->duration_ms, (long)remaining,
            unit_statusremainingfraction(status));
}

bool unit_statusshowstimedbar(uint32_t code) {
    return code == MAKEFOURCC('B', 'T', 'L', 'F') ||
           code == MAKEFOURCC('B', 'm', 'i', 'l') ||
           code == MAKEFOURCC('B', 'H', 'a', 'v') ||
           code == MAKEFOURCC('B', 'E', 'm', 'e') ||
           code == MAKEFOURCC('B', 'O', 'h', 'x');
}

float unit_statusremainingfraction(heroabilitystatus_t const *status) {
    uint32_t now;

    if (!status || !status->level || !status->timestamp || !status->duration_ms) {
        return 0.0f;
    }
    now = G_Time();
    if (now >= status->timestamp) {
        return 0.0f;
    }
    return MIN(1.0f, (float)(status->timestamp - now) / (float)status->duration_ms);
}

heroabilitystatus_t const *unit_findtimedbarstatus(edict_t const *ent) {
    heroabilitystatus_t const *result = NULL;
    uint32_t now;

    if (!ent) return NULL;
    now = G_Time();
    FOR_LOOP(i, ent->unit_state ? MAX_UNIT_STATUSES : 0) {
        heroabilitystatus_t const *status = ent->unit_state->statuses + i;
        if (!status->level || !status->timestamp || !status->duration_ms) continue;
        if (status->timestamp <= now || !unit_statusshowstimedbar(status->code)) continue;
        /* Warsmash owns one timed-status slot; later qualifying buffs replace
         * earlier ones during status population. Preserve that deterministic
         * single-slot behavior using abilstatus[] order. */
        result = status;
    }
    return result;
}

float G_UnitArmorValue(edict_t const *ent) {
    float armor;

    if (!ent) return 0.0f;
    armor = ent->unit_state ? ent->unit_state->armor_value : 0;

    /* Bdef is the stock Scroll of Protection status. Keep the authored armor
     * amount in AbilityData (AIda/DataA) rather than baking it into the unit or
     * status record; status expiry then removes the bonus automatically from
     * both combat and HUD calculations without adding save-state fields. */
    if (ent->unit_state) FOR_EACH_STATUS(ent->unit_state, i) {
        heroabilitystatus_t const *status = ent->unit_state->statuses + i;
        if (!status->level) continue;
        if (status->code == MAKEFOURCC('B', 'd', 'e', 'f'))
            armor += G_AbilityLevel(MAKEFOURCC('A', 'I', 'd', 'a'), status->level)->data[0].number;
    }
    return armor + unit_status_modifier_total(ent, WC3_STATUS_MOD_ARMOR_FLAT) +
        S_DevotionArmorBonus((edict_t *)ent) + S_SpikedArmorBonus(ent) +
        S_FrenzyArmorDelta(ent) + S_BarkskinArmorBonus(ent) +
        S_ManaFlareArmorBonus(ent) + S_UnitAbilityArmor((edict_t *)ent);
}



/* Generic status-lifecycle dispatch. The owner procedure resolves from the
 * status's origin ability rawcode, never from the victim's learned abilities
 * (the victim may not own the casting ability). REMOVE arrives while the slot
 * is still valid; the wipe happens after every owner has run. */
#ifdef BZ_TESTS
static uint32_t unit_status_tick_dispatch_attempts;
static uint32_t unit_status_sweep_calls;
void Unit_TestResetStatusUpdateCounts(void) {
    unit_status_tick_dispatch_attempts = 0;
    unit_status_sweep_calls = 0;
}
uint32_t Unit_TestStatusTickDispatchAttempts(void) { return unit_status_tick_dispatch_attempts; }
uint32_t Unit_TestStatusSweepCalls(void) { return unit_status_sweep_calls; }
#endif

static void UnitDispatchStatus(edict_t *ent, heroabilitystatus_t *slot, uint32_t ability, abilityMsg_t msg, status_remove_reason_t reason) {
    abilityitem_t item;
    abilityCall_t call;
#ifdef BZ_TESTS
    if (msg == A_STATUS_TICK) unit_status_tick_dispatch_attempts++;
#endif
    if (!ent || !slot || !slot->level || !ability) return;
    item = S_AbilityItem(ability);
    if (!item.ability || !item.ability->proc) return;
    call = MAKE(abilityCall_t, .item = &item);
    call.status.slot = slot; call.status.ability = ability; call.status.reason = reason;
    S_AbilityMessage(ent, msg, &call);
}

/* Return the live slot so an ability can attach its applying rawcode/source after insertion. */
heroabilitystatus_t *unit_findstatus(edict_t *ent, uint32_t code) {
    if (ent && ent->unit_state) FOR_EACH_STATUS(ent->unit_state, i)
        if (ent->unit_state->statuses[i].level && ent->unit_state->statuses[i].code == code) return ent->unit_state->statuses + i;
    return NULL;
}

heroabilitystatus_t *unit_findstatussource(edict_t *ent, uint32_t code, edict_t const *source) {
    if (ent && ent->unit_state) FOR_EACH_STATUS(ent->unit_state, i) {
        heroabilitystatus_t *status = ent->unit_state->statuses + i;
        if (status->level && status->code == code && status->source == source &&
            (!status->timestamp || status->timestamp > G_Time()) &&
            (!source || status->source_spawn_time == source->spawn_time)) return status;
    }
    return NULL;
}

/* Notify active victim statuses before death cleanup can discard their applying state. */
void unit_statusdeath(edict_t *ent) {
    FOR_LOOP(i, ent->unit_state ? MAX_UNIT_STATUSES : 0) {
        heroabilitystatus_t *slot = ent->unit_state->statuses + i;
        if (slot->level && (!slot->timestamp || slot->timestamp > G_Time()))
            UnitDispatchStatus(ent, slot, (slot->source_ability ? slot->source_ability : slot->data), A_STATUS_DEATH, STATUS_REMOVE_DEATH);
    }
    /* #1717: removing only art left buffs readable after KillUnit. Let death marks
     * run first, then retire buffs while preserving internal ability records. */
    FOR_LOOP(i, ent->unit_state ? MAX_UNIT_STATUSES : 0) {
        heroabilitystatus_t *slot = ent->unit_state->statuses + i;
        if (!slot->level) continue;
        if (G_UnitStatusBuffCode(slot)) unit_removestatus_deferred(ent, slot, STATUS_REMOVE_DEATH);
        else G_DestroyStatusEffectTarget(slot->code, ent);
    }
    unit_refreshstatusflags(ent);
    G_InvalidateUnitInfoPanel(ent);
}

/* Status records are sparse and 168 bytes each. The timed mask's high bit
 * also validates the occupied-slot index. Restored or directly edited state
 * has an invalid index and must be searched in full until the next rebuild. */
#define TIMED_STATUS_UPDATE_VALID (1u << MAX_UNIT_STATUSES)
#define TIMED_STATUS_UPDATE_BITS (TIMED_STATUS_UPDATE_VALID - 1u)

uint32_t unit_status_occupied_mask(unitState_t const *state) {
    if (!state) return 0;
    return (state->timed_status_update_mask & TIMED_STATUS_UPDATE_VALID) ?
        state->status_occupied_mask : TIMED_STATUS_UPDATE_BITS;
}

/* Query only live contributions; expired slots must never grant a state
 * while waiting for their next authoritative cleanup update. Multiple slots
 * compose by OR, so removing one cannot remove another's contribution.
 * Skip empty records using the same occupied-slot index as status levels. */
bool unit_hasstatusstate(edict_t const *ent, wc3_status_state_t state) {
    uint32_t const mask = (uint32_t)state;
    if (!ent || !ent->unit_state || !mask || (mask & (mask - 1u))) return false;
    /* Spirit Walker's ospm form is intrinsically ethereal, not a Banish buff.
     * Check the current unit type before the timed status contributions so
     * dispelling Banish cannot erase the form's immunity. */
    if (state == WC3_STATUS_STATE_ETHEREAL &&
        ent->class_id == MAKEFOURCC('o','s','p','m')) return true;
    FOR_EACH_STATUS(ent->unit_state, i) {
        heroabilitystatus_t const *status = ent->unit_state->statuses + i;
        if (!status->level || !((status->state_mask | G_BuffStates(status->code)) & mask)) continue;
        if (!status->timestamp || status->timestamp > G_Time()) return true;
    }
    return false;
}

/* Strongest-only families are resolved separately from independent additions.
 * A slot's values are consulted only while the owning status is live, so
 * removal/expiry/replace cannot leave a stale numeric contribution behind.
 * A nonzero family must use one consistent policy for a given modifier type.
 */
/* A descriptor the resolver can combine: a known channel and policy, a family for strongest-only, a finite value. */
static bool modifier_valid(wc3_status_modifier_t const *mod) {
    return mod && mod->type < WC3_STATUS_MOD_COUNT && mod->policy <= WC3_STATUS_MOD_STRONGEST_NEGATIVE &&
        (mod->policy == WC3_STATUS_MOD_ADD || mod->family) && isfinite(mod->value);
}

bool unit_status_setmodifier(heroabilitystatus_t *status, uint32_t index,
                             wc3_status_modifier_t const *modifier) {
    if (!status || !status->level || index >= WC3_STATUS_MAX_MODIFIERS || !modifier_valid(modifier)) return false;
    status->modifiers[index] = *modifier;
    if (status->modifier_count <= index) status->modifier_count = index + 1;
    return true;
}

/* Held item and added-ability bonuses enter here on A_ITEM_ADD/A_ENABLE. A full list is an error the log names:
 * dropping the bonus silently would leave the item doing nothing. */
bool unit_addpassivemodifier(edict_t *unit, unitPassiveModifier_t const *entry) {
    if (!unit || !unit->unit_state || !entry || !modifier_valid(&entry->mod)) return false;
    if (unit->unit_state->passive_count >= MAX_UNIT_PASSIVE_MODIFIERS) {
        fprintf(stderr, "unit_addpassivemodifier: %.4s has %d passive modifiers, %.4s gives nothing\n",
                (cstring_t)&unit->class_id, MAX_UNIT_PASSIVE_MODIFIERS, (cstring_t)&entry->code);
        return false;
    }
    unit->unit_state->passive[unit->unit_state->passive_count++] = *entry;
    return true;
}

/* A_ITEM_REMOVE/A_DISABLE take back one entry equal to the one they added: two copies of an item add two. */
bool unit_removepassivemodifier(edict_t *unit, unitPassiveModifier_t const *entry) {
    unitState_t *state = unit ? unit->unit_state : NULL;
    FOR_LOOP(i, state && entry ? state->passive_count : 0) {
        if (memcmp(state->passive + i, entry, sizeof(*entry))) continue;
        state->passive[i] = state->passive[--state->passive_count];
        memset(state->passive + state->passive_count, 0, sizeof(*entry));
        return true;
    }
    return false;
}

/* Folds one live modifier into a channel total: additions sum, a strongest-only family keeps its extreme value. */
static void modifier_fold(wc3_status_modifier_t const *mod, modifierFamily_t *families, bool *have, float *result) {
    uint32_t key;
    if (mod->policy == WC3_STATUS_MOD_ADD || !mod->family) {
        *result += mod->value;
        return;
    }
    /* Most units have no strongest-wins modifiers. Do not zero the table until the first one. */
    if (!*have) memset(families, 0, sizeof(modifierFamily_t) * MODIFIER_FAMILY_SLOTS), *have = true;
    key = mod->family * 2654435761u ^ mod->type * 17u ^ mod->policy;
    FOR_LOOP(probe, MODIFIER_FAMILY_SLOTS) {
        modifierFamily_t *family = families + ((key + probe) & (MODIFIER_FAMILY_SLOTS - 1));
        if (!family->used) {
            *family = (modifierFamily_t){ .family = mod->family, .policy = mod->policy, .value = mod->value, .used = true };
            return;
        }
        if (family->family != mod->family || family->policy != mod->policy) continue;
        if ((mod->policy == WC3_STATUS_MOD_STRONGEST_POSITIVE && mod->value > family->value) ||
            (mod->policy == WC3_STATUS_MOD_STRONGEST_NEGATIVE && mod->value < family->value))
            family->value = mod->value;
        return;
    }
}

/* Live status slots and held passive bonuses share one resolver, so an item's strongest-only family competes with
 * a buff's of the same family and removal/expiry cannot leave a stale contribution behind. */
float unit_status_modifier_total(edict_t const *unit, wc3_status_modifier_type_t type) {
    modifierFamily_t families[MODIFIER_FAMILY_SLOTS];
    bool have = false;
    float result = 0.0f;
    unitState_t const *state = unit ? unit->unit_state : NULL;
    if (!state || type >= WC3_STATUS_MOD_COUNT) return 0.0f;
    FOR_EACH_STATUS(state, i) {
        heroabilitystatus_t const *status = state->statuses + i;
        if (!status->level || !status->modifier_count || (status->timestamp && status->timestamp <= G_Time())) continue;
        FOR_LOOP(j, MIN(status->modifier_count, WC3_STATUS_MAX_MODIFIERS))
            if (status->modifiers[j].type == (uint32_t)type) modifier_fold(status->modifiers + j, families, &have, &result);
    }
    FOR_LOOP(i, state->passive_count)
        if (state->passive[i].mod.type == (uint32_t)type) modifier_fold(&state->passive[i].mod, families, &have, &result);
    FOR_LOOP(i, have ? MODIFIER_FAMILY_SLOTS : 0)
        if (families[i].used) result += families[i].value;
    return result;
}

/* Notify live status owners to reconcile flight/height and other inverse state.
 * Categorical locks are queried directly; no stun mirror needs refreshing. */
void unit_refreshstatusflags(edict_t *ent) {
    FOR_LOOP(i, ent->unit_state ? MAX_UNIT_STATUSES : 0) {
        heroabilitystatus_t *status = ent->unit_state->statuses + i;
        if (!status->level || (status->timestamp && status->timestamp <= G_Time())) continue;
        UnitDispatchStatus(ent, status, (status->source_ability ? status->source_ability : status->data), A_STATUS_REFRESH, STATUS_REMOVE_SCRIPT);
    }
}

/* Dispatch the inverse while the old record is still available. Callers may
 * choose the reason, but all termination paths must use this lifecycle. */
/* Zero metadata retains the pre-migration timed-status dispel behavior.
 * Timed-life/verified Cyclone exceptions remain in the existing predicate. */
bool unit_status_can_dispel(heroabilitystatus_t const *status) {
    if (!status || !status->level || !status->timestamp) return false;
    if (status->buff_flags & WC3_STATUS_BUFF_UNDISPELLABLE) return false;
    return !S_StatusIsUndispellable(status);
}

/* Dispel Magic, Purge and Abolish Magic are magical dispels. Explicitly
 * physical-only effects cannot be removed by these abilities. Unclassified
 * legacy statuses keep their existing dispellability until producers are
 * explicitly categorized. Ambiguous dual classification fails closed. */
bool unit_status_can_magic_dispel(heroabilitystatus_t const *status) {
    uint32_t kind;
    if (!unit_status_can_dispel(status)) return false;
    kind = status->buff_flags & (WC3_STATUS_BUFF_MAGICAL | WC3_STATUS_BUFF_PHYSICAL);
    return kind == 0 || kind == WC3_STATUS_BUFF_MAGICAL;
}

/* A transferred status must be explicitly opted in.  Never steal a generic
 * status with unknown payload, callbacks, source or periodic state. */
bool unit_status_can_steal(heroabilitystatus_t const *status) {
    uint32_t classification = status ? status->buff_flags & (WC3_STATUS_BUFF_POSITIVE | WC3_STATUS_BUFF_NEGATIVE) : 0;
    return unit_status_can_dispel(status) && (classification == WC3_STATUS_BUFF_POSITIVE ||
        classification == WC3_STATUS_BUFF_NEGATIVE) &&
        (status->buff_flags & WC3_STATUS_BUFF_TRANSFERABLE);
}

/* A_STATUS_REMOVE owners can perform nested cleanup. Keep the original slot
 * readable for callbacks, but never enter removal for the same slot twice. */
typedef struct status_removal_guard_s {
    edict_t *entity;
    heroabilitystatus_t *slot;
    struct status_removal_guard_s *previous;
} status_removal_guard_t;
static status_removal_guard_t *status_removal_stack;
static void unit_status_track_timed_slot(edict_t *, heroabilitystatus_t const *);

static void unit_removestatus_core(edict_t *ent, heroabilitystatus_t *status,
                                   status_remove_reason_t reason, bool reconcile) {
    uint32_t origin;
    bool other_targetart_owner = false;
    status_removal_guard_t guard;
    if (!ent || !status || !status->level) return;
    for (status_removal_guard_t *it = status_removal_stack; it; it = it->previous)
        if (it->entity == ent && it->slot == status) return;
    guard = (status_removal_guard_t){ .entity = ent, .slot = status,
                                    .previous = status_removal_stack };
    status_removal_stack = &guard;
    edict_t *source = reason == STATUS_REMOVE_EXPIRE ? S_StatusExpirySource(status) : NULL;
    uint32_t const states = status->state_mask | G_BuffStates(status->code);
    S_HumanStatusExpired(ent, status->code, status->level);
    origin = status->source_ability ? status->source_ability : status->data;
    UnitDispatchStatus(ent, status, origin, A_STATUS_REMOVE, reason);
    /* Callback can remove its own TargetArt; this second cleanup is safe and
     * ensures ordinary expiry/dispel/replacement also retires owned visuals.
     * The art's status tag is its ownership: a producer that rewrites buff_flags after applying (Faerie Fire)
     * must not leave the art on the unit, so the flag no longer gates the cleanup. */
    FOR_LOOP(i, ent->unit_state ? MAX_UNIT_STATUSES : 0) {
        heroabilitystatus_t const *other = ent->unit_state->statuses + i;
        if (other != status && other->level && other->code == status->code &&
            (!other->timestamp || other->timestamp > G_Time())) {
            other_targetart_owner = true;
            break;
        }
    }
    /* A replacement is the same buff again (Earthquake reapplies BOeq every second): its art keeps playing for the
     * new instance instead of dying and being born anew each time. */
    if (!other_targetart_owner && reason != STATUS_REMOVE_REPLACED) G_DestroyStatusEffectTarget(status->code, ent);
    memset(status, 0, sizeof(*status));
    if (states & WC3_STATUS_STATE_ROOTED) G_InvalidateUnitCommands(ent); /* a worker's buttons were dark (#2139) */
    unit_status_track_timed_slot(ent, status);
    status_removal_stack = guard.previous;
    if (reconcile) {
        unit_refreshstatusflags(ent);
        G_InvalidateUnitInfoPanel(ent);
    }
    /* A map callback must see the old slot gone and may apply a new one. */
    if (source && S_SpellIsAliveTarget(ent)) S_StatusClosingEvent(ent, source, origin);
    S_ManaFlareEnded(ent, origin, reason);
}

void unit_removestatus(edict_t *ent, heroabilitystatus_t *status, status_remove_reason_t reason) {
    unit_removestatus_core(ent, status, reason, true);
}

void unit_removestatus_deferred(edict_t *ent, heroabilitystatus_t *status, status_remove_reason_t reason) {
    unit_removestatus_core(ent, status, reason, false);
}

/* Compatibility API: existing explicit callers historically use this for all
 * removal causes; new sites should call unit_removestatus with their reason. */
void unit_expirestatus(edict_t *ent, heroabilitystatus_t *status) {
    unit_removestatus(ent, status, STATUS_REMOVE_EXPIRE);
}

bool unit_status_take_due_tick(heroabilitystatus_t *slot, uint32_t interval_ms, uint32_t now_ms) {
    if (!slot || !slot->level || !interval_ms || !slot->next_tick ||
        (slot->timestamp && slot->timestamp <= now_ms) || slot->next_tick > now_ms ||
        (slot->timestamp && slot->next_tick >= slot->timestamp)) return false;
    /* Do not wrap a live deadline back into an earlier game tick. */
    if (UINT32_MAX - slot->next_tick < interval_ms) {
        slot->next_tick = 0;
    } else {
        slot->next_tick += interval_ms;
    }
    return true;
}

static void unit_status_track_timed_slot(edict_t *ent, heroabilitystatus_t const *slot) {
    uint32_t bit;
    if (!ent || !ent->unit_state || !(ent->unit_state->timed_status_update_mask & TIMED_STATUS_UPDATE_VALID)) return;
    bit = 1u << (slot - ent->unit_state->statuses);
    if (slot->level) ent->unit_state->status_occupied_mask |= bit;
    else ent->unit_state->status_occupied_mask &= ~bit;
    /* Persistent status-owned periodic effects (Doom) also need update slots. */
    if (slot->level && (slot->timestamp || slot->next_tick)) ent->unit_state->timed_status_update_mask |= bit;
    else ent->unit_state->timed_status_update_mask &= ~bit;
}

void unit_status_invalidate_update_mask(edict_t *ent) {
    if (!ent || !ent->unit_state) return;
    ent->unit_state->timed_status_update_mask = 0;
    ent->unit_state->status_occupied_mask = 0;
}

void unit_updatestatuses(edict_t *ent) {
    uint32_t now;
    bool changed = false;
    bool kill = false;
    bool militia_expired = false;
    uint32_t mask;

#ifdef BZ_TESTS
    unit_status_sweep_calls++;
#endif
    if (!ent || !ent->unit_state) return;
    mask = ent->unit_state->timed_status_update_mask;
    if (!(mask & TIMED_STATUS_UPDATE_VALID)) {
        uint32_t occupied = 0;
        mask = TIMED_STATUS_UPDATE_VALID;
        FOR_LOOP(i, MAX_UNIT_STATUSES) {
            heroabilitystatus_t const *status = ent->unit_state->statuses + i;
            if (!status->level) continue;
            occupied |= 1u << i;
            if (status->timestamp || status->next_tick) mask |= 1u << i;
        }
        ent->unit_state->status_occupied_mask = occupied;
        ent->unit_state->timed_status_update_mask = mask;
    }
    if (!(mask & TIMED_STATUS_UPDATE_BITS)) return;
    now = G_Time();

    /* Read the live mask on each iteration: callbacks can alter higher slots. */
    for (uint32_t next = 0; next < MAX_UNIT_STATUSES;) {
        uint32_t remaining = ent->unit_state->timed_status_update_mask &
            TIMED_STATUS_UPDATE_BITS & (TIMED_STATUS_UPDATE_BITS << next);
        heroabilitystatus_t *status;
        uint32_t index;
        if (!remaining) break;
        index = (uint32_t)__builtin_ctz(remaining);
        next = index + 1;
        status = ent->unit_state->statuses + index;
        if (!status->level || (!status->timestamp && !status->next_tick)) {
            unit_status_track_timed_slot(ent, status);
            continue;
        }
        if (status->timestamp && now >= status->timestamp) {
            if (S_StatusIsTimedLife(status)) {
                kill = true;
            }
            if (status->code == MAKEFOURCC('B', 'm', 'i', 'l')) {
                militia_expired = true;
            }
            unit_timed_status_log("expire", ent, status);
            unit_removestatus_deferred(ent, status, STATUS_REMOVE_EXPIRE);
            changed = true;
        } else if ((!status->next_tick || now >= status->next_tick ||
                    !status->source || !status->source->inuse ||
                    status->source->spawn_time != status->source_spawn_time) &&
                   !M_IsDead(ent)) {
            /* Scheduled Poison, Disease Cloud and Roots pulses do no work
             * before next_tick while their applying source remains valid.
             * Do not defer a missing/recycled source: Disease Cloud's tick
             * callback also retires orphaned infections immediately.
             * Expiry above always takes precedence over either case. */
            UnitDispatchStatus(ent, status,
                               (status->source_ability ? status->source_ability : status->data),
                               A_STATUS_TICK, STATUS_REMOVE_SCRIPT);
        }
        unit_status_track_timed_slot(ent, status);
    }
    if (changed) {
        unit_refreshstatusflags(ent);
        G_InvalidateUnitInfoPanel(ent);
    }
    if (militia_expired && !M_IsDead(ent)) {
        S_MilitiaExpire(ent);
    }
    if (kill && !M_IsDead(ent)) S_ExpireTimedLife(ent);
}

/* Pure preflight for producers: validate before resource commit.
 * Default and independent records do not replace each other's owners. */
wc3_status_apply_check_t unit_status_checkapplication(edict_t const *ent, status_application_t const *app) {
    uint32_t code;
    bool free_slot = false;
    if (!ent || !app || !app->buff || !app->buff[0] ||
        strlen(app->buff) < 4 || !app->level)
        return WC3_STATUS_APPLY_INVALID;
    memcpy(&code, app->buff, sizeof(code));
    if (!code) return WC3_STATUS_APPLY_INVALID;
    if (!ent->unit_state) return WC3_STATUS_APPLY_FREE_SLOT;
    FOR_LOOP(i, ent->unit_state ? MAX_UNIT_STATUSES : 0) {
        heroabilitystatus_t const *status = ent->unit_state->statuses + i;
        if (status->level && status->code == code &&
            ((app->stack_policy == WC3_STATUS_STACK_DEFAULT &&
              status->stack_policy == WC3_STATUS_STACK_DEFAULT) ||
             (app->stack_policy == WC3_STATUS_STACK_INDEPENDENT &&
              status->stack_policy == WC3_STATUS_STACK_INDEPENDENT &&
              status->source == app->source && (!app->source ||
              status->source_spawn_time == app->source->spawn_time))))
            return WC3_STATUS_APPLY_REUSE;
        if (!status->level) free_slot = true;
    }
    return free_slot ? WC3_STATUS_APPLY_FREE_SLOT : WC3_STATUS_APPLY_FULL;
}

heroabilitystatus_t *unit_applystatus(edict_t *ent, status_application_t const *app) {
    cstring_t skill = app ? app->buff : NULL;
    uint32_t level = app ? app->level : 0;
    float duration = app ? app->duration : 0.0f;
    uint32_t code;
    uint32_t now;
    uint32_t duration_ms;
    heroabilitystatus_t *slot = NULL;
    cstring_t stacktype;
    wc3_status_apply_check_t preflight;
    bool status_replaced = false;

    /* Fail before any removal or state mutation when allocation is impossible. */
    preflight = unit_status_checkapplication(ent, app);
    if (preflight == WC3_STATUS_APPLY_INVALID || preflight == WC3_STATUS_APPLY_FULL) {
        return NULL;
    }

    G_InitUnitState(ent);
    memcpy(&code, skill, sizeof(code));
    now = G_Time();
    duration_ms = duration > 0.0f ? (uint32_t)(duration * 1000.0f) : 0;
    stacktype = S_SpellString(code, "BuffStackType", 0);

    FOR_LOOP(i, ent->unit_state ? MAX_UNIT_STATUSES : 0) {
        heroabilitystatus_t *status = ent->unit_state->statuses + i;
        if (status->level && status->code == code &&
            ((app->stack_policy == WC3_STATUS_STACK_DEFAULT &&
              status->stack_policy == WC3_STATUS_STACK_DEFAULT) ||
             (app->stack_policy == WC3_STATUS_STACK_INDEPENDENT &&
              status->stack_policy == WC3_STATUS_STACK_INDEPENDENT &&
              status->source == app->source && (!app->source ||
              status->source_spawn_time == app->source->spawn_time)))) {
            /* Existing buff of same code found — apply stacking rule. */
            if (stacktype && !strcmp(stacktype, "Stack")) {
                status->level += level;
                if (duration_ms) {
                    status->timestamp = now + duration_ms;
                    status->duration_ms = duration_ms;
                }
            } else if (stacktype && !strcmp(stacktype, "Refresh")) {
                if (duration_ms) {
                    status->timestamp = now + duration_ms;
                    status->duration_ms = duration_ms;
                }
            } else {
                /* Replace must retire the old owner's effects before the new
                 * instance becomes visible (Refresh/Stack must not). */
                unit_removestatus_deferred(ent, status, STATUS_REMOVE_REPLACED);
                status->code = code;
                status_replaced = true;
                status->instance_id = ++ent->unit_state->next_status_id;
                if (!status->instance_id) status->instance_id = ++ent->unit_state->next_status_id;
                status->stack_policy = app->stack_policy;
                status->level = level;
                status->data = app->data;
                status->source_ability = app->source_ability;
                status->state_mask = app->state_mask;
                status->buff_flags = app->buff_flags;
                status->source = app->source;
                status->source_spawn_time = app->source ? app->source->spawn_time : 0;
                status->rank = app->rank;
                status->next_tick = 0;
                if (duration_ms) {
                    status->timestamp = now + duration_ms;
                    status->duration_ms = duration_ms;
                } else {
                    status->timestamp = 0;
                    status->duration_ms = 0;
                }
            }
            unit_status_track_timed_slot(ent, status);
            if (status_replaced) S_HumanStatusApplied(ent, status);
            if (G_BuffHasLastingEffect(status->code)) status->buff_flags |= WC3_STATUS_BUFF_TARGET_ART;
            if (status->buff_flags & WC3_STATUS_BUFF_TARGET_ART)
                G_SpawnStatusEffectTarget(status->code, ent, "origin");
            unit_refreshstatusflags(ent);
            unit_timed_status_log("refresh", ent, status);
            G_InvalidateUnitInfoPanel(ent);
            return status;
        }
        if (!status->level && !slot) {
            slot = status;
        }
    }
    if (!slot) {
        return NULL;
    }

    slot->code = code;
    slot->instance_id = ++ent->unit_state->next_status_id;
    if (!slot->instance_id) slot->instance_id = ++ent->unit_state->next_status_id;
    slot->stack_policy = app->stack_policy;
    slot->level = level;
    slot->timestamp = duration_ms ? now + duration_ms : 0;
    slot->duration_ms = duration_ms;
    slot->data = app->data;
    slot->source_ability = app->source_ability;
    slot->state_mask = app->state_mask;
    slot->buff_flags = app->buff_flags;
    slot->source = app->source;
    slot->source_spawn_time = app->source ? app->source->spawn_time : 0;
    slot->rank = app->rank;
    slot->next_tick = 0;
    unit_status_track_timed_slot(ent, slot);
    S_HumanStatusApplied(ent, slot);
    /* 1.29.2 shows every buff's authored TargetArt while it lasts, whichever ability applied it; only buffs whose
     * producer asked for it with unit_status_enabletargetart showed it here, so Earthquake's BOeq showed nothing. A
     * buff with only a loop sound carries an effect for it too (issue #756). */
    if (G_BuffHasLastingEffect(slot->code)) slot->buff_flags |= WC3_STATUS_BUFF_TARGET_ART;
    if (slot->buff_flags & WC3_STATUS_BUFF_TARGET_ART)
        G_SpawnStatusEffectTarget(slot->code, ent, "origin");
    unit_refreshstatusflags(ent);
    unit_timed_status_log("add", ent, slot);
    G_InvalidateUnitInfoPanel(ent);
    if (S_BindBarsWork(ent)) G_InvalidateUnitCommands(ent); /* and now they are (hud/card_lit.c) */
    return slot;
}


bool unit_addtimedstatus(edict_t *ent, cstring_t skill, uint32_t level, float duration) {
    status_application_t app = { .buff = skill, .level = level, .duration = duration };
    return unit_applystatus(ent, &app) != NULL;
}

bool unit_addstatus(edict_t *ent, cstring_t skill, uint32_t level) {
    return unit_addtimedstatus(ent, skill, level, 0);
}

static uint32_t unit_rawcodefromlisttoken(cstring_t text) {
    char rawcode[5] = { 0 };
    uint32_t length = 0;

    if (!text) return 0;
    while (*text && (isspace((unsigned char)*text) || *text == ',' || *text == ';')) text++;
    while (text[length] && text[length] != ',' && text[length] != ';' &&
           !isspace((unsigned char)text[length]) && length < 4) {
        rawcode[length] = text[length];
        length++;
    }
    return length == 4 ? FS_SLKKey(rawcode) : 0;
}

uint32_t G_UnitStatusBuffCode(heroabilitystatus_t const *status) {
    AbilityData_t const *ability;
    abilityLevel_t const *row;
    uint32_t level;
    uint32_t buff;

    if (!status || !status->level) return 0;
    /* Runtime stun state is Bstu; Warcraft's visible pause buff is BPSE. */
    if (status->code == MAKEFOURCC('B','s','t','u'))
        return MAKEFOURCC('B','P','S','E');
    /* Auhf's TFT BuffID is BUhf, but AbilityBuffData uses Buhf. */
    if (status->code == MAKEFOURCC('B','U','h','f'))
        return MAKEFOURCC('B','u','h','f');
    if ((status->code & 0xff) == 'B') return status->code;
    /* Timed statuses use a separate progress-bar presentation. Persistent
     * Axxx status records (for example Devotion Aura on its caster) have
     * timestamp == 0 and may resolve through AbilityData.BuffID*. Cooldowns
     * are stored independently in edict_t::abilitycooldowns. */
    if (status->timestamp) return 0;
    ability = G_AbilityData(status->code);
    if (!ability || !ability->id) return 0;
    level = MAX(status->level, 1u);
    row = G_AbilityLevel(status->code, level);
    buff = unit_rawcodefromlisttoken(row->buffID);
    if (!buff && level != 1) buff = unit_rawcodefromlisttoken(G_AbilityLevel(status->code, 1)->buffID);
    return buff;
}

uint32_t G_UnitStatusLevel(edict_t const *ent, uint32_t code) {
    uint32_t occupied;
    if (!ent || !code || !ent->unit_state) return 0;
    occupied = unit_status_occupied_mask(ent->unit_state);
    while (occupied) {
        uint32_t const i = (uint32_t)__builtin_ctz(occupied);
        heroabilitystatus_t const *status;
        occupied &= occupied - 1;
        status = ent->unit_state->statuses + i;
        if (status->level && status->code == code &&
            (!status->timestamp || status->timestamp > G_Time())) return status->level;
    }
    return 0;
}

static heroability_t *G_FindRuntimeAbility(edict_t *ent, uint32_t abilcode) {
    if (!ent || !abilcode) {
        return NULL;
    }
    FOR_LOOP(i, ent->unit_state ? MAX_HERO_ABILITIES : 0) {
        heroability_t *ha = ent->unit_state->ranks + i;
        if (ha->level && ha->code == abilcode) {
            return ha;
        }
    }
    return NULL;
}

/* Exact learned rank for one candidate rawcode; never aliases sibling custom skills sharing a base code. */
static uint32_t G_HeroExactSkillLevel(edict_t const *ent, uint32_t abilcode) {
    FOR_LOOP(i, ent && abilcode && ent->unit_state ? MAX_HERO_ABILITIES : 0)
        if (ent->unit_state->ranks[i].level && ent->unit_state->ranks[i].code == abilcode)
            return ent->unit_state->ranks[i].level;
    return 0;
}

static uint32_t G_HeroSkillLevel(edict_t const *ent, uint32_t abilcode) {
    uint32_t const exact = G_HeroExactSkillLevel(ent, abilcode);
    uint32_t base_code = 0;
    if (exact || !ent || !abilcode) return exact;
    /* Base-code matching serves internal queries where one side is the canonical code (e.g. AHad for A00D, #1268;
     * ANen against Aens), never a hero's unlearned candidate skill or two sibling custom abilities (#2774). */
    FOR_LOOP(i, ent->unit_state ? MAX_HERO_ABILITIES : 0) {
        heroability_t const *ha = ent->unit_state->ranks + i;
        if (!ha->level) continue;
        if (!base_code) {
            if (G_HeroHasCandidateSkill(ent, abilcode)) return 0;
            base_code = G_AbilityCode(abilcode);
        }
        if (G_AbilityCode(ha->code) == base_code &&
            (abilcode == base_code || (ha->code == base_code && !G_HeroHasCandidateSkill(ent, ha->code))))
            return ha->level;
    }
    return 0;
}

void G_HeroInitializeProgression(edict_t *ent) {
    uint32_t spent_points;

    if (!ent) {
        return;
    }
    G_InitUnitState(ent);
    if (ent->unit_state->hero.level == 0) {
        ent->unit_state->hero.level = 1;
    }
    spent_points = G_HeroSpentPoints(ent);
    if (!ent->unit_state->hero.skillpoints && ent->unit_state->hero.level > spent_points) {
        ent->unit_state->hero.skillpoints = ent->unit_state->hero.level - spent_points;
    }
}

bool G_HeroModifySkillPoints(edict_t *ent, int32_t delta) {
    uint32_t old_points;
    uint32_t new_points;
    gameClient_t *owner;

    if (!ent || !ent->data.UnitBalance || !G_UnitIsHero(ent)) {
        return false;
    }

    old_points = ent->unit_state->hero.skillpoints;
    if (delta < 0) {
        unsigned long long const remove = (unsigned long long)(-(long long)delta);
        if (!old_points) {
            return false;
        }
        new_points = remove >= old_points ? 0 : old_points - (uint32_t)remove;
    } else if (delta > 0) {
        unsigned long long const sum = (unsigned long long)old_points + (unsigned long long)(uint32_t)delta;
        new_points = sum > (unsigned long long)INT32_MAX ? (uint32_t)INT32_MAX : (uint32_t)sum;
    } else {
        new_points = old_points;
    }

    ent->unit_state->hero.skillpoints = new_points;
    owner = G_GetPlayerClientByNumber(ent->s.player);
    if (new_points != old_points) {
        if (owner && owner->ps.number == ent->s.player) G_InvalidateCommands(owner);
        /* Hero shortcut badges used to stay stale after learning/gaining points; refresh every viewer that can control this Hero. */
        G_InvalidateUnitShortcutsForUnit(ent);
    }
    return true;
}

/* Tome of Retraining refunds only learned Hero-candidate ranks. Hero level,
 * XP, attributes, and ordinary UnitAbilities remain owned by their systems. */
bool G_HeroRetrainSkills(edict_t *ent) {
    uint32_t refund = 0;
    if (!ent || !G_UnitIsHero(ent) || !ent->unit_state) return false;
    for (uint32_t i = 0; i < MAX_HERO_ABILITIES; i++) {
        heroability_t const *rank = ent->unit_state->ranks + i;
        if (rank->level && G_HeroHasCandidateSkill(ent, rank->code)) refund += rank->level;
    }
    if (!refund || refund > INT32_MAX || !G_HeroModifySkillPoints(ent, (int32_t)refund)) return false;
    bool recompute_stats = false;
    for (uint32_t i = 0; i < MAX_HERO_ABILITIES; i++) {
        heroability_t *rank = ent->unit_state->ranks + i;
        if (!rank->level || !G_HeroHasCandidateSkill(ent, rank->code)) continue;
        uint32_t const effective = S_EngineeringResolve(ent, rank->code);
        uint32_t const base = G_AbilityCode(effective);
        if (base == MAKEFOURCC('A','a','m','k') || S_EngineeringIsContainerOrUpgrade(effective))
            recompute_stats = true;
        /* Retire the ability's active state while its learned rank is still
         * available to its inverse. Do not install a permanent removal override. */
        S_DisableAbility(ent, effective);
        rank->level = 0;
        rank->code = 0;
    }
    G_ResetHeroPassiveCaches();
    if (recompute_stats) G_HeroApplyLevel(ent, ent->unit_state->hero.level);
    G_InvalidateUnitInfoPanel(ent);
    gameClient_t *owner = G_GetPlayerClientByNumber(ent->s.player);
    if (owner && owner->ps.number == ent->s.player) G_InvalidateCommands(owner);
    return true;
}

uint32_t G_UnitAbilityLevel(edict_t const *ent, uint32_t abilcode) {
    bool eng_handled = false;
    uint32_t const eng_level = S_EngineeringAbilityLevel(ent, abilcode, &eng_handled);
    uint32_t hero_level;
    char id[5] = { 0 };
    if (eng_handled) return eng_level;
    hero_level = G_HeroSkillLevel(ent, abilcode);
    if (hero_level) {
        return hero_level;
    }
    if (!ent || !abilcode) return 0;
    /* Robo-Goblin's Nrob UnitAbilities row omits Demolish even though the
     * transformed form owns the passive and uses its authored ANd1..3 data. */
    if (ent->class_id == MAKEFOURCC('N','r','o','b') &&
        abilcode == MAKEFOURCC('A','N','d','e')) return 1;
    /* The TFT Bear Form unit row omits Roar even though Mark of the Claw
     * exposes it as a command. Treat the synthesized command as level one;
     * G_UnitAbilityResearchAvailable remains the authoritative cast gate. */
    if (ent->class_id == MAKEFOURCC('e','d','c','m') &&
        abilcode == MAKEFOURCC('A','r','o','a') && gi.CvarString &&
        atoi(gi.CvarString("fs_expansion", "0")) != 0) return 1;
    /* The burrowed Crypt Fiend unit row may omit Abur; its shared ability
     * remains available so the player can issue Unburrow. */
    if ((ent->class_id == MAKEFOURCC('u','c','r','y') ||
         ent->class_id == MAKEFOURCC('u','c','r','m')) &&
        abilcode == MAKEFOURCC('A','b','u','r') &&
        G_UnitAbilityResearchAvailable(ent, abilcode)) return 1;
    /* Both standard Spirit Walker forms author Acpf. The corporeal endpoint
     * exposes Aetf as its reciprocal command without permanently modifying
     * UnitAbilities or giving the morph to other unit classes. */
    if (ent->class_id == MAKEFOURCC('o','s','p','w') &&
        abilcode == MAKEFOURCC('A','e','t','f') && G_ActorHasSkill(ent, "Acpf")) return 1;
    memcpy(id, &abilcode, 4);
    if (G_ActorHasSkill(ent, id)) return 1;
    return S_SpellBookAbilityLevel(ent, abilcode);
}

/* SetUnitAbilityLevel / IncUnitAbilityLevel: rank lives in heroabilities[].
 * Returns the new level, or 0 when the unit does not own the ability. */
uint32_t G_UnitSetAbilityLevel(edict_t *ent, uint32_t abilcode, int32_t level) {
    heroability_t *existing;
    char id[5] = { 0 };
    uint32_t current, slot_code;

    if (!ent || !abilcode) return 0;
    current = G_UnitAbilityLevel(ent, abilcode);
    if (!current) return 0;
    if (level < 1) level = 1;
    slot_code = S_EngineeringOwnedBase(ent, abilcode);
    if (!slot_code) slot_code = abilcode;
    existing = G_FindRuntimeAbility(ent, slot_code);
    if (existing) {
        existing->level = (uint32_t)level;
        if (S_IsSpellBook(slot_code)) S_SpellBookOnLevelChanged(ent, slot_code, existing->level);
        if (S_EngineeringIsContainerOrUpgrade(abilcode) || S_EngineeringIsContainerOrUpgrade(slot_code))
            S_EngineeringOnChanged(ent);
        S_AuraProviderOwnershipChanged(ent);
        return existing->level;
    }
    /* Unit owns the skill via abilList/added/Spell Book but has no heroabilities slot yet. */
    memcpy(id, &slot_code, 4);
    if (!G_ActorHasSkill(ent, id) && !S_EngineeringOwnsContained(ent, slot_code) &&
        !S_SpellBookOwnsContained(ent, slot_code)) return 0;
    heroability_t *ha = G_FreeAbilityRank(ent, slot_code);
    if (!ha) return 0;
    ha->code = slot_code;
    ha->level = (uint32_t)level;
    if (S_IsSpellBook(slot_code)) S_SpellBookOnLevelChanged(ent, slot_code, ha->level);
    if (S_EngineeringIsContainerOrUpgrade(abilcode) || S_EngineeringIsContainerOrUpgrade(slot_code))
        S_EngineeringOnChanged(ent);
    S_AuraProviderOwnershipChanged(ent);
    return ha->level;
}

void unit_learnability(edict_t *ent, uint32_t abilcode) {
    heroability_t *existing = G_FindRuntimeAbility(ent, abilcode);
    if (existing) {
        existing->level++;
        S_AuraProviderOwnershipChanged(ent);
        return;
    }
    heroability_t *ha = G_FreeAbilityRank(ent, abilcode);
    if (!ha) return;
    ha->level = 1;
    ha->code = abilcode;
    S_AuraProviderOwnershipChanged(ent);
}

static uint32_t G_HeroAbilityLevelSkip(void) {
    cstring_t const value = Stb_IniCacheFind(&game.config.misc, "Misc", "HeroAbilityLevelSkip");
    uint32_t const skip = value ? (uint32_t)atoi(value) : 0;
    return skip > 0 ? skip : 2;
}

bool G_HeroHasCandidateSkill(edict_t const *ent, uint32_t abilcode) {
    cstring_t list;
    if (!ent || !G_UnitIsHero(ent) || !ent->data.UnitAbilities || !abilcode) {
        return false;
    }
    list = ent->data.UnitAbilities->heroAbilList;
    if (!list) return false;
    while (*list) {
        cstring_t start;
        cstring_t end;
        uint32_t item = 0;

        while (*list == ',' || isspace((unsigned char)*list)) list++;
        if (!*list) break;
        start = list;
        while (*list && *list != ',') list++;
        end = list;
        while (end > start && isspace((unsigned char)end[-1])) end--;
        if ((size_t)(end - start) == sizeof(item)) {
            memcpy(&item, start, sizeof(item));
            if (item == abilcode) return true;
        }
        if (*list == ',') list++;
    }
    return false;
}

uint32_t G_HeroSkillRequiredLevel(edict_t *ent, uint32_t abilcode) {
    AbilityData_t const *ability = G_AbilityData(abilcode);
    uint32_t const slot = S_EngineeringCandidateBase(ent, abilcode);
    uint32_t const current = G_HeroExactSkillLevel(ent, slot ? slot : abilcode);
    uint32_t const base = ability->reqLevel > 0 ? (uint32_t)ability->reqLevel : 1;
    uint32_t const skip = ability->levelSkip > 0 ? (uint32_t)ability->levelSkip : G_HeroAbilityLevelSkip();
    return base + current * skip;
}

heroSkillState_t G_HeroSkillState(edict_t *ent, uint32_t abilcode, uint32_t *next_level, uint32_t *required_level) {
    AbilityData_t const *ability;
    uint32_t slot, current, required;

    if (next_level) *next_level = 0;
    if (required_level) *required_level = 0;
    if (!ent || (ent->aiflags & AI_ILLUSION) || M_IsDead(ent)) {
        return HERO_SKILL_ABSENT;
    }
    if (!(slot = S_EngineeringCandidateBase(ent, abilcode))) {
        return HERO_SKILL_ABSENT;
    }
    if (!G_IsUnitAbilityAvailable(ent, abilcode)) {
        return HERO_SKILL_DISABLED;
    }

    ability = G_AbilityData(abilcode);
    if (!ability->id || ability->levels <= 0) {
        return HERO_SKILL_ABSENT;
    }
    current = G_HeroExactSkillLevel(ent, slot);
    if (next_level) *next_level = current + 1;
    if (current >= (uint32_t)ability->levels) {
        return HERO_SKILL_MAXED;
    }
    if (!ent->unit_state->hero.skillpoints) {
        return HERO_SKILL_NO_POINTS;
    }

    required = G_HeroSkillRequiredLevel(ent, abilcode);
    if (required_level) *required_level = required;
    if (ent->unit_state->hero.level < required) {
        return HERO_SKILL_LEVEL_LOCKED;
    }
    return HERO_SKILL_AVAILABLE;
}

bool G_HeroLearnSkill(edict_t *ent, uint32_t abilcode) {
    uint32_t const slot = S_EngineeringCandidateBase(ent, abilcode);
    uint32_t const old_level = slot ? G_HeroExactSkillLevel(ent, slot) : 0;

    if (!slot || G_HeroSkillState(ent, abilcode, NULL, NULL) != HERO_SKILL_AVAILABLE) {
        return false;
    }
    unit_learnability(ent, slot);
    if (G_HeroExactSkillLevel(ent, slot) != old_level + 1) {
        return false;
    }
    if (!G_HeroModifySkillPoints(ent, -1)) {
        return false;
    }
    if (S_IsSpellBook(abilcode))
        S_SpellBookOnLevelChanged(ent, slot, old_level + 1);
    if (S_EngineeringIsContainerOrUpgrade(abilcode))
        S_TinkerOnEngineeringLearned(ent, old_level);
    else if (G_AbilityCode(abilcode) == MAKEFOURCC('A','a','m','k'))
        G_HeroApplyLevel(ent, ent->unit_state->hero.level);
    G_InvalidateUnitInfoPanel(ent);
    /* GetLearnedSkill() reads the value; maps set up skill behaviour from these two events. */
    G_PublishEventWithValue(ent, EVENT_PLAYER_HERO_SKILL, NULL, (int32_t)abilcode);
    G_PublishEventWithValue(ent, EVENT_UNIT_HERO_SKILL, NULL, (int32_t)abilcode);
    return true;
}

/* WC3 hero attribute -> derived-stat bonuses.  Per-point constants are taken
 * exactly from UnitBalance.slk (consistent across every hero): +25 max HP per
 * Strength, +15 max mana per Intelligence, +0.3 armor per Agility.  The unit's
 * realHP/realM/realdef columns are precomputed at the hero's BASE attributes,
 * so we add the delta for the hero's current attributes.  Current HP/mana move
 * with the max (gaining Strength heals by the HP gained; losing attributes
 * cannot drop a living hero below 1 HP).  Non-heroes (no attributes) are a
 * no-op.  Call whenever a hero's str/agi/intel change. */
void G_RecomputeHeroStats(edict_t *ent) {
    UnitBalance_t const *balance = ent->data.UnitBalance;
    int32_t const baseStr = balance->strength;
    int32_t const baseAgi = balance->agility;
    int32_t const baseInt = balance->intelligence;
    if (!G_UnitIsHero(ent)) return;
    bool const loaded = game.constants.combatConstantsLoaded;
    float const hpPerStr = loaded ? game.constants.strHitPointBonus : 25.0f;
    float const manaPerInt = loaded ? game.constants.intManaBonus : 15.0f;
    float const agiDefenseBonus = loaded ? game.constants.agiDefenseBonus : 0.3f;
    float const agiDefenseBase = loaded ? game.constants.agiDefenseBase : -2.0f;
    /* WC3 derives hero stats from the base columns (HP, manaN, def) and the
     * active Misc constants. realHP/realM/realdef are editor previews made
     * with stock constants, so they are only a fallback for rows without HP. */
    bool const base_columns = balance->baseHealth > 0;
    float const hpBase = base_columns ? balance->baseHealth + baseStr * hpPerStr : balance->maxHealth;
    float const manaBase = base_columns ? balance->baseMana + baseInt * manaPerInt : balance->maxMana;
    float const armorBase = base_columns ? balance->baseArmor + baseAgi * agiDefenseBonus + agiDefenseBase
                                         : balance->armor;
    /* The base and the strength over it are rounded apart, as 1.29.2 measures: a Paladin at 75% has 488 of 650, and
     * ten more strength give 188 of 187.5 (676), not 675 of the whole 900. */
    float const newMaxHP = G_HandicapLife(ent, hpBase) + G_HandicapLife(ent, ((int32_t)ent->unit_state->hero.str - baseStr) * hpPerStr) +
                           ent->unit_state->permanent_health_bonus + ent->unit_state->temporary_health_bonus;
    float const newMaxMana = manaBase + ((int32_t)ent->unit_state->hero.intel - baseInt) * manaPerInt +
                             G_UnitUpgradeEffectBonus(ent, ID_UPGRADE_EFFECT_MAX_MANA) +
                             ent->unit_state->temporary_mana_bonus;
    float const newArmor = armorBase + ((int32_t)ent->unit_state->hero.agi - baseAgi) * agiDefenseBonus + S_TinkerRoboArmor(ent);

    bool const alive = ent->health.value > 0.0f;
    float const oldMaxHP = ent->health.max_value;
    float const hpRatio = oldMaxHP > 0.0f ? ent->health.value / oldMaxHP : 1.0f;
    ent->health.max_value = MAX(1.0f, newMaxHP);
    if (alive) G_SetHealth(ent, MAX(1.0f, MIN(ent->health.max_value, ent->health.max_value * hpRatio)));

    float const oldMaxMana = ent->mana.max_value;
    ent->mana.max_value = MAX(0.0f, newMaxMana);
    /* Preserve current/max mana percentage (retail 1.29.2), while keeping Siphon Mana overcharge intact. */
    if (oldMaxMana > 0.0f) {
        float const manaCap = ent->mana.value > oldMaxMana
            ? WC3_MANA_OVERCHARGE_LIMIT * ent->mana.max_value : ent->mana.max_value;
        float const manaRatio = ent->mana.value / oldMaxMana;
        ent->mana.value = MAX(0.0f, MIN(manaCap, ent->mana.max_value * manaRatio));
    } else {
        ent->mana.value = MIN(ent->mana.max_value, ent->mana.value);
    }

    ent->unit_state->armor_value = newArmor + ent->unit_state->permanent_armor_bonus + ent->unit_state->temporary_armor_bonus;

    /* Warsmash applies Misc.StrAttackBonus to whichever attribute is primary.
     * Open Work Work does not yet split hero base-vs-bonus attributes, so the current
     * primary value remains in the permanent displayed range; attack/item
     * bonuses themselves are kept separate below. */
    {
        cstring_t const prim = balance->primaryAttribute;
        uint32_t primVal = ent->unit_state->hero.str;
        float const strAttackBonus = game.constants.combatConstantsLoaded
                                   ? game.constants.strAttackBonus
                                   : 1.0f;
        int32_t primaryDamage;
        if (prim) {
            if (!strcmp(prim, "AGI")) primVal = ent->unit_state->hero.agi;
            else if (!strcmp(prim, "INT")) primVal = ent->unit_state->hero.intel;
        }
        primaryDamage = (int32_t)((float)primVal * strAttackBonus);
        if (ent->data.UnitWeapons) {
            ent->unit_state->attack1.damageBase = (uint32_t)MAX(0,
                (int32_t)ent->data.UnitWeapons->attack1.damageBase + primaryDamage
                + (int32_t)ent->unit_state->attack1.permanentDamageBonus
                + (int32_t)S_TinkerEngineeringDamageBonus(ent));
            ent->unit_state->attack2.damageBase = (uint32_t)MAX(0,
                (int32_t)ent->data.UnitWeapons->attack2.damageBase + primaryDamage
                + (int32_t)ent->unit_state->attack2.permanentDamageBonus
                + (int32_t)S_TinkerEngineeringDamageBonus(ent));
        }
    }
    S_AttackRateChanged(ent); /* agility */
}

/* ---- Hero experience / leveling (verified against WC3/Warsmash data flow) ---
 * - Max level: Misc/MaxHeroLevel gameplay constant (default 10).
 * - XP to REACH level L: sum the per-level Misc/NeedHeroXP table, extending it
 *   with NeedHeroXPFormulaA/B/C when the authored list is exhausted. Stock data
 *   yields L1=0, L2=200, L3=500, L4=900, L10=5400.
 * - Attributes are derived live from level, not stored per level-up: each
 *   primary attribute = base + trunc((level-1) * perLevelGain).  The product is
 *   TRUNCATED toward zero (the binary's attribute getter converts the float via
 *   a bare float->int, no rounding) — a (int32_t) cast matches that exactly.
 * - SetHeroLevel works by granting enough XP to reach the level; XP is the
 *   source of truth and level only ever increases. */
uint32_t G_MaxHeroLevel(void) {
    cstring_t const v = Stb_IniCacheFind(&game.config.misc, "Misc", "MaxHeroLevel");
    uint32_t const m = v ? (uint32_t)atoi(v) : 0;
    return m > 0 ? m : 10;
}

/* Warcraft stores NeedHeroXP as the XP required for each next level, not as
 * cumulative XP.  When the authored list runs out, MiscGame extends it with
 * f(i) = A*f(i-1) + B*i + C, where i is the zero-based table index used by
 * Warsmash's CGameplayConstants parser.
 *
 * Walk the levels once, reading the authored list as it goes and stepping the
 * recurrence one index per level. Stops at `level`, or below the first level
 * whose cumulative XP exceeds `xp`; *total gets the cumulative XP of the level
 * returned (saturating at UINT32_MAX). Fix: the old lookup re-read the list and
 * replayed the recurrence from its end for every index, and the level search
 * repeated that sum for every level, cubic in the level: Legend of the Dragon's
 * SetHeroLevel 2900 ran for minutes. */
static uint32_t G_HeroWalkXP(uint32_t level, uint32_t xp, uint32_t *total) {
    cstring_t list = Stb_IniCacheFind(&game.config.misc, "Misc", "NeedHeroXP");
    cstring_t aText = Stb_IniCacheFind(&game.config.misc, "Misc", "NeedHeroXPFormulaA");
    cstring_t bText = Stb_IniCacheFind(&game.config.misc, "Misc", "NeedHeroXPFormulaB");
    cstring_t cText = Stb_IniCacheFind(&game.config.misc, "Misc", "NeedHeroXPFormulaC");
    double const a = (aText && *aText) ? atof(aText) :
        1.0; /* BZ_HARDCODED_DATA_FALLBACK: stock NeedHeroXP formula A. */
    double const b = (bText && *bText) ? atof(bText) :
        100.0; /* BZ_HARDCODED_DATA_FALLBACK: stock NeedHeroXP formula B. */
    double const c = (cText && *cText) ? atof(cText) :
        0.0; /* BZ_HARDCODED_DATA_FALLBACK: stock NeedHeroXP formula C. */
    /* When Misc data is unavailable, use the stock per-level sequence directly:
     * 200, 300, 400, ... .  Do not feed a synthetic single 200 entry through
     * the extension recurrence; doing that with A=1/B=100 produces
     * 200,300,500,... and breaks the canonical cumulative thresholds. */
    bool stock = !list || !*list;
    uint32_t reached = 1, count = 0, current = 0, sum = 0;
    for (uint32_t i = 0; reached < level; i++) {
        char *end = NULL;
        double const value = stock || !list ? 0.0 : strtod(list, &end);
        bool const authored = end && end != list;
        uint32_t goal;
        if (authored) {
            current = (uint32_t)MAX(0.0, MIN(value, (double)UINT32_MAX)), count++;
            for (list = end; *list == ' ' || *list == '\t'; list++);
            list = *list == ',' ? list + 1 : list + strlen(list); /* text after an entry ends the list */
        } else if (!stock && list) {
            /* The authored list ran out. Retail 1.29's stock MiscGame data
             * authors only NeedHeroXP=200, while the measured level
             * requirements are 200,300,400,... . The formula fields describe
             * that stock linear progression; applying B*the absolute table
             * index recursively instead produces 200,300,500,... and makes
             * scripted level-4 heroes carry 1000 XP. Keep custom formula
             * tables on the general recurrence. */
            list = NULL;
            stock = !count || (count == 1 && current == 200 && a == 1.0 && b == 100.0 && c == 0.0);
        }
        if (stock)
            current = (uint32_t)MIN(200ull + 100ull * i, (unsigned long long)UINT32_MAX);
        else if (!authored)
            current = (uint32_t)MAX(0.0, MIN(a * (double)current + b * (double)i + c, (double)UINT32_MAX));
        goal = current > UINT32_MAX - sum ? UINT32_MAX : sum + current;
        if (xp < goal)
            break;
        sum = goal, reached++;
    }
    if (total) *total = sum;
    return reached;
}

uint32_t G_HeroXPForLevel(uint32_t level) {
    uint32_t total;
    G_HeroWalkXP(level, UINT32_MAX, &total);
    return total;
}

uint32_t G_HeroLevelForXP(uint32_t xp) { return G_HeroWalkXP(G_MaxHeroLevel(), xp, NULL); }

/* Set a hero's level and derive its attributes + HP/mana/armor for that level. */
void G_HeroApplyLevel(edict_t *ent, uint32_t level) {
    UnitBalance_t const *balance = ent->data.UnitBalance;
    int32_t const baseStr = balance->strength;
    int32_t const baseAgi = balance->agility;
    int32_t const baseInt = balance->intelligence;
    if (!G_UnitIsHero(ent)) return; /* not a hero */
    if (level < 1) level = 1;
    if (level > G_MaxHeroLevel()) level = G_MaxHeroLevel();

    if (level != ent->unit_state->hero.level && G_UnitHasFlag(ent, UNIT_FLAG_SCRIPT_PAUSED))
        G_SetUnitFlag(ent, UNIT_FLAG_PAUSED_STRENGTH_REGEN | UNIT_FLAG_PAUSED_INTELLIGENCE_REGEN, true);
    float const steps = (float)(level - 1);
    ent->unit_state->hero.level = level;
    /* Reforged unit fields can restate a Hero's per-level gains (G_RestatUnit). */
    bool const restated = ent->runtime.flags & UNIT_BALANCE_RESTATED;
    float const gain[3] = { restated ? ent->runtime.attribute_gain[0] : balance->strengthPerLevel,
                            restated ? ent->runtime.attribute_gain[1] : balance->agilityPerLevel,
                            restated ? ent->runtime.attribute_gain[2] : balance->intelligencePerLevel };
    doodadHero_t *hero = &ent->unit_state->hero;
    int32_t ab_agi = 0, ab_int = 0, ab_str = 0;
    S_AttributeBonusStats(ent, &ab_agi, &ab_int, &ab_str);
    /* perm_* keeps tome/SetHeroStr gains; Aamk and Robo-Goblin STR derive live so level-ups never lose them. */
    hero->str = (uint32_t)MAX(0, hero->bonus_str + hero->perm_str + ab_str +
                              S_TinkerRoboStrBonus(ent) + baseStr + (int32_t)(steps * gain[0]));
    hero->agi = (uint32_t)MAX(0, hero->bonus_agi + hero->perm_agi + ab_agi + baseAgi + (int32_t)(steps * gain[1]));
    hero->intel = (uint32_t)MAX(0, hero->bonus_intel + hero->perm_intel + ab_int + baseInt + (int32_t)(steps * gain[2]));
    G_RecomputeHeroStats(ent);
}

/* SetHeroStr/Agi/Int: permanent updates perm_* relative to the level-derived base so future level-ups keep it
 * without clobbering green item bonuses (bonus_*). */
void G_HeroSetBaseAttribute(edict_t *ent, uint32_t attr_index, int32_t new_val, bool permanent) {
    UnitBalance_t const *balance;
    doodadHero_t *hero;
    bool restated;
    float steps;
    int32_t clamped = MAX(0, new_val);
    int32_t ab[3] = { 0, 0, 0 };
    if (!ent || attr_index >= 3) return;
    G_InitUnitState(ent);
    balance = ent->data.UnitBalance;
    hero = &ent->unit_state->hero;
    if (!G_UnitIsHero(ent)) {
        uint32_t *fields[3] = { &hero->str, &hero->agi, &hero->intel };
        *fields[attr_index] = (uint32_t)clamped;
        return;
    }
    restated = (ent->runtime.flags & UNIT_BALANCE_RESTATED) != 0;
    steps = (float)(MAX(1u, hero->level) - 1u);
    S_AttributeBonusStats(ent, &ab[1], &ab[2], &ab[0]);
    if (permanent) {
        int32_t const base[3] = { balance->strength, balance->agility, balance->intelligence };
        float const gain[3] = { restated ? ent->runtime.attribute_gain[0] : balance->strengthPerLevel,
                                restated ? ent->runtime.attribute_gain[1] : balance->agilityPerLevel,
                                restated ? ent->runtime.attribute_gain[2] : balance->intelligencePerLevel };
        int32_t *perm[3] = { &hero->perm_str, &hero->perm_agi, &hero->perm_intel };
        *perm[attr_index] = clamped - (base[attr_index] + (int32_t)(steps * gain[attr_index]) + ab[attr_index]);
        G_HeroApplyLevel(ent, MAX(1u, hero->level));
    } else {
        int32_t const bonus[3] = { hero->bonus_str + S_TinkerRoboStrBonus(ent), hero->bonus_agi, hero->bonus_intel };
        uint32_t *fields[3] = { &hero->str, &hero->agi, &hero->intel };
        *fields[attr_index] = (uint32_t)MAX(0, clamped + bonus[attr_index]);
        G_RecomputeHeroStats(ent);
    }
    if (G_UnitHasFlag(ent, UNIT_FLAG_SCRIPT_PAUSED)) {
        static unitFlags_t const regen_flags[3] = {
            UNIT_FLAG_PAUSED_STRENGTH_REGEN, 0, UNIT_FLAG_PAUSED_INTELLIGENCE_REGEN,
        };
        G_SetUnitFlag(ent, regen_flags[attr_index], true);
    }
}

/* Update a hero's accumulated XP, leveling it up if a threshold was crossed, or to `level` when a script set it
 * (0: the level the XP reaches). */
static bool G_HeroSetXPInternal(edict_t *ent, uint32_t xp, uint32_t level) {
    uint32_t const oldLevel = ent->unit_state->hero.level;
    bool const count_score = !level;
    uint32_t newLevel;

    /* Retail/Warsmash SetHeroXP is raise-only: a lower requested XP value does
     * not reduce either XP or level.  Keeping that rule in the shared mutation
     * path also prevents internally inconsistent high-level/low-XP states. A
     * set level still rises when the XP is already saturated. */
    if (xp <= ent->unit_state->hero.xp && level <= oldLevel) {
        return false;
    }
    if (xp > ent->unit_state->hero.xp) {
        BZ_WC3_SCORE_LOG("score hero xp transition owner=%u rawcode=%08x entity=%u old=%u new=%u level=%u credited=%u",
            ent->s.player, ent->class_id, ent->s.number, ent->unit_state->hero.xp, xp,
            ent->unit_state->hero.level, (unsigned)count_score);
        if (count_score) G_PlayerScoreExperienceGained(ent, xp - ent->unit_state->hero.xp);
        else ent->unit_state->score_level_xp = (uint32_t)MIN((uint64_t)ent->unit_state->score_level_xp + xp - ent->unit_state->hero.xp, (uint64_t)INT32_MAX);
        ent->unit_state->hero.xp = xp;
    }
    newLevel = level ? level : G_HeroLevelForXP(xp);
    if (newLevel > oldLevel) {
        /* WC3 exposes both player-unit and unit-specific Hero level events.
         * Queue both once for every crossed level; GetLevelingUnit resolves to
         * the same hero through the ordinary event context. */
        for (uint32_t lv = oldLevel + 1; lv <= newLevel; lv++) {
            G_HeroApplyLevel(ent, lv);
            G_HeroModifySkillPoints(ent, 1);
            G_PublishEvent(ent, EVENT_PLAYER_HERO_LEVEL);
            G_PublishEvent(ent, EVENT_UNIT_HERO_LEVEL);
        }
        G_BotHeroSkills(ent);
    }
    return newLevel > oldLevel;
}

void G_HeroSetXPWithPresentation(edict_t *ent, uint32_t xp, bool show) {
    if (G_HeroSetXPInternal(ent, xp, 0) && show) G_HeroPresentLevelGain(ent);
}

/* SetHeroLevel is a scripted level assignment, not experience earned in play.
 * Keep identical hero-level events and skill updates, but do not score the XP
 * automatically introduced to reach the requested level. The Hero gets that
 * level (up to MaxHeroLevel), not the one its XP reads back: fix, Legend of the
 * Dragon's NeedHeroXP passes UINT32_MAX near level 630, every later level then
 * needs the same saturated XP, and SetHeroLevel 2000 gave MaxHeroLevel 9000. */
void G_HeroSetLevel(edict_t *ent, uint32_t level) {
    level = MIN(level, G_MaxHeroLevel());
    if (level > ent->unit_state->hero.level)
        G_HeroSetXPInternal(ent, MAX(ent->unit_state->hero.xp, G_HeroXPForLevel(level)), level);
}

/* Adjust only the level-derived fraction of an attribute. The remaining
 * value may contain permanent tome/script bonuses and must survive a strip. */
static uint32_t G_HeroLevelAdjustedAttribute(uint32_t value, float per_level,
                                             float old_steps, float new_steps) {
    int64_t const delta = (int32_t)(new_steps * per_level) -
                          (int32_t)(old_steps * per_level);
    int64_t const result = (int64_t)value + delta;
    return (uint32_t)MAX(0, MIN(result, (int64_t)INT32_MAX));
}

/* Remove Hero levels without going through the raise-only XP path. The native
 * returns false if no level can be removed; stripping past level 1 clamps there.
 * Unspent points are removed first. If the lost levels had already been spent,
 * discard ranks that are now illegal and then reclaim remaining spent points.
 * Retail's tie-break among equally legal learned skills is not established;
 * use a deterministic reverse-slot order rather than inventing learn history. */
bool G_HeroStripLevels(edict_t *ent, uint32_t levels) {
    UnitBalance_t const *balance;
    uint32_t old_level, new_level, removed, debt;
    uint32_t old_points;
    float old_steps, new_steps;
    gameClient_t *owner;

    if (!ent || !ent->data.UnitBalance || !G_UnitIsHero(ent) ||
        !levels || ent->unit_state->hero.level <= 1) return false;

    balance = ent->data.UnitBalance;
    old_level = ent->unit_state->hero.level;
    removed = MIN(levels, old_level - 1);
    new_level = old_level - removed;
    old_steps = (float)(old_level - 1);
    new_steps = (float)(new_level - 1);

    /* XP must not remain above the new level's threshold. Keep the level
     * reached by the strip operation even with custom Misc XP tables. */
    ent->unit_state->hero.xp = MIN(ent->unit_state->hero.xp, G_HeroXPForLevel(new_level));

    /* Preserve scripted/tome attribute modifications: subtract only the
     * level-derived difference, using restated gains when present. */
    {
        bool const restated = (ent->runtime.flags & UNIT_BALANCE_RESTATED) != 0;
        float const str_gain = restated ? ent->runtime.attribute_gain[0] : balance->strengthPerLevel;
        float const agi_gain = restated ? ent->runtime.attribute_gain[1] : balance->agilityPerLevel;
        float const int_gain = restated ? ent->runtime.attribute_gain[2] : balance->intelligencePerLevel;
        ent->unit_state->hero.str = G_HeroLevelAdjustedAttribute(ent->unit_state->hero.str, str_gain, old_steps, new_steps);
        ent->unit_state->hero.agi = G_HeroLevelAdjustedAttribute(ent->unit_state->hero.agi, agi_gain, old_steps, new_steps);
        ent->unit_state->hero.intel = G_HeroLevelAdjustedAttribute(ent->unit_state->hero.intel, int_gain, old_steps, new_steps);
    }
    ent->unit_state->hero.level = new_level;
    G_RecomputeHeroStats(ent);

    old_points = ent->unit_state->hero.skillpoints;
    debt = removed;
    if (old_points) {
        uint32_t const spent = MIN(old_points, debt);
        G_HeroModifySkillPoints(ent, -(int32_t)spent);
        debt -= spent;
    }

    /* First unlearn ranks whose authored Hero-level gate is now too high.
     * Do not mutate ordinary abilities in heroabilities[]: only entries from
     * this Hero's candidate list are subject to level-loss reconciliation. */
    for (uint32_t i = 0; i < MAX_HERO_ABILITIES; i++) {
        heroability_t *ha = ent->unit_state->ranks + i;
        AbilityData_t const *ability;
        uint32_t base, skip;
        if (!ha->level || !G_HeroHasCandidateSkill(ent, ha->code)) continue;
        ability = G_AbilityData(S_EngineeringResolve(ent, ha->code));
        if (!ability->id) continue;
        base = ability->reqLevel > 0 ? (uint32_t)ability->reqLevel : 1;
        skip = ability->levelSkip > 0 ? (uint32_t)ability->levelSkip : G_HeroAbilityLevelSkip();
        while (ha->level && (uint64_t)base + (uint64_t)(ha->level - 1) * skip > new_level) {
            ha->level--;
            if (debt) debt--;
        }
        if (!ha->level) ha->code = 0;
    }
    /* A lost level also removes a spent skill point when every remaining rank
     * is individually legal. The exact retail ordering needs comparative tests. */
    for (uint32_t i = MAX_HERO_ABILITIES; debt && i > 0; i--) {
        heroability_t *ha = ent->unit_state->ranks + (i - 1);
        if (!ha->level || !G_HeroHasCandidateSkill(ent, ha->code)) continue;
        uint32_t const count = MIN(debt, ha->level);
        ha->level -= count;
        debt -= count;
        if (!ha->level) ha->code = 0;
    }

    G_RecomputeHeroStats(ent);
    G_InvalidateUnitInfoPanel(ent);
    owner = G_GetPlayerClientByNumber(ent->s.player);
    if (owner && owner->ps.number == ent->s.player) G_InvalidateCommands(owner);
    G_InvalidateUnitShortcutsForUnit(ent);
    S_AuraProviderOwnershipChanged(ent);
    /* Hero LEVEL events are gain events, so level loss publishes none. */
    return true;
}

/* --- XP-on-kill (data-driven from Units\MiscGame.txt) ------------------------
 * Constants read live from config.misc so map overrides stay 1:1.  Stock TFT
 * uses HeroExpRange=1200, formula-driven normal/Hero kill XP, HeroFactorXP as a
 * receiving-Hero-level creep reduction table, BuildingKillsGiveExp=0,
 * SummonedKillFactor=0.50, and MaxLevelHeroesDrainExp=1. */

static float const WC3_XP_RANGE_DEFAULT =
    1200.0f; /* BZ_HARDCODED_DATA_FALLBACK: stock HeroExpRange. */
static float const WC3_XP_BUILDING_KILLS_DEFAULT =
    0.0f; /* BZ_HARDCODED_DATA_FALLBACK: stock BuildingKillsGiveExp. */
static float const WC3_XP_SUMMON_FACTOR_DEFAULT =
    0.50f; /* BZ_HARDCODED_DATA_FALLBACK: stock SummonedKillFactor. */
static float const WC3_XP_NORMAL_TABLE_DEFAULT[] = {
    25.0f
}; /* BZ_HARDCODED_DATA_FALLBACK: stock GrantNormalXP[0]. */
static float const WC3_XP_NORMAL_FORMULA_A_DEFAULT =
    1.0f; /* BZ_HARDCODED_DATA_FALLBACK: stock GrantNormalXPFormulaA. */
static float const WC3_XP_NORMAL_FORMULA_B_DEFAULT =
    5.0f; /* BZ_HARDCODED_DATA_FALLBACK: stock GrantNormalXPFormulaB. */
static float const WC3_XP_NORMAL_FORMULA_C_DEFAULT =
    5.0f; /* BZ_HARDCODED_DATA_FALLBACK: stock GrantNormalXPFormulaC. */
static float const WC3_XP_HERO_TABLE_DEFAULT[] = {
    100.0f, 120.0f, 160.0f, 220.0f, 300.0f
}; /* BZ_HARDCODED_DATA_FALLBACK: stock GrantHeroXP table. */
static float const WC3_XP_HERO_FORMULA_A_DEFAULT =
    1.0f; /* BZ_HARDCODED_DATA_FALLBACK: stock GrantHeroXPFormulaA. */
static float const WC3_XP_HERO_FORMULA_B_DEFAULT =
    0.0f; /* BZ_HARDCODED_DATA_FALLBACK: stock GrantHeroXPFormulaB. */
static float const WC3_XP_HERO_FORMULA_C_DEFAULT =
    100.0f; /* BZ_HARDCODED_DATA_FALLBACK: stock GrantHeroXPFormulaC. */
static float const WC3_XP_CREEP_FACTOR_DEFAULT[] = {
    80.0f, 70.0f, 60.0f, 50.0f, 0.0f
}; /* BZ_HARDCODED_DATA_FALLBACK: stock HeroFactorXP table. */

static bool G_KillXPDebugEnabled(void) {
    return gi.CvarString && atoi(gi.CvarString("wc3_kill_xp_debug", "0")) != 0;
}

static float G_MiscNum(cstring_t key, float fallback) {
    cstring_t const v = Stb_IniCacheFind(&game.config.misc, "Misc", key);
    return (v && *v) ? (float)atof(v) : fallback;
}

static float G_KillXPMiscNum(cstring_t key, float fallback) {
    cstring_t const value = Stb_IniCacheFind(&game.config.misc, "Misc", key);
    char *end = NULL;
    double parsed;

    if (!value || !*value) return fallback;
    parsed = strtod(value, &end);
    while (end && (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n')) end++;
    if (!end || end == value || *end || !isfinite(parsed) ||
        parsed > (double)FLT_MAX || parsed < -(double)FLT_MAX) {
        fprintf(stderr, "WC3 kill XP: invalid Misc/%s value '%s'; using fallback %.3f\n",
                key, value, fallback);
        return fallback;
    }
    return (float)parsed;
}

/* n-th (0-based) comma-separated entry of a Misc list, clamped to the last. */
static float G_MiscListNum(cstring_t key, uint32_t n, float fallback) {
    cstring_t v = Stb_IniCacheFind(&game.config.misc, "Misc", key);
    if (!v || !*v) {
        return fallback;
    }
    float val = fallback;
    for (uint32_t i = 0;; i++) {
        char *end = NULL;
        double parsed;
        while (*v == ' ' || *v == '\t') v++;
        parsed = strtod(v, &end);
        if (!end || end == v || !isfinite(parsed) ||
            parsed > (double)FLT_MAX || parsed < -(double)FLT_MAX) {
            fprintf(stderr, "WC3 kill XP: malformed Misc/%s list near '%s'; using %.3f\n",
                    key, v, fallback);
            return fallback;
        }
        if (parsed < 0.0) {
            fprintf(stderr, "WC3 kill XP: negative Misc/%s entry %.3f; using zero\n",
                    key, parsed);
            parsed = 0.0;
        }
        val = (float)parsed;
        if (i >= n) return val;

        v = end;
        while (*v == ' ' || *v == '\t') v++;
        if (*v != ',') {
            if (*v) {
                fprintf(stderr, "WC3 kill XP: malformed Misc/%s list near '%s'; using %.3f\n",
                        key, v, fallback);
            }
            return val;
        }
        v++;
    }
}

/* Warcraft extends the authored kill-XP tables with:
 *   f(level) = A * f(level - 1) + B * level + C
 * The table itself is 1-based by victim level. */
static uint32_t G_KillXPForLevel(cstring_t tableKey, cstring_t formulaAKey,
                                 cstring_t formulaBKey, cstring_t formulaCKey,
                                 uint32_t level, float const *tableFallback,
                                 uint32_t tableFallbackCount,
                                 float formulaAFallback, float formulaBFallback,
                                 float formulaCFallback) {
    cstring_t value = Stb_IniCacheFind(&game.config.misc, "Misc", tableKey);
    uint32_t count = 0;
    double current = 0.0; /* set on every path that reads it; GCC 11 cannot see that (-Wmaybe-uninitialized) */
    double requested = 0.0;
    bool hasRequested = false;

    if (level < 1) level = 1;
    if (!value || !*value) {
        value = NULL;
    }
    while (value && *value) {
        char *end = NULL;
        double parsed;
        while (*value == ' ' || *value == '\t') value++;
        parsed = strtod(value, &end);
        if (!end || end == value || !isfinite(parsed)) {
            fprintf(stderr, "WC3 kill XP: malformed Misc/%s XP table near '%s'\n",
                    tableKey, value);
            break;
        }
        if (parsed < 0.0) {
            fprintf(stderr, "WC3 kill XP: negative Misc/%s XP table entry %.3f; using zero\n",
                    tableKey, parsed);
            parsed = 0.0;
        }
        if (parsed > (double)UINT32_MAX) {
            fprintf(stderr, "WC3 kill XP: Misc/%s XP table entry %.3f exceeds the XP limit; clamping\n",
                    tableKey, parsed);
            parsed = (double)UINT32_MAX;
        }
        current = parsed;
        count++;
        if (count == level) {
            requested = current;
            hasRequested = true;
        }
        value = end;
        while (*value == ' ' || *value == '\t') value++;
        if (*value == ',') {
            value++;
            cstring_t next = value;
            while (*next == ' ' || *next == '\t') next++;
            if (!*next) {
                fprintf(stderr, "WC3 kill XP: malformed Misc/%s XP table after trailing comma\n",
                        tableKey);
                break;
            }
        } else if (*value) {
            fprintf(stderr, "WC3 kill XP: malformed Misc/%s XP table near '%s'\n",
                    tableKey, value);
            break;
        }
    }
    if (hasRequested) return (uint32_t)requested;
    if (!count) {
        count = tableFallbackCount;
        current = tableFallback[count - 1];
        if (level <= count) return (uint32_t)tableFallback[level - 1];
    }

    double const a = G_KillXPMiscNum(formulaAKey, formulaAFallback);
    double const b = G_KillXPMiscNum(formulaBKey, formulaBFallback);
    double const c = G_KillXPMiscNum(formulaCKey, formulaCFallback);
    for (uint32_t victimLevel = count + 1; victimLevel <= level; victimLevel++) {
        current = a * current + b * (double)victimLevel + c;
        if (current < 0.0) current = 0.0;
        if (current > (double)UINT32_MAX) current = (double)UINT32_MAX;
    }
    return (uint32_t)current;
}

bool G_UnitIsHero(edict_t const *ent) {
    return ent && G_UnitBalanceIsHero(ent->class_id, ent->data.UnitBalance);
}

static cstring_t G_HeroKillXPRejectReason(edict_t const *hero, edict_t const *victim,
                                         edict_t const *killer, float range) {
    if (!hero->inuse) return "unused";
    if (!(hero->svflags & SVF_MONSTER)) return "not-monster";
    if (!hero->data.UnitBalance) return "no-unit-balance";
    if (hero->health.value <= 0) return "dead";
    if (hero->unit_state->hero.suspend_xp) return "xp-suspended";
    if (hero->aiflags & AI_ILLUSION) return "illusion";
    if (!G_UnitIsHero(hero)) return "not-hero";
    if (G_KillXPMiscNum("MaxLevelHeroesDrainExp", 1.0f) == 0.0f &&
        hero->unit_state->hero.level >= G_MaxHeroLevel()) return "max-level";
    if (range >= 0.0f && Vector2_distance(&hero->s.origin2, &victim->s.origin2) > range)
        return "out-of-range";
    if (hero->s.player != killer->s.player &&
        !(hero->s.player < MAX_PLAYERS && killer->s.player < MAX_PLAYERS &&
          (level.alliances[killer->s.player][hero->s.player] & (1 << ALLIANCE_SHARED_XP))))
        return "not-owned-or-shared-xp";
    return NULL;
}

static bool G_KillXPDebugHeroCandidate(edict_t const *ent) {
    return ent->inuse && ent->data.UnitBalance && G_UnitIsHero(ent);
}

static bool G_HeroReceivesKillXP(edict_t const *hero, edict_t const *victim, edict_t const *killer, float range) {
    return G_HeroKillXPRejectReason(hero, victim, killer, range) == NULL;
}

static bool G_StructureGrantsKillXP(edict_t const *victim) {
    if (!G_UnitIsStructure(victim)) return true;
    return victim->data.UnitWeapons && victim->data.UnitWeapons->attacksEnabled != 0;
}

/* Award experience for killing `victim` to nearby heroes owned by the killer
 * or covered by the killer player's directional SHARED_XP alliance. Warcraft
 * divides the available victim XP across all eligible nearby heroes before
 * applying each receiving Hero's creep/player modifiers. */
void G_GrantKillXP(edict_t *victim, edict_t *killer) {
    bool const debug = G_KillXPDebugEnabled();
    if (!victim || !killer) return;
    if (!victim->data.UnitBalance || (victim->aiflags & AI_ILLUSION)) {
        if (debug) fprintf(stderr, "WC3 kill XP: skip victim=%u killer=%u reason=%s\n",
            (unsigned)(victim - globals.edicts), (unsigned)(killer - globals.edicts),
            !victim->data.UnitBalance ? "no-unit-balance" : "illusion");
        return;
    }
    uint32_t receivers = 0;
    if (G_PlayerTreatsPlayerAsAlly(killer->s.player, victim->s.player)) {
        if (debug) fprintf(stderr, "WC3 kill XP: skip victim=%u owner=%u killer=%u owner=%u reason=allied-victim\n",
            (unsigned)(victim - globals.edicts), victim->s.player,
            (unsigned)(killer - globals.edicts), killer->s.player);
        return; /* forced attacks on passive allies do not award Hero XP */
    }
    /* Retail grants no Hero XP when the killing blow comes from a building,
     * unless the map explicitly enables BuildingKillsGiveExp. */
    if (G_UnitIsStructure(killer) && G_KillXPMiscNum("BuildingKillsGiveExp", WC3_XP_BUILDING_KILLS_DEFAULT) == 0.0f) {
        if (debug) fprintf(stderr, "WC3 kill XP: skip victim=%u killer=%u reason=building-killer\n",
            (unsigned)(victim - globals.edicts), (unsigned)(killer - globals.edicts));
        return;
    }
    /* Enemy buildings award XP only when they have an authored attack (towers,
     * attacking Ancients, etc.); passive structures such as Farms do not. */
    if (!G_StructureGrantsKillXP(victim)) {
        if (debug) fprintf(stderr, "WC3 kill XP: skip victim=%u killer=%u reason=passive-structure\n",
            (unsigned)(victim - globals.edicts), (unsigned)(killer - globals.edicts));
        return;
    }

    bool const victimHero = G_UnitIsHero(victim);
    uint32_t const victimLevel = victimHero ? (uint32_t)MAX(1, (int32_t)victim->unit_state->hero.level)
                                         : (uint32_t)MAX(1, G_UnitLevel(victim));
    uint32_t baseXP;
    if (victimHero) {
        baseXP = G_KillXPForLevel("GrantHeroXP", "GrantHeroXPFormulaA",
                                  "GrantHeroXPFormulaB", "GrantHeroXPFormulaC",
                                  victimLevel, WC3_XP_HERO_TABLE_DEFAULT,
                                  (uint32_t)(sizeof(WC3_XP_HERO_TABLE_DEFAULT) /
                                             sizeof(WC3_XP_HERO_TABLE_DEFAULT[0])),
                                  WC3_XP_HERO_FORMULA_A_DEFAULT, WC3_XP_HERO_FORMULA_B_DEFAULT,
                                  WC3_XP_HERO_FORMULA_C_DEFAULT);
    } else {
        baseXP = G_KillXPForLevel("GrantNormalXP", "GrantNormalXPFormulaA",
                                  "GrantNormalXPFormulaB", "GrantNormalXPFormulaC",
                                  victimLevel, WC3_XP_NORMAL_TABLE_DEFAULT,
                                  (uint32_t)(sizeof(WC3_XP_NORMAL_TABLE_DEFAULT) /
                                             sizeof(WC3_XP_NORMAL_TABLE_DEFAULT[0])),
                                  WC3_XP_NORMAL_FORMULA_A_DEFAULT, WC3_XP_NORMAL_FORMULA_B_DEFAULT,
                                  WC3_XP_NORMAL_FORMULA_C_DEFAULT);
    }
    if (victim->summon_ability) {
        double summoned = (double)baseXP *
            (double)G_KillXPMiscNum("SummonedKillFactor", WC3_XP_SUMMON_FACTOR_DEFAULT);
        if (summoned < 0.0) summoned = 0.0;
        if (summoned > (double)UINT32_MAX) summoned = (double)UINT32_MAX;
        baseXP = (uint32_t)(summoned + 0.5);
    }

    if (debug) fprintf(stderr,
        "WC3 kill XP: death victim=%u code=%08x owner=%u level=%u hero=%u summoned=%u killer=%u code=%08x owner=%u pos=(%.1f,%.1f) base=%u range=%.1f global-config=%.1f hero-table='%s' normal-table='%s'\n",
        (unsigned)(victim - globals.edicts), victim->data.UnitBalance->id, victim->s.player,
        victimLevel, victimHero, victim->summon_ability != 0,
        (unsigned)(killer - globals.edicts), killer->data.UnitBalance ? killer->data.UnitBalance->id : 0,
        killer->s.player, victim->s.origin2.x, victim->s.origin2.y, baseXP,
        G_KillXPMiscNum("HeroExpRange", WC3_XP_RANGE_DEFAULT),
        G_KillXPMiscNum("GlobalExperience", 1.0f),
        Stb_IniCacheFind(&game.config.misc, "Misc", "GrantHeroXP") ?: "<default>",
        Stb_IniCacheFind(&game.config.misc, "Misc", "GrantNormalXP") ?: "<default>");

    float const range = G_KillXPMiscNum("HeroExpRange", WC3_XP_RANGE_DEFAULT);

    FOR_LOOP(i, globals.num_edicts) {
        edict_t const *hero = &globals.edicts[i];
        cstring_t const reason = G_HeroKillXPRejectReason(hero, victim, killer, range);
        if (reason) {
            if (debug && G_KillXPDebugHeroCandidate(hero))
                fprintf(stderr, "WC3 kill XP: range candidate hero=%u code=%08x owner=%u level=%u rejected=%s distance=%.1f\n",
                    i, hero->data.UnitBalance ? hero->data.UnitBalance->id : 0,
                    hero->s.player, hero->unit_state->hero.level, reason,
                    Vector2_distance(&hero->s.origin2, &victim->s.origin2));
        } else {
            receivers++;
        }
    }

    /* Warcraft's GlobalExperience policy is a fallback: use global eligible
     * heroes only when no receiver is inside HeroExpRange. */
    bool const global = !receivers &&
        G_KillXPMiscNum("GlobalExperience",
            1.0f /* BZ_HARDCODED_DATA_FALLBACK: stock WC3 default. */) != 0.0f;
    if (global) {
        FOR_LOOP(i, globals.num_edicts) {
            edict_t const *hero = &globals.edicts[i];
            cstring_t const reason = G_HeroKillXPRejectReason(hero, victim, killer, -1.0f);
            if (reason) {
                if (debug && G_KillXPDebugHeroCandidate(hero))
                    fprintf(stderr, "WC3 kill XP: global candidate hero=%u code=%08x owner=%u level=%u rejected=%s distance=%.1f\n",
                        i, hero->data.UnitBalance ? hero->data.UnitBalance->id : 0,
                        hero->s.player, hero->unit_state->hero.level, reason,
                        Vector2_distance(&hero->s.origin2, &victim->s.origin2));
            } else {
                receivers++;
            }
        }
    }
    if (debug) fprintf(stderr, "WC3 kill XP: receivers victim=%u count=%u mode=%s base=%u\n",
        (unsigned)(victim - globals.edicts), receivers,
        global ? "global-fallback" : "range", baseXP);
    if (!receivers || !baseXP) {
        if (debug) fprintf(stderr, "WC3 kill XP: no-award victim=%u reason=%s\n",
            (unsigned)(victim - globals.edicts), !receivers ? "no-eligible-heroes" : "zero-base-xp");
        return;
    }

    uint32_t const maxLevel = G_MaxHeroLevel();
    FOR_LOOP(i, globals.num_edicts) {
        edict_t *h = &globals.edicts[i];
        if (!G_HeroReceivesKillXP(h, victim, killer, global ? -1.0f : range) ||
            h->unit_state->hero.level >= maxLevel) {
            continue;
        }

        double factor = 1.0;
        double creepFactor = 1.0;
        double handicap = 1.0, tierBonus = 0.0;
        /* HeroFactorXP is the neutral-creep reduction table indexed by the
         * receiving Hero's level. Enemy player-controlled units and Heroes do
         * not use this reduction, so level-5+ Heroes can keep progressing. */
        if (victim->s.player == PLAYER_NEUTRAL_AGGRESSIVE) {
            uint32_t const index = h->unit_state->hero.level ? h->unit_state->hero.level - 1 : 0;
            uint32_t const fallbackIndex = MIN(index,
                (uint32_t)(sizeof(WC3_XP_CREEP_FACTOR_DEFAULT) /
                           sizeof(WC3_XP_CREEP_FACTOR_DEFAULT[0]) - 1));
            creepFactor = (double)G_MiscListNum("HeroFactorXP", index,
                WC3_XP_CREEP_FACTOR_DEFAULT[fallbackIndex]) / 100.0;
            factor *= creepFactor;
        }
        gameClient_t *owner = G_GetPlayerClientByNumber(h->s.player);
        if (owner && owner->ps.number == h->s.player) {
            /* Resolve by player number rather than raw client slot: slot 0 holds local_player when local_player != 0. */
            handicap = (double)MAX(0.0f, owner->jass.handicap_xp);
            factor *= handicap;
            /* Retail multiplies every kill's experience, a creep's or a player's, by 1 + the bonus its owner's
             * hall tier gives a player with few heroes (ItemFunc.txt XPFactor); nothing read it, so a lone hero
             * gained no more beside a Castle than beside a Town Hall. */
            tierBonus = (double)G_HeroTierXPBonus(owner, h->class_id);
            factor *= 1.0 + tierBonus;
        }

        double awardValue = ((double)baseXP / (double)receivers) * factor + 0.5;
        if (!isfinite(awardValue) || awardValue > (double)UINT32_MAX) {
            fprintf(stderr, "WC3 kill XP: computed award for player %u exceeds the XP limit; clamping\n",
                    h->s.player);
            awardValue = (double)UINT32_MAX;
        }
        if (awardValue < 0.0) awardValue = 0.0;
        uint32_t const award = (uint32_t)awardValue;
        if (debug) fprintf(stderr,
            "WC3 kill XP: award hero=%u code=%08x owner=%u level=%u xp-before=%u victim=%u receivers=%u base=%u creep-factor=%.3f handicap-multiplier=%.3f tier-bonus=%.3f total-factor=%.3f award=%u\n",
            i, h->data.UnitBalance->id, h->s.player, h->unit_state->hero.level, h->unit_state->hero.xp,
            (unsigned)(victim - globals.edicts), receivers, baseXP,
            creepFactor, handicap, tierBonus, factor,
            award);
        if (award > 0) {
            uint32_t const xp = (uint32_t)MIN((uint64_t)h->unit_state->hero.xp + award, (uint64_t)UINT32_MAX);
            uint32_t levelXP;
            uint32_t const reached = G_HeroWalkXP(maxLevel, xp, &levelXP);
            G_HeroSetXP(h, reached == maxLevel ? levelXP : xp);
        }
        if (debug) fprintf(stderr, "WC3 kill XP: result hero=%u xp-after=%u level-after=%u\n",
            i, h->unit_state->hero.xp, h->unit_state->hero.level);
    }
}

/* Scripted hero revival (ReviveHero native): bring a dead hero back to life at
 * (x,y) with HP/mana set from the MiscGame revive factors (defaults: full life,
 * no mana).  Dead heroes persist (unit_decay_think) so the edict is still valid. */
bool G_ReviveHero(edict_t *ent, float x, float y) { return G_ReviveHeroAs(ent, x, y, HERO_RETURN_REVIVE); }

/* The same return with the life and mana of its kind: MiscGame.txt has HeroRevive* for an Altar and a script, and
 * HeroAwaken* for a Tavern (half life and no mana in 1.29.2). Only the Revive keys were read, so there was no
 * way to bring a hero back the Tavern's way. */
bool G_ReviveHeroAs(edict_t *ent, float x, float y, heroReturn_t kind) {
    static cstring_t const keys[HERO_RETURN_COUNT][3] = {
        [HERO_RETURN_REVIVE] = { "HeroReviveLifeFactor", "HeroReviveManaFactor", "HeroReviveManaStart" },
        [HERO_RETURN_AWAKEN] = { "HeroAwakenLifeFactor", "HeroAwakenManaFactor", "HeroAwakenManaStart" },
    };
    float mana;

    if (!ent || !ent->inuse || !G_UnitIsHero(ent) || !M_IsDead(ent) ||
        (ent->aiflags & (AI_SOUL_TRAPPED | AI_ILLUSION))) return false;
    if (G_HeroIsReviving(ent)) G_CancelHeroRevive(G_GetRevival(ent)->producer, ent);
    S_TinkerBeforeRevive(ent);
    float const lifeFactor = G_MiscNum(keys[kind][0], kind == HERO_RETURN_AWAKEN ? 0.5f : 1.0f);
    float const manaFactor = G_MiscNum(keys[kind][1], 0.0f);
    float const manaStart = G_MiscNum(keys[kind][2], kind == HERO_RETURN_REVIVE ? 1.0f : 0.0f);
    ent->svflags &= ~SVF_DEADMONSTER;
    ent->s.flags &= ~EF_NOT_SELECTABLE;
    ent->aiflags &= ~AI_HOLD_FRAME;
    ent->combatentity = NULL;
    revival_t *revival = G_AddRevival(ent);
    *revival = (revival_t){ .component = revival->component };
    ent->s.renderfx &= ~(RF_HIDDEN | RF_NO_SHADOW);
    G_SetHealth(ent, MIN(ent->health.max_value, MAX(1.0f, ent->health.max_value * lifeFactor)));
    mana = ent->mana.max_value * manaFactor;
    if (ent->data.UnitBalance) mana += ent->data.UnitBalance->initialMana * manaStart;
    ent->mana.value = MAX(0.0f, MIN(ent->mana.max_value, mana));
    ent->s.origin2.x = x;
    ent->s.origin2.y = y;
    ent->s.origin.x = x;
    ent->s.origin.y = y;
    ent->s.origin.z = CM_GetHeightAtPoint(x, y);
    if (ent->s.flags & EF_FOW_BLOCKER) G_FowMarkBlockersDirty();
    G_ActivateUnitFood(ent);
    unit_stand(ent); /* back to a living idle state */
    gi.LinkEntity(ent);
    G_InvalidateUnitShortcutsForUnit(ent);
    return true;
}

void SP_monster_unit(edict_t *self) {
    self->movetype = unit_movedistance(self) > 0 ? MOVETYPE_STEP : MOVETYPE_NONE;
    self->die = unit_die;
    self->stand = unit_stand;
    self->birth = unit_birth;
    
    unit_setmove(self, &unit_move_stand);
    S_GoldMineInitUnit(self);
    monster_start(self);
}
