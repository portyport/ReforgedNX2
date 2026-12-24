#include "g_local.h"
#include "skills/s_skills.h"
#include "units/ghost_draw.h"

/* 1.29.2 adds these units onto the scene: under them the ground only brightens and their dark texels vanish
 * (measured with ghost-units.j and ghost-two.j, #2177 and #2215). */
bool G_UnitDrawsAdditive(edict_t const *ent) {
    return ent && ent->inuse && (G_UnitIsDissipating(ent) || unit_hasstatusstate(ent, WC3_STATUS_STATE_ETHEREAL));
}

/* The owner and allies sharing vision see an invisible unit translucent (G_UnitTint), and 1.29.2 fades its
 * ground shadow with it; a SetUnitVertexColor alpha fades only the model (shadow-fade.j, #2278). */
void G_CustomizeGhostDraw(uint32_t player, edict_t const *ent, entityState_t *state) {
    bool const unit = ent->svflags & SVF_MONSTER;
    bool const sees = unit && (ent->s.player == player || G_FowPlayersShareVision(player, ent->s.player));
    SET_FLAG(state->flags, EF_ADDITIVE, unit && G_UnitDrawsAdditive(ent));
    SET_FLAG(state->flags, EF_FADE_SHADOW, sees && S_UnitHasInvisibilityState(ent));
}
