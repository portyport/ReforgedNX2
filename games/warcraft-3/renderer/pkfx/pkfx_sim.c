/*
 * pkfx_sim.c -- Plays effects: instances and their particles, in pools of a fixed size.
 *
 * An instance starts with one particle of the first layer. That one, as any other, may send events, and each layer an
 * event reaches starts new particles with the values it brought. So a step is: age every particle, run its layer's
 * program, take out the dead, then start what was sent, which may send more. docs/nx/popcorn.md#playing.
 */
#include "pkfx.h"
#include <math.h>
#include <stdlib.h>

#define PKFX_MAX_QUEUE 256u // events between layers in one step of an instance
#define PKFX_LONGEST_STEP 0.1f // seconds; a longer frame counts as this

pkfxScene_t pkfx_scene;

static struct {
    pkfxPage_t *pages; /* made with the first instance */
    uint16_t free_page;
    uint32_t pages_used;
    pkfxInstance_t instances[PKFX_MAX_INSTANCES];
    pkfxSpawn_t queue[PKFX_MAX_QUEUE];
    uint32_t num_queued;
} pkfx_pool;

pkfxPage_t *PKFX_Page(uint32_t index) { return pkfx_pool.pages + index; }
uint32_t PKFX_PagesUsed(void) { return pkfx_pool.pages_used; }

static bool PKFX_MakePages(void) {
    if (pkfx_pool.pages) return true;
    pkfx_pool.pages = malloc(PKFX_MAX_PAGES * sizeof(*pkfx_pool.pages));
    if (!pkfx_pool.pages) return false;
    FOR_LOOP(i, PKFX_MAX_PAGES) pkfx_pool.pages[i].next = i + 1 < PKFX_MAX_PAGES ? (uint16_t)(i + 1) : PKFX_NONE;
    pkfx_pool.free_page = 0;
    return true;
}

void PKFX_Shutdown(void) {
    free(pkfx_pool.pages);
    memset(&pkfx_pool, 0, sizeof(pkfx_pool));
}

static uint32_t PKFX_TakePage(void) {
    uint16_t const index = pkfx_pool.free_page;
    if (index == PKFX_NONE) return index;
    pkfxPage_t *page = PKFX_Page(index);
    pkfx_pool.free_page = page->next;
    pkfx_pool.pages_used++;
    page->next = PKFX_NONE;
    page->count = page->fresh = 0;
    return index;
}

static void PKFX_GivePage(uint32_t index) {
    PKFX_Page(index)->next = pkfx_pool.free_page;
    pkfx_pool.free_page = (uint16_t)index;
    pkfx_pool.pages_used--;
}

/* The next to fill, or NULL. It is written whole but for `counted`. */
pkfxSpawn_t *PKFX_QueueSpawn(void) {
    if (pkfx_pool.num_queued == PKFX_MAX_QUEUE) return NULL;
    pkfxSpawn_t *spawn = pkfx_pool.queue + pkfx_pool.num_queued++;
    spawn->counted = 0;
    return spawn;
}

/* The page that a layer's next particles go to. */
static pkfxPage_t *PKFX_RoomyPage(pkfxInstance_t *instance, uint32_t layer) {
    uint16_t *first = instance->first + layer, *last = instance->last + layer;
    uint32_t const capacity = instance->effect->layers[layer].capacity;
    if (*first != PKFX_NONE && PKFX_Page(*last)->count < capacity) return PKFX_Page(*last);
    uint32_t const index = PKFX_TakePage();
    if (index == PKFX_NONE) return NULL;
    if (*first == PKFX_NONE) *first = (uint16_t)index;
    else PKFX_Page(*last)->next = (uint16_t)index;
    *last = (uint16_t)index;
    return PKFX_Page(index);
}

static pkfxWord_t *PKFX_Words(pkfxPage_t *page, pkfxLayer_t const *layer, uint32_t field) {
    return page->words + layer->fields[field].at * layer->capacity;
}

/* Which of `count` particles from `first` on are at the end of their life. */
static uint32_t PKFX_Over(pkfxPage_t *page, pkfxLayer_t const *layer, uint32_t first, uint32_t count) {
    pkfxWord_t const *life = PKFX_Words(page, layer, layer->life) + first;
    uint32_t over = 0;
    FOR_LOOP(i, count) if (!(life[i].f < 1)) over |= 1u << i;
    return over;
}

