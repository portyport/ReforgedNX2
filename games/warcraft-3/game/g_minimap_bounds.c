#include "g_local.h"

box2_t G_CameraBoundsRect(float const bounds[8]) {
    return MAKE(box2_t,
        .min = {
            MIN(MIN(bounds[0], bounds[2]), MIN(bounds[4], bounds[6])),
            MIN(MIN(bounds[1], bounds[3]), MIN(bounds[5], bounds[7])),
        },
        .max = {
            MAX(MAX(bounds[0], bounds[2]), MAX(bounds[4], bounds[6])),
            MAX(MAX(bounds[1], bounds[3]), MAX(bounds[5], bounds[7])),
        });
}

box2_t G_PlayableMapBounds(void) {
    mapCameraBounds_t const *camera = &level.mapinfo->cameraBounds;
    box2_t playable = CM_GetWorldBounds();

    /* W3I complements describe the terrain cells outside the playable map.
     * They are not the values returned by the JASS GetCameraMargin native. */
    playable.min.x += camera->complement.left * TILE_SIZE;
    playable.max.x -= camera->complement.right * TILE_SIZE;
    playable.min.y += camera->complement.bottom * TILE_SIZE;
    playable.max.y -= camera->complement.top * TILE_SIZE;
    return playable;
}

/* 1.29.2 keeps each GetCameraMargin inset as SetCameraBounds moves the corresponding edge
 * (#1106, minimap-bounds.j). Clearing the override restores the renderer's original playable area. */
void G_PublishMinimapBounds(void) {
    if (!level.mapinfo) return;
    box2_t const original = G_CameraBoundsRect(level.mapinfo->cameraBounds.bounds);
    box2_t const live = level.camera_bounds;
    box2_t area = G_PlayableMapBounds();
    /* SV_QueuePendingConfigStrings skips empty values. A live reset must reach existing clients. */
    char value[MAX_PATHLEN] = "default";
    if (live.min.x != original.min.x || live.min.y != original.min.y ||
        live.max.x != original.max.x || live.max.y != original.max.y) {
        area.min.x += live.min.x - original.min.x;
        area.min.y += live.min.y - original.min.y;
        area.max.x += live.max.x - original.max.x;
        area.max.y += live.max.y - original.max.y;
        snprintf(value, sizeof(value), "%.9g %.9g %.9g %.9g", area.min.x, area.min.y,
                 area.max.x - area.min.x, area.max.y - area.min.y);
    }
    gi.configstring(CS_MINIMAP_WORLD, value);
}
