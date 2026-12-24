#ifndef s_item_ratings_h
#define s_item_ratings_h

#include "../g_local.h"

/* The ratings of Reforged 3.0's equipment and talents, each a sum over everything its unit holds. They share the list
 * of passive modifiers with Gloves of Haste, and so its place in a saved game, but nothing except S_Rating reads them:
 * they take the channel numbers from WC3_STATUS_MOD_RATINGS on. A percentage is kept as its row writes it, a fraction
 * for most and a whole number for the critical ones. Append only: a saved game holds the numbers. */
typedef enum {
    RATING_SPELL_AMP = WC3_STATUS_MOD_RATINGS, /* fraction more damage and healing of the unit's spells */
    RATING_SPELL_AMP_FLAT,    /* points more */
    RATING_CRIT_CHANCE,       /* whole percent of the attacks that strike critically */
    RATING_CRIT_DAMAGE,       /* whole percent on top of a critical strike's own damage */
    RATING_SPELL_CRIT_CHANCE, /* whole percent of the spell hits and heals that strike critically */
    RATING_SPELL_CRIT_DAMAGE, /* whole percent on top of a spell critical's own */
    RATING_EVASION,           /* fraction of the attacks on the unit that miss */
    RATING_COOLDOWN,          /* fraction off the cooldown of the unit's spells */
    RATING_COOLDOWN_FLAT,     /* seconds off */
    RATING_MANA,              /* fraction off the mana the unit's spells cost */
    RATING_MANA_FLAT,         /* mana off */
    RATING_LIFE_STEAL,        /* fraction of an attack's damage that heals the unit */
    RATING_SPELL_VAMP,        /* fraction of a spell's damage that heals the unit */
    RATING_SPELL_VAMP_FLAT,   /* hit points for each unit a spell hurts */
    RATING_SPELL_RESIST,      /* fraction off the spell damage the unit takes */
    RATING_RESOLVE,           /* fraction off the time a debuff lies on the unit */
    RATING_RESOLVE_FLAT,      /* seconds off */
    RATING_REFLECT,           /* fraction of a melee hit that its attacker takes too */
    RATING_HARDENED_SKIN,     /* points off a hit; the entry's row says how often, off which hits and what is left */
    RATING_ON_ATTACK,         /* not a sum: the ability casts another on a basic attack (s_item_procs.c) */
    RATING_ON_CAST,           /* on a spell */
    RATING_ON_HURT,           /* on being attacked */
    RATING_DEATHSEEKER,       /* not a sum: Deathseeker Arrows count the unit's attacks (s_anya.c); the damage they add */
    RATING_ATTACK_HASTE,      /* not a sum: seconds each of the unit's attacks takes off the ability's own cooldown */
    RATING_GUARD_HASTE,       /* not a sum: Undying Defiance takes seconds off the cleave's when the unit is attacked */
    RATING_GRIT,              /* not a sum: Grit adds this armor for each attack on the unit (s_leonid.c) */
    RATING_HEADSPLIT,         /* not a sum: Headsplitter's empowered attack has landed (s_leonid.c); its bonus damage */
    RATING_MAGIC_MARK,        /* not a sum: the unit's attacks leave a mark, this fraction more spell damage taken */
    RATING_END
} rating_t;
_Static_assert((int)RATING_END == (int)WC3_STATUS_MOD_COUNT, "WC3_STATUS_MOD_COUNT leaves room for each rating");

float S_Rating(edict_t const *unit, rating_t rating); /* 0 without any; what the unit holds and its buffs */
bool S_RatingCounts(edict_t const *unit, unitPassiveModifier_t const *entry, rating_t rating); /* one entry of it, now */
uint32_t S_RatingLevel(edict_t const *unit, unitPassiveModifier_t const *entry); /* its row's; an item's is 1 */
void S_RatingsOwnershipChanged(edict_t *unit); /* the abilities the unit has itself, or their levels, changed */
float S_RatedLifeSteal(edict_t const *attacker, edict_t *target); /* fraction, over the entries that take `target` */
float S_RatedSkin(edict_t *target, edict_t const *source, float damage); /* what is left of an attack's hit */
float S_RatedCritical(edict_t const *attacker, bool own, float multiplier); /* `own`: Critical Strike's, with its DataB */
float S_RatedCooldown(edict_t const *caster, float seconds);
float S_RatedManaCost(edict_t const *caster, float mana);
float S_RatedDebuffTime(edict_t const *unit, cstring_t buff, float seconds);
float S_RatedSpellDamage(edict_t const *caster, float damage, bool tick);
float S_RatedSpellHeal(edict_t const *caster, float amount);
void S_RatedSpellVamp(edict_t *caster, edict_t const *target, float dealt, bool tick);

#endif
