#ifndef units_hero_morph_h
#define units_hero_morph_h

#include "g_local.h"

/* What a Hero carries into another Hero type when it morphs (Metamorphosis, Chemical Rage, Robo-Goblin and the
 * campaign forms, #1830). G_TransformUnitType fills it with G_HeroMorphSave before it rebinds the type and hands it
 * to G_HeroMorphTake after SP_SpawnUnit; it lives on the stack for that one call and is never saved. */
typedef struct {
    doodadHero_t hero;                       // level, XP, attributes and their bonuses
    heroability_t ranks[MAX_HERO_ABILITIES]; // learned abilities and their levels
    int32_t level_attr[3];                   // the old type's level-derived strength, agility, intelligence
    float armor;                             // armor without temporary bonuses and the form's own (Robo-Goblin DataF)
} heroMorph_t;

bool G_HeroMorphSave(edict_t const *unit, heroMorph_t *out);
void G_HeroMorphTake(edict_t *unit, heroMorph_t const *in);

#endif
