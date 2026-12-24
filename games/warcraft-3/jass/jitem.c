/* A native can push the same item independently in a pickup action and in the map script.
 * Index each such light handle once. Copies already share its jassref_t, including sleeping locals. */
#include "game/g_local.h"
#include "jstate.h"

#define BZ_JASS_ITEM_BUCKETS 256

struct jass_item_ref {
    jassref_t ref;
    handle_t value;
    jassItemRef_t *next, **prev;
};

jassref_t *jass_lightref(jass_t *j, handle_t value, jassref_t ref) {
    ref.light = true;
    if (!ref.serial || !ref.type || strcmp(ref.type->name, "item")) {
        jassref_t *plain = jass_alloc(sizeof(*plain));
        if (plain) *plain = ref;
        return plain;
    }
    jass_t *root = jass_getroot(j);
    if (!root->items) root->items = jass_alloc(BZ_JASS_ITEM_BUCKETS * sizeof(*root->items));
    if (!root->items) return NULL;
    jassItemRef_t **head = &root->items[ref.serial % BZ_JASS_ITEM_BUCKETS];
    jassItemRef_t *entry = jass_alloc(sizeof(*entry));
    if (!entry) return NULL;
    ref.tracked_item = true;
    *entry = MAKE(jassItemRef_t, .ref = ref, .value = value, .next = *head, .prev = head);
    if (*head) (*head)->prev = &entry->next;
    *head = entry;
    return &entry->ref;
}

void jass_release_item(jassref_t *ref) {
    jassItemRef_t *entry = (jassItemRef_t *)ref;
    *entry->prev = entry->next;
    if (entry->next) entry->next->prev = entry->prev;
    jass_free(entry);
}

bool jass_holds_item(jass_t *j, edict_t const *item) {
    jass_t *root = jass_getroot(j);
    if (!root->items) return false;
    FOR_EACH_LIST(jassItemRef_t, entry, root->items[item->serial % BZ_JASS_ITEM_BUCKETS])
        if (entry->value == item && entry->ref.serial == item->serial) return true;
    return false;
}
