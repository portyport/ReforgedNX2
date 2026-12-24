#ifndef s_timed_aura_state_h
#define s_timed_aura_state_h

#include "common/shared.h"
#include "core/component.h"

/* Distinct aura families, in lookup order; s_hero_passives.c's aura_owned_codes names each one's base rawcode.
 * The three regeneration families come first and keep their own clocks; s_timed_aura.c gives all the others. */
typedef enum {
    AURA_OWNED_LIFE_ORC,
    AURA_OWNED_LIFE_BLIGHT,
    AURA_OWNED_MANA,
    AURA_OWNED_DEVOTION,
    AURA_OWNED_UNHOLY,
    AURA_OWNED_BRILLIANCE,
    AURA_OWNED_ENDURANCE,
    AURA_OWNED_VAMPIRIC,
    AURA_OWNED_TRUESHOT,
    AURA_OWNED_THORNS,
    AURA_OWNED_COMMAND, /* AOac, and ACac, the creeps' */
    AURA_OWNED_WAR_DRUMS,
    AURA_OWNED_SLOW,
    AURA_OWNED_COUNT
} auraOwnedSlot_t;

#define AURA_TIMED_FIRST AURA_OWNED_DEVOTION // the first family of s_timed_aura.c; every later one is its too
#define AURA_CONTACTS 16 // sources in reach a unit remembers; more of them renew their help at each 0.5 s check

/* A carrier's aura clocks, one per family. */
typedef struct {
    component_t component;
    uint32_t next[AURA_OWNED_COUNT];  /* G_Time() of the family's next 0.5 s check; 0 while it is not carried */
    uint32_t last[AURA_OWNED_COUNT];  /* and of its last one, which a unit it found in reach has as its contact's seen */
    uint8_t checks[AURA_OWNED_COUNT]; /* checks made; every fourth one renews the help of units already in reach */
} timedAuraProvider_t;

/* What one family gives a unit until `expires`, whatever becomes of the source: only the source's edict_t.serial. */
typedef struct {
    uint32_t expires, serial;
    uint32_t alias, rank;
    float value[2]; /* DataA, then DataB; an attack aura's second is its Flat Bonus flag, DataD */
} timedAuraEffect_t;

/* A source's last check that found the unit in reach. */
typedef struct {
    uint32_t serial, slot, seen; /* edict_t.serial, auraOwnedSlot_t, G_Time() */
} timedAuraContact_t;

typedef struct {
    component_t component;
    timedAuraEffect_t effect[AURA_OWNED_COUNT];
    timedAuraContact_t contact[AURA_CONTACTS];
} timedAuraRecipient_t;

#endif
