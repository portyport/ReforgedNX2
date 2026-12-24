#ifndef units_unit_model_h
#define units_unit_model_h

#include "g_local.h"

/* The registered model of a unit type (G_RegisterModel's index) in the edition played, its model version where the
 * data has one (#2991, docs/games/warcraft-3/unit-model-versions.md); 0 when its row names none. A unit, its build
 * cursor and site, a morph's form, a speaker's portrait and a loaded game all take their model from here. */
int G_UnitModel(UnitUI_t const *ui);

#endif
