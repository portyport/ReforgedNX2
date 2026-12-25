#ifndef war3map_h
#define war3map_h

#include "common.h"

/* cmodel.h is included by common.h before common.h reaches its own edict
 * forward declaration, so declare the tag here before using it in prototypes. */
struct edict_s;

#include "session.h"
typedef mapLoadYield_t cmLoadYield_t;

/* Generic byte-mask pathing channels used by the shared router. Existing
 * walkability APIs keep their historical UNWALKABLE behavior; games select
 * the channels and match policy required by their movement rules. */
#define CM_PATHING_UNWALKABLE   0x02
#define CM_PATHING_UNFLYABLE    0x04
#define CM_PATHING_UNSWIMMABLE  0x40
/* Generic query modifier: require every selected static blocker bit instead of
 * the default any-selected-bit match. This is a routing policy bit, not WPM data. */
#define CM_PATHING_REQUIRE_ALL  0x80

/* A bounded point search. Only a scheduled detour may span distant obstacles. */
typedef struct {
    vec2_t const *from, *target;
    float radius;
    uint8_t blocked_flags; /* channels + query modifiers; 0 preserves legacy UNWALKABLE */
    bool detour; /* one complete search on grant, never a per-frame steering query */
} pathAccelParams_t;

struct War3MapVertex {
    uint16_t accurate_height;
    uint16_t waterlevel;
    uint8_t mapedge;
    uint8_t ground;
    uint8_t ramp;
    uint8_t blight;
    uint8_t water;
    uint8_t boundary;
    uint8_t groundVariation;
    uint8_t cliffVariation; // used also to mark mid-ramp
    uint8_t level;
    uint8_t cliff;
};

struct war3map {
    uint32_t header;
    uint32_t version;
    uint8_t tileset;
    uint32_t custom;
    uint32_t *grounds;
    uint32_t *cliffs;
    vec2_t center;
    uint32_t width;
    uint32_t height;
    handle_t vertices;
    uint32_t num_grounds;
    uint32_t num_cliffs;
};

/* Synchronous format parsers cooperatively yield through the caller-owned callback. A map that cannot be loaded
 * raises ERR_DROP (Com_Error, or gi.error in the game module) and does not return (docs/architecture/runtime.md#errors). */
void CM_LoadMap(cstring_t mapFilename, cmLoadYield_t yield);
uint32_t CM_GetMapChecksum(void);
bool CM_IsMapLoaded(cstring_t mapFilename);
float CM_GetHeightAtPoint(float sx, float sy);
float CM_GetWaterHeightAtPoint(float sx, float sy);
int32_t CM_GetCliffLevelAtPoint(float sx, float sy);
doodad_t *CM_GetDoodads(void);
//mapPlayer_t const *CM_GetPlayer(uint32_t index);
uint32_t CM_GetLocalPlayerNumber(void);
mapInfo_t const *CM_GetMapInfo(void);
bool CM_ReadMapInfo(cstring_t filename, mapInfo_t *info);
void CM_FreeMapInfo(mapInfo_t *info);
/* war3map.wts text into info->strings, one mapTrigStr_t per STRING entry; CM_FreeMapInfo frees them. */
void CM_ParseStrings(cstring_t text, mapInfo_t *info);
void CM_ReadAbilities(handle_t archive);
void CM_ReadDestructables(handle_t archive);
void CM_ReadBuffs(handle_t archive);
void CM_ReadUpgrades(handle_t archive);
void CM_ReadDoodadOverrides(handle_t archive);
vec2_t CM_GetNormalizedMapPosition(float x, float y);
vec2_t CM_GetDenormalizedMapPosition(float x, float y);
bool CM_ClosestPathablePoint(vec2_t const *location, vec2_t *out);
bool CM_ClosestPathablePointForRadius(vec2_t const *location, float radius, vec2_t *out);
/* Bracket one group order: its point orders share one unit stamp of the pathing map (nothing moves or dies in
 * between). Nests; the stamp is dropped at the outermost end. */
void CM_BeginPathingBatch(void);
void CM_EndPathingBatch(void);
bool CM_ClosestPathablePointForRadiusFlags(vec2_t const *location, float radius, uint8_t blocked_flags,
                                           vec2_t *out);
bool CM_ClosestReachablePointForRadius(vec2_t const *from, vec2_t const *target, float radius, vec2_t *out);
bool CM_ClosestReachablePointForRadiusFlags(vec2_t const *from, vec2_t const *target, float radius,
                                            uint8_t blocked_flags, vec2_t *out);
bool CM_ClosestReachablePointWithinForRadiusFlags(vec2_t const *from, vec2_t const *target, float radius,
                                                  uint8_t blocked_flags, float reach, vec2_t *out);
