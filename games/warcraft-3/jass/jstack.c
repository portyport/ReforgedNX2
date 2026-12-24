#include "jstate.h"

/* A native may hold a value pointer while it calls back into JASS. Resizing the index leaves slots in place. */
static void jass_stack_resize_index(jass_t *j, uint32_t capacity) {
    jassVar_t **pages = jass_alloc(capacity * sizeof(*pages));
    if (j->stack_pages_used) memcpy(pages, j->stack_pages, j->stack_pages_used * sizeof(*pages));
    SAFE_DELETE(j->stack_pages, jass_free);
    j->stack_pages = pages;
    j->stack_pages_capacity = capacity;
}

static void jass_stack_addpage(jass_t *j) {
    if (j->stack_pages_used == j->stack_pages_capacity)
        jass_stack_resize_index(j, MAX(4u, 2 * j->stack_pages_capacity));
    j->stack_pages[j->stack_pages_used++] = jass_alloc(BZ_JASS_STACK_PAGE * sizeof(jassVar_t));
}

jassVar_t *jass_stack_push(jass_t *j) {
    if (j->num_stack >= BZ_JASS_STACK_LIMIT) jass_rterror(j, "stack overflow");
    if (j->num_stack / BZ_JASS_STACK_PAGE == j->stack_pages_used) jass_stack_addpage(j);
    jassVar_t *slot = jass_slot(j, j->num_stack++);
    memset(slot, 0, sizeof(*slot));
    return slot;
}

void jass_stack_trim(jass_t *j, uint32_t keep) {
    uint32_t const pages = (keep + BZ_JASS_STACK_PAGE - 1) / BZ_JASS_STACK_PAGE;
    while (j->stack_pages_used > pages) jass_free(j->stack_pages[--j->stack_pages_used]);
    if (!j->stack_pages_used) {
        SAFE_DELETE(j->stack_pages, jass_free);
        j->stack_pages_capacity = 0;
    } else if (j->stack_pages_capacity > 4 && pages <= j->stack_pages_capacity / 4) {
        jass_stack_resize_index(j, MAX(4u, 2 * pages));
    }
}