/* A life of no length passes in the one run a new particle gets, so that what it sends is spread over all of it. */
static void PKFX_EndAtOnce(pkfxPage_t *page, pkfxLayer_t const *layer, uint32_t first, uint32_t count) {
    pkfxField_t const *field = layer->fields + layer->inv_life;
    pkfxWord_t const *inv = field->at == PKFX_NONE ? NULL : PKFX_Words(page, layer, layer->inv_life) + first;
    pkfxWord_t *life = PKFX_Words(page, layer, layer->life) + first;
    FOR_LOOP(i, count) if (isinf(inv ? inv[i].f : field->value->f)) life[i].f = 1;
}

/* Closes the gaps the dead leave, in order. */
static void PKFX_Compact(pkfxPage_t *page, pkfxLayer_t const *layer, uint32_t dead) {
    uint8_t keep[PKFX_LANES];
    uint32_t kept = 0;
    FOR_LOOP(i, page->count) if (!(dead >> i & 1)) keep[kept++] = (uint8_t)i;
    FOR_LOOP(word, layer->words) {
        pkfxWord_t *at = page->words + word * layer->capacity;
        FOR_LOOP(i, kept) at[i] = at[keep[i]];
    }
    page->count = (uint16_t)kept;
}

/* Starts the particles of one event. They are moved on at once, by no time: only that program sets what is drawn. */
static void PKFX_Spawn(pkfxInstance_t *instance, pkfxSpawn_t const *spawn) {
    pkfxLayer_t const *layer = spawn->layer;
    uint32_t done = 0;
    while (done < spawn->count) {
        pkfxPage_t *page = PKFX_RoomyPage(instance, spawn->layer_index);
        if (!page) return;
        uint32_t const count = MIN(spawn->count - done, (uint32_t)(layer->capacity - page->count));
        pkfxRun_t run = { .instance = instance, .layer = layer, .page = page, .first = page->count, .count = count,
                          .spawn = spawn, .spawned = done };
        FOR_LOOP(i, layer->words) memset(page->words + i * layer->capacity + run.first, 0, count * sizeof(*page->words));
        page->count += count;
        PKFX_Run(&run, &layer->init);
        PKFX_EndAtOnce(page, layer, run.first, count);
        run.spawn = NULL;
        PKFX_Run(&run, &layer->evolve);
        uint32_t const dead = run.killed | PKFX_Over(page, layer, run.first, count);
        if (dead) PKFX_Compact(page, layer, dead << run.first);
        page->fresh += page->count - run.first;
        done += count;
    }
}

/* Events may send events: the queue is worked off in order, and what does not fit is lost. */
static void PKFX_SpawnQueued(pkfxInstance_t *instance) {
    static pkfxSpawn_t spawn; /* the queue may start again under it */
    for (uint32_t i = 0; i < pkfx_pool.num_queued; i++) { /* it grows meanwhile */
        spawn = pkfx_pool.queue[i];
        PKFX_Spawn(instance, &spawn);
    }
    pkfx_pool.num_queued = 0;
}

/* A life without an end has a rate of 0. */
static void PKFX_Age(pkfxPage_t *page, pkfxLayer_t const *layer, uint32_t count, float seconds) {
    pkfxField_t const *field = layer->fields + layer->inv_life;
    pkfxWord_t *life = PKFX_Words(page, layer, layer->life);
    pkfxWord_t const *inv = field->at == PKFX_NONE ? NULL : PKFX_Words(page, layer, layer->inv_life);
    FOR_LOOP(i, count) {
        float const next = life[i].f + seconds * (inv ? inv[i].f : field->value->f);
        life[i].f = next < 1 ? next : 1;
    }
}

/* One layer's particles, but for those that came in this step. */
static void PKFX_StepLayer(pkfxInstance_t *instance, uint32_t index, float seconds) {
    pkfxLayer_t const *layer = instance->effect->layers + index;
    for (uint32_t at = instance->first[index]; at != PKFX_NONE; at = PKFX_Page(at)->next) {
        pkfxPage_t *page = PKFX_Page(at);
        uint32_t const count = page->count - page->fresh;
        if (!count) continue;
        PKFX_Age(page, layer, count, seconds);
        /* Those at their end run once more: their program may send an event for it. */
        pkfxRun_t run = { .instance = instance, .layer = layer, .page = page, .count = count, .seconds = seconds };
        PKFX_Run(&run, &layer->evolve);
        uint32_t const dead = run.killed | PKFX_Over(page, layer, 0, count);
        if (dead) PKFX_Compact(page, layer, dead);
        PKFX_SpawnQueued(instance);
    }
}

