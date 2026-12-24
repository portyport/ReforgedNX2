#ifndef s_forsaken_h
#define s_forsaken_h

#include "../g_local.h"

/* What the hero spells of Reforged 3.0's Forsaken Kingdom (s_garek.c, s_anya.c, s_leonid.c) share with each other and
 * with the engine: docs/games/warcraft-3/forsaken-heroes.md. */

/* s_charges.c: spells with charges, each of which comes back on its own time. */
uint32_t S_AbilityCharges(edict_t *unit, uint32_t code, uint32_t *max); /* ready now; *max is 0 for a spell without */
void S_ChargeSpend(edict_t *unit, uint32_t code);                       /* at the cast's effect, after its cooldown began */
void S_ChargeHasten(edict_t *unit, uint32_t code, uint32_t ms);         /* the next charge comes this much sooner */
void S_ChargesRefill(edict_t *unit, uint32_t code);                     /* all of them back; code 0: of every spell */
void charge_think(edict_t *timer);

/* One attack that landed, for one entry of what the attacked or the attacking unit holds (s_item_procs.c). */
typedef struct {
    edict_t *unit;                     /* whose entry it is */
    edict_t *other;                    /* the unit it struck, or that struck it */
    unitPassiveModifier_t const *entry;
    uint32_t level;                    /* the entry's ability's */
} heroHit_t;
void S_DeathseekerAttack(heroHit_t const *hit); /* s_anya.c */
void S_MagicMarkAttack(heroHit_t const *hit);   /* s_anya.c */
void S_GuardAttacked(heroHit_t const *hit);     /* s_garek.c */
void S_GritAttacked(heroHit_t const *hit);      /* s_leonid.c */
void S_HeadsplitterHit(heroHit_t const *hit);   /* s_leonid.c; the unit it struck may have died of it */

/* A status whose modifiers are the caller's: `mods` up to `count`, of which one of value 0 is left out. */
typedef struct {
    uint32_t code, rank;               /* the ability and its level */
    cstring_t buff;                    /* four letters or more; what follows them is not read */
    uint32_t level;                    /* the status's own level, a count for one that stacks */
    float seconds;
    edict_t *source;
    uint32_t side;                     /* WC3_STATUS_BUFF_POSITIVE or _NEGATIVE */
    bool per_source;                   /* one from each source instead of one in all */
    struct { uint32_t type; float value; } mods[WC3_STATUS_MAX_MODIFIERS];
} heroBuff_t;
heroabilitystatus_t *S_HeroBuff(edict_t *target, heroBuff_t const *buff); /* s_garek.c; NULL when the unit has no room */

bool S_SoulLanternEnd(edict_t *caster, uint32_t code); /* s_anya.c; false when none burns */

/* The thinkers a saved game holds (g_save.c). */
void cleave_think(edict_t *strike);
void ram_think(edict_t *dash);
void lantern_think(edict_t *tether);

#endif
