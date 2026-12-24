#include "server.h"

/* The area index is a loose uniform grid. An entity is filed in the cell that holds its centre; a query widens its
 * box by AREA_LOOSE so neighbours whose bounds reach in are still visited. Entities wider than that (big doodads,
 * some buildings) go in one oversized list that every query scans. Dense fights used to walk hundreds of candidates
 * per query in the old 64-leaf tree, and everything crossing a split plane sat in an inner node every query visited:
 * 21% of all CPU with 1,700 units in a spawn map (docs/games/warcraft-3/performance.md). */
#define AREA_CELL 128.0f          /* world units per cell */
#define AREA_LOOSE AREA_CELL      /* largest half-extent filed by centre */
#define AREA_MAX_CELLS_PER_AXIS 1024

#define STRUCT_FROM_LINK(l,t,m) ((t *)((uint8_t *)l - (long long)&(((t *)0)->m)))
#define EDICT_FROM_AREA(l) STRUCT_FROM_LINK(l,edict_t,area)

static struct {
    box2_t bounds;
    int32_t width, height;
    link_t *cells;      /* width * height list heads */
    link_t oversized;
} sv_grid;

/* Optional inspection counters. No global scans or logs on ordinary builds.
 * The server already publishes Link/Unlink immediately; measure redundant
 * relinks before adding a second dirty-object registry. */
static svSpatialProfile_t sv_spatial_profile;

void SV_ResetSpatialProfile(void) { memset(&sv_spatial_profile, 0, sizeof(sv_spatial_profile)); }
svSpatialProfile_t SV_GetSpatialProfile(void) { return sv_spatial_profile; }
#ifdef BZ_PROFILE_SPATIAL
#define SV_SPATIAL_COUNT(field) (++sv_spatial_profile.field)
#else
#define SV_SPATIAL_COUNT(field) ((void)0)
#endif

void ClearLink (link_t *l) {
    l->prev = l->next = l;
}

void RemoveLink (link_t *l) {
    l->next->prev = l->prev;
    l->prev->next = l->next;
}

void InsertLinkBefore (link_t *l, link_t *before) {
    l->next = before;
    l->prev = before->prev;
    l->prev->next = l;
    l->next->prev = l;
}

static int32_t SV_GridColumn(float x) {
    int32_t const column = (int32_t)floorf((x - sv_grid.bounds.min.x) / AREA_CELL);
    return column < 0 ? 0 : column >= sv_grid.width ? sv_grid.width - 1 : column;
}

static int32_t SV_GridRow(float y) {
    int32_t const row = (int32_t)floorf((y - sv_grid.bounds.min.y) / AREA_CELL);
    return row < 0 ? 0 : row >= sv_grid.height ? sv_grid.height - 1 : row;
}

void SV_ClearWorld(void) {
    box2_t const bounds = ge->GetWorldBounds();
    float const w = MAX(AREA_CELL, bounds.max.x - bounds.min.x), h = MAX(AREA_CELL, bounds.max.y - bounds.min.y);
    int32_t const width = MIN(AREA_MAX_CELLS_PER_AXIS, (int32_t)ceilf(w / AREA_CELL) + 1);
    int32_t const height = MIN(AREA_MAX_CELLS_PER_AXIS, (int32_t)ceilf(h / AREA_CELL) + 1);

    SV_ResetSpatialProfile();
    /* Forget every membership first: the cell array may be reallocated below, and a stale link must never be
     * followed into it (SV_LinkEntity's reciprocal check reads prev->next). */
    if (ge && ge->edicts)
        for (int i = 0; i < ge->max_edicts; i++) EDICT_NUM(i)->area.prev = EDICT_NUM(i)->area.next = NULL;
    if (!sv_grid.cells || sv_grid.width * sv_grid.height < width * height) {
        free(sv_grid.cells);
        sv_grid.cells = malloc(sizeof(*sv_grid.cells) * (size_t)width * (size_t)height);
        if (!sv_grid.cells) Com_Error(ERR_FATAL, "SV_ClearWorld: out of memory for a %dx%d area grid", width, height);
    }
    sv_grid.bounds = bounds;
    sv_grid.width = width;
    sv_grid.height = height;
    for (int32_t i = 0; i < width * height; i++) ClearLink(&sv_grid.cells[i]);
    ClearLink(&sv_grid.oversized);
}

void SV_UnlinkEntity(edict_t *ent) {
    if (!ent->area.prev)
        return;        // not linked in anywhere
    RemoveLink(&ent->area);
    ent->area.prev = ent->area.next = NULL;
}

