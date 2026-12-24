/* jtable.c: what a script saves in its hashtables (InitHashtable; the natives are in game/api/api_hashtable.h).
 * An entry keeps its value as a variable does: it holds its object and that object's number, may differ per player and
 * is saved with the machine. The host kept bare pointers, so a point that no variable named any more was freed under
 * its entry, and every load walked through the whole table.
 *
 * In 1.29.2 a hashtable has one table of parents, and each parent one table of entries for every kind of value. A flush
 * frees the entries' numbers chain by chain, which decides what numbers the next objects get (#2897), so the chains
 * here fill and double as its do (hashtable-flush-order.j, docs/games/warcraft-3/hashtables.md). */

#include "jstate.h"

#define BZ_JASS_TABLE_SLOTS 4u // chains; a table's first ones, which double whenever it is full
#define BZ_JASS_TABLE_MOST 8192u // chains; no table gets more, however many nodes it has
#define BZ_JASS_TABLE_FULL 13u // nodes; a table is full when its last ones met more than these in their chains
#define BZ_JASS_TABLE_EASE 3u // nodes; every new one takes this many off that count first
#define BZ_JASS_KINDS (jasstype_handle + 1) // tables; a parent's, by JASSTYPEID, where the one of `code` stays empty

struct jass_node {
    jassNode_t *next; /* the one before it in the same chain */
    int32_t key;
};

typedef struct {
    jassNode_t node;
    uint32_t lanes; /* the players whose machines saved it */
    jassVar_t value;
} jassEntry_t;

typedef struct {
    jassNode_t node;
    jassTable_t kinds[BZ_JASS_KINDS];
} jassParent_t;

#define FOR_EACH_NODE(node, table) \
    FOR_LOOP(slot, (table)->count) FOR_EACH_LIST(jassNode_t, node, (table)->slots[slot])

/* =========================================================================
 * Chains
 * ========================================================================= */

static jassNode_t **node_slot(jassTable_t const *table, int32_t key) {
    return table->slots + ((uint32_t)key & (table->count - 1u));
}

/* What points at the node of `key`, or its chain's end when there is none. NULL for a table without chains. */
static jassNode_t **node_link(jassTable_t const *table, int32_t key) {
    jassNode_t **link = table->count ? node_slot(table, key) : NULL;
    while (link && *link && (*link)->key != key) link = &(*link)->next;
    return link;
}

static jassNode_t *node_find(jassTable_t const *table, int32_t key) {
    jassNode_t **const link = node_link(table, key);
    return link ? *link : NULL;
}

/* Every chain splits in two, and both keep its order. */
static void table_grow(jassTable_t *table) {
    uint32_t const old = table->count, count = old ? old * 2 : BZ_JASS_TABLE_SLOTS;
    jassNode_t **const slots = jass_alloc((long)(count * sizeof(*slots)));
    FOR_LOOP(i, old) {
        jassNode_t **ends[] = { slots + i, slots + old + i };
        FOR_EACH_LIST(jassNode_t, node, table->slots[i]) {
            jassNode_t ***const end = ends + (((uint32_t)node->key & old) != 0);
            **end = node, *end = &node->next;
        }
        *ends[0] = *ends[1] = NULL;
    }
    SAFE_DELETE(table->slots, jass_free);
    table->slots = slots, table->count = (uint16_t)count;
}

/* The newest comes first in a chain. The older ones it meets there count towards the next doubling. */
static void node_add(jassTable_t *table, jassNode_t *node) {
    if (!table->count) table_grow(table);
    if (table->count < BZ_JASS_TABLE_MOST) {
        table->load = MAX(table->load, BZ_JASS_TABLE_EASE) - BZ_JASS_TABLE_EASE;
        FOR_EACH_LIST(jassNode_t const, older, *node_slot(table, node->key))
            if (++table->load > BZ_JASS_TABLE_FULL) break;
        if (table->load > BZ_JASS_TABLE_FULL) table->load = 0, table_grow(table);
    }
    jassNode_t **const slot = node_slot(table, node->key);
    node->next = *slot, *slot = node;
}

