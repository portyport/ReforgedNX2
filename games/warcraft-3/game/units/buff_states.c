/*
 * buff_states.c -- what a stock buff does to its unit by its rawcode alone.
 *
 * Legacy Warcraft buff identities provide their categorical contributions even when applied by the old
 * unit_addtimedstatus() API. unit_hasstatusstate (m_unit.c) adds them to the slot's own state_mask, so movement and
 * spell consumers need no rawcode checks. The explicit state_mask remains available for custom/app-authored states.
 */
#include "g_local.h"
#include "units/buff_states.h"

uint32_t G_BuffStates(uint32_t code) {
    switch (code) {
    case MAKEFOURCC('B','s','t','u'):
    case MAKEFOURCC('B','s','t','a'):
    case MAKEFOURCC('B','p','o','s'):
    case MAKEFOURCC('B','U','i','m'): /* Impale; stun persists after the 1s lift */
    case MAKEFOURCC('B','c','y','c'): /* Cyclone's two and Aerial Shackles. Fix (#3179, #2139): a script read a unit in */
    case MAKEFOURCC('B','c','y','2'): /* one or the other as idle, and its own order was gone. 1.29.2 holds it as under a */
    case MAKEFOURCC('B','m','l','t'): /* Storm Bolt (hold-keeps-order.j, net-on-errands.j) */
        return WC3_STATUS_STATE_STUNNED;
    case MAKEFOURCC('B','U','s','l'):
        return WC3_STATUS_STATE_STUNNED | WC3_STATUS_STATE_SLEEPING;
    case MAKEFOURCC('B','N','s','i'):
    case MAKEFOURCC('B','N','s','o'):
        return WC3_STATUS_STATE_SILENCED;
    case MAKEFOURCC('B','E','e','r'):
    case MAKEFOURCC('B','e','n','s'):
    case MAKEFOURCC('B','e','n','a'):
    case MAKEFOURCC('B','e','n','g'):
    case MAKEFOURCC('B','w','e','a'):
    case MAKEFOURCC('B','w','e','b'):
        return WC3_STATUS_STATE_ROOTED;
    case MAKEFOURCC('B','H','b','n'):
        return WC3_STATUS_STATE_ETHEREAL;
    case MAKEFOURCC('B','H','d','s'):
        /* Divine Shield answers spell targeting as spell immunity: 1.29.2 refused Abolish Magic and an enemy's
         * Death Coil on it as on an Avatar, and took them on a unit SetUnitInvulnerable or a potion made
         * invulnerable (spell-immunity.md). It was invulnerability alone (issue #660). */
        return WC3_STATUS_STATE_INVULNERABLE | WC3_STATUS_STATE_MAGIC_IMMUNE;
    case MAKEFOURCC('B','O','v','d'): /* Big Bad Voodoo invulnerability */
    case MAKEFOURCC('B','U','s','p'): /* Sleep's DataA grace (SleepPause; was BUst before #2156) */
    case MAKEFOURCC('B','v','u','l'): /* Item Invulnerability */
        return WC3_STATUS_STATE_INVULNERABLE;
    case MAKEFOURCC('B','H','a','v'):
    case MAKEFOURCC('B','O','w','w'): /* Bladestorm spell immunity */
    case MAKEFOURCC('B','a','m','s'):
    case MAKEFOURCC('B','u','n','s'):
        return WC3_STATUS_STATE_MAGIC_IMMUNE;
    default:
        return 0;
    }
}
