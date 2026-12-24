#ifndef s_hero_aura_h
#define s_hero_aura_h

/*
 * s_hero_aura.h -- what the aura owners and their reach (s_hero_passives.c), the clocks and values (s_timed_aura.c)
 * and the aura art (s_aura_art.c: the carrier's ground pattern, the recipient's glow, its buff) share.
 */
#include "s_skills.h"

#define ID_BRILLIANCE MAKEFOURCC('A', 'H', 'a', 'b')
#define ID_DEVOTION_AURA MAKEFOURCC('A', 'H', 'a', 'd')
#define ID_UNHOLY_AURA MAKEFOURCC('A', 'U', 'a', 'u')
#define ID_ENDURANCE_AURA MAKEFOURCC('A', 'O', 'a', 'e')
#define ID_VAMPIRIC_AURA MAKEFOURCC('A', 'U', 'a', 'v')
#define ID_THORNS_AURA MAKEFOURCC('A', 'E', 'a', 'h')
#define ID_TRUESHOT_AURA MAKEFOURCC('A', 'E', 'a', 'r')
#define ID_SLOW_AURA MAKEFOURCC('A', 'a', 's', 'l')
#define ID_COMMAND_AURA MAKEFOURCC('A', 'O', 'a', 'c')
#define ID_COMMAND_AURA_CREEP MAKEFOURCC('A', 'C', 'a', 'c')
#define ID_WAR_DRUMS MAKEFOURCC('A', 'a', 'k', 'b')
#define ID_REGEN_LIFE_ORC MAKEFOURCC('A', 'o', 'a', 'r')
#define ID_REGEN_LIFE_BLIGHT MAKEFOURCC('A', 'a', 'b', 'r')
#define ID_REGEN_MANA MAKEFOURCC('A', 'a', 'r', 'm')

/* An owned aura: the actual rawcode and its rank. */
typedef struct {
    uint32_t alias;
    uint32_t level;
} auraAbilityRef_t;

/* One unit that owns an aura in this frame's provider snapshot, dead and hidden ones included. */
typedef struct {
    edict_t *source;
    auraAbilityRef_t owned[AURA_OWNED_COUNT];
} auraProvider_t;

/* The strongest regeneration aura that reaches a unit. */
typedef struct {
    float amount; /* the strongest source in reach, for the recipient art */
    float live;   /* the strongest source not on the check grid (s_regen_grid.c), for the regeneration value */
    uint32_t alias;
    uint32_t buff;
} regenerationAuraInfo_t;

/* s_hero_passives.c */
auraProvider_t const *S_AuraProviders(uint32_t *count, uint32_t *scan); /* this frame's snapshot, and which scan's */
uint32_t S_AuraBuffCode(cstring_t buff_id);                                          /* 0 for an empty BuffID */
regenerationAuraInfo_t const *S_RegenAuraInfo(edict_t *unit, auraOwnedSlot_t slot);  /* a regeneration family's */
bool S_AuraReaches(edict_t *source, edict_t *unit, abilityLevel_t const *row, bool enemy); /* Area, targs, side */
bool S_AuraAttackAllows(edict_t const *unit, auraOwnedSlot_t slot, abilityLevel_t const *row);
void S_RemoveBlightAura(edict_t *unit); /* its value, until the next 2 s snapshot */

/* s_timed_aura.c */
void S_TimedAuraOwnershipChanged(edict_t *unit, auraAbilityRef_t const owned[AURA_OWNED_COUNT]);

/* s_aura_art.c */
void S_AuraArtReset(void);
void S_AuraArtForget(void);                   /* the buffs, when the clock went back */
void S_AuraArtUnbind(uint32_t rows);          /* before a scan binds this frame's effects again */
bool S_IsAuraArtCode(uint32_t code);
void S_AuraArtBind(edict_t *effect);
bool S_TimedAuraArtStale(edict_t *unit);
void S_AuraArtUnitDied(edict_t *unit);
#ifdef BZ_TESTS
size_t S_TestAuraArtCopy(void *to); /* the bindings, for S_TestAuraScanMatchesFull; the size with NULL */
#endif

#endif
