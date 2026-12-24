#include "ai/bot_site.h"
#include "ai/bot_route.h"

#define BOT_SITE_RADIUS 50 // path cells, the town's 1600-unit search radius on each axis
#define BOT_SITE_SIDE (2 * BOT_SITE_RADIUS + 1) // cells along the search square, including the centre
#define BOT_SITE_COUNT (BOT_SITE_SIDE * BOT_SITE_SIDE) // cells in the breadth-first walk
#define BOT_SITE_DEFAULT 6 // path cells from a footprint with no AI radius, measured with Farms and Vaults
#define BOT_SITE_BUFFER 5 // path cells between a buffer footprint and another buffer's centre, measured with towers

/* A raw path cell relative to the centre, before snapping to the structure's build grid. */
typedef struct { int8_t x, y; } botSiteCell_t;

/* Exclusion rectangle of a live structure, including its AI placement margin. */
typedef struct { vec2_t at, half; } botSiteBlock_t;

/* A worker who could go, and the walkable region its way begins in. */
typedef struct {
    edict_t *worker;
    uint32_t region;
} botSiteHand_t;

/* One SetProduce search. Only the walk order is shared across requests. */
typedef struct {
    ARRAY(botSiteBlock_t, blocks);
    ARRAY(botSiteHand_t, hands);
    uint32_t width, height, deferred;
    bool seen[BOT_SITE_SIDE][BOT_SITE_SIDE];
    vec2_t later[BOT_SITE_COUNT];
} botSiteSearch_t;

static botSiteCell_t bsite_cells[BOT_SITE_COUNT];

/* #1513. The first visit decides a tie. Walking the 32-unit cells before snapping accounts for
 * centres between sites, including on the far side of zero, without ranking approximate rings. */
static void bsite_walk(void) {
    static int8_t const dx[] = {-1,-1,-1, 1, 1, 1, 0, 0}, dy[] = {0,-1,1, 0,-1,1,-1,1};
    bool seen[BOT_SITE_SIDE][BOT_SITE_SIDE] = {0};
    uint32_t tail = 1;
    seen[BOT_SITE_RADIUS][BOT_SITE_RADIUS] = true;
    for (uint32_t i = 0; i < tail; i++) FOR_LOOP(j, 8) {
        int32_t const x = bsite_cells[i].x + dx[j], y = bsite_cells[i].y + dy[j];
        if (abs(x) > BOT_SITE_RADIUS || abs(y) > BOT_SITE_RADIUS) continue;
        if (seen[y + BOT_SITE_RADIUS][x + BOT_SITE_RADIUS]) continue;
        seen[y + BOT_SITE_RADIUS][x + BOT_SITE_RADIUS] = true;
        bsite_cells[tail++] = MAKE(botSiteCell_t, x, y);
    }
}

static bool bsite_buffer(UnitData_t const *data) { return data->buffType && !strcasecmp(data->buffType, "buffer"); }

/* #1513. The standing building supplies the margin in path cells. A fixed gap between
 * footprints gave a Farm and Scout Tower the same clearance and moved larger requests. */
static vec2_t bsite_half(edict_t const *ent, bool buffer) {
    UnitData_t const *data = G_UnitData(ent->class_id);
    float cells = data->buffRadius > 0 ? data->buffRadius : BOT_SITE_DEFAULT;
    if (buffer && bsite_buffer(data)) cells = BOT_SITE_BUFFER;
    pathTexTransform_t const rot = CM_GetPathTexTransform(ent);
    vec2_t const half = {rot.width * 0.5f + cells, rot.height * 0.5f + cells};
    return Vector2_scale(&half, WC3_BUILD_CELL);
}

/* The walkable region a worker's way to a site begins in, 0 for none. A site is one the worker can walk to, round
 * buildings too (#1414), so one in the same region. The way began at the worker itself. A Wisp gathering lumber stands
 * at its tree's centre (ai_wisp_walktree), inside the tree's pathing, so no way began there: once all its Wisps were at
 * work, at minute 3 of a Lost Temple game, a Night Elf computer found no site for any building again (#583). A worker
 * inside a footprint walks out to its nearest free point first (move_egress_begin), so its way begins there. */
uint32_t G_BotWorkerRegion(edict_t const *worker) {
    vec2_t const *at = &worker->s.origin2;
    vec2_t from = *at;
    if (!CM_PointIsPathableForRadius(at, worker->collision) &&
        !CM_ClosestPathablePointForRadius(at, worker->collision, &from)) return 0;
    return CM_StaticRegionForRadius(&from, worker->collision);
}

/* The workers who can go at all. Each one's region was looked up at every site, and for a worker inside a footprint that
 * takes a copy of the path map with every unit in it: a crew that no way led out for held the game up for seconds.
 * Nothing moves during a search, so one look is enough, and one copy for the whole crew. */
static void bsite_crew(botSiteSearch_t *s, botSiteQuery_t const *q) {
    s->hands = gi.MemAlloc(ARRAY_COUNT(q->crew) * sizeof(*s->hands));
    CM_BeginPathingBatch();
    FOR_LOOP(i, ARRAY_COUNT(q->crew)) {
        uint32_t const region = G_BotWorkerRegion(q->crew[i]);
        if (region) s->hands[ARRAY_COUNT(s->hands)++] = MAKE(botSiteHand_t, q->crew[i], region);
    }
    CM_EndPathingBatch();
}

