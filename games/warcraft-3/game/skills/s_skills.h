#ifndef s_skills_h
#define s_skills_h

#include "../g_local.h"
#include "s_shadowmeld.h"

bool S_AttackOrderUsesPoint(edict_t const *attacker, edict_t const *target);
bool S_AttackTooClose(edict_t const *ent, edict_t const *target); /* s_attack.c: inside the minimum range */
bool S_AttackHeldShort(edict_t const *ent, edict_t const *target); /* s_attack.c: held where it is, out of reach */
void S_AttackNetEnds(edict_t *unit);
bool S_FleeStep(edict_t *unit, edict_t const *attacker, vec2_t *point); /* s_attack_flee.c; `point` is where it goes */
void S_SpellHitAnswer(edict_t *target, edict_t *caster);
/* s_attack_misfit.c: a target no weapon of the unit hits, or one inside its minimum range */
cstring_t S_AttackMisfitKey(edict_t const *ent, edict_t const *target);
bool S_AttackClickActive(void);
bool S_AttackClickError(edict_t *clent, edict_t *target, bool button);
bool S_AttackClickUnits(edict_t *clent, edict_t *target);
bool S_OrderAttackOrFollow(edict_t *ent, edict_t *target, bool smart);
bool S_AttackFollowStrikes(edict_t *ent, edict_t *target);
bool S_OrderIdAttacks(uint32_t order);
bool S_OrderAttacks(cstring_t order);
bool S_AttackCanReachFrom(edict_t const *ent, vec2_t const *at);
void S_ScriptDamageTarget(edict_t *target, scriptDamage_t const *dmg, uint32_t weapon);
void T_DamageTick(edict_t *target, edict_t *source, float damage, bool answered); /* S_SpellTickDamage's, past the spell's own factors */

#define AURA_UPDATE_MS 2000 // milliseconds; retail aura refresh interval; used to throttle recipient recalculation

edict_t *S_SpellBeginAreaPresentation(edict_t *owner, uint32_t code, uint32_t level, vec2_t const *point);
void S_SpellEndAreaPresentation(edict_t *owner);
void impale_wave_think(edict_t *wave);
void S_ChannelThink(edict_t *thinker);
void M_GetEntityMatrix(entityState_t const *entity, mat4_t *matrix); /* s_attack.c */
float G_UnitProjectileScale(edict_t const *owner); /* g_phys.c: UnitUI scaleBull ('uscb') live scale */
void G_CustomizeProjectileSnapshot(edict_t const *ent, entityState_t *state); /* g_phys.c: smooth launch/arrival trail */
void G_ClearProjectilePresentation(edict_t const *ent); /* g_phys.c: release transient trail slot on free */
void G_ResetProjectilePresentations(void); /* g_phys.c: clear transient trails on map/save/test reset */
void FillUnitData(entityState_t *ent, uint32_t unit_id, cstring_t anim); /* s_build.c: a build cursor's preview */
bool S_UnitHasAuthoredBuilds(edict_t const *unit); /* s_build.c: non-empty 4-char Builds (ubui) entry */
#define BZ_NAGA_BUILD MAKEFOURCC('A', 'G', 'b', 'u') // ability id; Naga Build rawcode
#define BZ_NEUTRAL_BUILD MAKEFOURCC('A', 'N', 'b', 'u') // ability id; Neutral Build / shared removed-build sentinel
static inline bool S_IsBuildAbilityCode(uint32_t code) {
    return code == MAKEFOURCC('A', 'H', 'b', 'u') || code == MAKEFOURCC('A', 'O', 'b', 'u') ||
           code == MAKEFOURCC('A', 'U', 'b', 'u') || code == MAKEFOURCC('A', 'E', 'b', 'u') ||
           code == BZ_NAGA_BUILD || code == BZ_NEUTRAL_BUILD;
}
#define BZ_AATK MAKEFOURCC('A','a','t','k') // ability id; Attack, held through weapsOn, removable by script (s_attack.c)
#include "s_move_ability.h"
#define ID_LIGHTNING_SHIELD MAKEFOURCC('B','l','s','h') // buff id; on the shield's carrier (s_orc_abilities.c)
#define ID_BLADESTORM MAKEFOURCC('B','O','w','w') // buff id; on the spinning Blademaster (s_requested_abilities.c)
/* Cluster Rockets' channelled waves, which Healing Spray (its derived class) shares: 1.29.2 (build/retail/hspray*.j,
 * crock*.j) lands wave k at EFFECT + FIRST + k * DataB and ends the channel at the last wave + DataB + TAIL. */
#define CLUSTER_WAVE_FIRST_MS 790 // milliseconds; EFFECT to the first wave, 1.29.2 for intervals 0.25-2 s, targets 189-700 away
#define CLUSTER_WAVE_TAIL_MS 480 // milliseconds; the channel's end after the last wave plus one DataB, 1.29.2 (same probes)
void attack_ranged(edict_t *ent);          /* s_attack.c */
void S_RevealShot(edict_t const *attacker, edict_t const *target);
void attack_ground_cooldown(edict_t *ent); /* s_attack.c */
void S_CustomizeAttackAim(uint32_t player, edict_t const *ent, entityState_t *state); /* s_attack.c: state->look_at */
void harvest_walk(edict_t *ent);           /* s_harvest_lumber.c */
void harvest_walkback(edict_t *ent);       /* s_harvest_lumber.c */
void harvestgold_minegold(edict_t *ent);   /* s_goldmine.c */
void harvestgold_walkback(edict_t *ent);   /* s_goldmine.c */
extern umove_t death_and_decay_area_effect_move; /* s_area_spell.c */
void AbilitySummonMisha_Execute(edict_t *caster, spellTarget_t st, abilityitem_t const *spell);  /* s_campaign_abilities.c */
void AbilityHowlOfTerror_Execute(edict_t *caster, spellTarget_t st, abilityitem_t const *spell); /* s_requested_abilities.c */

/* NAME##_Execute is extern so a test can run the effect without the cast machinery (see the prototypes below). */
#define BZ_SIMPLE_SPELL_PROC(NAME) \
    void NAME##_Execute(edict_t *caster, spellTarget_t st, abilityitem_t const *spell); \
    BZ_ABILITY_PROC(C##NAME) { \
        if (msg == A_EXECUTE) { \
            spellTarget_t target = call && call->target ? *call->target : MAKE(spellTarget_t, .type = SPELL_TARGET_NONE); \
            NAME##_Execute(ent, target, call ? call->item : NULL); \
            return true; \
        } \
        return CAbilitySimpleSpell(ent, msg, call); \
    } \
    void NAME##_Execute(edict_t *caster, spellTarget_t st, abilityitem_t const *spell)
#define BZ_VALIDATED_SPELL_PROC(NAME, VALIDATE, EXECUTE) \
    BZ_ABILITY_PROC(C##NAME) { \
        spellTarget_t target = (msg == A_VALIDATE || msg == A_EXECUTE) && call && call->target ? \
            *call->target : MAKE(spellTarget_t, .type = SPELL_TARGET_NONE); \
        switch (msg) { \
        case A_VALIDATE: return VALIDATE(ent, target, call ? call->item : NULL); \
        case A_EXECUTE: EXECUTE(ent, target, call ? call->item : NULL); return true; \
        default: return CAbilitySimpleSpell(ent, msg, call); \
        } \
    }
/* A ward spell (Sentry Ward, Healing Ward, Stasis Trap, Serpent Ward): BZ_SIMPLE_SPELL_PROC whose target point must
 * be walkable terrain (S_WardSpellValidate, #1813). */
