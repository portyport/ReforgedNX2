#include "units/hero_ability_delete.h"
#include "skills/s_skills.h"

bool G_DeleteHeroAbility(edict_t *unit, uint32_t code) {
    if (!unit || !code) return false;
    uint32_t const owned_base = S_EngineeringOwnedBase(unit, code);
    uint32_t const remove_code = owned_base ? owned_base : code;
    bool const installed = G_ActorHasSkill(unit, GetClassName(remove_code));
    if (installed && !G_ActorRemoveSkill(unit, remove_code)) return false;

    FOR_LOOP(i, unit->unit_state ? MAX_HERO_ABILITIES : 0) {
        heroability_t *rank = unit->unit_state->ranks + i;
        if (!rank->level) continue;
        if (rank->code != remove_code && S_EngineeringResolve(unit, rank->code) != code) continue;
        if (!installed) {
            S_DisableAbility(unit, code);
            S_SpellForgetUnitCooldowns(unit, rank->code);
        }
        /* Remove the learned rank while leaving the authored learn list and points intact. */
        *rank = (heroability_t){0};
        if (S_EngineeringIsContainerOrUpgrade(code) || S_EngineeringIsContainerOrUpgrade(remove_code))
            S_EngineeringOnChanged(unit);
        S_AuraProviderOwnershipChanged(unit);
        G_InvalidateUnitInfoPanel(unit);
        G_InvalidateUnitCommands(unit);
        return true;
    }
    return installed;
}
