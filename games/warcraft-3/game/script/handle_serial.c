/*
 * handle_serial.c - jassHost_t.HandleSerial: which lifetime of a host object a JASS handle names, so a handle to a
 * removed unit or a destroyed group never reaches what took its slot (jass_checkhandle, jassref_t.serial).
 * docs/games/warcraft-3/leak-cleanup-idioms.md#how-a-dead-handle-is-told-apart.
 */
#include "script/handle_serial.h"
#include "script/effect_handle.h"
#include "script/handle_ids.h"
#include "script/multiboard.h"

bool G_HandleIsEdict(handle_t h, uint32_t *out_id) {
    edict_t *ent = h;
    uintptr_t ptr, base;
    if (!h || !g_edicts || globals.num_edicts == 0) return false;
    ptr = (uintptr_t)ent;
    base = (uintptr_t)g_edicts;
    if (ptr < base || ptr >= base + sizeof(*g_edicts) * globals.num_edicts) return false;
    if ((ptr - base) % sizeof(*g_edicts)) return false;
    if (out_id) *out_id = (uint32_t)(ent - g_edicts);
    return true;
}

/* A freed slot answers its last serial complemented: a handle to the removed occupant ends at once, not only when
 * G_InitEdict gives the slot out again. Until then natives were handed the zeroed slot (GetOwningPlayer: Player 0). */
uint32_t G_JassHandleSerial(handle_t value, cstring_t type) {
    edict_t const *ent = value;
    ggroup_t const *group = value;
    if (G_HandleIsEdict(value, NULL)) return ent->inuse ? ent->serial : ~ent->serial;
    if (G_EffectHandleIndex(value, NULL)) return ((scriptEffect_t const *)value)->serial;
    uint32_t const object = G_JassTimerTriggerSerial(value, type);
    if (object) return object;
    uint32_t const board = G_MultiboardSerial(value); /* 0 for a destroyed board and for anything that is no board slot */
    if (board) return board;
    uint32_t const table = G_HashtableSerial(value);
    if (table) return table;
    /* G_AllocJassGroup gives a destroyed group's slot to the next CreateGroup at once; a handle that kept only the
     * pointer then added units to, and compared equal to, that next group (a trigger's stale udg_TempGroup).
     * Only a handle pushed as a group is read as one: an event id or a region token is no pointer. */
    if (!type || strcmp(type, "group") || !G_JassGroupIndex(value, NULL)) return 0;
    return group->inuse ? group->serial : ~group->serial;
}
