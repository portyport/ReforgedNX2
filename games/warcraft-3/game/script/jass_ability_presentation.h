#ifndef G_JASS_ABILITY_PRESENTATION_H
#define G_JASS_ABILITY_PRESENTATION_H

#include <stdint.h>

typedef enum {
    ABILITY_TIP, ABILITY_EXTENDED_TIP,
    ABILITY_ACTIVE_TIP, ABILITY_ACTIVE_EXTENDED_TIP,
    ABILITY_RESEARCH_TIP, ABILITY_RESEARCH_EXTENDED_TIP,
    ABILITY_ICON, ABILITY_ACTIVE_ICON,
} abilityTextField_t;

typedef enum {
    ABILITY_POS_X, ABILITY_POS_Y, ABILITY_ACTIVE_POS_X, ABILITY_ACTIVE_POS_Y,
} abilityPositionField_t;

char const *G_AbilityTextKey(abilityTextField_t field);
char const *G_AbilityTextOverride(uint32_t code, int32_t rank, abilityTextField_t field);
void G_SetAbilityTextOverride(uint32_t code, int32_t rank, abilityTextField_t field, char const *text);
int32_t G_AbilityPositionOverride(uint32_t code, abilityPositionField_t field);
void G_SetAbilityPositionOverride(uint32_t code, abilityPositionField_t field, int32_t value);
void G_ClearAbilityPresentationOverrides(void);

#endif
