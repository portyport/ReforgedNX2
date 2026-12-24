#ifndef S_CHANNEL_END_H
#define S_CHANNEL_END_H

#include "../g_local.h"

/* Death can tear down the cast before the corpse is safe for callbacks.
 * Keep the response and both edict generations on the caller's stack. */
typedef struct {
    gameEvent_t event;
    uint32_t caster_serial, target_serial;
} channelEnd_t;

bool S_TakeChannelEnd(edict_t *caster, channelEnd_t *end);
uint32_t S_SpellCastsBegun(edict_t *caster); /* in their cast point or backswing; s_spell.c */
bool S_TakeWorkCast(edict_t *unit, gameEventPointParams_t *params, vec2_t *point); /* s_work_cast.c, for the above */
/* True while the original edict exists. A deferred corpse still owes its death event. */
bool S_RunChannelEnd(channelEnd_t *end);
#ifdef BZ_TESTS
/* Told of each such ENDCAST before its listeners run: it never enters the event queue the tests read. Reset per test. */
extern void (*S_TestChannelEnd)(gameEvent_t const *event);
#endif
void G_RunChannelEndScope(gameEvent_t *event);

#endif
