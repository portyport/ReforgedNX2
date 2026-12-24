/*
 * cl_scene_fog.c: the server-authored scene fog (CS_SCENE_FOG) copied into the view. A file of its own so the core
 * tests reach it without cl_view.c's renderer and world state.
 */
#include "client.h"

/* Copy CS_SCENE_FOG into the world view; a menu or portrait view and a cleared string draw no fog. */
void V_UpdateSceneFog(viewDef_t *view, bool world) {
    static bool invalid_logged;
    int style = 0;
    float start = 0.0f, end = 0.0f, density = 0.0f;
    float red = 0.0f, green = 0.0f, blue = 0.0f, thin = 0.0f;
    vec4_t height = {0};
    int sky = 0, count;

    if (!view) return;
    view->fogEnable = false;
    view->fogEquation = FOG_LINEAR;
    view->fogStart = view->fogEnd = view->fogDensity = view->fogThin = 0.0f;
    view->fogHeight = (vec4_t){0};
    view->fogOverSky = false;
    view->fogColor = (vec3_t){0};
    if (!world || !*cl.configstrings[CS_SCENE_FOG]) {
        invalid_logged = false;
        return;
    }
    count = sscanf(cl.configstrings[CS_SCENE_FOG], "%d %f %f %f %f %f %f %f %f %f %f %f %d", &style, &start, &end, &density,
                   &red, &green, &blue, &height.x, &height.y, &height.z, &height.w, &thin, &sky);
    if (count != 7 && count != 13) {
        if (!invalid_logged) fprintf(stderr, "CL: invalid scene fog configstring\n");
        invalid_logged = true;
        return;
    }
    if (style > FOG_EQUATIONS) {
        if (!invalid_logged) fprintf(stderr, "CL: scene fog style %d names no fog equation\n", style);
        invalid_logged = true;
        return;
    }
    invalid_logged = false;
    if (style <= 0) return;
    /* Fix (#991): the density was dropped and every style drew the linear ramp; 1.29.2 draws styles 2 and 3
     * (SetTerrainFogEx 1 and 2) as exponential curves in the density alone. */
    view->fogEnable = true;
    view->fogEquation = (fogEquation_t)(style - 1);
    view->fogStart = start;
    view->fogEnd = end;
    view->fogDensity = density;
    view->fogThin = thin;
    view->fogHeight = height;
    view->fogOverSky = sky != 0;
    view->fogColor = (vec3_t){ red, green, blue };
}
