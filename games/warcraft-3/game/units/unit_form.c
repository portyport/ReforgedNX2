#include "units/unit_form.h"
#include "units/upgrade_effect.h"

/* #1890. A trained caster's pool shrinks to its untrained size and grows again.
 * 1.29.2 rounds each change separately (at 3:2, 48.89 -> 33 -> 50). Ordinary
 * form changes and temporary overcharge keep their fractional share. */
float G_FormMana(edict_t const *unit, edictStat_t old, float training) {
    float const max = unit->mana.max_value;
    float const base = old.max_value - training;
    if (training > 0 && base > 0 && old.value <= old.max_value && max == old.max_value &&
        G_UnitUpgradeEffectBonus(unit, ID_UPGRADE_EFFECT_MAX_MANA) == training) {
        float const untrained = roundf(old.value * base / old.max_value);
        return MIN(max, MAX(0.0f, roundf(untrained * max / base)));
    }
    float const ratio = old.max_value > 0 ? old.value / old.max_value : 0.0f;
    return MIN(WC3_MANA_OVERCHARGE_LIMIT * max, MAX(0.0f, max * ratio));
}