void SV_LinkEntity(edict_t *ent) {
    SV_SPATIAL_COUNT(link_calls);
    if (ent == ge->edicts || !ent->inuse) {
        SV_UnlinkEntity(ent);
        return; // world and removed entities have no spatial representation
    }

    vec2_t const size = { ent->collision + 1.0f, ent->collision + 1.0f };
    box2_t const bounds = {
        Vector2_sub(&ent->s.origin2, &size),
        Vector2_add(&ent->s.origin2, &size)
    };
    /* The area tree is already incrementally maintained. If this link has
     * not changed its collision-sized AABB, avoid unlink/reinsert entirely.
     * Reciprocal links also reject stale membership after SV_ClearWorld().
     * Query predicates inspect live flags/category, so visibility and unit
     * pathing toggles do not require a geometry-only relink. */
    if (ent->area.prev && ent->area.next &&
        ent->area.prev->next == &ent->area &&
        ent->area.next->prev == &ent->area &&
        ent->bounds.min.x == bounds.min.x &&
        ent->bounds.min.y == bounds.min.y &&
        ent->bounds.max.x == bounds.max.x &&
        ent->bounds.max.y == bounds.max.y) {
        SV_SPATIAL_COUNT(unchanged_links);
        return;
    }
    SV_SPATIAL_COUNT(rebuilt_links);
    SV_UnlinkEntity(ent);
    ent->bounds = bounds;
    if (!sv_grid.cells) return; /* no map loaded */
    if (size.x > AREA_LOOSE) {
        ent->areanum = (uint32_t)-1;
        ent->areabounds = sv_grid.bounds;
        InsertLinkBefore(&ent->area, &sv_grid.oversized);
        return;
    }
    {
        int32_t const column = SV_GridColumn(ent->s.origin2.x), row = SV_GridRow(ent->s.origin2.y);
        vec2_t const min = { sv_grid.bounds.min.x + column * AREA_CELL, sv_grid.bounds.min.y + row * AREA_CELL };
        ent->areanum = (uint32_t)(row * sv_grid.width + column);
        ent->areabounds = MAKE(box2_t, min, { min.x + AREA_CELL, min.y + AREA_CELL });
        InsertLinkBefore(&ent->area, &sv_grid.cells[ent->areanum]);
    }
}

typedef struct {
    box2_t bounds;
    edict_t * *list;
    uint32_t maxcount;
    uint32_t count;
    bool (*pred)(edict_t const *);
} areaworker_t;

/* False once the list is full. */
static bool SV_AreaCollect(link_t const *start, areaworker_t *worker) {
    for (link_t const *l = start->next; l != start; l = l->next) {
        edict_t *check = EDICT_FROM_AREA(l);
        SV_SPATIAL_COUNT(area_candidates);
        if (   check->bounds.min.x > worker->bounds.max.x
            || check->bounds.min.y > worker->bounds.max.y
            || check->bounds.max.x < worker->bounds.min.x
            || check->bounds.max.y < worker->bounds.min.y)
            continue; // not touching
        if (worker->pred && !worker->pred(check)) continue;
        if (worker->count == worker->maxcount) {
            fprintf(stdout, "SV_AreaEdicts: MAXCOUNT\n");
            return false;
        }
        worker->list[worker->count++] = check;
    }
    return true;
}

uint32_t SV_AreaEdicts(box2_t const *area, edict_t * *list, uint32_t maxcount, bool (*pred)(edict_t const *)) {
    SV_SPATIAL_COUNT(area_queries);
    areaworker_t w = {
        .bounds = *area,
        .list = list,
        .count = 0,
        .maxcount = maxcount,
        .pred = pred,
    };
    if (!sv_grid.cells || !SV_AreaCollect(&sv_grid.oversized, &w)) return w.count;
    {
        int32_t const x0 = SV_GridColumn(area->min.x - AREA_LOOSE), x1 = SV_GridColumn(area->max.x + AREA_LOOSE);
        int32_t const y0 = SV_GridRow(area->min.y - AREA_LOOSE), y1 = SV_GridRow(area->max.y + AREA_LOOSE);
        for (int32_t y = y0; y <= y1; y++)
            for (int32_t x = x0; x <= x1; x++)
                if (!SV_AreaCollect(&sv_grid.cells[y * sv_grid.width + x], &w)) return w.count;
    }
    return w.count;
}
