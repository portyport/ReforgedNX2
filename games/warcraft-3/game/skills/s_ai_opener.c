/*
 * s_ai_opener.c - the spells a creep throws as its camp goes to war (#2267).
 *
 * 1.29.2's creeps do not wait for an attack turn with these. A creep orders one the moment its camp calls it against an
 * enemy, the moment it is hit, and again at each later hit on a camp mate, at that very enemy and from any distance: it
 * walks into range. At an enemy it found itself it orders one only if that is a Hero and a camp mate stands by, so a
 * creep alone waits for the first hit (units/creep_camp.c). Which enemies a spell wants differs per spell. Measured in
 * docs/games/warcraft-3/creep-opening-spells.md (creep-opener.j). The engine asked for another creep attacking the same
 * unit, inside the spell's range, so a Dark Troll High Priest beside a fighting camp seldom slept anybody.
 */
#include "s_skills.h"
#include "s_ai_cast.h"

#define OPENER_LIFE_MIN 150 // HP; Hurl Boulder, Firebolt and Frost Bolt went at a Footman with 150 life and not with 149
#define OPENER_LIFE_MAX 250 // HP; the same Footman at 250 drew them and at 251 did not
#define OPENER_SLEEP_RADIUS 1000.0f // units from the creep to a fighter's edge; a Footman at 1031 counted, not at 1032 (#1684)
#define OPENER_SLEEP_FIGHTERS 2 // enemies; with one Footman near, fifteen hits drew no Sleep (#1684)

/* One opening spell by its registered procedure, so that a map's own version is one too, and the enemies it wants
 * besides what its target list says; NULL wants all. */
typedef struct {
    abilityProc_t proc;
    bool (*wants)(edict_t *creep, edict_t *enemy);
} creepOpener_t;

/* Peasants and buildings do not make a fight. Militia does. */
static bool opener_fighter(edict_t const *unit) { return !G_UnitIsWorker(unit) && !G_UnitIsStructure(unit); }

static bool opener_not_worker(edict_t *creep, edict_t *enemy) { return (void)creep, !G_UnitIsWorker(enemy); }

static bool opener_not_hero(edict_t *creep, edict_t *enemy) { return (void)creep, !G_UnitIsHero(enemy); }

static bool opener_soldier(edict_t *creep, edict_t *enemy) {
    return opener_not_worker(creep, enemy) && opener_not_hero(creep, enemy);
}

/* #1125. Enough life to be worth the bolt, and so little that it is nearly spent. */
static bool opener_bolt(edict_t *creep, edict_t *enemy) {
    (void)creep;
    return G_UnitIsHero(enemy) || (enemy->health.value >= OPENER_LIFE_MIN && enemy->health.value <= OPENER_LIFE_MAX);
}

/* The enemy itself counts only when it is as near as the others must be. */
static bool opener_sleep(edict_t *creep, edict_t *enemy) {
    uint32_t count = 0;
    if (!opener_fighter(enemy)) return false;
    FILTER_EDICTS(foe, S_SpellIsAliveTarget(foe) && S_SpellIsEnemy(creep, foe) && opener_fighter(foe) &&
                  S_SpellInArea(foe, &creep->s.origin2, OPENER_SLEEP_RADIUS) && S_SpellCasterSees(creep, foe))
        if (++count >= OPENER_SLEEP_FIGHTERS) return true;
    return false;
}

static creepOpener_t const creep_openers[] = {
    { CAbilitySleep, opener_sleep },
    { CAbilityCyclone, opener_soldier },
    { CAbilityPurge, NULL },
    { CAbilityThunderBolt, opener_bolt },
    { CAbilityFireBolt, opener_bolt },
    { CAbilityCharm, opener_not_worker },
    { CAbilityDrainNeutral, opener_not_hero },
    { CAbilityDrain, opener_not_hero }, /* BZ_COMPAT_GUESS: Siphon Mana was not measured, its sibling Drain Life was */
};

static creepOpener_t const *creep_opener(abilityProc_t proc) {
    FOR_LOOP(i, sizeof(creep_openers) / sizeof(*creep_openers))
        if (creep_openers[i].proc == proc) return creep_openers + i;
    return NULL;
}

/* Does `code` hold off every other creep's spell for a second (spell_ai_order_ready)? Ensnare does, though it is cast in
 * ordinary turns alone. */
bool S_CreepSpellShares(uint32_t code) {
    ability_t const *spell = S_SpellAbilityForCode(code);
    return spell && (spell->proc == CAbilityEnsnare || creep_opener(spell->proc));
}

/* Does this creep keep the spell for an opening, so that its ordinary turns leave it alone? Only Cyclone has both. */
bool S_CreepSpellWaits(edict_t const *caster, abilityProc_t proc) {
    return caster->s.player == PLAYER_NEUTRAL_AGGRESSIVE && proc != CAbilityCyclone && creep_opener(proc);
}

/* Is this an enemy a creep takes the spell for? Cyclone's ordinary turns ask it: 1.29.2's creeps never lift a Peasant or
 * a Hero, and the engine's did both. */
bool S_CreepSpellWants(edict_t *caster, abilityProc_t proc, edict_t *enemy) {
    creepOpener_t const *row = caster->s.player == PLAYER_NEUTRAL_AGGRESSIVE ? creep_opener(proc) : NULL;
    return !row || !row->wants || row->wants(caster, enemy);
}

static bool creep_opens_with(edict_t *creep, uint32_t code, edict_t *enemy) {
    abilityitem_t const item = S_AbilityItem(code);
    creepOpener_t const *row = item.ability ? creep_opener(item.ability->proc) : NULL;
    uint32_t const level = row ? G_UnitAbilityLevel(creep, code) : 0;
    return level && (!row->wants || row->wants(creep, enemy)) && S_AICastUsable(creep, &item, level) &&
        !S_AICastWasted(&item, level, enemy) &&
        S_IssueSpellOrder(&MAKE(spellOrder_t, .caster = creep, .code = code, .unit = enemy,
                                .order = S_AbilityOrder(creep, code)));
}

/* The moment for `creep` to throw its opening spell at `enemy`: true when it took the order. A second one within a
 * second, by any creep on the map, is refused and not made up for. Tower defence waves without mana stop at the first
 * line. */
bool S_TryCreepOpener(edict_t *creep, edict_t *enemy) {
    uint32_t codes[MAX_ABILITIES * 2 + MAX_HERO_ABILITIES], count;
    bool cast = false;
    if (!(creep->mana.value > 0) || creep->s.player != PLAYER_NEUTRAL_AGGRESSIVE || !S_AICastUnit(creep) ||
        G_UnitHasFlag(creep, UNIT_FLAG_PAUSED) || S_SpellIsChanneling(creep) || S_SpellOnItsWay(creep)) return false;
    count = S_EngineeringCollectUnitAbilities(creep, codes, sizeof(codes) / sizeof(*codes));
    S_SpellIssues(creep);
    if (S_UnitAttackTarget(creep)) S_SpellInterrupt(creep);
    for (uint32_t i = 0; i < count && !cast; i++) cast = creep_opens_with(creep, codes[i], enemy);
    S_SpellInterrupt(NULL);
    S_SpellIssues(NULL);
    return cast;
}
