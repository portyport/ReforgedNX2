#include "r_terrain_layers.h"
#include "../r_hd.h"

void R_DrawTerrainSegment(mapsegment_t const *segment, uint32_t mask) {
    if (!segment || (segment->layer_mask && !(segment->layer_mask & mask)) ||
        !Frustum_ContainsAABox(&tr.viewDef.frustum, &segment->bbox))
        return;
    FOR_EACH_LIST(maplayer_t, layer, segment->layers) {
        if (((1 << layer->type) & mask) == 0)
            continue;
        R_HdBindGround(layer->texture);
        tr.shader_default.state.baseColor = layer->type == MAPLAYERTYPE_WATER
            ? tr.viewDef.waterBaseColor
            : (vec4_t){ 1.0f, 1.0f, 1.0f, 1.0f };
        /* Enhanced lighting: cliffs get painted relief, water its reflection and glint. */
        tr.shader_default.state.surface = layer->type == MAPLAYERTYPE_WATER ? SURFACE_WATER
            : layer->type == MAPLAYERTYPE_CLIFF ? SURFACE_RELIEF : SURFACE_PLAIN;
        R_ApplyShader(&tr.shader_default);
        R_DrawBuffer(layer->buffer, layer->num_vertices);
    }
    tr.shader_default.state.baseColor = (vec4_t){ 1.0f, 1.0f, 1.0f, 1.0f };
    tr.shader_default.state.surface = SURFACE_PLAIN;
}
