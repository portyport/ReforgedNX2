#ifndef BZ_SERVER_ROUTING_H
#define BZ_SERVER_ROUTING_H

#define BZ_ROUTE_SLIDE_STEP (15.0f * (float)M_PI / 180.0f) // radians; WC3 deflection increment; used by local steering
#define BZ_ROUTE_SLIDE_RINGS 6 // steps/side; WC3 searches through 90 degrees; bounds local steering

#define BZ_PATH_WORK_BUDGET 32768 // queue pops/tick; WC3 default completes a 256x256 open field in two ticks

typedef struct {
    vec2_t waypoint, target;
    float radius;
    bool valid;
} routePath_t;



/* One local deflection search for CM_SlideRoute. side 0 tries both sides ring by ring (+ first); +1 or -1
 * searches only that side (+ is counter-clockwise of angle), so a caller can keep a mover on the side it has
 * already chosen before it considers the other one. */
typedef struct {
    edict_t *ent;
    float angle, dist;
    int rings, side;
    bool (*valid)(edict_t *ent, vec2_t const *point);
} routeSlide_t;



/* A path texture's authored cells can be remapped by the owning game before
 * they are stamped into the shared path map.  The router owns the generic
 * quarter-turn geometry; games own the policy that selects the turn. */
typedef struct {
    int width, height, turn;
} pathTexTransform_t;

typedef struct {
    edict_t const *ent;
    pathTex_t const *pathtex;
} pathTexTransformParams_t;

float CM_SlideRoute(routeSlide_t const *slide);
bool CM_AccelerateRoute(routePath_t *path, pathAccelParams_t const *params, vec2_t *dir);
pathTexTransform_t CM_GetPathTexTransform(edict_t const *ent);

#if defined(TOOL_COMMON_NO_MPQ) || defined(BZ_TESTS)
/* The router's work counters since the last reset, for the tests and the path tools that measure it. */
typedef struct routePerfStats_s {
    uint32_t cache_hits, cache_misses, heatmap_iterations, pathability_checks, flow_cells_computed, closest_reachable_calls;
    uint32_t region_labels; /* floods of label_static_components */
    uint32_t unit_stamps; /* copies of the whole path map with every unit stamped into them */
} routePerfStats_t;
void CM_ResetTestPathPerfStats(void);
routePerfStats_t CM_GetTestPathPerfStats(void);
#endif
#endif
