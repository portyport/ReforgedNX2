#ifndef BOT_RELEASE_H
#define BOT_RELEASE_H

#include "g_local.h"
#include "ai/bot_spawn_guard.h" // G_BotGuardRemoved

/* Whose a computer's unit is: a captain's, its script's or free for the engine's next pass (ai/g_bot_release.c). */
bool G_BotCaptainLeads(bot_t const *bot, botCaptainType_t type, edict_t const *unit);
bool G_BotCaptainHasUnit(bot_t const *bot, edict_t const *unit);
bool G_BotUnitFree(bot_t const *bot, edict_t const *unit); // no captain's, and not released with RemoveGuardPosition
bool G_BotWorkerBusy(edict_t const *unit); // released, hidden, repairing or on a script's order: no pass gives it work
void G_BotLeaveCaptains(edict_t const *unit);

#endif
