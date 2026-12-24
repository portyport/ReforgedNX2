/*
 * r_air_marks.c -- Show Air To Ground Indicators: a small ring on the ground straight under every flyer, which tells
 * where it really is, so what reaches it and what it covers. r_air_indicators: 0 never, 1 in the alliance colours of
 * the selection rings, 2 in the owner's team colour.
 */
#include "r_local.h"
#include "r_game.h"

#define AIR_MARK_RADIUS 28.0f // world units; well inside the smallest flyer's selection ring
#define AIR_MARK_ALPHA 220

void R_DrawAirMarks(void) {
    int const mode = atoi(ri.CvarString ? ri.CvarString("r_air_indicators", "0") : "0");
    if (mode < 1) return;
    FOR_LOOP(i, tr.viewDef.num_entities) {
        renderEntity_t const *entity = tr.viewDef.entities + i;
        /* RF_RING_ALOFT: the flag of a flyer, whose own rings hang in the air. */
        if ((entity->flags & RF_HIDDEN) || !entity->model || !(entity->flags & RF_RING_ALOFT)) continue;
        int const relation = entity->flags & RF_HOSTILE ? RING_HOSTILE :
                             entity->flags & RF_NEUTRAL ? RING_NEUTRAL : RING_FRIEND;
        color32_t color = mode == 2 ? R_TeamColor(entity->team) : tr.ring_color[RING_SELECTED][relation];
        vec2_t const at = { entity->origin.x, entity->origin.y };
        color.a = AIR_MARK_ALPHA;
        R_RenderSplat(&at, AIR_MARK_RADIUS, tr.texture[TEX_SELECTION_CIRCLE], R_SPLAT_SHADER(&tr.shader_splat), color);
    }
}