static jassNode_t *node_ensure(jassTable_t *table, int32_t key, size_t size) {
    jassNode_t *node = node_find(table, key);
    if (node) return node;
    node = jass_alloc((long)size);
    node->key = key;
    node_add(table, node);
    return node;
}

static void entry_free(jassNode_t *node) {
    jass_setnull(&((jassEntry_t *)node)->value);
    jass_free(node);
}

/* `release` frees a node of this table. Their order is the one in which the entries' numbers come free. */
static void table_clear(jassTable_t *table, void (*release)(jassNode_t *node)) {
    FOR_EACH_NODE(node, table) release(node);
    SAFE_DELETE(table->slots, jass_free);
    *table = (jassTable_t){ 0 };
}

static void parent_free(jassNode_t *node) {
    FOR_LOOP(i, BZ_JASS_KINDS) table_clear(((jassParent_t *)node)->kinds + i, entry_free);
    jass_free(node);
}

/* =========================================================================
 * Hashtables
 * ========================================================================= */

static jassTable_t *table_find(jass_t *j, uint32_t table) {
    jassTables_t const *const tables = &jass_getroot(j)->tables;
    return table < ARRAY_COUNT(tables->items) ? tables->items + table : NULL;
}

static jassTable_t *table_ensure(jassTables_t *tables, uint32_t table) {
    if (table >= ARRAY_COUNT(tables->items)) {
        uint32_t const count = MAX(table + 1, 2 * ARRAY_COUNT(tables->items));
        jassTable_t *const items = jass_alloc((long)(count * sizeof(*items)));
        if (tables->items) memcpy(items, tables->items, ARRAY_COUNT(tables->items) * sizeof(*items));
        SAFE_DELETE(tables->items, jass_free);
        tables->items = items, ARRAY_COUNT(tables->items) = count;
    }
    return tables->items + table;
}

/* What points at the entry of `key`, or at none. NULL when its parent has no entries of that kind. */
static jassNode_t **entry_link(jass_t *j, jassKey_t key) {
    jassTable_t const *const table = table_find(j, key.table);
    jassParent_t const *const parent = table ? (jassParent_t *)node_find(table, key.parent) : NULL;
    return parent ? node_link(parent->kinds + key.type, key.child) : NULL;
}

static jassEntry_t *entry_find(jass_t *j, jassKey_t key) {
    jassNode_t **const link = entry_link(j, key);
    return link ? (jassEntry_t *)*link : NULL;
}

/* The player whose machine alone runs this call, -1 when every machine does. A native that ran once per player has
 * lost nothing then, as each kept its own (jass_callperplayer). */
static int32_t table_lane(jass_t *j) {
    jassLaneIds_t *const call = jass_getroot(j)->lane_ids;
    if (call) call->kept = true;
    return jass_currentlane();
}

/* The kind of the key converts the value, as a variable of that type does: SaveReal takes an integer. */
void jass_tablesave(jass_t *j, jassKey_t key, int index) {
    int32_t const lane = table_lane(j);
    jassTable_t *const table = table_ensure(&jass_getroot(j)->tables, key.table);
    jassParent_t *const parent = (jassParent_t *)node_ensure(table, key.parent, sizeof(*parent));
    jassEntry_t *const entry = (jassEntry_t *)node_ensure(parent->kinds + key.type, key.child, sizeof(*entry));
    entry->value.type = &jass_types[key.type];
    entry->lanes |= lane < 0 ? BZ_JASS_ALL_LANES : 1u << lane;
    jass_assign(j, &entry->value, jass_stackvalue(j, index), true);
}

