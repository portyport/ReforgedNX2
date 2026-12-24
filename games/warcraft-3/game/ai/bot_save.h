#ifndef BOT_SAVE_H
#define BOT_SAVE_H

#include "g_local.h"
#include "jass/jass.h"

bool G_BotLoadProgram(bot_t *bot, bool restoring);
bool G_BotSnapshot(jassSnapshot_t *stream, bool reading);

#endif
