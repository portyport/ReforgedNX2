/* Map script turns. Keep deadlines in game milliseconds so a snapshot still carries the remaining
 * time. Neither pausing the world nor a speed change should change the requested real duration. */
#include "jstate.h"

/* SetGameSpeed changes the pace of the next server frame. The current frame, including a wait
 * issued by the same callback, is still being dispatched in its original units. */
uint32_t jass_waitstep(jass_t *j) { return jass_getroot(j)->wait_step; }

/* A change of pace applies only to the part of an outstanding wait that has not elapsed yet. */
static void wait_rescale(jass_t *j, uint32_t start, uint32_t old, uint32_t step) {
    FOR_EACH_LIST(jasscoroutine_t, co, j->coroutines) {
        if (!co->timed || co->wake_time <= start) continue;
        uint64_t const left = (uint64_t)(co->wake_time - start) * step;
        co->wake_time = start + MIN((left + old - 1) / old, UINT32_MAX - start);
    }
}

/* Return the offset of the next script turn. A dialog answer starts another turn's worth of
 * script time at the button event. Keep that phase on later frames and through speed changes. */
uint32_t jass_waitframe(jass_t *j, uint32_t start, uint32_t step, uint32_t answer) {
    uint32_t const old = j->wait_step ? j->wait_step : step;
    uint32_t next = old - (start % old + old - j->wait_phase) % old;
    if (old != step) {
        wait_rescale(j, start, old, step);
        next = (next * step + old - 1) / old;
    }
    if (answer) next = answer + step;
    j->wait_step = step;
    j->wait_phase = (start % step + next) % step;
    return next;
}

/* A pause can stop the countdowns partway through the frame. Exclude exactly that unspent time
 * from the absolute deadlines too, so no sleeper pays for the tail of the frame twice. */
void jass_freezewaits(jass_t *j, uint32_t unused) {
    if (!unused) return;
    j->wait_phase = (j->wait_phase + unused) % j->wait_step;
    FOR_EACH_LIST(jasscoroutine_t, co, j->coroutines)
        if (co->timed) co->wake_time += MIN(UINT32_MAX - co->wake_time, unused);
}

/* Merge in deadline order. Equal deadlines retain sleep order, including across a save. A modal
 * release unwinds the original requests in reverse order even when their deadlines differed. */
static jasscoroutine_t *wait_sort(jasscoroutine_t *a, bool release) {
    if (!a || !a->next) return a;
    jasscoroutine_t *mid = a, *head = NULL, **tail = &head;
    for (jasscoroutine_t *p = a->next; p && p->next; p = p->next->next) mid = mid->next;
    jasscoroutine_t *b = mid->next;
    mid->next = NULL;
    a = wait_sort(a, release);
    b = wait_sort(b, release);
    while (a && b) {
        bool const take = release ? a->crossing > b->crossing : a->wake_time <= b->wake_time;
        jasscoroutine_t **first = take ? &a : &b;
        *tail = *first;
        *first = (*first)->next;
        tail = &(*tail)->next;
    }
    *tail = a ? a : b;
    return head;
}

/* Take this turn's batch before running any code so a new child cannot consume a previous delta.
 * Sort before subtracting elapsed pause time, which can collapse several deadlines to zero. */
static jasscoroutine_t *wait_batch(jass_t *j, uint32_t at, uint32_t paused, uint32_t opening) {
    jasscoroutine_t *ready = NULL, **tail = &ready, **link = &j->coroutines, *prev = NULL;
    bool sorted = true;
    uint32_t last = 0, order = 0;
    while (*link) {
        jasscoroutine_t *co = *link;
        co->crossing = 0;
        if (!co->done && (!co->timed || co->wake_time > (uint64_t)at + paused || co->wake_run > j->runs)) {
            if (co->timed && paused) co->wake_time -= MIN(co->wake_time, paused);
            prev = co;
            link = &co->next;
            continue;
        }
        *link = co->next;
        if (co->done) {
            jass_free_coroutine(co);
            continue;
        }
        if (opening && co->wake_time >= opening - 1) co->crossing = ++order;
        if (co->wake_time < last) sorted = false;
        last = co->wake_time;
        *tail = co;
        tail = &co->next;
    }
    j->coroutine_tail = prev;
    *tail = NULL;
    return sorted ? ready : wait_sort(ready, false);
}

