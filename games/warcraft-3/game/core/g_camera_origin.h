#ifndef G_CAMERA_ORIGIN_H
#define G_CAMERA_ORIGIN_H

#include "../g_local.h"

/* Compose a server camera sample on the camera's smoothed ground, the one 1.29.2's GetCameraTargetPositionZ reports and
 * the client's renderer draws on; it was the exact ground under the target, which a cliff or a bump moved by its whole
 * height (#1233). */
static vec3_t G_MakeCameraOrigin(gameClient_t *client, float x, float y, float z_offset) {
    float const base = CM_GetCameraHeightAtPoint(x, y) + CM_GetCameraHeightOffset();
    client->camera.target_height = base;
    return (vec3_t){ x, y, base + z_offset };
}

/* A camera of 3.0's absolute type stands at its own height; its client is told not to follow the ground between two
 * samples. Runs after whatever composed the view's origin on the ground. */
static void G_HoldAbsoluteCamera(gameClient_t *client, camerasetup_t const *now) {
    bool const absolute = now->type == CAMERA_TYPE_ABSOLUTE;
    SET_FLAG(client->ps.rdflags, RDF_CAMERA_ABSOLUTE, absolute);
    if (absolute) client->ps.vieworigin.z = now->z_absolute;
}

/* A zero timer can read main's completed move before the first G_RunClients (#2315). Leave moving cameras
 * to their controllers and keep reads inside main on the start location. */
static void G_ApplyInitialCameraPositions(void) {
    FOR_LOOP(i, game.max_clients) FOR_CLIENT_VIEWS(game.clients + i) {
        gameClient_t *client = game.clients + i;
        vec2_t const p = client->camera.state.position;
        if (client->camera.pan.active || client->camera.rotate.active || client->camera.target_controller ||
            client->camera.end_time > G_Time()) continue;
        if (p.x == client->ps.vieworigin.x && p.y == client->ps.vieworigin.y) continue;
        client->ps.vieworigin = G_MakeCameraOrigin(client, p.x, p.y, client->camera.state.z_offset);
        G_HoldAbsoluteCamera(client, &client->camera.state);
    }
}

#endif
