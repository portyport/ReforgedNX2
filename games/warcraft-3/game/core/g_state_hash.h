/*
 * g_state_hash.h - one number for the simulation's state after a game frame, to prove two runs played the same game
 * (core/g_state_hash.c, docs/games/warcraft-3/server-tick.md#same-game-every-run).
 */
#ifndef G_STATE_HASH_H
#define G_STATE_HASH_H

#include <stdint.h>

struct edict_s;

uint32_t G_RunSeed(void); /* the seed a run starts with: the clock's, or the one `wc3_seed` names */
uint64_t G_RandomState(void); /* G_Rand's state (g_utils.c), which every later draw follows from */
uint64_t G_StateHashEdict(struct edict_s const *ent);
uint64_t G_StateHashWorld(void);
void G_StateHashFrame(void);

#endif