uint32_t CM_StaticRegionForRadius(vec2_t const *location, float radius);
bool CM_PointIsPathableForRadius(vec2_t const *location, float radius);
bool CM_PointIsPathableForRadiusFlags(vec2_t const *location, float radius, uint8_t blocked_flags);
int CM_FootprintCells(float radius);
/* Pure size classification for routing and presentation. A remote client has no server pathmap. */
#define PATH_FOOTPRINT_MAX_CELLS 4
static inline int CM_FootprintCellsForSize(float radius, float cell) {
    float const side = MAX(0.f, radius) / (cell * 0.5f);
    return 1 + (int)MIN(side, PATH_FOOTPRINT_MAX_CELLS - 1);
}
bool CM_LineIsWalkable(vec2_t const *a, vec2_t const *b);
/* Optional byte-mask pathing sample used by generic local presentation.
 * Backends without a compatible cell mask return false and clear flags. */
bool CM_GetPathingFlagsAt(vec2_t const *location, uint8_t *flags);
bool CM_TerrainPointIsWalkable(vec2_t const *location);
bool CM_TerrainPointIsSwimmable(vec2_t const *location);
bool CM_LineIsWalkableForRadius(vec2_t const *a, vec2_t const *b, float radius);
bool CM_LineIsPathableForRadiusFlags(vec2_t const *a, vec2_t const *b, float radius, uint8_t blocked_flags);
bool CM_TracePathableLine(vec2_t const *a, vec2_t const *b, float radius, uint8_t blocked_flags, vec2_t *last);
/* A bounded local A* route. The caller owns the waypoint array and may
 * continue a PARTIAL prefix with another query or a shared flow field.
 * COMPLETE means A* reached the legal (possibly corrected) navigation goal,
 * not that an order/ability has completed. NONE has no usable progress.
 * Each emitted segment is checked with the same radius/mask line predicate
 * as direct routing. The last point is result.endpoint. */
typedef enum {
    CM_ROUTE_NONE,
    CM_ROUTE_COMPLETE,
    CM_ROUTE_PARTIAL
} cmRouteStatus_t;

typedef struct {
    cmRouteStatus_t status;
    uint32_t count;
    uint32_t map_revision;
    vec2_t endpoint;
    vec2_t navigation_goal;
    bool goal_adjusted;
    bool truncated;
} cmRoutePath_t;

/* Optional local-only occupancy veto; true means the candidate footprint is
 * blocked. No state is inserted into the shared pathmap or flow cache. */
typedef bool (*cmRouteBlocked_t)(vec2_t const *point, void *context);
bool CM_FindBoundedPathWithBlockers(pathAccelParams_t const *params, vec2_t *points,
                                    uint32_t capacity, cmRoutePath_t *result,
                                    cmRouteBlocked_t blocked, void *context);
bool CM_FindBoundedPath(pathAccelParams_t const *params, vec2_t *points,
                        uint32_t capacity, cmRoutePath_t *result);
uint32_t CM_GetPathRevision(void);
bool CM_FindPathWaypoint(pathAccelParams_t const *params, vec2_t *out);
bool CM_GetTerrainPathingFlagsAt(vec2_t const *location, uint8_t *flags);
/* Sets (blocked) or clears the mask bits of the authored terrain cell at location, for scripts that edit the map's
 * own pathing; returns the cell index, or -1 off the map. The caller rebakes with CM_BakeTerrainCell. */
int32_t CM_SetTerrainPathingFlags(vec2_t const *location, uint8_t mask, bool blocked);
float CM_PathDistanceForRadiusFlags(vec2_t const *from, vec2_t const *target, float radius, uint8_t blocked_flags);
bool CM_FindDirectApproachPointForRadius(vec2_t const *from, vec2_t const *target, float range, float radius, vec2_t *out);
float CM_PathCellWorldSize(void);
uint32_t CM_RequestHeatmapForRadius(struct edict_s *goalentity, float radius);
uint32_t CM_RequestHeatmapForRadiusFlags(struct edict_s *goalentity, float radius, uint8_t blocked_flags);
bool CM_ActivateCachedFlowForFlags(uint32_t generation, uint8_t blocked_flags);
void CM_ProcessPathJobs(uint32_t work_budget);
bool CM_FindApproachPointToFootprintForRadius(struct edict_s const *target, vec2_t const *from, float range, float radius, vec2_t *out);
bool CM_FindInnerApproachPointToFootprintForRadius(struct edict_s const *target, vec2_t const *from, float range, float radius, vec2_t *out);
/* Distance from a world point to the target entity's authored no-walk
 * pathing footprint. Returns FLT_MAX when the target has no usable footprint. */
float CM_DistanceToPathingFootprint(struct edict_s const *target, vec2_t const *point);
float CM_DistanceToPathingFootprintFlags(struct edict_s const *target, vec2_t const *point,
                                         uint8_t blocked_flags);
/* The larger axis gap from a world point to the same footprint: a mover whose square of CM_FootprintCells cells is
 * pressed against it stands half that square off. FLT_MAX without a usable footprint. */
float CM_SquareGapToPathingFootprint(struct edict_s const *target, vec2_t const *point);
box2_t CM_GetWorldBounds(void);

void CM_BakeStaticObstacles(void);
void CM_AddStaticObstacle(struct edict_s const *);
void CM_BakeTerrainCell(int32_t cell); /* the same after a change of one terrain cell alone */
void CM_InvalidatePathCache(void);
void CM_SetupPathMap(uint32_t width, uint32_t height, uint8_t const *cells);

#endif
