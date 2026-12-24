#include <stdlib.h>
#include "r_local.h"
#include "r_game.h"

static vec2_t R_PointToViewSpace(viewDef_t const *viewdef, float x, float y) {
    size2_t window = R_GetWindowSize();
    rect_t viewport = viewdef ? viewdef->viewport : (rect_t){ 0, 0, 1, 1 };
    float left;
    float top;
    float width;
    float height;

    if (viewport.w <= 0.0f || viewport.h <= 0.0f) {
        viewport = (rect_t){ 0, 0, 1, 1 };
    }
    left = viewport.x * window.width;
    top = (1.0f - (viewport.y + viewport.h)) * window.height;
    width = viewport.w * window.width;
    height = viewport.h * window.height;
    return (vec2_t){
        .x = ((x - left) / width - 0.5f) * 2.0f,
        .y = (0.5f - (y - top) / height) * 2.0f,
    };
}

line3_t R_LineForScreenPoint(viewDef_t const *viewdef, float x, float y) {
    mat4_t invproj;
    Matrix4_inverse(&viewdef->viewProjectionMatrix, &invproj);
    vec2_t const p = R_PointToViewSpace(viewdef, x, y);
    line3_t const line = {
        Matrix4_multiply_vector3(&invproj, &(vec3_t const) { p.x, p.y, 0 }),
        Matrix4_multiply_vector3(&invproj, &(vec3_t const) { p.x, p.y, 1 }),
    };
    return line;
}

/* Drag-panning stays on the camera target plane instead of jumping across terrain tiers. */
bool R_TraceCameraPlane(viewDef_t const *viewdef, float x, float y, vec3_t *point) {
    line3_t line;
    plane3_t plane;

    if (!viewdef || !point) return false;
    line = R_LineForScreenPoint(viewdef, x, y);
    /* Snapshot terrain Z can dip below the rendered focus; sharing its target prevents drag-anchor jumps. */
    plane = (plane3_t){ .normal = { 0, 0, 1 }, .distance = -viewdef->target.z };
    return Line3_intersect_plane3(&line, &plane, point);
}

bool R_TraceEntity(viewDef_t const *viewdef, float x, float y, uint32_t *number) {
    if (!viewdef || !number) {
        return false;
    }
    /* Sync tr.viewDef for pose/billboard evaluation during picking, then restore so input
     * queries never mutate renderer state across views or tests. */
    viewDef_t const saved_view = tr.viewDef;
    tr.viewDef = *viewdef;
    line3_t const line = R_LineForScreenPoint(viewdef, x, y);
    traceHitTier_t best_tier = R_TRACE_HIT_NONE;
    float best_dist = FLT_MAX;
    uint32_t best_number = 0;
    bool best_pointed = false;

    FOR_LOOP(i, viewdef->num_entities) {
        renderEntity_t *ent = &viewdef->entities[i];
        traceHit_t hit = { 0 };

        if (!ent->number || !ent->model || (ent->flags & (RF_HIDDEN | RF_NOT_SELECTABLE))) {
            continue;
        }
        bool const pointed = ent->pointed && !viewdef->trace_scenery;
        if (best_pointed && !pointed) continue;
        if (!R_TraceModel(ent, &line, &hit) || hit.tier == R_TRACE_HIT_NONE) continue;
        /* Fix (#3088): what the pointer marks beats the scenery in front of it. A tree's crown took every click on the
         * units and items behind it; 1.29.2 hits them through it. Higher hit tiers (direct visible mesh) beat lower
         * tiers (coarse collision volume); nearest distance breaks ties within the same tier. */
        if (pointed != best_pointed || hit.tier > best_tier ||
            (hit.tier == best_tier && hit.distance < best_dist)) {
            best_pointed = pointed;
            best_tier = hit.tier;
            best_dist = hit.distance;
            best_number = ent->number;
        }
    }
    tr.viewDef = saved_view;
    if (best_number) {
        *number = best_number;
        return true;
    }
    return false;
}

typedef struct {
    float distance;
    uint32_t number;
} rectProp_t;

static int R_CompareRectProps(void const *a, void const *b) {
    rectProp_t const *left = a, *right = b;
    if (left->distance != right->distance) return left->distance < right->distance ? -1 : 1;
    return left->number < right->number ? -1 : left->number > right->number;
}

uint32_t R_EntitiesInRect(viewDef_t const *viewdef, rect_t const *rect, uint32_t max, uint32_t *array) {
    static rectProp_t props[MAX_GAME_ENTITIES];
    uint32_t nprops = 0;
    if (!viewdef || !rect || !array || max == 0) {
        return 0;
    }
    tr.viewDef = *viewdef;
    vec2_t const a = R_PointToViewSpace(viewdef, rect->x, rect->y);
    vec2_t const b = R_PointToViewSpace(viewdef, rect->x+rect->w, rect->y+rect->h);
    rect_t const screen = {
        .x = MIN(a.x, b.x),
        .y = MIN(a.y, b.y),
        .w = MAX(a.x, b.x) - MIN(a.x, b.x),
        .h = MAX(a.y, b.y) - MIN(a.y, b.y),
    };
    size2_t const window = R_GetWindowSize();
    vec2_t const middle = { screen.x + screen.w * 0.5f, screen.y + screen.h * 0.5f };
    uint32_t count = 0;
    /* The result is a bounded candidate list, not an authoritative selection.
     * Order player units, allied units, other units, then props so scenery or
     * hostile/neutral units cannot crowd the player's force out before the
     * server filters candidates. Props come nearest to the middle of the box
     * first, as a game may select one of them alone. */
    FOR_LOOP(pass, 4) {
        FOR_LOOP(i, viewdef->num_entities) {
            renderEntity_t const *ent = &viewdef->entities[i];
            bool const is_unit = (ent->flags & RF_UNIT) != 0;
            uint32_t const priority = !is_unit ? 3u : ent->owner == viewdef->player ? 0u :
                (ent->flags & RF_ALLIED) ? 1u : 2u;
            if (priority != pass || !ent->number || !ent->model ||
                (ent->flags & (RF_HIDDEN | RF_NOT_SELECTABLE))) {
                continue;
            }
            vec3_t const org = Matrix4_multiply_vector3(&viewdef->viewProjectionMatrix, &ent->origin);
            if (!Rect_contains(&screen, (vec2_t *)&org)) continue;
            if (pass == 3) {
                float const dx = (org.x - middle.x) * window.width, dy = (org.y - middle.y) * window.height;
                if (nprops < MAX_GAME_ENTITIES) props[nprops++] = (rectProp_t){ dx * dx + dy * dy, ent->number };
                continue;
            }
            array[count++] = ent->number;
            if (count >= max) return count;
        }
    }
    qsort(props, nprops, sizeof(*props), R_CompareRectProps);
    for (uint32_t i = 0; i < nprops && count < max; i++) array[count++] = props[i].number;
    return count;
}
