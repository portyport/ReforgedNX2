/* g_hashtable.c: the handles that InitHashtable gives. What a script saves in one is the script machine's
 * (jass/jtable.c, docs/games/warcraft-3/hashtables.md). */

#include "g_local.h"
#include "script/handle_ids.h"

/* The slot a handle names, also after that table's flush. -1 for what is no slot. */
static int32_t hashtable_slot(hashtable_t const *table) {
    uintptr_t const offset = (uintptr_t)table - (uintptr_t)level.hashtables;
    if (offset >= sizeof(level.hashtables) || offset % sizeof(*table)) return -1;
    return (int32_t)(offset / sizeof(*table));
}

bool G_HashtableIndex(hashtable_t const *table, uint32_t *index) {
    int32_t const slot = hashtable_slot(table);
    if (slot < 0 || !table->inuse) return false;
    if (index) *index = (uint32_t)slot;
    return true;
}

/* Which of its slot's tables a handle names, 0 for what is no slot. A flushed one's gives another at once. */
uint32_t G_HashtableSerial(hashtable_t const *table) {
    if (hashtable_slot(table) < 0) return 0;
    return table->inuse ? table->serial : ~table->serial;
}

/* 1.29.2 gives a flushed table's place to the next InitHashtable. It stayed taken for the rest of the game here, so a
 * map that made one per round had none left after 256. */
hashtable_t *G_AllocHashtable(void) {
    FOR_LOOP(i, MAX_HASHTABLES) if (!level.hashtables[i].inuse) {
        hashtable_t *table = &level.hashtables[i];
        *table = (hashtable_t){
            .inuse = true, .serial = table->serial + 1, .script_id = G_AllocJassObjectId(NULL)
        };
        return table;
    }
    fprintf(stderr, "InitHashtable: hashtable registry is full (%u)\n", (unsigned)MAX_HASHTABLES);
    return NULL;
}