/* 1.29.2 gives null for an entry whose object is gone, though the entry stays, and for an object of another type. */
static void answer_handle(jass_t *j, jassVar_t *value, cstring_t type) {
    jassType_t const *const own = value->ref ? value->ref->type : NULL;
    if (value->lanes) FOR_LOOP(k, BZ_JASS_LANES) answer_handle(j, &value->lanes[k], type);
    else if (value->value && !jass_objectgone(value) && (!own || jass_handletypeis(j, own->name, type))) {
        value->type = own ? own : jass_findtype(j, type);
        return;
    } else jass_setnull(value);
    value->type = jass_findtype(j, type);
}

bool jass_tableload(jass_t *j, jassKey_t key, cstring_t type) {
    jassEntry_t const *const entry = entry_find(j, key);
    if (!entry) return false;
    jass_pushvalue(j, &entry->value);
    if (key.type == jasstype_handle) answer_handle(j, jass_stackvalue(j, -1), type);
    return true;
}

uint32_t jass_tablehas(jass_t *j, jassKey_t key) {
    jassEntry_t const *const entry = entry_find(j, key);
    int32_t const lane = jass_currentlane();
    uint32_t const lanes = entry ? entry->lanes : 0;
    return lane < 0 ? jass_pushmask(j, lanes) : jass_pushboolean(j, lanes >> lane & 1);
}

/* One machine lets go of its own value. */
static void entry_forget(jass_t *j, jassEntry_t *entry, uint32_t lane) {
    jassVar_t const none = { .type = entry->value.type };
    entry->lanes &= ~(1u << lane);
    jass_assign(j, &entry->value, &none, true);
}

void jass_tableremove(jass_t *j, jassKey_t key) {
    jassNode_t **const link = entry_link(j, key), *const node = link ? *link : NULL;
    int32_t const lane = table_lane(j);
    if (!node) return;
    if (lane >= 0) { entry_forget(j, (jassEntry_t *)node, lane); return; }
    *link = node->next;
    entry_free(node);
}

/* An emptied parent keeps its place in the order. This is what ends one. */
void jass_tableflushparent(jass_t *j, uint32_t table, int32_t parent) {
    jassTable_t const *const parents = table_find(j, table);
    jassNode_t **const link = parents ? node_link(parents, parent) : NULL, *const node = link ? *link : NULL;
    int32_t const lane = table_lane(j);
    if (!node) return;
    if (lane >= 0) {
        FOR_LOOP(i, BZ_JASS_KINDS)
            FOR_EACH_NODE(entry, ((jassParent_t *)node)->kinds + i) entry_forget(j, (jassEntry_t *)entry, lane);
        return;
    }
    *link = node->next;
    parent_free(node);
}

void jass_tableflush(jass_t *j, uint32_t table) {
    jassTable_t *const parents = table_find(j, table);
    if (parents) table_clear(parents, parent_free);
}

void jass_freetables(jassTables_t *tables) {
    FOR_EACH_ARRAY(jassTable_t, table, tables->items) table_clear(table, parent_free);
    SAFE_DELETE(tables->items, jass_free);
    *tables = (jassTables_t){ 0 };
}

/* =========================================================================
 * Saves: every table as its chains and their nodes in order, which a flush after the load still depends on
 * ========================================================================= */

static bool table_writehead(jassSnapshot_t *snapshot, jassTable_t *table) {
    uint32_t nodes = 0;
    FOR_EACH_NODE(node, table) nodes++;
    return jass_snapshot_io(snapshot, &table->count, sizeof(table->count)) &&
        jass_snapshot_io(snapshot, &table->load, sizeof(table->load)) &&
        jass_snapshot_io(snapshot, &nodes, sizeof(nodes));
}

