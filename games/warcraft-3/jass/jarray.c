/* jarray.c: JASS array elements found by index in one step (jassArrayTable_t in jstate.h, #1268). jdo.c owns the
 * values: it copies, snapshots and frees them through `items`, whose order this file keeps as the list's was. */

#include "jstate.h"

#define BZ_JASS_ARRAY_FIRST_BITS 3 // log2 buckets; a new table starts with 8 chains and doubles when full
#define BZ_JASS_ARRAY_HASH 0x9E3779B1u // Fibonacci multiplier: spreads counters and the return-bug ids, whose bucket
                                       // (jass_handlebucket) fixes their low bits, over every chain

static uint32_t jass_arrayslot(jassArrayTable_t const *table, uint32_t index) {
    return (index * BZ_JASS_ARRAY_HASH) >> (32 - table->bits);
}

/* Doubles the chains once there are as many elements as chains, so a chain holds about one element. */
static void jass_arraygrow(jassArrayTable_t *table) {
    jass_free(table->buckets);
    table->bits++;
    table->buckets = jass_alloc(sizeof(jassArray_t *) << table->bits);
    for (jassArray_t *item = table->items; item; item = item->next) {
        uint32_t const slot = jass_arrayslot(table, item->index);
        item->hash_next = table->buckets[slot];
        table->buckets[slot] = item;
    }
}

jassVar_t *jass_arrayfind(jassArrayTable_t const *table, uint32_t index) {
    if (!table) return NULL;
    for (jassArray_t *item = table->buckets[jass_arrayslot(table, index)]; item; item = item->hash_next)
        if (item->index == index) return &item->value;
    return NULL;
}

/* A new element takes the array's declared type and goes first in `items`, as ADD_TO_LIST put it on the list. */
jassVar_t *jass_arrayensure(jassVar_t *array, uint32_t index) {
    jassVar_t *found = jass_arrayfind(array->_array, index);
    jassArrayTable_t *table = array->_array;
    if (found) return found;
    if (!table) {
        table = array->_array = jass_alloc(sizeof(jassArrayTable_t));
        table->bits = BZ_JASS_ARRAY_FIRST_BITS;
        table->buckets = jass_alloc(sizeof(jassArray_t *) << table->bits);
    } else if (table->count >= 1u << table->bits)
        jass_arraygrow(table);
    jassArray_t *item = jass_alloc(sizeof(jassArray_t));
    uint32_t const slot = jass_arrayslot(table, index);
    item->index = index;
    item->value.type = array->type;
    item->next = table->items, table->items = item;
    item->hash_next = table->buckets[slot], table->buckets[slot] = item;
    table->count++;
    return &item->value;
}