/* Build clearance includes unbuildable borders. Routes use only the solid core. */
static void bsite_init(botSiteSearch_t *s, botSiteQuery_t const *q) {
    UnitData_t const *data = G_UnitData(q->class_id);
    pathTex_t *tex = M_LoadPathTex(data->pathingTexture);
    bool const buffer = bsite_buffer(data);
    if (tex) {
        s->width = tex->width;
        s->height = tex->height;
    }
    if (!bsite_cells[1].x) bsite_walk();
    s->blocks = gi.MemAlloc(globals.num_edicts * sizeof(*s->blocks));
    FILTER_EDICTS(ent, ent->inuse && ent->pathtex && G_UnitIsStructure(ent) && !M_IsDead(ent)) {
        botSiteBlock_t block = { .at = ent->s.origin2, .half = bsite_half(ent, buffer) };
        float const reach = BOT_SITE_RADIUS * WC3_BUILD_CELL;
        if (fabsf(block.at.x - q->center.x) <= reach + block.half.x &&
            fabsf(block.at.y - q->center.y) <= reach + block.half.y) s->blocks[ARRAY_COUNT(s->blocks)++] = block;
    }
}

/* The right and top edges of a clearance rectangle can be touched, the left and bottom cannot. */
static bool bsite_clear(botSiteSearch_t *s, vec2_t p, vec2_t center) {
    int32_t const x = BOT_SITE_RADIUS + (int32_t)floorf((p.x - center.x) / WC3_BUILD_CELL);
    int32_t const y = BOT_SITE_RADIUS + (int32_t)floorf((p.y - center.y) / WC3_BUILD_CELL);
    if ((unsigned)x >= BOT_SITE_SIDE || (unsigned)y >= BOT_SITE_SIDE || s->seen[y][x]) return false;
    s->seen[y][x] = true;
    FOR_EACH_ARRAY(botSiteBlock_t const, b, s->blocks) {
        if (p.x >= b->at.x - b->half.x && p.x < b->at.x + b->half.x &&
            p.y >= b->at.y - b->half.y && p.y < b->at.y + b->half.y) return false;
    }
    return true;
}

/* Test the actual worker from its own position after the town has picked a candidate. */
static botBuild_t bsite_try(botSiteSearch_t const *s, uint32_t id, vec2_t const *at) {
    float size = -1.0f; /* of the workers `region` is the site's for */
    uint32_t region = 0;
    FOR_EACH_ARRAY(botSiteHand_t const, hand, s->hands) {
        edict_t *worker = hand->worker;
        if (worker->collision != size) size = worker->collision, region = CM_StaticRegionForRadius(at, size);
        if (region != hand->region) continue;
        if (G_EvaluateBotSitePlacement(worker, id, at) != PLACE_OK) break;
        if (G_IssueBuildOrder(worker, id, at)) return BOT_BUILD_STARTED;
        /* #1512, #1522. Own units that cannot be shoved hold the site. Retail reports each
         * refused AI order there, and the next request asks for that same site again. */
        if (G_EvaluateBuildPlacement(worker, id, at, NULL) == PLACE_UNIT_BLOCKED) {
            G_PublishIssuedPointOrder(worker, id, at, worker->s.player, "build");
            return BOT_BUILD_HELD;
        }
    }
    return BOT_BUILD_NONE;
}

/* #1513. A legal site can miss the town's short route search. Keep it in order for the second
 * pass if nothing closer works. Previously the first legal footprint always won, even in fbA. */
botBuild_t G_BotOrderBuilding(botSiteQuery_t const *q) {
    botSiteSearch_t *s = gi.MemAlloc(sizeof(*s));
    botRoutes_t *routes = G_BotRoutes(q->center, NULL);
    botBuild_t result = BOT_BUILD_NONE;
    memset(s, 0, sizeof(*s));
    bsite_init(s, q);
    bsite_crew(s, q);
    FOR_LOOP(i, BOT_SITE_COUNT) {
        botSiteCell_t const cell = bsite_cells[i];
        vec2_t p = {q->center.x + cell.x * WC3_BUILD_CELL, q->center.y + cell.y * WC3_BUILD_CELL};
        WC3_SnapBuildPoint(&p, s->width, s->height);
        if (!bsite_clear(s, p, q->center)) continue;
        if (!G_BotSiteRoute(routes, p)) {
            s->later[s->deferred++] = p;
            continue;
        }
        result = bsite_try(s, q->class_id, &p);
        if (result != BOT_BUILD_NONE) break;
    }
    for (uint32_t i = 0; i < s->deferred && result == BOT_BUILD_NONE; i++)
        result = bsite_try(s, q->class_id, &s->later[i]);
    gi.MemFree(s->hands);
    gi.MemFree(s->blocks);
    gi.MemFree(routes);
    gi.MemFree(s);
    return result;
}
