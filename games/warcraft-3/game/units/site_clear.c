/*
 * site_clear.c - a player's units leave the place one of its buildings is to stand on (#3210).
 *
 * 1.29.2 gives them a Move order of their own, issued event and all, as the order for the place is taken
 * (tools/parity/probes/input-site-clear.j): over the side they stand nearest to, 160 to 192 past the footprint's edge,
 * their other coordinate 0 to 32 further east or north. A unit on the middle leaves north. One that holds its position
 * goes too, one already on a Move order goes on.
 *
 * A busy unit goes as well and takes its old order up again where the Move ends, with that order's event, before the
 * orders that wait behind it (input-site-busy.j): attack, harvest, repair, build, Smart and a patrol at a unit. A patrol
 * between points goes on between the same two points without an event, and a channelled spell is over.
 */
#include "units/site_clear.h"
#include "units/script_order.h"
#include "skills/s_skills.h"

#define SITE_CELL 32.0f // world units; a pathing cell, the span of 1.29.2's random part of each coordinate
#define SITE_EXIT 160.0f // world units; from the footprint's edge to the nearest point a unit is sent to

static float site_random(void) { return SITE_CELL * (float)G_Rand() / ((float)G_RAND_MAX + 1.0f); }

/* Where 1.29.2 sends a unit at `from` off a footprint `half` to each side of `site`. */
static vec2_t site_exit(vec2_t const *from, vec2_t const *site, vec2_t const *half) {
    float const dx = from->x - site->x, dy = from->y - site->y;
    if (half->x - fabsf(dx) < half->y - fabsf(dy))
        return MAKE(vec2_t, site->x + (dx < 0 ? -half->x - SITE_EXIT - SITE_CELL : half->x + SITE_EXIT) + site_random(),
                    from->y + site_random());
    return MAKE(vec2_t, from->x + site_random(),
                site->y + (dy < 0 ? -half->y - SITE_EXIT - SITE_CELL : half->y + SITE_EXIT) + site_random());
}

/* Queues the order `unit` had before its way off the site: `id` at `target` or `point`, whichever it was given. */
static void site_requeue(edict_t *unit, uint32_t id, bool builds, vec2_t const *point, edict_t *target) {
    cstring_t const name = builds ? "build" : G_OrderId2String(id);
    if (!id || !name) return;
    if (builds) {
        if (point) G_IssueUnitBuildOrder(unit, id, point, true, unit->s.player);
    } else if (!strcmp(name, "returnresources"))
        G_QueueUnitOrder(unit, name, UNIT_ORDER_TARGET_NONE, NULL, NULL, unit->s.player, 0.0f, 0);
    /* A cast is over once its caster left: 1.29.2's Blizzard was. One still on its way to cast is not measured. */
    else if ((target || point) && !G_UnitSpellForOrder(unit, name))
        G_QueueUnitOrder(unit, name, target ? UNIT_ORDER_TARGET_ENTITY : UNIT_ORDER_TARGET_POINT, target ? NULL : point,
                         target, unit->s.player, 0.0f, 0);
}

/* Sends a unit off with a Move and puts its order and the ones that waited behind it after that. */
static void site_send_off(edict_t *unit, vec2_t const *out) {
    G_InitUnitOrders(unit);
    unitOrders_t *const orders = unit->orders;
    unitOrderQueue_t const waiting = orders->queue;
    uint32_t const id = G_GetCurrentOrderId(unit);
    edict_t *const target = G_GetIssuedOrderTarget(unit);
    bool const patrols = orders->patrol_a != NULL, builds = id && orders->build_project == id;
    vec2_t point;
    bool const at_point = G_GetIssuedOrderPoint(unit, &point);
    if (patrols) S_PatrolDefer(unit);
    memset(&orders->queue, 0, sizeof(orders->queue)); /* the Move must not cancel the orders that wait */
    if (unit_issueorder(unit, "move", out)) {
        orders->patrol_resume_pending = patrols;
        if (!patrols && waiting.count < MAX_UNIT_ORDER_QUEUE)
            site_requeue(unit, id, builds, at_point ? &point : NULL, target);
    }
    FOR_LOOP(i, waiting.count)
        orders->queue.entries[(orders->queue.head + orders->queue.count++) % MAX_UNIT_ORDER_QUEUE] =
            waiting.entries[(waiting.head + i) % MAX_UNIT_ORDER_QUEUE];
}

void G_ClearSite(edict_t *builder, uint32_t building_id, vec2_t const *site) {
    pathTex_t *const tex = M_LoadPathTex(G_UnitData(building_id)->pathingTexture);
    if (!tex) return;
    vec2_t const half = { tex->width * SITE_CELL * 0.5f, tex->height * SITE_CELL * 0.5f };
    edict_t *around[MAX_UNITS_IN_BOX];
    uint32_t const count = G_UnitsInBox(&(box2_t){ Vector2_sub(site, &half), Vector2_add(site, &half) }, around, MAX_UNITS_IN_BOX);
    FOR_LOOP(i, count) {
        edict_t *const ent = around[i];
        if (ent == builder || !ent->inuse || M_IsDead(ent) || G_IsDeferredFree(ent) || (ent->s.renderfx & RF_HIDDEN) ||
            (ent->aiflags & (AI_FLYING | AI_IMMOBILE)) || !G_BuildUnitCanDisplace(builder, ent) ||
            fabsf(ent->s.origin2.x - site->x) >= half.x + ent->collision ||
            fabsf(ent->s.origin2.y - site->y) >= half.y + ent->collision) continue;
        vec2_t const out = site_exit(&ent->s.origin2, site, &half);
        if (G_GetCurrentOrderId(ent) != G_OrderId("move")) site_send_off(ent, &out);
    }
}
