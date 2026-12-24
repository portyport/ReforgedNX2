/* s_target_side.c: the side words of a target list: enemy, friend, ally, player and neutral (#2931).
 * Measured in 1.29.2 by tools/parity/probes/alliance-words.j and alliance-spells.j (spell-target-refusals.md). The
 * flags the caster's player gives the owner decide, the owner's own do not count. Without ALLIANCE_PASSIVE the owner
 * is an enemy. With it and ALLIANCE_SHARED_SPELLS it is a friend, as every ally of a melee game or of Blizzard.j's
 * allied states is. With ALLIANCE_PASSIVE alone it is neutral, whatever else is shared, and so is Neutral Passive, whom
 * every player is only passive to. Ours read ALLIANCE_PASSIVE alone as friend and the map's neutral slots as neutral.
 * IsUnitAlly, IsUnitEnemy, attack orders and acquisition ask ALLIANCE_PASSIVE alone (S_SpellIsEnemy, S_SpellIsFriend). */
#include "s_skills.h"

#define SIDE_WORDS (BZ_TARG_BIT(TARG_FRIEND) | BZ_TARG_BIT(TARG_PLAYERUNITS) | BZ_TARG_BIT(TARG_ALLIES) | \
                    BZ_TARG_BIT(TARG_ENEMIES) | BZ_TARG_BIT(TARG_NEUTRAL)) // every word S_TargetSides answers

/* Neutral Hostile, and a slot the map makes neutral, answer `neutral` while they are enemies too: Mass Teleport takes
 * Neutral Hostile through it, also on a map that describes no neutral slot (#1660, #1710). */
static bool side_player_is_neutral(uint32_t player) {
    return player == PLAYER_NEUTRAL_AGGRESSIVE || player == PLAYER_NEUTRAL_PASSIVE ||
        (level.mapinfo && level.mapinfo->players[player].playerType == kPlayerTypeNeutral);
}

/* The side words `target` answers for `caster`, as BZ_TARG_BIT flags; 0 for a unit without an owner. */
uint32_t S_TargetSides(edict_t const *caster, edict_t const *target) {
    if (!caster || !target || caster->s.player >= MAX_PLAYERS || target->s.player >= MAX_PLAYERS) return 0;
    uint32_t const owner = target->s.player, given = level.alliances[caster->s.player][owner];
    if (caster->s.player == owner) return BZ_TARG_BIT(TARG_PLAYERUNITS) | BZ_TARG_BIT(TARG_FRIEND);
    if (!(given & (1u << ALLIANCE_PASSIVE)))
        return BZ_TARG_BIT(TARG_ENEMIES) | (side_player_is_neutral(owner) ? BZ_TARG_BIT(TARG_NEUTRAL) : 0);
    return given & (1u << ALLIANCE_SHARED_SPELLS) ? BZ_TARG_BIT(TARG_FRIEND) | BZ_TARG_BIT(TARG_ALLIES)
                                                  : BZ_TARG_BIT(TARG_NEUTRAL);
}

/* Whether a list (S_SpellTargetMask) takes the target's side; one that names no side takes every side. */
bool S_ListAllowsSide(uint32_t mask, edict_t const *caster, edict_t const *target) {
    return !(mask & SIDE_WORDS) || (mask & S_TargetSides(caster, target));
}

bool S_SpellAllowsSide(uint32_t code, edict_t *caster, edict_t *target) {
    abilityLevel_t const *row = G_AbilityLevel(code, S_SpellLevel(caster, code));
    return S_ListAllowsSide(row && row->targs ? S_SpellTargetMask(row->targs) : 0, caster, target);
}

/* Own units and those of an ally whom the player shares spells with: whom the `friend` word means, whom a Priest's and
 * a Shaman's autocast helps, and whom no hostile spell takes. */
bool S_SharesSpells(edict_t const *caster, edict_t const *target) {
    return (S_TargetSides(caster, target) & BZ_TARG_BIT(TARG_FRIEND)) != 0;
}

/* Whom a hostile area effect hurts: every enemy, and a neutral unit where the list names `neutral` or no side.
 * 1.29.2's Immolation, Impale, Drunken Haze, Thunder Clap and War Stomp hit a unit its player was only passive to.
 * Carrion Swarm, Shockwave, Breath of Fire, Frost Nova's ring and Chain Lightning's jumps did not: they ask
 * S_SpellIsEnemy. A unit that ShowUnit hid is spared (S_SpellInArea). */
bool S_SpellHurtsSide(uint32_t code, edict_t *caster, edict_t *target) {
    if (G_UnitHasFlag(target, UNIT_FLAG_SCRIPT_HIDDEN)) return false;
    if (S_SpellIsEnemy(caster, target)) return true;
    return !S_SharesSpells(caster, target) && S_SpellAllowsSide(code, caster, target);
}
