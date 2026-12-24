/* jnumber.c: what the script machine holds of the numbers GetHandleId gives (#2897). 1.29.2 gives the number of an
 * object that is gone to the next one it makes, once no variable is left that was set to it. A map reads its place in
 * that sequence to tell versions apart, so every value here holds its number while it lasts. jassHost_t.Numbers
 * counts; without one, handles have no numbers and none of this does anything. */

#include "jstate.h"

static jassNumber_t jass_numberof(uint32_t id) {
    return (jassNumber_t){ id, id ? jass_host.Numbers->Life(id) : 0 };
}

jassNumber_t jass_objectnumber(handle_t value, cstring_t type) {
    return jass_numberof(value && jass_host.Numbers ? jass_host.Numbers->Of(value, type) : 0);
}

/* A VM-owned object's public number. A later lane of a per-player native call reuses the number its first lane gave
 * the object of that type made in the same order, as every machine numbers its own from the same count. */
jassNumber_t jass_newnumber(jass_t *j, cstring_t type) {
    jassLaneIds_t *const lanes = jass_getroot(j)->lane_ids;
    if (!jass_host.Numbers) return jass_numberof(0);
    if (lanes && type && lanes->next < lanes->count && !strcmp(lanes->type[lanes->next], type))
        return jass_numberof(lanes->id[lanes->next++]);
    uint32_t const id = jass_host.Numbers->New(j, type);
    if (lanes && type && id && lanes->count < BZ_JASS_LANE_OBJECT_IDS) {
        lanes->type[lanes->count] = type, lanes->id[lanes->count] = id;
        lanes->next = ++lanes->count;
    }
    return jass_numberof(id);
}

static bool jass_numbered(jassVar_t const *var) {
    return var->value && var->ref && var->ref->number.id && jass_host.Numbers;
}

void jass_holdnumber(jassVar_t const *var) {
    if (jass_numbered(var)) jass_host.Numbers->Hold(var->ref->number);
}

void jass_dropnumber(jassVar_t const *var) {
    if (jass_numbered(var))
        jass_host.Numbers->Drop(var->ref->number, var->value, var->ref->type ? var->ref->type->name : NULL);
}

/* Count all a variable holds once more or once less: every player's value and every element of an array. */
void jass_countvar(jassVar_t const *var, bool hold) {
    if (var->lanes) FOR_LOOP(k, BZ_JASS_LANES) jass_countvar(&var->lanes[k], hold);
    if (var->_array) FOR_EACH_LIST(jassArray_t const, item, var->_array->items) jass_countvar(&item->value, hold);
    if (hold) jass_holdnumber(var);
    else jass_dropnumber(var);
}

/* The host knows it by the number. A handle without one goes by what it says itself. */
bool jass_objectgone(jassVar_t const *var) {
    bool const ended = var->ref && (var->ref->invalid || jass_handleended(var));
    return jass_numbered(var) ? jass_host.Numbers->Gone(var->ref->number, ended) : ended;
}

bool jass_handlelives(jass_t *j, int index) {
    jassVar_t const *const var = jass_stackvalue(j, index);
    return var->value && !jass_objectgone(var);
}

/* Condition() of one function gives one number, which its handle finds here. */
uint32_t *jass_functionnumber(jassFunc_t const *func) { return func ? &((jassFunc_t *)func)->script_id : NULL; }

static handle_t jass_answer(jasscoroutine_t const *co, uint32_t what) {
    jassContext_t const *context = &co->state->context;
    return what == JASS_HELD_TRIGGER ? (handle_t)context->trigger : (handle_t)jass_triggerunit(context);
}

void jass_holdanswer(jasscoroutine_t *co, uint32_t what, jassNumber_t number) {
    co->held[what] = number;
    jass_host.Numbers->Hold(number);
}

void jass_holdthreads(jass_t *j, handle_t object, jassNumber_t number) {
    if (!object || !number.id || !jass_host.Numbers) return;
    FOR_EACH_LIST(jasscoroutine_t, co, jass_getroot(j)->coroutines) FOR_LOOP(i, JASS_HELD_COUNT)
        if (!co->done && !co->held[i].id && jass_answer(co, i) == object) jass_holdanswer(co, i, number);
}

/* A thread started from another (ExecuteFunc, TriggerExecute) answers the same event, also after the object's end. */
void jass_inheritholds(jasscoroutine_t *co, jasscoroutine_t const *outer) {
    FOR_LOOP(i, JASS_HELD_COUNT)
        if (outer->held[i].id && jass_answer(co, i) == jass_answer(outer, i)) jass_holdanswer(co, i, outer->held[i]);
}

/* However a thread ends, its answers' numbers come free then. Harmless for one that has ended. */
void jass_endthread(jasscoroutine_t *co) {
    co->done = true;
    FOR_LOOP(i, JASS_HELD_COUNT) {
        jassNumber_t const number = co->held[i];
        co->held[i] = (jassNumber_t){ 0 };
        if (number.id && jass_host.Numbers) jass_host.Numbers->Drop(number, NULL, NULL);
    }
}