/* Gives back the empty pages and counts what lives. */
static void PKFX_Tidy(pkfxInstance_t *instance) {
    instance->num_particles = 0;
    FOR_LOOP(i, instance->effect->num_layers) {
        uint16_t last = PKFX_NONE;
        for (uint16_t *link = instance->first + i; *link != PKFX_NONE;) {
            uint16_t const at = *link;
            pkfxPage_t *page = PKFX_Page(at);
            page->fresh = 0;
            instance->num_particles += page->count;
            if (page->count) { last = at; link = &page->next; continue; }
            *link = page->next;
            PKFX_GivePage(at);
        }
        instance->last[i] = last;
    }
}

static void PKFX_Begin(pkfxInstance_t *instance) {
    static uint8_t nothing[PKFX_MAX_PAYLOADS];
    memset(nothing, 0xff, sizeof(nothing)); /* the first particle gets no values */
    instance->begun = true;
    pkfx_pool.num_queued = 0;
    PKFX_Spawn(instance, &(pkfxSpawn_t){ .layer = instance->effect->layers, .slots = nothing, .count = 1 });
    PKFX_SpawnQueued(instance);
    PKFX_Tidy(instance);
}

void PKFX_Step(pkfxInstance_t *instance, float seconds) {
    if (!instance->begun) PKFX_Begin(instance);
    seconds = MIN(seconds, PKFX_LONGEST_STEP);
    instance->age += seconds;
    FOR_LOOP(i, instance->effect->num_layers) PKFX_StepLayer(instance, i, seconds);
    PKFX_Tidy(instance);
    instance->teleported = false;
    memcpy(instance->was_at, instance->at, sizeof(instance->at));
    memcpy(instance->was_inverse, instance->inverse, sizeof(instance->inverse));
}

/* The inverse of a turn with a scale in it. */
static void PKFX_Invert(float const (*m)[3], float (*out)[3]) {
    float const a = m[1][1] * m[2][2] - m[1][2] * m[2][1], b = m[1][2] * m[2][0] - m[1][0] * m[2][2], c = m[1][0] * m[2][1] - m[1][1] * m[2][0];
    float const size = m[0][0] * a + m[0][1] * b + m[0][2] * c, by = fabsf(size) > 1e-12f ? 1 / size : 0;
    out[0][0] = a * by, out[0][1] = (m[0][2] * m[2][1] - m[0][1] * m[2][2]) * by, out[0][2] = (m[0][1] * m[1][2] - m[0][2] * m[1][1]) * by;
    out[1][0] = b * by, out[1][1] = (m[0][0] * m[2][2] - m[0][2] * m[2][0]) * by, out[1][2] = (m[0][2] * m[1][0] - m[0][0] * m[1][2]) * by;
    out[2][0] = c * by, out[2][1] = (m[0][1] * m[2][0] - m[0][0] * m[2][1]) * by, out[2][2] = (m[0][0] * m[1][1] - m[0][1] * m[1][0]) * by;
}

void PKFX_Place(pkfxInstance_t *instance, mat4_t const *place) {
    FOR_LOOP(i, 3) {
        instance->at[i] = place->v[12 + i];
        FOR_LOOP(k, 3) instance->turn[i][k] = place->v[4 * k + i];
    }
    PKFX_Invert((float const (*)[3])instance->turn, instance->inverse);
}

pkfxInstance_t *PKFX_Start(pkfxEffect_t const *effect, mat4_t const *place, uint32_t seed) {
    pkfxInstance_t *instance = NULL;
    if (!effect->num_layers || !PKFX_MakePages()) return NULL;
    FOR_LOOP(i, PKFX_MAX_INSTANCES) if (!pkfx_pool.instances[i].effect) { instance = pkfx_pool.instances + i; break; }
    if (!instance) return NULL;
    *instance = (pkfxInstance_t){ .effect = effect, .random = seed, .num_particles = 1, .running = true, .teleported = true };
    memset(instance->first, 0xff, sizeof(instance->first));
    memset(instance->last, 0xff, sizeof(instance->last));
    FOR_LOOP(i, effect->num_attributes) memcpy(instance->attributes[i], effect->attributes[i].value, sizeof(*instance->attributes));
    PKFX_Place(instance, place);
    memcpy(instance->was_at, instance->at, sizeof(instance->at));
    memcpy(instance->was_inverse, instance->inverse, sizeof(instance->inverse));
    return instance;
}

void PKFX_Stop(pkfxInstance_t *instance) {
    if (!instance || !instance->effect) return;
    FOR_LOOP(i, instance->effect->num_layers)
        for (uint32_t at = instance->first[i], next; at != PKFX_NONE; at = next) {
            next = PKFX_Page(at)->next;
            PKFX_GivePage(at);
        }
    instance->effect = NULL;
}
