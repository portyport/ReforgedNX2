#ifndef BOT_SPAWN_GUARD_H
#define BOT_SPAWN_GUARD_H

#include "g_local.h"

#define GUARD_RETURN_RADIUS 81.0f // world units; sleep-return.j gives a Footman no order at 81, Attack at 82

/* Resume an unscripted computer guard's attack-move after Sleep expires. */
void G_BotWakeGuard(edict_t *unit);
bool G_BotFleeGuard(edict_t *unit, edict_t const *attacker);
bool G_BotGuardRemoved(edict_t const *unit); // RemoveGuardPosition took the post of this computer's unit
void G_BotGuardBack(edict_t *unit); // its order is over: an attack back to its post on the next frame

#endif
