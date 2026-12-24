#ifndef script_handle_ids_h
#define script_handle_ids_h

#include "g_local.h"
#include "script/handle_reuse.h"

#define JASS_OBJECT_ID_FIRST (HASHTABLE_HANDLE_ID_BASE + 1) // 1.29.2's first; Blizzard.j's globals take 1..7 (#2897)
#define JASS_OBJECT_ID_PLACED UINT32_MAX // script_id of a map placement until G_NumberPlacedObjects

void G_NumberPlacedObjects(void);
uint32_t G_NewJassOwnedId(jass_t *j, cstring_t type);
uint32_t G_JassHostObjectId(handle_t value, cstring_t type);
uint32_t *G_JassNumberSlot(handle_t value, cstring_t type);
uint32_t G_JassTimerTriggerSerial(handle_t value, cstring_t type);
uint32_t *G_FogModifierScriptId(handle_t value);
bool G_JassObjectIdValid(uint32_t id);
bool G_SavedObjectIdsValid(void);
uint32_t G_JassFallbackId(uint32_t hash);
int32_t G_JassTextTagId(texttag_t const *tag);
bool G_JassIsZeroHandle(handle_t value);

#endif