/* Restore the batch to the VM list before any event context or object lifetime checks see it. */
static jasscoroutine_t *wait_prepend(jass_t *j, jasscoroutine_t *ready) {
    jasscoroutine_t *last = ready;
    while (last->next) last = last->next;
    last->next = j->coroutines;
    j->coroutines = ready;
    if (!j->coroutine_tail) j->coroutine_tail = last;
    return last;
}

/* The running thread is its state's: the one that asks counts too. */
bool jass_triggerruns(jass_t *j, trigger_t const *trigger) {
    jasscoroutine_t const *const running = jass_getroot(j)->current_coroutine;
    if (!trigger) return false;
    if (running && !running->done && running->state->context.trigger == trigger) return true;
    FOR_EACH_LIST(jasscoroutine_t const, co, jass_getroot(j)->coroutines)
        if (!co->done && co->state->context.trigger == trigger) return true;
    return false;
}

/* Ended threads are freed on the next turn, so a walk of the list that called this goes on. */
void jass_interrupttrigger(jass_t *j, trigger_t const *trigger) {
    jasscoroutine_t const *const running = jass_getroot(j)->current_coroutine;
    FOR_EACH_LIST(jasscoroutine_t, co, jass_getroot(j)->coroutines) {
        if (!trigger || co == running || co->done || !co->yielded || co->state->context.trigger != trigger) continue;
        jass_endthread(co);
        co->wake_time = 0;
    }
}

/* A pending wake can finish a partial turn when a dialog opens. A zero wait created at display
 * cannot do that. In the paired control a wait due at 4.960 pulled the 5.000 choice forward. */
static bool wait_overdue(jass_t const *j, uint32_t opened) {
    FOR_EACH_LIST(jasscoroutine_t const, co, j->coroutines)
        if (co->timed && !co->done && co->wake_time < opened && co->wake_run <= j->runs) return true;
    return false;
}

/* Return whether this turn ran, including an idle turn. The next wait belongs behind any children
 * that yielded during this slice, even on a later tie. */
bool jass_runwaits(jass_t *j, uint32_t at, uint32_t paused, uint32_t opening) {
    if (opening && at >= opening && at - (opening - 1) < j->wait_step && !wait_overdue(j, opening - 1))
        return false;
    jasscoroutine_t *ready = wait_batch(j, at, paused, opening);
    if (!ready) return true;
    jasscoroutine_t *last = wait_prepend(j, ready);
    while (true) {
        jasscoroutine_t *co = j->coroutines;
        bool const end = co == last;
        if (paused) co->wake_time = at;
        jass_resume(j, co);
        j->coroutines = co->next;
        if (j->coroutine_tail == co) j->coroutine_tail = NULL;
        if (co->done) jass_free_coroutine(co);
        else {
            if (j->coroutine_tail) j->coroutine_tail->next = co;
            else j->coroutines = co;
            j->coroutine_tail = co;
            co->next = NULL;
        }
        if (end || j->halt_events) break;
    }
    j->runs++;
    return true;
}

/* On the turn that accepts a modal pause, only wakes crossing its opening get a second delivery
 * when play continues. The old deadline distinguishes them from children started on that same turn. */
void jass_waitboundary(jass_t *j, uint32_t at) {
    jasscoroutine_t **link = &j->coroutines, *prev = NULL, *resume = NULL;
    while (*link) {
        jasscoroutine_t *co = *link;
        if (!co->timed || !co->crossing) {
            prev = co;
            link = &co->next;
            continue;
        }
        *link = co->next;
        co->wake_time = at;
        co->next = resume;
        resume = co;
    }
    j->coroutine_tail = prev;
    if (resume) wait_prepend(j, wait_sort(resume, true));
}
