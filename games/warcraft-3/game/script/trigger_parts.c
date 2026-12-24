/* trigger_parts.c: an action or condition of a trigger is known in a save by its trigger and its place in the list, so
 * that a script can still take it off after a load. */

#include "script/trigger_parts.h"
#include "script/handle_ids.h"

/* Both kinds of list are the same but for their names, as the save's own code for them has it. */
_Static_assert(sizeof(gTriggerAction_t) == sizeof(gTriggerCondition_t) &&
               offsetof(gTriggerAction_t, next) == offsetof(gTriggerCondition_t, next), "one walk for both");

static gTriggerAction_t *trigger_parts(cstring_t type, trigger_t const *trigger) {
    return !strcmp(type, "triggeraction") ? trigger->actions : (gTriggerAction_t *)trigger->conditions;
}

bool G_TriggerPartNumbersValid(trigger_t const *trigger) {
    FOR_EACH_LIST(gTriggerAction_t const, item, trigger->actions)
        if (item->script_id && !G_JassObjectIdValid(item->script_id)) return false;
    FOR_EACH_LIST(gTriggerCondition_t const, item, trigger->conditions)
        if (item->script_id && !G_JassObjectIdValid(item->script_id)) return false;
    return true;
}

bool G_TriggerPartId(cstring_t type, void const *part, uint32_t *id) {
    FOR_LOOP(i, level.num_triggers) {
        uint32_t place = 0;
        FOR_EACH_LIST(gTriggerAction_t const, item, trigger_parts(type, level.triggers + i)) {
            if (item == part) {
                *id = place * MAX_TRIGGERS + i;
                return place < UINT32_MAX / MAX_TRIGGERS;
            }
            place++;
        }
    }
    return false;
}

void *G_TriggerPartById(cstring_t type, uint32_t id) {
    uint32_t place = id / MAX_TRIGGERS;
    if (id % MAX_TRIGGERS >= level.num_triggers) return NULL;
    gTriggerAction_t *item = trigger_parts(type, level.triggers + id % MAX_TRIGGERS);
    while (item && place--) item = item->next;
    return item;
}
