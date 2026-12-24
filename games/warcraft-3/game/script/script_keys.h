#ifndef WC3_SCRIPT_KEYS_H
#define WC3_SCRIPT_KEYS_H

#include "../g_local.h"

/* common.j's oskeytype is a Windows virtual-key code; METAKEY_* are these bits. */
#define SCRIPT_KEYS 256
enum { SCRIPT_META_SHIFT = 1, SCRIPT_META_CTRL = 2, SCRIPT_META_ALT = 4, SCRIPT_META_WINDOWS = 8 };

/* BlzTriggerRegisterPlayerKeyEvent's registration; the caller gives it its trigger. */
event_t *G_ScriptKeyListen(uint32_t player, uint32_t key, uint32_t meta, bool down);
/* What BlzIsKeyPressed and BlzIsMetaKeyPressed answer for one player, whose client reports its keys from then on. */
bool G_ScriptKeyHeld(uint32_t player, uint32_t key);
uint32_t G_ScriptMetaKeys(uint32_t player);
/* A new map or a loaded game: nothing is held. */
void G_ResetScriptKeys(uint32_t player);
/* A client's `key <code> <1|0>`. */
void CMD_ScriptKey(edict_t *ent, uint32_t argc, cstring_t argv[]);

#endif
