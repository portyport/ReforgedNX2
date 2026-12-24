/*
 * r_war3map_bounds.c - war3map.w3i as the renderer keeps it for the drawn map: the flags that turn shore waves on, and
 * the playable area the minimap shows. World Editor draws war3mapMap.blp over the terrain less the w3i's four margins,
 * and 1.29.2 lays fog, contacts and the camera box over that same area (issue #509,
 * docs/games/warcraft-3/minimap-playable-area.md).
 */
#include "r_war3map.h"
#include "renderer/r_game.h"

static w3MapInfo_t w3_map_info; /* the drawn map's; zero (no shore waves, the whole terrain) without a usable w3i */
static rect_t w3_boundary; /* world units, shared by ground and model tint until the terrain changes */
static bool w3_boundary_valid;

void R_W3InvalidateBoundary(void) { w3_boundary_valid = false; }

uint32_t R_W3MapFlags(void) { return w3_map_info.flags; }

/* Keep the drawn map's w3i (NULL forgets it). A w3i that does not read, or margins the terrain in tr.world cannot
 * hold, are logged and dropped: no shore waves, or a minimap that spans the whole terrain; false then. */
bool R_W3LoadMapInfo(uint8_t const *data, size_t size) {
    w3MapInfo_t info = { 0 };
    R_W3InvalidateBoundary();
    w3_map_info = info;
    if (!R_W3ParseMapInfo(data, size, &info)) {
        if (data) fprintf(stderr, "WC3 renderer: invalid war3map.w3i; shore waves are off, the minimap shows the "
                          "whole terrain\n");
        return false;
    }
    int32_t const *m = info.margins, cols = tr.world ? (int32_t)tr.world->width - 1 : 0;
    int32_t const rows = tr.world ? (int32_t)tr.world->height - 1 : 0;
    bool const fits = m[0] >= 0 && m[1] >= 0 && m[2] >= 0 && m[3] >= 0 && m[0] + m[1] < cols && m[2] + m[3] < rows;
    if (!fits) {
        fprintf(stderr, "WC3 renderer: war3map.w3i margins %d %d %d %d do not fit %dx%d tiles; the minimap shows the "
                "whole terrain\n", m[0], m[1], m[2], m[3], cols, rows);
        memset(info.margins, 0, sizeof(info.margins));
    }
    w3_map_info = info;
    return fits;
}

/* The map's playable area in world units: the terrain less war3map.w3i's four margins. */
static rect_t R_W3PlayableWorld(void) {
    int32_t const *m = w3_map_info.margins;
    vec2_t const at = R_WorldOrigin(), size = R_WorldSize();
    return MAKE(rect_t, at.x + m[0] * TILE_SIZE, at.y + m[2] * TILE_SIZE, size.x - (m[0] + m[1]) * TILE_SIZE,
                size.y - (m[2] + m[3]) * TILE_SIZE);
}

/* The playable area in world units: the minimap frame's content, where contacts, the camera box and clicks map. */
rect_t R_MinimapWorld(void) {
    if (!tr.world) return (rect_t){ 0 };
    if (tr.viewDef.minimapWorld.w > 0 && tr.viewDef.minimapWorld.h > 0) return tr.viewDef.minimapWorld;
    return R_W3PlayableWorld();
}

/* #2653: changing W3I margins alone left the tint fixed in 1.29.2. Either W3E flag at a tile's southwest
 * vertex can extend the dark border. Only complete outer strips move the rectangular shader bounds.
 * Defer the scan until a fog view needs it so editor brush strokes without fog never walk the map. */
static rect_t R_W3BoundaryWorld(void) {
    war3map_t const *map = tr.world;
    if (!map || !map->vertices) return (rect_t){ 0 };
    if (w3_boundary_valid) return w3_boundary;
    war3mapVertex_t const *v = map->vertices;
    uint32_t left = map->width, bottom = map->height, right = 0, top = 0;
    for (uint32_t y = 0; y + 1 < map->height; y++) {
        for (uint32_t x = 0; x + 1 < map->width; x++) {
            war3mapVertex_t const *tile = &v[y * map->width + x];
            if (tile->mapedge || tile->boundary) continue;
            left = MIN(left, x), bottom = MIN(bottom, y);
            right = MAX(right, x + 1), top = MAX(top, y + 1);
        }
    }
    w3_boundary_valid = true;
    if (!right) return w3_boundary = (rect_t){ 0 };
    w3_boundary = MAKE(rect_t, map->center.x + left * TILE_SIZE, map->center.y + bottom * TILE_SIZE,
                       (right - left) * TILE_SIZE, (top - bottom) * TILE_SIZE);
    return w3_boundary;
}

/* 1.29.2's BoundaryObject tint is one weight per model. The west and south thresholds start half a tile outside
 * the playable rectangle. East and north start at the rectangle's maximum coordinates (#1766, #2334).
 * A view without boundary tint, an exempt model, or a model drawn without fog has zero weight. */
float R_W3BoundaryObject(renderEntity_t const *entity) {
    if (tr.scene.fogBounds.z <= tr.scene.fogBounds.x ||
        (entity->flags & (RF_NO_FOGOFWAR | RF_NO_BOUNDARY_TINT))) return 0.0f;
    rect_t const a = R_W3BoundaryWorld();
    vec2_t const o = R_W3GroundOrigin(entity);
    float const half_tile = TILE_SIZE * 0.5f;
    return o.x <= a.x - half_tile || o.y <= a.y - half_tile ||
           o.x >= a.x + a.w || o.y >= a.y + a.h ? 1.0f : 0.0f;
}

/* Where 1.29.2's boundary tint begins (#1676): the playable area in the fog texture's coordinates, (world - origin) /
 * size as R_SetupTextureMatrix maps v_texcoord2. The map's own edge: SetCameraBounds moves the minimap's area only. */
vec4_t R_FogBoundary(void) {
    rect_t const area = R_W3BoundaryWorld();
    vec2_t const at = R_WorldOrigin(), size = R_WorldSize();
    if (!tr.world || size.x <= 0 || size.y <= 0) return (vec4_t){ 0 };
    return (vec4_t){ (area.x - at.x) / size.x, (area.y - at.y) / size.y, (area.x + area.w - at.x) / size.x,
                     (area.y + area.h - at.y) / size.y };
}

/* The playable part of the fog grid, which spans the whole terrain. The minimap fog shader flips v, so uv's top is
 * the north edge: the top margin. */
rect_t R_W3MinimapFogUV(void) {
    rect_t const area = R_MinimapWorld();
    vec2_t const at = R_WorldOrigin(), size = R_WorldSize();
    if (size.x <= 0 || size.y <= 0) return MAKE(rect_t, 0, 0, 1, 1);
    return MAKE(rect_t, (area.x - at.x) / size.x, 1 - (area.y + area.h - at.y) / size.y,
                area.w / size.x, area.h / size.y);
}
