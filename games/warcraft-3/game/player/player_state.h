#ifndef WC3_PLAYER_STATE_H
#define WC3_PLAYER_STATE_H

#include "common/common.h"

bool G_PlayerCanControl(uint32_t viewer, uint32_t owner);

/* These two script states express the tax. Player snapshots and income logic store the retained share. */
static inline bool G_PlayerStateIsUpkeep(uint32_t state) {
    return state == PLAYERSTATE_GOLD_UPKEEP_RATE || state == PLAYERSTATE_LUMBER_UPKEEP_RATE;
}

#endif