#define BZ_WARD_SPELL_PROC(NAME) \
    void NAME##_Execute(edict_t *caster, spellTarget_t st, abilityitem_t const *spell); \
    BZ_VALIDATED_SPELL_PROC(NAME, S_WardSpellValidate, NAME##_Execute) \
    void NAME##_Execute(edict_t *caster, spellTarget_t st, abilityitem_t const *spell)
#define BZ_COMMAND_PROC(NAME) \
    static void NAME##_Command(edict_t *clent); \
    BZ_ABILITY_PROC(C##NAME) { \
        if (msg != A_COMMAND) return false; \
        NAME##_Command(call && call->entity ? call->entity : ent); \
        return true; \
    } \
    void NAME##_Command(edict_t *clent)
#define BZ_ITEM_PROC(NAME) \
    static bool NAME##_ItemUse(edict_t *clent); \
    BZ_ABILITY_PROC(C##NAME) { \
        (void)call; \
        return msg == A_ITEM_USE && NAME##_ItemUse(ent); \
    } \
    bool NAME##_ItemUse(edict_t *clent)

/* Concrete AbilityData implementations. */

extern cstring_t const raven_orders[];
extern cstring_t const barkskin_orders[];
extern cstring_t const stone_form_orders[];
extern cstring_t const corporeal_form_orders[];
extern cstring_t const ethereal_form_orders[];
extern cstring_t const crypt_fiend_burrow_orders[];
extern cstring_t const submerge_orders[];
extern cstring_t const ancient_root_orders[];
BZ_ABILITY_PROC(CAbilityHarvest);
BZ_ABILITY_PROC(CAbilityHarvestBase);
BZ_ABILITY_PROC(CAbilityPower);
BZ_ABILITY_PROC(CAbilityMove);
BZ_ABILITY_PROC(CAbilityRavenForm);
void S_BeginRise(edict_t *unit, float height, uint32_t delay_ms, float seconds); /* from the ground, under any order */
float S_UnitFlyHeight(edict_t const *unit); /* what a script reads: the height a rise ends at */
BZ_ABILITY_PROC(CAbilityAttack);
BZ_ABILITY_PROC(CAbilityAttackGround);
BZ_ABILITY_PROC(CAbilityBuild);
BZ_ABILITY_PROC(CAbilityTrain);
bool G_StructureHasTrainingQueue(edict_t const *producer);
void TrainSetBuildMove(edict_t *producer);
void G_RefreshTrainingQueue(edict_t *producer);
void ProductionStarted(edict_t *producer);
void unit_add_build_queue(edict_t *self, edict_t *item);
BZ_ABILITY_PROC(CAbilityGoldMine);
BZ_ABILITY_PROC(CAbilityEntangledGoldMine);
BZ_ABILITY_PROC(CAbilityCancel);
BZ_ABILITY_PROC(CAbilityRepair);
BZ_ABILITY_PROC(CAbilityStop);
BZ_ABILITY_PROC(CAbilityHoldPosition);
BZ_ABILITY_PROC(CAbilityPatrol);
BZ_ABILITY_PROC(CAbilityRally);
BZ_ABILITY_PROC(CAbilityMilitiaConvert);
BZ_ABILITY_PROC(CAbilityMilitia);
BZ_ABILITY_PROC(CAbilitySelectSkill);
void S_SelectHeroSkill(edict_t *clent, uint32_t code);
BZ_ABILITY_PROC(CAbilityAuraDevotion);
BZ_ABILITY_PROC(CAbilityHolyBolt);
BZ_ABILITY_PROC(CAbilitySimpleSpell);
BZ_ABILITY_PROC(CAbilityModalSpell);
BZ_ABILITY_PROC(S_AbilityMessage);
bool S_UnitAbilityMessage(edict_t *ent, abilityMsg_t msg, abilityCall_t const *call);
void S_BuildOrderRefund(edict_t *builder); /* skills/s_build.c: a pending build order's cost back (#1704) */
void S_BuildFootprint(edict_t const *building, entityState_t *state);
intptr_t S_UnitStatusAbilityEvent(edict_t *ent, abilityMsg_t msg, abilityCall_t const *payload);
BZ_ABILITY_PROC(CAbilityNoop);
BZ_ABILITY_PROC(CAbilityPassive);
BZ_ABILITY_PROC(CAbilityPermanentInvisibility);
BZ_ABILITY_PROC(CAbilityWindWalk);
BZ_ABILITY_PROC(CAbilityShadowMeld);
BZ_ABILITY_PROC(CAbilityShadowMeldAkama);
BZ_ABILITY_PROC(CAbilityThunderBolt);
BZ_ABILITY_PROC(CAbilityFireBolt);
BZ_ABILITY_PROC(CAbilityWaterElemental);
BZ_ABILITY_PROC(CAbilitySpiritWolf);
BZ_ABILITY_PROC(CAbilityForceOfNature);
BZ_ABILITY_PROC(CAbilitySpawnSpiders);
BZ_ABILITY_PROC(CAbilitySummonGrizzly);
BZ_ABILITY_PROC(CAbilitySummonQuillbeast);
BZ_ABILITY_PROC(CAbilitySummonWarEagle);
BZ_ABILITY_PROC(CAbilityPocketFactory);
BZ_ABILITY_PROC(CAbilitySelfDestruct);
BZ_ABILITY_PROC(CAbilityDetonate);
BZ_ABILITY_PROC(CAbilityDeathDamageAoe);
BZ_ABILITY_PROC(CAbilityMindRot);
BZ_ABILITY_PROC(CAbilityLiquidFire);
BZ_ABILITY_PROC(CAbilityCorrosiveBreath);
BZ_ABILITY_PROC(CAbilityLightningAttack);
BZ_ABILITY_PROC(CAbilitySlowAura);
BZ_ABILITY_PROC(CAbilityCommandAura);
BZ_ABILITY_PROC(CAbilityWarDrums);
BZ_ABILITY_PROC(CAbilityBash);
BZ_ABILITY_PROC(CAbilityFeedback);
BZ_ABILITY_PROC(CAbilityCleavingAttack);
BZ_ABILITY_PROC(CAbilityPulverize);
BZ_ABILITY_PROC(CAbilitySpiked);
BZ_ABILITY_PROC(CAbilityHardenedSkin);
BZ_ABILITY_PROC(CAbilityAuraRegenMana);
BZ_ABILITY_PROC(CAbilityDiseaseCloud);
BZ_ABILITY_PROC(CAbilityResistantSkin);
BZ_ABILITY_PROC(CAbilityCreepAura);
BZ_ABILITY_PROC(CAbilityReincarnation);
BZ_ABILITY_PROC(CAbilityItemReincarnation);
BZ_ABILITY_PROC(CAbilityTrueSight);
BZ_ABILITY_PROC(CAbilityAbsorb);
BZ_ABILITY_PROC(CAbilityChaos);
BZ_ABILITY_PROC(CAbilitySpiderAttack);
BZ_ABILITY_PROC(CAbilityWander);
BZ_ABILITY_PROC(CAbilityMagicImmunity);
BZ_ABILITY_PROC(CAbilityClusterRockets);
BZ_ABILITY_PROC(CAbilityRoboGoblin);
uint32_t S_TinkerEngineeringRank(edict_t const *unit);
uint32_t S_TinkerVariant(edict_t const *unit, uint32_t code);
float S_TinkerEngineeringMoveBonus(edict_t const *unit);
float S_TinkerEngineeringDamageBonus(edict_t const *unit);
bool S_EngineeringIsContainerOrUpgrade(uint32_t code);
uint32_t S_EngineeringResolve(edict_t const *unit, uint32_t code);
bool S_EngineeringHasAuthoredPairs(edict_t const *unit);
bool S_EngineeringOwnsContained(edict_t const *unit, uint32_t code);
uint32_t S_EngineeringCandidateBase(edict_t const *unit, uint32_t effective_code);
uint32_t S_EngineeringOwnedBase(edict_t const *unit, uint32_t effective_code);
uint32_t S_EngineeringAbilityLevel(edict_t const *unit, uint32_t abilcode, bool *handled);
uint32_t S_EngineeringCollectUnitAbilities(edict_t const *unit, uint32_t *codes, uint32_t capacity);
float S_EngineeringMoveBonus(edict_t const *unit);
float S_EngineeringDamageBonus(edict_t const *unit);
void S_EngineeringOnChanged(edict_t *unit);
float S_TinkerRoboArmor(edict_t const *unit);
int32_t S_TinkerRoboStrBonus(edict_t const *unit);
void S_TinkerOnDeath(edict_t *unit);
void S_TinkerBeforeRevive(edict_t *unit);
bool S_TinkerCanOrder(edict_t const *unit, uint32_t code, cstring_t order);
void S_AttributeBonusStats(edict_t const *unit, int32_t *agi, int32_t *intel, int32_t *str);
float S_TinkerDemolishMultiplier(edict_t const *attacker, edict_t const *target);
void S_TinkerOnEngineeringLearned(edict_t *unit, uint32_t previous_rank);
void tinker_rockets_think(edict_t *pulse);
void volcano_rock_launch(edict_t *rock); /* a Volcano rock waiting to leave (s_volcano.c) */
void volcano_rock_land_wait(edict_t *rock); /* a Volcano rock in flight, landing on its own clock */
/* A bouncing bolt's visits (s_chain_lightning.c) and the bolts that land late (#3185). */
bool S_BounceVisited(edict_t *thinker, edict_t const *target);
bool S_BounceMarkVisited(edict_t *thinker, edict_t *target);
void S_BounceFinish(edict_t *thinker);
void healing_wave_think(edict_t *thinker); /* s_healing_wave.c: the next heal of a Healing Wave */
void mana_burn_think(edict_t *thinker);    /* s_ability_stubs.c: a Mana Burn's bolt landing */
BZ_ABILITY_PROC(CAbilityEngineeringUpgrade);
BZ_ABILITY_PROC(CAbilityDemolish);
BZ_ABILITY_PROC(CAbilityFactory);
BZ_ABILITY_PROC(CAbilityTornadoDamage);
BZ_ABILITY_PROC(CAbilityRevenge);
BZ_ABILITY_PROC(CAbilityGhost);
BZ_ABILITY_PROC(CAbilityGhostVisible);
BZ_ABILITY_PROC(CAbilityEthereal);
BZ_ABILITY_PROC(CAbilityScout);
BZ_ABILITY_PROC(CAbilityBallsOfFire);
BZ_ABILITY_PROC(CAbilitySalvage);
BZ_ABILITY_PROC(CAbilityTreeOfLife);
BZ_ABILITY_PROC(CAbilityWarp);
BZ_ABILITY_PROC(CAbilityGrabTree);
bool S_WarClubActive(edict_t const *unit);
void S_WarClubEquip(edict_t *unit, uint32_t ability);
void S_WarClubConsumeAttack(edict_t *unit);
void S_WarClubClear(edict_t *unit);

BZ_ABILITY_PROC(CAbilityDetector);
BZ_ABILITY_PROC(CAbilityMagicSentry);
BZ_ABILITY_PROC(CAbilityNeutralSpell);
BZ_ABILITY_PROC(CAbilityDrunkenBrawler);
BZ_ABILITY_PROC(CAbilitySellItem);
BZ_ABILITY_PROC(CAbilitySellUnit);
BZ_ABILITY_PROC(CAbilityUnstableConcoction);
BZ_ABILITY_PROC(CAbilityMirrorImage);
BZ_ABILITY_PROC(CAbilityItemIllusion);
BZ_ABILITY_PROC(CAbilityBlizzard);
BZ_ABILITY_PROC(CAbilityStarfall);
BZ_ABILITY_PROC(CAbilityCarrionSwarm);
BZ_ABILITY_PROC(CAbilityShockwave);
BZ_ABILITY_PROC(CAbilityRainOfFire);
BZ_ABILITY_PROC(CAbilityDeathAndDecay);
BZ_ABILITY_PROC(CAbilityThunderClap);
BZ_ABILITY_PROC(CAbilityFrostNova);
BZ_ABILITY_PROC(CAbilityTranquility);
BZ_ABILITY_PROC(CAbilityChannel);
BZ_ABILITY_PROC(CAbilityImmolation);
BZ_ABILITY_PROC(CAbilityColdArrows);
BZ_ABILITY_PROC(CAbilityCharm);
BZ_ABILITY_PROC(CAbilityEatTree);
BZ_ABILITY_PROC(CAbilityManaBattery);
/* Non-caching, custom-alias-aware Moon Well update dispatch guard. */
bool S_MoonWellMayUpdate(edict_t const *ent);
BZ_ABILITY_PROC(CAbilityBlightedGoldMine);
BZ_ABILITY_PROC(CAbilityBlightGrowth);
BZ_ABILITY_PROC(CAbilityAcolyteHarvest);
BZ_ABILITY_PROC(CAbilityReturn);
BZ_ABILITY_PROC(CAbilityWispHarvest);
BZ_ABILITY_PROC(CAbilityHarvestLumber);
BZ_ABILITY_PROC(CAbilityRepairGeneric);
bool S_RepairTakesOrder(edict_t *ent, cstring_t order); /* "repair", or its own ability's order */
bool S_RepairGoesOn(edict_t const *ent, uint32_t order, edict_t const *building); /* the order it is at already */
BZ_ABILITY_PROC(CAbilityRoot);
void S_AncientBeginMorph(edict_t *, bool rooted);
bool S_AncientTurnsRooted(edict_t const *);
BZ_ABILITY_PROC(CAbilityBlink);
BZ_ABILITY_PROC(CAbilityFanOfKnives);
BZ_ABILITY_PROC(CAbilityShadowStrike);
BZ_ABILITY_PROC(CAbilityEntangle);
BZ_ABILITY_PROC(CAbilityCargoHold);
BZ_ABILITY_PROC(CAbilityBattlestations);
BZ_ABILITY_PROC(CAbilityStandDown);
BZ_ABILITY_PROC(CAbilityCargoLoad);
BZ_ABILITY_PROC(CAbilityCargoDrop);
BZ_ABILITY_PROC(CAbilityCargoDropInstant);
BZ_ABILITY_PROC(CAbilityCorpseLoad); /* skills/s_corpse_orders.c: the Meat Wagon's two casts (#3215) */
BZ_ABILITY_PROC(CAbilityCorpseDrop);
bool S_CorpseLoadNearest(edict_t *wagon);
bool S_CorpseLoadUnplaced(edict_t *wagon, uint32_t code);
bool S_CargoIsEntangledHarvester(edict_t const *unit, edict_t *mine);
bool S_CargoOrderUnloadAll(edict_t *transport, vec2_t const *point);
BZ_ABILITY_PROC(CAbilityInventory);
BZ_ABILITY_PROC(CAbilityPurchaseItem);
BZ_ABILITY_PROC(CAbilityCoupleInstant);
BZ_ABILITY_PROC(CAbilityCoupleArcher);
BZ_ABILITY_PROC(CAbilityCoupleHippogryph);
BZ_ABILITY_PROC(CAbilityDecouple);
BZ_ABILITY_PROC(CAbilityItemHeal);
BZ_ABILITY_PROC(CAbilityItemRestore);
BZ_ABILITY_PROC(CAbilityItemRetraining);
BZ_ABILITY_PROC(CAbilityItemManaRestore);
BZ_ABILITY_PROC(CAbilityItemRegeneration);
BZ_ABILITY_PROC(CAbilityItemBlight);
BZ_ABILITY_PROC(CAbilityItemInvis);
BZ_ABILITY_PROC(CAbilityItemInvul);
BZ_ABILITY_PROC(CAbilityItemVampirism);
BZ_ABILITY_PROC(CAbilityInvulnerable);
BZ_ABILITY_PROC(CAbilityItemImmolation);
BZ_ABILITY_PROC(CAbilityItemChainDispel);
BZ_ABILITY_PROC(CAbilityMechanicalCritter);
BZ_ABILITY_PROC(CAbilityItemSanctuary);
BZ_ABILITY_PROC(CAbilityItemPreservation);
BZ_ABILITY_PROC(CAbilityItemDetectByBuff);
BZ_ABILITY_PROC(CAbilityItemDetectAoe);
BZ_ABILITY_PROC(CAbilityAttackBonus);
BZ_ABILITY_PROC(CAbilityLifeRegenBonus);
BZ_ABILITY_PROC(CAbilityAttackSpeedBonus);
BZ_ABILITY_PROC(CAbilityMoveSpeedBonus);
BZ_ABILITY_PROC(CAbilitySightBonus);
BZ_ABILITY_PROC(CAbilityVampireBonus);
BZ_ABILITY_PROC(CAbilityRating);
BZ_ABILITY_PROC(CAbilityHeroCleave);
BZ_ABILITY_PROC(CAbilityHeroGuard);
BZ_ABILITY_PROC(CAbilityBatteringRam);
BZ_ABILITY_PROC(CAbilityGrimConviction);
BZ_ABILITY_PROC(CAbilityWitheringFire);
BZ_ABILITY_PROC(CAbilitySoulLantern);
BZ_ABILITY_PROC(CAbilityHeadsplitter);
BZ_ABILITY_PROC(CAbilityItemRegenMana);
BZ_ABILITY_PROC(CAbilityAttackMod);
BZ_ABILITY_PROC(CAbilityAttributeBonus);
BZ_ABILITY_PROC(CAbilityStrengthMod);
BZ_ABILITY_PROC(CAbilityDefenseBonus);
BZ_ABILITY_PROC(CAbilityMaxLifeBonus);
BZ_ABILITY_PROC(CAbilityMaxManaBonus);
BZ_ABILITY_PROC(CAbilityFigurineSkeleton);
BZ_ABILITY_PROC(CAbilityMaxLifeMod);
BZ_ABILITY_PROC(CAbilityExperienceMod);
BZ_ABILITY_PROC(CAbilityTalentPoint);
BZ_ABILITY_PROC(CAbilityLevelMod);
BZ_ABILITY_PROC(CAbilityItemDefenseAoe);
BZ_ABILITY_PROC(CAbilityItemHealAoe);
BZ_ABILITY_PROC(CAbilityItemManaAoe);
BZ_ABILITY_PROC(CAbilityItemDispelAoe);
BZ_ABILITY_PROC(CAbilityItemRestoreAoe);
BZ_ABILITY_PROC(CAbilityItemRevealEntireMap);
BZ_ABILITY_PROC(CAbilityItemGlyphUpgrade);
BZ_ABILITY_PROC(CAbilityItemResurrection);
BZ_ABILITY_PROC(CAbilityItemGold);
BZ_ABILITY_PROC(CAbilityItemLumber);
BZ_ABILITY_PROC(CAbilityItemSpeed);
BZ_ABILITY_PROC(CAbilityItemSpeedAoe);
abilityitem_t S_ItemPowerup(edict_t const *unit, edict_t const *item);
abilityitem_t S_ItemTypePowerup(edict_t const *unit, uint32_t class_id, ItemData_t const *data);
bool S_ItemSpeedActive(edict_t const *unit);
float S_ItemSpeedBonus(edict_t const *unit);
float S_WindWalkMoveBonus(edict_t *unit);
float S_WindWalkProgress(edict_t *unit); /* 0 without one, then to 1 over its fade */
BZ_ABILITY_PROC(CAbilityItemChangeTOD);
BZ_ABILITY_PROC(CAbilitySoulTrap);
BZ_ABILITY_PROC(CAbilitySoulTrapped);
BZ_ABILITY_PROC(CAbilityFlameStrikeNeutral);
BZ_ABILITY_PROC(CAbilityDrainNeutral);
BZ_ABILITY_PROC(CAbilityFlameStrike);
BZ_ABILITY_PROC(CAbilityDrain);
BZ_ABILITY_PROC(CAbilityManaBurn);
BZ_ABILITY_PROC(CAbilityStomp);
BZ_ABILITY_PROC(CAbilityWindWalk);
BZ_ABILITY_PROC(CAbilityEntanglingRoots);
BZ_ABILITY_PROC(CAbilityDarkRitual);
BZ_ABILITY_PROC(CAbilityFrostArmor);
spellTargetType_t S_SpellTargetTypeForCode(ability_t const *spell, uint32_t code);
BZ_ABILITY_PROC(CAbilityDivineShield);
BZ_ABILITY_PROC(CAbilityPhaseShift);
BZ_ABILITY_PROC(CAbilityStoneForm);
BZ_ABILITY_PROC(CAbilitySpiritWalkerForm);
BZ_ABILITY_PROC(CAbilityCryptFiendBurrow);
BZ_ABILITY_PROC(CAbilityCriticalStrike);
BZ_ABILITY_PROC(CAbilityEvasion);
BZ_ABILITY_PROC(CAbilityMassTeleport);
BZ_ABILITY_PROC(CAbilityDarkSummoning);
BZ_ABILITY_PROC(CAbilityStampede);
BZ_ABILITY_PROC(CAbilityWhirlwind);
BZ_ABILITY_PROC(CAbilityTornado);
BZ_ABILITY_PROC(CAbilityTornadoSpin);
void tornado_think(edict_t *thinker);
BZ_ABILITY_PROC(CAbilityBanish);
BZ_ABILITY_PROC(CAbilitySummonPhoenix);
BZ_ABILITY_PROC(CAbilityPhoenixMorphing);
BZ_ABILITY_PROC(CAbilityPhoenixFire);
void S_SummonPhoenix(edict_t *caster, uint32_t code);
BZ_ABILITY_PROC(CAbilityCarrionScarabs);
BZ_ABILITY_PROC(CAbilityImpale);
BZ_ABILITY_PROC(CAbilityLocustSwarm);
bool S_LocustAttacking(edict_t const *member);
unitAttack_t const *S_AttackWeapon(edict_t const *attacker, edict_t const *target);
bool S_AttackAreaAllows(edict_t *attacker, edict_t *target, uint32_t mask);
bool S_AttackHasArea(weaponType_t weapon);
uint32_t S_LocustAttackPoint(edict_t *locust, unitAttack_t const *atk);
void S_LocustAttackFire(edict_t *locust, edict_t *target, unitAttack_t const *atk);
void locust_member_think(edict_t *member);
BZ_ABILITY_PROC(CAbilityBlackArrow);
BZ_ABILITY_PROC(CAbilityBlackArrowPassive);
BZ_ABILITY_PROC(CAbilitySilence);
BZ_ABILITY_PROC(CAbilityAnimateDead);
BZ_ABILITY_PROC(CAbilityDeathCoil);
BZ_ABILITY_PROC(CAbilityDeathPact);
BZ_ABILITY_PROC(CAbilityMetamorphosis);
BZ_ABILITY_PROC(CAbilitySleep);
BZ_ABILITY_PROC(CAbilitySleepAlways);
BZ_ABILITY_PROC(CAbilityCreepSleep);
BZ_ABILITY_PROC(CAbilityDreadLordInferno);
BZ_ABILITY_PROC(CAbilityChainLightning);
BZ_ABILITY_PROC(CAbilityForkedLightning);
BZ_ABILITY_PROC(CAbilityEarthquake);
BZ_ABILITY_PROC(CAbilityFarSight);
BZ_ABILITY_PROC(CAbilityResurrection);
BZ_ABILITY_PROC(CAbilitySoulPreservation);
BZ_ABILITY_PROC(CAbilityAncestralSpirit);
BZ_ABILITY_PROC(CAbilityBreathOfFire);
BZ_ABILITY_PROC(CAbilityBreathOfFrost); /* s_breath_of_frost.c: Breath of Fire's cone, then a buff that hurts (#3095) */
void S_BreathOfFrostHit(edict_t *caster, edict_t *victim, uint32_t code, uint32_t level);
BZ_ABILITY_PROC(CAbilityHowlOfTerror);
BZ_ABILITY_PROC(CAbilityFlamingArrows);
BZ_ABILITY_PROC(CAbilityHealingWave);
BZ_ABILITY_PROC(CAbilityHex);
BZ_ABILITY_PROC(CAbilitySpiritOfVengeance);
BZ_ABILITY_PROC(CAbilityVengeance);
BZ_ABILITY_PROC(CAbilityVoodoo);
BZ_ABILITY_PROC(CAbilityAcidBomb);
BZ_ABILITY_PROC(CAbilityManaShield);
BZ_ABILITY_PROC(CAbilityManaFlare);
void S_ManaFlareOnCast(edict_t *caster, uint32_t spell_code, uint32_t spell_level);
BZ_ABILITY_PROC(CAbilityOnFireHuman);
BZ_ABILITY_PROC(CAbilityAttributeModSkill);
BZ_ABILITY_PROC(CAbilitySpawnTentacle);
BZ_ABILITY_PROC(CAbilityDarkConversion);
BZ_ABILITY_PROC(CAbilityShockwaveCampaign);
void S_ShockwaveExecute(edict_t *caster, spellTarget_t st, abilityitem_t const *spell);
BZ_ABILITY_PROC(CAbilityWarStompCampaign);
BZ_ABILITY_PROC(CAbilityFeralSpiritCampaign);
BZ_ABILITY_PROC(CAbilitySpiritBeast);
BZ_ABILITY_PROC(CAbilityReincarnationCampaign);
BZ_ABILITY_PROC(CAbilityFeedbackCampaign);
BZ_ABILITY_PROC(CAbilityAbolishMagic);
BZ_ABILITY_PROC(CAbilitySubmergeMyrmidon);
BZ_ABILITY_PROC(CAbilitySubmergeRoyalGuard);
BZ_ABILITY_PROC(CAbilitySubmergeSnapDragon);
bool S_UnitIsSubmerged(edict_t const *unit);
BZ_ABILITY_PROC(CAbilityEnsnare);
BZ_ABILITY_PROC(CAbilityFrostArmorCampaign);
BZ_ABILITY_PROC(CAbilityParasiteCampaign);
BZ_ABILITY_PROC(CAbilityCycloneCampaign);
BZ_ABILITY_PROC(CAbilityCyclone);
BZ_ABILITY_PROC(CAbilitySummoningRitual);
BZ_ABILITY_PROC(CAbilitySummonQuilbeastCampaign);
BZ_ABILITY_PROC(CAbilitySummonMisha);
BZ_ABILITY_PROC(CAbilityBattleRoar);
BZ_ABILITY_PROC(CAbilityStormBoltCampaign);
void S_StormBoltCampaignLaunch(edict_t *, spellTarget_t, abilityitem_t const *);
BZ_ABILITY_PROC(CAbilityBreathOfFireCampaign);
BZ_ABILITY_PROC(CAbilityDrunkenHazeCampaign);
BZ_ABILITY_PROC(CAbilityStormEarthFire);
BZ_ABILITY_PROC(CAbilityHealingWaveCampaign);
BZ_ABILITY_PROC(CAbilityHexCampaign);
BZ_ABILITY_PROC(CAbilitySerpentWard);
BZ_ABILITY_PROC(CAbilityShockwaveCairne);
BZ_ABILITY_PROC(CAbilityEnduranceAuraCampaign);
BZ_ABILITY_PROC(CAbilityReincarnationCairne);
BZ_ABILITY_PROC(CAbilityVoodooSpirits);
BZ_ABILITY_PROC(CAbilityMagicLeash);
BZ_ABILITY_PROC(CAbilityControlMagic);
BZ_ABILITY_PROC(CAbilityMagicDefense);
BZ_ABILITY_PROC(CAbilitySpellSteal);
BZ_ABILITY_PROC(CAbilitySpellShieldAoe);
BZ_ABILITY_PROC(CAbilityIncinerate);
BZ_ABILITY_PROC(CAbilityCloudOfFog);
BZ_ABILITY_PROC(CAbilityDefend);
BZ_ABILITY_PROC(CAbilityFlare);
BZ_ABILITY_PROC(CAbilityInnerFire);
BZ_ABILITY_PROC(CAbilityDispelMagic);
BZ_ABILITY_PROC(CAbilityHeal);
BZ_ABILITY_PROC(CAbilitySlow);
BZ_ABILITY_PROC(CAbilityInvisibility);
BZ_ABILITY_PROC(CAbilityPolymorph);
BZ_ABILITY_PROC(CAbilityAvatar);
BZ_ABILITY_PROC(CAbilityDoom);
BZ_ABILITY_PROC(CAbilityFingerOfDeath);
BZ_ABILITY_PROC(CAbilityMonsoon);
BZ_ABILITY_PROC(CAbilityWeb);
BZ_ABILITY_PROC(CAbilityDrunkenHaze);
BZ_ABILITY_PROC(CAbilityBloodlust);
BZ_ABILITY_PROC(CAbilityFaerieFire);
BZ_ABILITY_PROC(CAbilityShadowSight);
BZ_ABILITY_PROC(CAbilityRejuvination);
BZ_ABILITY_PROC(CAbilityRoar);
BZ_ABILITY_PROC(CAbilityFrenzy);
BZ_ABILITY_PROC(CAbilityUnholyFrenzy);
BZ_ABILITY_PROC(CAbilityCurse);
BZ_ABILITY_PROC(CAbilityCripple);
BZ_ABILITY_PROC(CAbilitySoulBurn);
BZ_ABILITY_PROC(CAbilityTaunt);
BZ_ABILITY_PROC(CAbilityPurge);
BZ_ABILITY_PROC(CAbilityLightningShield);
BZ_ABILITY_PROC(CAbilityHealingWard);
BZ_ABILITY_PROC(CAbilityStasisTrap);
BZ_ABILITY_PROC(CAbilityPlaceMine);
uint32_t S_TinyStructureUnitId(edict_t const *caster, uint32_t code, uint32_t level);
BZ_ABILITY_PROC(CAbilityTinyStructure);
BZ_ABILITY_PROC(CAbilityLandMine);
BZ_ABILITY_PROC(CAbilityEvilEye);
BZ_ABILITY_PROC(CAbilitySentinel);
void sentinel_owl_think(edict_t *owl);
uint32_t S_SentinelDispelAt(vec2_t const *point, float radius);
BZ_ABILITY_PROC(CAbilityItemWatcherWard);
BZ_ABILITY_PROC(CAbilityMonsterLure);
BZ_ABILITY_PROC(CAbilityItemRebirth);
BZ_ABILITY_PROC(CAbilityItemSpiritLink);
BZ_ABILITY_PROC(CAbilityAuraRegenLife);
BZ_ABILITY_PROC(CAbilityMoonGlaive);
BZ_ABILITY_PROC(CAbilitySlowPoison);
BZ_ABILITY_PROC(CAbilityPoisonAttack);
BZ_ABILITY_PROC(CAbilityBarkskin);
BZ_ABILITY_PROC(CAbilityReplenish);
BZ_ABILITY_PROC(CAbilityReplenishLife);
BZ_ABILITY_PROC(CAbilityReplenishMana);
BZ_ABILITY_PROC(CAbilityCannibalize);
BZ_ABILITY_PROC(CAbilityDevour);
void devour_think(edict_t *thinker);
void S_DevourUnitExit(edict_t *unit);
bool S_DevourHasVictim(edict_t const *caster);
edict_t *S_UnitHolder(edict_t const *unit);
void S_CargoPublishLoaded(edict_t *unit, edict_t *holder);
void S_CargoPublishStop(edict_t *unit);
void S_CargoHolderGone(edict_t *transport);
BZ_ABILITY_PROC(CAbilityRaiseDead);
BZ_ABILITY_PROC(CAbilityExhumeCorpses);
BZ_ABILITY_PROC(CAbilityGraveyard);
BZ_ABILITY_PROC(CAbilityAntiMagicShell);
BZ_ABILITY_PROC(CAbilitySpiritLink);
BZ_ABILITY_PROC(CAbilityAntiMagicShellInstant);
BZ_ABILITY_PROC(CAbilityPossession);
BZ_ABILITY_PROC(CAbilityPossessionTwo);
BZ_ABILITY_PROC(CAbilityRainOfChaos);
BZ_ABILITY_PROC(CAbilityInferno);
BZ_ABILITY_PROC(CAbilityDarkPortal);
BZ_ABILITY_PROC(CAbilityVolcano);
BZ_ABILITY_PROC(CAbilityUnsummon);
bool S_UnsummonInRange(edict_t *worker, edict_t *building, uint32_t code, uint32_t level);
BZ_ABILITY_PROC(CAbilitySacrifice);
BZ_ABILITY_PROC(CAbilityHealingSpray);
BZ_ABILITY_PROC(CAbilityTransmute);

void human_ability_think(edict_t *thinker);
void reincarnation_think(edict_t *thinker);
void acid_bomb_think(edict_t *thinker);
void morph_end(edict_t *thinker);
void divine_shield_think(edict_t *thinker);
void rain_of_chaos_think(edict_t *thinker);
void inferno_think(edict_t *thinker);
void dark_portal_think(edict_t *thinker);
void exhume_think(edict_t *thinker);
void stasis_trap_think(edict_t *thinker);
void land_mine_think(edict_t *thinker);
void death_damage_aoe_think(edict_t *thinker);
void healing_spray_think(edict_t *thinker);
void cannibalize_think(edict_t *thinker);
void possession_two_think(edict_t *thinker);
void lsh_think(edict_t *thinker);
bool S_UnitIsDetected(edict_t const *unit);
bool S_UnitIsDetectedByPlayer(edict_t const *unit, uint32_t player);
void S_DetectorBirth(edict_t *unit);
bool S_DetectorDeadline(edict_t *unit, uint64_t *remaining);
void S_ScanDetector(edict_t *unit);
bool S_DetectorContact(edict_t const *detector, edict_t const *target);
bool S_UnitIsInvisibleToPlayer(edict_t const *unit, uint32_t player);
bool S_UnitIsHiddenFromPlayer(edict_t const *unit, uint32_t player);
bool S_UnitStatusIsTemporaryInvisibility(heroabilitystatus_t const *status);
bool S_UnitHasTemporaryInvisibility(edict_t const *unit, heroabilitystatus_t const *except);
bool S_UnitHasInvisibilityState(edict_t const *unit);
bool S_AuraUnitActive(edict_t const *unit);
void S_AuraProviderOwnershipChanged(edict_t *unit);
/* What an edict is to the aura provider scan (s_aura_scan.c): nothing, a unit owning no aura, or a provider or an
 * effect that may be bound, which every scan visits again. */
typedef enum { AURA_SCAN_NONE, AURA_SCAN_COLD, AURA_SCAN_HOT } auraScanClass_t;
void S_AuraScanTouch(edict_t const *ent, bool spawned);
void S_AuraScanReset(void);
bool S_AuraScanWalk(bool listed, bool skip_cold, auraScanClass_t (*visit)(edict_t *));
bool S_UnitUsesInvisibilityRenderFlag(edict_t const *unit);
bool S_PermanentInvisibilityActive(edict_t const *unit);
bool S_UnitIsBurrowed(edict_t const *unit); /* in the burrowed form of an Abur ability */
float S_PermanentInvisibilityProgress(edict_t const *unit); /* 0 plain to 1 invisible, over the transition */
bool S_GhostActive(edict_t const *unit);
void S_PermanentInvisibilityInitialize(edict_t *unit);
void S_PermanentInvisibilityReveal(edict_t *unit);
void S_InfernoLand(edict_t *caster, uint32_t code, uint32_t level, vec2_t const *point);
bool S_HoldPosition(edict_t *unit);
bool S_HoldPositionQueued(edict_t *unit);
bool S_MilitiaEnsureHallAbility(edict_t *hall);
float S_MilitiaPairSearchRadius(uint32_t ability);
float S_RegenerationHealthAura(edict_t *unit);
float S_RegenerationManaAura(edict_t *unit);
edict_t *S_RegenAuraSource(uint32_t index, bool mana, uint32_t *alias, uint32_t *lvl);
bool S_RegenAuraReaches(edict_t *source, edict_t *unit, abilityLevel_t const *row);
/* s_regen_grid.c: a non-hero source's Aoar/Aarm auras apply as 4 s instances on 1.29.2's 0.5 s check grid (#1579) */
bool S_RegenGridSource(edict_t const *source);
float S_RegenGridAmount(edict_t const *unit, bool mana);
bool S_RegenGridNamedRunning(edict_t const *unit);
bool S_RegenGridHasBuff(edict_t const *unit, uint32_t buff);
void S_UpdateRegenGrid(edict_t *unit);
void S_UpdateRegenerationAuraEffects(edict_t *unit);
void S_UpdateHeroAuraEffects(edict_t *unit);
void S_UpdateUnitPassiveEffects(edict_t *unit);
void S_ClearDeadUnitPassiveEffects(edict_t *unit);
void S_UpdateMagicSentryPresentation(edict_t *unit);
void S_RemoveMagicSentryPresentation(edict_t *unit);
uint32_t S_DevotionAuraBuff(edict_t *unit);
uint32_t S_UnholyAuraBuff(edict_t *unit);
uint32_t S_BrillianceAuraBuff(edict_t *unit);
uint32_t S_EnduranceAuraBuff(edict_t *unit);
uint32_t S_VampiricAuraBuff(edict_t *unit);
uint32_t S_ThornsAuraBuff(edict_t *unit);
uint32_t S_TrueshotAuraBuff(edict_t *unit);
uint32_t S_CommandAuraBuff(edict_t *unit);
uint32_t S_WarDrumsAuraBuff(edict_t *unit);
uint32_t S_SlowAuraBuff(edict_t *unit);
uint32_t S_BlightAuraBuff(edict_t *unit);
bool S_UnitHasAuraBuff(edict_t *unit, uint32_t buff); /* s_aura_buffs.c: a passive aura's buff on unit (#1840) */
int32_t S_CountAuraBuffs(edict_t *unit, bool positive); /* one side: Slow Aura's is the negative one */
uint32_t S_AuraBuffIcons(edict_t *unit, uint32_t *buffs, uint32_t max);
void S_RemoveAuraBuffs(edict_t *unit, bool positive);
bool S_RegenerationAuraUpdateDue(edict_t *unit);
float S_BrillianceManaRegen(edict_t *unit);
float S_DevotionArmorBonus(edict_t *unit);
float S_UnholyHealthRegen(edict_t *unit);
float S_TranquilityRegen(edict_t const *unit); /* life a second from a Tranquility the unit stands in */
float S_UnitAbilityLifeRegen(edict_t *ent); /* life a second from ent's own abilities (A_LIFE_REGEN) */
float S_UnitAbilityArmor(edict_t *ent);
float S_UnholyMoveBonus(edict_t *unit);
float S_EnduranceMoveBonus(edict_t *unit);
float S_EnduranceAttackBonus(edict_t *unit);
float S_VampiricLifeSteal(edict_t *unit);
float S_ItemLifeSteal(edict_t const *attacker, edict_t *target);
float S_TrueshotAttackBonus(edict_t *unit);
float S_SearingArrowDamage(edict_t *attacker, float damage);
bool S_DestroyerOrbCommitAttack(edict_t *attacker, edict_t *target,
                                uint32_t *ability, uint32_t *rank, int *bonus);
cstring_t S_SearingArrowsMissileArt(edict_t *attacker);
bool S_SearingArrowsIssueOrder(edict_t *attacker, edict_t *target, uint32_t ability);
bool S_ColdArrowsIssueOrder(edict_t *attacker, edict_t *target, uint32_t ability);
bool S_AttackArmOneShot(edict_t *attacker, edict_t *target, uint32_t ability);
/* s_arrow_cast.c: the spell events an armed arrow's swing fires (#1380). */
void S_ArrowCastSwing(edict_t *self);
void S_ArrowCastLaunch(edict_t *self);
void S_ArrowCastFrame(edict_t *ent);
float S_ArrowCastRange(edict_t const *self);
bool S_ArrowArmed(edict_t const *self);
/* An arrow's one-shot attack at a target (S_BlackArrowIssueOrder, S_SearingArrowsIssueOrder, ...). */
typedef bool (*arrowFire_t)(edict_t *attacker, edict_t *target, uint32_t ability);
abilityOrderResult_t S_SpellArrowOrder(edict_t *ent, abilityCall_t const *call, arrowFire_t fire);
float S_ThornsDamageReturn(edict_t const *target, edict_t const *attacker, float damage);
float S_ThornsMeleeDamageReturn(edict_t const *target, float damage);
typedef struct { uint32_t alias; uint32_t level; } abilityAliasRef_t;
float S_ColdArrowsBonus(edict_t *attacker, edict_t *target, abilityAliasRef_t *breath);
bool S_FrostBreathHit(edict_t *attacker, edict_t *target, abilityAliasRef_t breath);
abilityAliasRef_t S_ResolveAbilityAlias(edict_t *ent, uint32_t base_code);
bool S_AutocastOrder(edict_t *ent, uint32_t code, bool on); /* false when it is so already */
bool S_AutocastSwitchOrder(uint32_t code, cstring_t order); /* its on or off order, no cast */
bool S_BrewmasterHazeMiss(edict_t const *victim);
void S_BrewmasterBreathOfFire(edict_t *caster, vec2_t const *point, uint32_t code);
bool S_BreathWaveHit(edict_t *target);
void S_BrewmasterBreathHit(edict_t *caster, edict_t *victim, carrionWave_t const *wave);
void S_BrewmasterDrunkenHaze(edict_t *caster, edict_t *target, uint32_t code);
void brewmaster_burn_think(edict_t *burn);
void brewmaster_split_think(edict_t *controller);
uint32_t S_BrewmasterElementals(edict_t *hero, edict_t **out, uint32_t cap); /* his living ones, in list order */
void mirror_image_think(edict_t *self); /* a Mirror Image missile in flight; lands its image or the Blademaster */
bool S_MirrorImageHides(edict_t const *unit); /* a Blademaster from the effect until its own missile lands */
bool S_MirrorImageTakesStop(edict_t *unit); /* the event of a stop it is given; true */
bool S_MirrorImagesGo(edict_t *hero); /* a script removes him: his images die; true when he had any */
void S_BrewmasterOnUnitRemoved(edict_t *hero);
bool S_EvasionRoll(edict_t *target);
float S_CriticalStrikeDamage(edict_t *attacker, float damage);
float S_CriticalStrikeMultiplier(edict_t *attacker, float damage);
float S_SpikedArmorBonus(edict_t const *unit);
float S_SpikedDamageReturn(edict_t const *unit, float damage);
float S_SpikedCarapaceDamageReturn(edict_t const *unit, float damage);
float S_SpikedBarricadesDamageReturn(edict_t const *unit, float damage);
void S_PulverizeAttack(edict_t *attacker, edict_t const *primary);
void S_IncinerateOnHit(edict_t *attacker, edict_t *target);
bool S_IncinerateArrowIssueOrder(edict_t *attacker, edict_t *target, uint32_t ability);
void S_LavaSpawnAttackHit(edict_t *attacker);
void S_LavaSpawnRelease(edict_t *unit);
bool S_LavaSpawnIsSplitting(edict_t const *unit);
void S_LavaSpawnRegister(edict_t *unit, edict_t *caster, uint32_t code, uint32_t rank);
void lava_spawn_split_think(edict_t *marker);
void S_CreepAttackOnHit(edict_t *attacker, edict_t *target);
bool S_BurningOilEnabled(edict_t const *attacker);
cstring_t S_BurningOilMissileArt(edict_t const *attacker);
void S_BurningOilImpact(edict_t *attacker, vec2_t const *impact);
float S_CreepAttackSpeedReduction(edict_t const *unit);
float S_SlowAuraMoveReduction(edict_t const *unit);
float S_SlowAuraAttackReduction(edict_t const *unit);
float S_CommandAuraAttackBonus(edict_t *unit);
float S_WarDrumsAttackBonus(edict_t *unit);
float S_ManaShieldDamage(edict_t *target, float damage);
void S_SummonAbilityUnits(edict_t *caster, uint32_t code, spellTarget_t const *target);
bool S_WardSpellValidate(edict_t *caster, spellTarget_t st, abilityitem_t const *spell);
edict_t *S_SummonAt(edict_t *caster, uint32_t unit_id, vec2_t const *loc, float duration);
edict_t *S_SummonAbilityAt(edict_t *caster, uint32_t code, uint32_t unit_id, vec2_t const *loc, float duration);
edict_t *S_SummonAbilityFacing(edict_t *caster, uint32_t code, uint32_t unit_id, vec2_t const *loc, float duration);
edict_t *S_SummonAbilityAhead(edict_t *caster, uint32_t code, uint32_t unit_id, float duration);
edict_t *S_SummonQuietFacing(edict_t *caster, uint32_t unit_id, vec2_t const *loc);
vec2_t S_SummonPoint(edict_t const *unit, uint32_t code, uint32_t level);
bool S_PlaceSummon(edict_t *summon, vec2_t const *requested);
edict_t *S_SummonQuietAt(edict_t *caster, uint32_t unit_id, vec2_t const *loc, float duration);
edict_t *S_SummonAbilityQuietAt(edict_t *caster, uint32_t code, uint32_t unit_id, vec2_t const *loc, float duration);
uint32_t S_EnforceSummonedUnitTypeLimit(edict_t *caster, uint32_t unit_id, uint32_t max_count);
bool S_UnitHasStatus(edict_t const *unit, uint32_t code);
bool S_UnitPolymorphed(edict_t const *unit);
void S_PolymorphRemove(edict_t *unit);
bool S_BlackArrowIssueOrder(edict_t *attacker, edict_t *target, uint32_t ability);
bool S_BlackArrowPrepareAttack(edict_t *attacker, edict_t *target, uint32_t *ability, uint32_t *rank);
float S_BlackArrowDamageForShot(uint32_t ability, uint32_t level, float damage);
void S_BlackArrowMarkHit(edict_t *attacker, edict_t *target, uint32_t ability, uint32_t level);
void S_BlackArrowOrbOnHit(edict_t *attacker, edict_t *target);
/* A weapon hit as it lands (s_attack.c): its roll before armor and the attack type (raw, atk; a missile's attack type
 * is the one snapshotted at its launch), the share a miss leaves, and the arrow it carries. The hit adds its bonuses
 * to the roll and takes critical strike, Hardened Skin, the attack type and armor itself (#2217, #2538). */
typedef struct {
    float raw, share;
    uint32_t atk, arrow_code, arrow_level;
} attackHit_t;
/* Direct hits take a white roll. Typed weapon hits already include launch bonuses and the selected attack type. */
void S_ResolveAttackHit(edict_t *attacker, edict_t *target, float damage);
void S_ResolveAttackHitWithArrow(edict_t *attacker, edict_t *target, float damage,
                                 uint32_t arrow_code, uint32_t arrow_level);
void S_ResolveAttackHitTyped(edict_t *attacker, edict_t *target, attackHit_t hit);
/* Primary attack damage only; secondary/spell/retaliation damage must not Pillage. */
void S_PillageOnAttackDamage(edict_t *attacker, edict_t *target, float health_removed);
bool S_AttackHitAllowed(edict_t const *attacker, edict_t const *primary, edict_t const *target);
bool S_AttackProfileIsMelee(unitAttack_t const *);
void S_ResolveArtilleryHit(edict_t *attacker, edict_t *target, int raw_damage);
void S_ResolveArtilleryPointHit(edict_t *attacker, edict_t *primary, vec2_t const *impact, int raw_damage,
                                struct artillery_s const *profile);
void S_ResolveMissileSplashHit(edict_t *attacker, edict_t *primary, vec2_t const *impact, int raw_damage,
                               struct artillery_s const *profile);
void S_ResolveSplashProjectile(edict_t *shot, edict_t *primary, vec2_t const *impact, float part);
bool S_OrderAttackGround(edict_t *unit, vec2_t const *point);
/* The unit walks its attack-move toward the point (s_attack.c), not fighting on the way: its group's pace holds. */
bool S_AttackMoveWalking(edict_t const *unit);
uint32_t S_NextMoveUpdate(uint32_t from);
void S_FinishPointTurn(edict_t *unit);
void S_MoveChaseStep(edict_t *unit, float before);
bool S_MoveYieldStand(edict_t *unit);
bool S_MoveToLoadRange(edict_t *unit, float reach);
void S_MoveToPawnRange(edict_t *unit, float reach);
void S_MoveToTreeEdge(edict_t *self, vec2_t const *edge);
void S_MoveWorkerStep(edict_t *self, float before, bool ignore_units);
bool S_MoveWorkerArrival(edict_t *ent, vec2_t const *goal, float before);
bool S_MoveWorkerCrossing(edict_t *self, vec2_t const *goal);
edict_t *S_MoveTouchedOccupant(edict_t *self);
bool S_MovePointArrival(edict_t *ent, float step);
/* A player's group "move" or "attack" to a point: slots round it, formation as the player's preference says (s_move.c). */
bool S_FollowClick(edict_t *clent, edict_t *target, cstring_t order); /* Move or Patrol clicked on a unit */
void S_FlashClickTarget(edict_t *clent, edict_t *target);
bool S_MovePlayerGroupOrder(edict_t *clent, vec2_t const *location, cstring_t order);
bool S_ReincarnationOnDeath(edict_t *unit);
bool S_UnitWillReincarnate(edict_t const *unit); /* reads only; the same pick as S_ReincarnationOnDeath */
void S_SpawnReincarnationReturnEffect(edict_t *unit, uint32_t ability_id, wc3EffectType_t effect_type);
bool S_HumanCanAttack(edict_t const *unit);
float S_HumanMoveFactor(edict_t const *unit);
float S_DefendAttackReduction(edict_t const *unit);
float S_HumanArmorBonus(edict_t const *unit);
float S_DamageTaken(edict_t *unit, uint32_t atk, float damage); /* s_damage_taken.c */
bool S_MagicDefenseOn(edict_t const *unit);
float S_HumanAttackDamage(edict_t *attacker, edict_t *target, float damage);
bool S_DefendDeflectsHit(edict_t *attacker, edict_t *target, uint32_t attack_type, float damage);
float S_FeedbackDamage(edict_t *attacker, edict_t *target, float damage);
float S_HardenedSkinDamage(edict_t *target, float damage);
float S_HardenedSkinHit(edict_t *target, edict_t const *source, float damage);
float S_ArmorDamageFactor(float armor);
bool S_UnitIsResistant(edict_t const *unit);
void S_HumanAttackSplash(edict_t *attacker, edict_t *target, float damage);
void S_HumanBreakInvisibility(edict_t *unit);
void S_HumanStatusExpired(edict_t *unit, uint32_t code, uint32_t level);
void S_HumanStatusApplied(edict_t *unit, heroabilitystatus_t const *status);
bool S_UnitSpellImmune(edict_t const *unit);
bool S_UnitIsFreezingBreathFrozen(edict_t const *unit);
float S_AntiMagicShellAbsorb(edict_t *target, float damage);
float S_SpiritLinkRedirect(edict_t *target, edict_t *attacker, float damage);
bool S_PossessionSpellImmune(edict_t const *unit);
float S_PossessionDamageTaken(edict_t *target, float damage);
/* Return the amount passed to T_Damage after spell resistance and absorption. */
float S_ApplySpellDamage(edict_t *target, edict_t *caster, float damage);
bool S_SpellDamage(edict_t *target, edict_t *caster, float damage);
bool S_SpellReturnDamage(edict_t *target, edict_t *source, float damage); /* a hit's return, no spell of `source`'s */
/* A buff's damage over time (1.29.2, tick-reaction.j). Most ticks call no friend and make nobody flee. An Ultimate's
 * pierces spell immunity; Shadow Strike's and Acid Bomb's are answered as any hit. */
typedef enum { TICK_PLAIN, TICK_ULTIMATE, TICK_ANSWERED } spellTick_t;
bool S_SpellTickDamage(edict_t *target, edict_t *source, float damage, spellTick_t kind);
void S_AttackDropTarget(edict_t *target);
void S_AttackScriptDeath(edict_t *target, uint32_t death);
void S_AttackCompletionRan(edict_t *unit);
void S_AttackInterrupt(edict_t *attacker);
void S_AttackStartsOver(edict_t *self);
void S_AttackCooldownScaled(edict_t *ent, float part);
void S_AttackRateChanged(edict_t *ent);
bool S_SpellDamageUltimate(edict_t *target, edict_t *caster, float damage, bool pure);
void S_AvatarExpire(edict_t *unit);
float S_BloodlustAttackBonus(edict_t const *unit);
float S_BloodlustMoveBonus(edict_t const *unit);
float S_FaerieArmorDelta(edict_t const *unit);
float S_RoarDamageBonus(edict_t const *unit);
float S_FrenzyAttackBonus(edict_t const *unit);
float S_FrenzyArmorDelta(edict_t const *unit);
float S_UnholyFrenzyAttackBonus(edict_t const *unit);
float S_CurseMissChance(edict_t const *unit);
float S_CrippleMoveReduction(edict_t const *unit);
float S_EarthquakeMoveReduction(edict_t const *unit);
float S_CrippleAttackReduction(edict_t const *unit);
float S_CrippleDamageReduction(edict_t const *unit);
float S_SoulBurnDamageRate(edict_t const *unit);
float S_SoulBurnDamageReduction(edict_t const *unit);
void S_SoulBurnTick(edict_t *unit);
float S_PurgeMoveReduction(edict_t const *unit);
bool S_PurgeIsImmobilized(edict_t const *unit);
void S_MoonGlaiveAttack(edict_t *attacker, edict_t *primary, float damage);
bool S_SlowPoisonOnHit(edict_t *attacker, edict_t *target);
bool S_PoisonOnHit(edict_t *attacker, edict_t *target);
float S_SlowPoisonMoveReduction(edict_t const *unit);
float S_SlowPoisonAttackReduction(edict_t const *unit);
abilityAliasRef_t S_FireOrb(edict_t *attacker);
bool S_OrbBlocksWeapon(edict_t *attacker, weaponType_t weapon);
bool S_OrbOnHit(edict_t *attacker, edict_t *target);
void S_OrbProc(edict_t *attacker, edict_t *target);
float S_ItemSpellDamageReduction(edict_t const *unit);
float S_BarkskinArmorBonus(edict_t const *unit);
float S_ManaFlareArmorBonus(edict_t const *unit);
bool S_ManaFlareActive(edict_t const *unit);
bool S_UnitWhirls(edict_t *unit); /* in Bladestorm */
bool S_UnitWhirlsIdly(edict_t const *unit); /* and neither walks nor carries out an order */
bool S_ManaFlareAllowsOrder(edict_t const *unit, cstring_t order);
bool S_ManaFlareOff(edict_t *unit, uint32_t code, cstring_t order);
void S_ManaFlareEnded(edict_t *unit, uint32_t buff, status_remove_reason_t reason);

/* Channel's (ANcl) Options, its DataC bits, as UnitEditorData.txt's [channelFlags] names them; what each does in
 * play is in spell-cast-phases.md#channel-options. Read by s_spell.c's target rules and hud_unit.c's command card. */
typedef enum {
    CHANNEL_VISIBLE = 1,
    CHANNEL_TARGET_IMAGE = 2,
    CHANNEL_PHYSICAL = 4,
    CHANNEL_UNIVERSAL = 8,
    CHANNEL_UNIQUE_CAST = 16,
} channelOption_t;
bool S_SpellOrdersLocked(edict_t *unit);
uint32_t S_SpellPendingCode(edict_t *unit);

float AB_Data(cstring_t classname, uint32_t level, uint32_t index);
uint32_t AB_DataId(cstring_t classname, uint32_t level, uint32_t index);

typedef enum {
	RETURN_RESOURCE_GOLD = 1,
	RETURN_RESOURCE_LUMBER = 2,
} returnResource_t;

bool S_CanReturnResourceAt(edict_t *unit, edict_t *building, returnResource_t resource);
edict_t *S_FindNearestResourceDropoff(edict_t *unit, returnResource_t resource);
void S_SetCarriedResource(edict_t *unit, returnResource_t resource, uint32_t amount);
bool S_HarvestGathers(edict_t const *unit, returnResource_t resource);
edict_t *S_HarvestFindOrdinaryGoldTarget(edict_t *worker);
edict_t *S_HarvestAutoGoal(edict_t const *worker);
bool S_HarvestAutoFinds(edict_t const *worker, edict_t const *target);
bool S_HarvestGather(edict_t *worker, edict_t *target);
bool S_GatherTargetMode(gameClient_t const *client); /* Gather is armed and takes trees; not an Acolyte's */
uint32_t S_GoldMineGoldFor(uint32_t player, edict_t *mine);
uint32_t S_GoldMinesFor(uint32_t player, edict_t **mines);
bool S_EntangleGoldMine(edict_t *caster, edict_t *mine);
void S_EntangledMineStartIncome(edict_t *mine);

typedef enum {
	ABILITY_NUMBER_CAST,
	ABILITY_NUMBER_DURATION,
	ABILITY_NUMBER_HERO_DURATION,
	ABILITY_NUMBER_COOLDOWN,
	ABILITY_NUMBER_COST,
	ABILITY_NUMBER_AREA,
	ABILITY_NUMBER_RANGE
} abilityNumber_t;
uint32_t S_SpellCurrentCode(edict_t *clent, uint32_t fallback);
bool S_SpellPointTargetMode(edict_t *clent);
bool S_SpellPointTargetEntity(edict_t *clent, edict_t *target);
float M_GroundSupportHeight(vec2_t const *point);
bool S_SpellEntityTargetMode(edict_t *clent);
bool S_SpellTargetModeOpen(edict_t const *clent);
bool S_TargetModePlacesBuilding(gameClient_t const *client);
bool S_AncientRootPlacing(gameClient_t const *client);
bool S_UnitIsTownHall(edict_t const *unit);
bool S_SpellEntityTarget(edict_t *clent, edict_t *target);
void S_AbilityTargetModeExit(edict_t *clent);
ability_t const *S_SpellAbilityForCode(uint32_t code);
uint32_t S_SpellLevel(edict_t const *caster, uint32_t code);
float S_SpellNumber(uint32_t code, abilityNumber_t field, uint32_t level);
cstring_t S_SpellString(uint32_t code, cstring_t field, uint32_t level);
float S_SpellData(uint32_t code, uint32_t level, uint32_t index);
uint32_t S_CorpseSpellTargets(edict_t *caster, abilityitem_t const *spell);
edict_t *S_AncestralSpiritTarget(edict_t *caster, abilityitem_t const *spell, bool ai);
bool S_AncestralSpiritFits(edict_t *caster, edict_t *corpse);
void S_AIAncestralSpirit(edict_t *unit);
edict_t *S_CannibalizeCorpse(edict_t *caster, abilityitem_t const *spell);
edict_t *S_RaiseDeadCorpse(edict_t *caster, uint32_t code);
uint32_t S_SpellDataId(uint32_t code, uint32_t level, uint32_t index);
uint32_t S_SpellUnitId(uint32_t code, uint32_t level);
bool S_SpellIsUnitForm(uint32_t code);
bool S_SpellIsForm(uint32_t code);
uint32_t S_SpellMorphMs(edict_t const *caster, uint32_t code); /* a morph's hold; a unit morph's type changes at its end */
void S_ApplyChemicalRageBuff(edict_t *caster, uint32_t code, uint32_t rank);
void S_SpellPublish(gameEventPointParams_t params, EVENTTYPE type); /* one SPELL event: `type`, then its unit form */
edict_t *S_SpellSelfTarget(edict_t *caster, uint32_t code); /* whom the events of a cast without a target name, or NULL */
void S_SpellPublishEffect(edict_t *caster, uint32_t code); /* a lone EFFECT: a timed Hero morph's way back */
void S_SpellPublishFinish(edict_t *caster, uint32_t code); /* a channel's end, or FINISH alone once it was cut */
float S_SpellRange(uint32_t code, uint32_t level);
float S_SpellDuration(uint32_t code, uint32_t level, bool hero);
float S_SpellHeroDuration(uint32_t code, uint32_t level, edict_t const *target);
float S_SpellResistantDuration(uint32_t code, uint32_t level, edict_t const *target);
cstring_t S_SpellBuffId(uint32_t code, uint32_t level);
bool S_SpellCooldownReady(edict_t *caster, uint32_t code);
bool S_SpellCanActivate(edict_t *caster, uint32_t code, uint32_t level, bool ignore_cooldown);
void S_SpellReportRefusal(edict_t *clent, edict_t *caster, uint32_t code);
void S_SpellCommitCast(edict_t *caster, uint32_t code, uint32_t level);
void S_SpellInterrupt(edict_t *unit); /* casts `unit` starts until S_SpellInterrupt(NULL) resume its order after */
void S_AttackIdle(edict_t *self, edict_t *target);
void G_UnitAcquire(edict_t *self); /* g_ai.c: an idle unit's acquisition turn, off ai_stand's stagger (#1247) */
void S_SpellIssues(edict_t *unit); /* casts `unit` starts until S_SpellIssues(NULL) issue their spell's order first */
float S_SpellCooldownRemaining(edict_t *caster, uint32_t code);
float S_SpellCooldownLength(edict_t *caster, uint32_t code);
bool S_SpellCooldownWindow(edict_t *caster, uint32_t code, abilityCooldownWindow_t *window);
float S_SpellCooldownFraction(edict_t *caster, uint32_t code, uint32_t level);
void S_SpellStartCooldownDuration(edict_t *caster, uint32_t code, float seconds);
void S_SpellStartCooldown(edict_t *caster, uint32_t code, uint32_t level);
void S_SpellEndCooldown(edict_t *caster, uint32_t code); /* with the charges of a spell that has some */
void S_SpellCoolUntil(edict_t *caster, uint32_t code, uint32_t end_ms);
void S_SpellHastenCooldown(edict_t *caster, uint32_t code, uint32_t ms);
void S_SpellResetCooldowns(edict_t *caster);
void S_SpellScriptResetCooldowns(edict_t *caster); /* UnitResetCooldown: ready from the next moment on */
bool S_SpellSpendMana(edict_t *caster, uint32_t code, uint32_t level);
bool S_SpellCanPay(edict_t *caster, uint32_t code, uint32_t level);
bool S_CastNoTargetSpell(edict_t *caster, uint32_t code);
bool S_CastOrderedNoTargetSpell(edict_t *caster, uint32_t code, cstring_t order);
bool S_CastOrderSpells(edict_t *caster, uint32_t code, cstring_t order);
bool S_CastPointTargetSpell(edict_t *caster, uint32_t code, vec2_t const *point);
bool S_CastUnitTargetSpell(edict_t *caster, uint32_t code, edict_t *target);
bool S_SpellCastFaces(edict_t const *caster, uint32_t code, vec2_t const *at); /* closely enough to cast at `at` */
bool S_AutocastAcquireUnit(edict_t *caster, uint32_t code, bool friendly, bool wounded, float fallback_range);
/* An ability's own reason to autocast on `target`; s_spell.c's acquisition asks it before the ordinary validation. */
typedef bool (*autocastSense_t)(edict_t *caster, uint32_t code, edict_t *target);
/* Which of the units an autocast may go on it takes first (s_spell.c S_AutocastAcquire). */
typedef enum {
    AUTOCAST_NEAREST, /* the nearest; every autocast but those below */
    AUTOCAST_FACING,  /* the smallest angle off the caster's facing, the nearer on a tie (Inner Fire, #1856) */
} autocastOrder_t;
/* What one autocast acquisition looks for; S_AutocastAcquire reads it, the two entries below build it. */
typedef struct {
    edict_t *caster;
    uint32_t code;
    float fallback; /* world units; the search radius of a spell without a range */
    autocastSense_t sense; /* the ability's own reason to cast on a unit; NULL selects the side filter */
    bool friendly, wounded; /* the side filter: which side, and only units below full life */
    autocastOrder_t order; /* which unit first */
    bool caster_last; /* the caster only when no other unit qualifies, whatever the order (Heal #1864, Inner Fire #1856) */
} autocastPick_t;
bool S_AutocastAcquire(autocastPick_t const *pick);
bool S_AutocastAcquireSensed(edict_t *caster, uint32_t code, autocastSense_t sense);
bool S_DispelSense(edict_t *caster, uint32_t code, edict_t *target);
bool S_AutocastFoeSense(edict_t *caster, uint32_t code, edict_t *target);
bool S_AutocastFighterSense(edict_t *caster, uint32_t code, edict_t *target);
edict_t *S_UnitAttackTarget(edict_t const *unit);
bool S_SpellTargetHasOwnBuff(edict_t const *target, uint32_t code);
bool S_TryUnitAICast(edict_t *unit); /* s_ai_cast.c: a computer's or creep's fighting unit uses a spell without autocast */
void S_TryUnitAIHitCast(edict_t *unit, edict_t *attacker, float life_before_hit);
bool S_TryUnitAIIdleCast(edict_t *unit); /* s_ai_cast.c: a computer's or creep's idle healer heals its side */
bool S_AIChannelSpent(edict_t *unit); /* s_ai_cast.c: a computer's or creep's area channel has no enemy left in it */
edict_t *S_SpawnUnitTargetSpellMissile(edict_t *caster, uint32_t code, edict_t *target, float speed, umove_t *move);
edict_t *S_SpellProjectileOwner(edict_t *missile);
edict_t *S_SpellProjectileTarget(edict_t *missile);
bool S_SpellBounceTargetAllowed(edict_t *caster, uint32_t code, edict_t const *from, edict_t *target, float radius, bool friendly);
bool S_SpellTargetVisited(edict_t *const *visited, uint32_t count, edict_t const *target);
void S_SpellCommitRelocation(edict_t *unit, vec2_t const *position);
void S_SpellRelocateUnit(edict_t *unit, uint32_t code, vec2_t const *position);
/* Cancels an active Locust Swarm on explicit spell relocation or caster death. */
void S_LocustSwarmCancelForCaster(edict_t *caster);
cstring_t S_SpellBuffToken(cstring_t list, uint32_t index);
heroabilitystatus_t *S_SpellApplyTimedStatus(edict_t *target, cstring_t buff, uint32_t level, float duration);
edict_t *S_SpellStatusSource(heroabilitystatus_t const *slot);
heroabilitystatus_t *S_SpellApplyTimedLife(edict_t *unit, uint32_t level, float duration);
bool S_StatusIsTimedLife(heroabilitystatus_t const *status);
void S_ExpireTimedLife(edict_t *unit);
void S_KeepSummonCorpse(edict_t *unit);
bool S_SpellRemoveTimedLife(edict_t *unit);
heroabilitystatus_t *S_SpellApplyTimedTargetStatus(edict_t *target, uint32_t code, uint32_t level, cstring_t buff, float duration);
heroabilitystatus_t *S_SpellApplyTimedStatusFromAbility(edict_t *target, uint32_t code, uint32_t level, cstring_t buff, float duration);
heroabilitystatus_t *S_SpellApplyStun(edict_t *target, float duration);
bool S_DisableEvent(edict_t *target, edict_t *caster);
bool S_SpellTouch(edict_t *target, edict_t *caster);
bool S_SpellHoldTouch(edict_t *target, edict_t *caster);
void S_SpellHoldAnswer(edict_t *target, edict_t *caster);
bool S_SpellCastTouch(ability_t const *spell, edict_t *target, edict_t *caster);
void S_SpellCastAnswer(ability_t const *spell, edict_t *target, edict_t *caster);
void S_DisableSource(heroabilitystatus_t *status, edict_t *caster, uint32_t ability);
edict_t *S_StatusExpirySource(heroabilitystatus_t const *status);
void S_StatusClosingEvent(edict_t *ent, edict_t *source, uint32_t ability);
/* s_paused_buffs.c: what PauseUnit stops on a unit (#3114) */
bool S_BuffTimeStands(edict_t const *unit);
void S_HoldPausedBuffs(edict_t *unit);
bool S_HoldPausedBurn(edict_t const *target, uint32_t ms, uint32_t *beat, uint32_t *end);
uint32_t S_ShadowStrikeTickMs(uint32_t code, uint32_t rank);
void S_SpellDamageEnemiesInRadius(edict_t *caster, vec2_t const *center, float radius, uint32_t damage);
void S_ToggleUnitAbilityStatus(edict_t *unit, uint32_t code, uint32_t level);
/* A spell order at `unit` or at `point` (S_IssueSpellOrder): the caster's spell `code`, and the order its issued event
 * names, by `order` or, for one the order table does not name, by `id`; neither for a cast that issues none. `aimed`
 * takes a spell whose button names no target, for the one order of its own that does name one (S_IssueAimedSpell).
 * `unnamed` issues the order without its target, which the ability picked itself (S_CorpseLoadNearest). */
typedef struct {
    edict_t *caster, *unit;
    vec2_t const *point;
    uint32_t code, id;
    cstring_t order;
    bool aimed, unnamed;
} spellOrder_t;
bool S_IssueSpellOrder(spellOrder_t const *o);
#define ORDER_SPELLS_MAX 40 // abilities on one order; every slot a unit has: 5 ranks, 16 added, the longest stock list 11
/* A unit's spells that answer one order, in the order 1.29.2 asks them (s_order_spells.c); lives for one call. */
typedef struct {
    uint32_t codes[ORDER_SPELLS_MAX], count;
} orderSpells_t;
void S_UnitSpellsForOrder(edict_t *ent, cstring_t order, uint32_t code, orderSpells_t *out);
void S_UnitSpellsForOrderId(edict_t *ent, uint32_t id, orderSpells_t *out);
bool S_IssueOrderSpells(spellOrder_t const *o);
bool S_FormCommand(edict_t *clent, edict_t *lead, uint32_t code);
bool S_OrderCastGoesOn(edict_t *unit, uint32_t order); /* the order again, while the cast it began lasts */
bool S_SpellOrderedAgain(edict_t *caster, uint32_t order, bool *accepted); /* as above, for every other spell; s_spell.c */
bool S_IssueUnitTargetSpell(edict_t *caster, uint32_t code, edict_t *target);
bool S_IssueAimedSpell(edict_t *caster, uint32_t code, edict_t *unit);
bool S_IssuePointTargetSpell(edict_t *caster, uint32_t code, vec2_t const *point);
float S_SelfDestructReach(edict_t const *caster, edict_t const *target, float full);
bool S_SelfDestructLists(uint32_t code, edict_t *caster, edict_t *target);
bool S_SpellTargetInRange(edict_t *caster, edict_t *target, float range);
bool S_SpellAreaReaches(edict_t *target);
bool S_SpellInArea(edict_t const *target, vec2_t const *centre, float area);
bool S_SpellCasterSees(edict_t const *caster, edict_t const *unit);
bool S_SpellIsAliveTarget(edict_t *target);
bool S_UnitIsCycloned(edict_t const *unit);
bool S_CycloneRestoreLiftHeight(edict_t *unit, heroabilitystatus_t const *removed);
bool S_StatusIsUndispellable(heroabilitystatus_t const *status);
bool S_SummonIsDispelImmune(edict_t const *unit);
bool S_UnitIsSilenced(edict_t const *unit);
bool S_StatusIsEnsnare(uint32_t code);
bool S_UnitIsEnsnared(edict_t const *unit);
/* What holds a unit where it is, and what becomes of its order (s_bind.c). */
bool S_UnitIsEntanglingRooted(edict_t const *unit);
bool S_UnitIsDisarmed(edict_t const *unit);
bool S_UnitIsBound(edict_t const *unit);
bool S_UnitTakesWalk(edict_t const *unit);
bool S_UnitCanTranslate(edict_t const *unit);
void S_NetEndsWork(edict_t *unit);
void S_RootsEndOrder(edict_t *unit);
bool S_BindBarsWork(edict_t const *unit);
bool S_BindBarsAbility(edict_t const *unit, uint32_t code);
bool S_BindRefusesOrder(edict_t const *unit, cstring_t order, edict_t const *target);
void S_BindLosesOrder(edict_t *unit);
void S_WorkStartsOver(edict_t *unit);
void S_RepairStartsOver(edict_t *ent); /* s_repair.c */
bool S_WalkWaits(edict_t *unit); /* s_move.c */
/* The speed the unit moves at (s_move.c): base, bonuses and limits; what the info panel's Move Speed word reads. */
float S_UnitMoveSpeed(edict_t *unit);
float S_UnitSetMoveSpeed(edict_t const *unit, float speed);
/* GroupPointOrder's move spreads the group over 1.29.2's grid round the point (s_move.c); other orders go unit by unit. */
bool S_MoveScriptGroupOrder(edict_t *const *group, uint32_t count, uint32_t order, vec2_t const *point);
/* Idle flyers with UnitBalance's repulse step apart, once a frame after every unit moved (s_move_repulse.c). */
void S_MoveRepulse(void);
float S_EnsnareMeleeRange(edict_t const *unit);
bool S_SpellIsEnemy(edict_t *caster, edict_t *target);
bool S_SpellIsFriend(edict_t *caster, edict_t *target);
/* The side words of target lists (s_target_side.c). */
uint32_t S_TargetSides(edict_t const *caster, edict_t const *target);
bool S_ListAllowsSide(uint32_t mask, edict_t const *caster, edict_t const *target);
bool S_SpellAllowsSide(uint32_t code, edict_t *caster, edict_t *target);
bool S_SharesSpells(edict_t const *caster, edict_t const *target);
bool S_SpellHurtsSide(uint32_t code, edict_t *caster, edict_t *target);
void S_DispelMagicArea(edict_t *caster, uint32_t code, uint32_t level, vec2_t const *point);
uint32_t S_DispelUnitMagic(edict_t *target);
uint32_t S_DispelUnitSide(edict_t *target, uint32_t side); /* only the buffs, or only the debuffs: WC3_STATUS_BUFF_* */
void S_SpellEndBeam(edict_t *thinker); /* the lightning whose handle is in its variation, its sound and its effects */
bool S_UnitIsSummoned(edict_t const *unit);
bool S_DispelIsSummoned(edict_t const *target);
bool S_UnitInvulnerable(edict_t const *unit);
bool S_SpellAllowsTarget(uint32_t code, edict_t *caster, edict_t *target);
bool S_TryBlockSpellShield(edict_t *caster, uint32_t code, edict_t *target);
bool S_SpellShieldImpactDeferred(uint32_t code);
#define BZ_TARG_BIT(type) (1u << (uint32_t)(type)) // bitmask entry for TARGTYPE in S_SpellTargetMask
uint32_t S_SpellTargetMask(cstring_t targets);
bool S_SpellTargetHasType(cstring_t targets, TARGTYPE type);
bool S_SpellAllowsAreaTargetLevel(uint32_t code, uint32_t level, edict_t *caster, edict_t *target);
bool S_SpellAllowsAreaTarget(uint32_t code, edict_t *caster, edict_t *target);
bool S_SpellTargetHasToken(cstring_t targets, cstring_t full, cstring_t short_name);
bool S_SpellAllowsCorpseTarget(uint32_t code, edict_t *caster, edict_t *target);
bool S_SpellAllowsStoredCorpseTarget(uint32_t code, edict_t *caster, edict_t *target);
bool S_SpellCorpseTargetPosition(uint32_t code, edict_t *caster, edict_t *corpse, vec2_t *position);
void S_SpellReserveCorpse(edict_t *corpse, uint32_t code, uint32_t level);
void S_SpellReleaseCorpse(edict_t *corpse, uint32_t code);
void S_SpellHeal(edict_t *target, float amount);
void S_SpellHealFrom(edict_t const *caster, edict_t *target, float amount);
void S_SpellCursorSplat(edict_t *clent, float radius);
void S_SpellCodeString(uint32_t code, string_t out);
bool S_SpellIsChanneling(edict_t *caster);
void unit_stand_channel(edict_t *self); /* m_unit.c: the stand a channel holds its caster in */
bool S_SpellIsCasting(edict_t const *unit);
bool S_SpellIsItemApproach(edict_t *goal);
bool S_SpellWalksOntoPoint(edict_t *goal);
float S_SpellCorpseReach(edict_t *caster);
bool S_SpellApproachArrived(edict_t *caster, uint32_t code);
bool S_SpellStraightApproach(edict_t *caster, vec2_t *end);
bool S_SpellIsHeld(edict_t const *unit); /* a morph holds its order to the end of its Dur */
bool S_SpellIsRising(edict_t const *unit); /* that morph is a takeoff: the unit has its new type already */
bool S_StopWaits(edict_t *ent); /* s_stop.c: a stop given meanwhile is queued for that end */
void S_SpellCancelChannel(edict_t *caster);
edict_t *S_SpellIdentityThinker(edict_t *owner, uint32_t code, edict_t *target);
edict_t *S_SpellChannelThinker(edict_t *caster, uint32_t code);
edict_t *S_SpellChannelTargetThinker(edict_t *caster, uint32_t code, edict_t *target);
edict_t *S_SpellChannelOwner(edict_t const *thinker);
edict_t *S_SpellChannelTarget(edict_t const *thinker);
bool S_SpellChannelActive(edict_t *thinker);
void S_SpellEndChannel(edict_t *thinker);

/* Unified spell pipeline owns targeting and cast lifecycle; concrete procedures
 * receive validation and execution messages through the registry row. */
void spell_cmd(edict_t *clent);
void spell_run_frame(edict_t *ent);
float S_ManaExcessDecayRate(edict_t *ent);
bool S_UnitHasLifeDrainBuff(edict_t *unit, uint32_t buff);

void possession_projectile_death_think(edict_t *missile);

/* Spell Book (Aspb) container, passive ownership, shared cooldowns, and command-card submenu (s_spellbook.c). */
BZ_ABILITY_PROC(CAbilitySpellBook);
bool S_IsSpellBook(uint32_t code);
cstring_t S_SpellBookOrder(edict_t const *unit, uint32_t book_code);
uint32_t S_SpellBookCollectContained(edict_t const *unit, uint32_t *codes, uint32_t capacity);
bool S_SpellBookOwnsContained(edict_t const *unit, uint32_t abilcode);
uint32_t S_SpellBookAbilityLevel(edict_t const *unit, uint32_t abilcode);
bool S_SpellBookHoldsRank(edict_t const *unit, uint32_t code);
void S_SpellBookOnLevelChanged(edict_t *unit, uint32_t book_code, uint32_t new_level);
bool S_SpellBookRemoveContained(edict_t *unit, uint32_t child_code);
void S_SpellBookOnSpellCooldown(edict_t *caster, uint32_t spell_code, float duration);
void S_SpellBookFreeEdict(edict_t const *unit);
void S_SpellBookReset(void);
void S_SpellBookClearClient(edict_t *clent);
void S_SpellBookRefresh(edict_t *clent);
void S_SpellBookButton(edict_t *clent, uint32_t code);
bool S_SpellBookIsOpen(gameClient_t const *client);
bool S_SpellBookDispatchCommand(edict_t *clent, cstring_t classname, bool ability_off, bool queued);
bool S_SpellBookResumeFromTargetMode(edict_t *clent);
void S_SpellBookAfterTargetCast(edict_t *clent);

/* Retail 1.29.2 numeric order IDs for active item abilities without OrderId2String names (s_skills.c / s_spell.c). */
uint32_t S_AbilityOrderId(edict_t *ent, uint32_t code);
uint32_t S_UnitAbilityForOrderId(edict_t *ent, uint32_t id);
uint32_t S_UnitOrderedSpell(edict_t *ent);
bool S_IssueUnitSpellOrderById(edict_t *self, uint32_t id, vec2_t const *point, edict_t *target);

#endif