static bool parent_write(jass_t *root, jassSnapshot_t *snapshot, jassParent_t *parent) {
    if (!jass_snapshot_io(snapshot, &parent->node.key, sizeof(parent->node.key))) return false;
    FOR_LOOP(i, BZ_JASS_KINDS) {
        if (!table_writehead(snapshot, parent->kinds + i)) return false;
        FOR_EACH_NODE(node, parent->kinds + i) {
            jassEntry_t *const entry = (jassEntry_t *)node;
            if (jass_snapshot_io(snapshot, &node->key, sizeof(node->key)) &&
                jass_snapshot_io(snapshot, &entry->lanes, sizeof(entry->lanes)) &&
                jass_snapshot_writevar(root, snapshot, &entry->value)) continue;
            fprintf(stderr, "JASS snapshot: hashtable entry %d, %d could not be saved\n",
                    (int)parent->node.key, (int)node->key);
            return false;
        }
    }
    return true;
}

bool jass_snapshot_writetables(jass_t *root, jassSnapshot_t *snapshot) {
    jassTables_t *const tables = &root->tables;
    if (!jass_snapshot_io(snapshot, &ARRAY_COUNT(tables->items), sizeof(ARRAY_COUNT(tables->items)))) return false;
    FOR_EACH_ARRAY(jassTable_t, table, tables->items) {
        if (!table_writehead(snapshot, table)) return false;
        FOR_EACH_NODE(node, table) if (!parent_write(root, snapshot, (jassParent_t *)node)) return false;
    }
    return true;
}

static bool table_readhead(jassSnapshot_t *snapshot, jassTable_t *table, uint32_t *nodes) {
    jassTable_t head = { 0 };
    if (!jass_snapshot_io(snapshot, &head.count, sizeof(head.count)) ||
        !jass_snapshot_io(snapshot, &head.load, sizeof(head.load)) ||
        !jass_snapshot_io(snapshot, nodes, sizeof(*nodes)) ||
        head.count & (head.count - 1) || head.count > BZ_JASS_TABLE_MOST || head.load > BZ_JASS_TABLE_FULL ||
        (*nodes && !head.count)) return false;
    if (head.count) head.slots = jass_alloc((long)(head.count * sizeof(*head.slots)));
    *table = head;
    return true;
}

/* The next node, at its chain's end. NULL for a key that is there already. */
static jassNode_t *node_read(jassSnapshot_t *snapshot, jassTable_t *table, size_t size) {
    int32_t key;
    jassNode_t **const link = jass_snapshot_io(snapshot, &key, sizeof(key)) ? node_link(table, key) : NULL;
    if (!link || *link) return NULL;
    *link = jass_alloc((long)size);
    (*link)->key = key;
    return *link;
}

static bool parent_read(jass_t *root, jassSnapshot_t *snapshot, jassParent_t *parent) {
    uint32_t nodes;
    FOR_LOOP(i, BZ_JASS_KINDS) {
        if (!table_readhead(snapshot, parent->kinds + i, &nodes)) return false;
        FOR_LOOP(n, nodes) {
            jassEntry_t *const entry = (jassEntry_t *)node_read(snapshot, parent->kinds + i, sizeof(*entry));
            if (!entry || !jass_snapshot_io(snapshot, &entry->lanes, sizeof(entry->lanes)) ||
                !jass_snapshot_readvar(root, snapshot, &entry->value) ||
                jass_getvarbasetype(&entry->value) != i) return false;
        }
    }
    return true;
}

/* Into `tables`, which the caller frees when this fails. Only a hashtable that the host has can hold anything. */
bool jass_snapshot_readtables(jass_t *root, jassSnapshot_t *snapshot, jassTables_t *tables) {
    uint32_t count, nodes;
    if (!jass_snapshot_io(snapshot, &count, sizeof(count))) return false;
    FOR_LOOP(i, count) {
        jassTable_t *const table = table_ensure(tables, i);
        if (!table_readhead(snapshot, table, &nodes) ||
            (nodes && (!jass_host.LoadHandle || !jass_host.LoadHandle("hashtable", i)))) return false;
        FOR_LOOP(n, nodes) {
            jassParent_t *const parent = (jassParent_t *)node_read(snapshot, table, sizeof(*parent));
            if (!parent || !parent_read(root, snapshot, parent)) return false;
        }
    }
    return true;
}
