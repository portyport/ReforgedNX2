/* r_shader_hd_ground.c - the ground's program in the Reforged and Definitive graphics (docs/nx/hd-graphics.md).
 *
 * It takes sd_default's state and stands in for it while the view's lighting is LIGHTING_HD: tiles, cliffs, blight, the
 * pictures laid on them, and water. The ground's vertices have no tangents; how the picture lies on the screen gives
 * the normal map its axes. */
#include "r_local.h"
#include "r_shader.h"
#include "r_hd_glsl.h"
#include "r_hd_water_glsl.h"

#define SHADER_TYPE defaultState_t
const shader_desc_t sd_ground_hd = {
    .Name = "ground_hd",
    .Uniforms = {
        UNIFORM(viewProjection, UT_FLOAT_MAT4, PRECISION_HIGH),
        UNIFORM(textureMatrix,  UT_FLOAT_MAT4, PRECISION_HIGH),
        UNIFORM(model,          UT_FLOAT_MAT4, PRECISION_HIGH),
        UNIFORM(lightMatrix,    UT_FLOAT_MAT4, PRECISION_HIGH),
        UNIFORM(normalMatrix,   UT_FLOAT_MAT3_TRANSPOSE, PRECISION_HIGH),
        UNIFORM(lightCount,     UT_INT,        PRECISION_LOW),
        UNIFORM(lights,         UT_FLOAT_MAT4, PRECISION_HIGH, BZ_TERRAIN_LIGHT_MAX),
        UNIFORM(texture,        UT_SAMPLER_2D, PRECISION_LOW),
        UNIFORM(shadowmap,      UT_SAMPLER_2D, PRECISION_LOW),
        UNIFORM(fogOfWar,       UT_SAMPLER_2D, PRECISION_LOW),
        UNIFORM(normalMap,      UT_SAMPLER_2D, PRECISION_HIGH),
        UNIFORM(ormMap,         UT_SAMPLER_2D, PRECISION_LOW),
        BZ_HD_UNIFORMS,
        UNIFORM(material,       UT_INT,        PRECISION_LOW),
        UNIFORM(fogEnable,      UT_BOOL,       PRECISION_LOW),
        UNIFORM(fogColor,       UT_FLOAT_VEC3, PRECISION_LOW),
        UNIFORM(fogParams,      UT_FLOAT_VEC4, PRECISION_HIGH),
        UNIFORM(fogShape,       UT_FLOAT_VEC4, PRECISION_HIGH),
        UNIFORM(baseColor,      UT_FLOAT_VEC4, PRECISION_LOW),
        UNIFORM(shadowMode,     UT_INT,        PRECISION_LOW),
        UNIFORM(shadeColor,     UT_FLOAT_VEC4, PRECISION_LOW),
        UNIFORM(shadeGrid,      UT_FLOAT_VEC3, PRECISION_HIGH),
        UNIFORM(surface,        UT_INT,        PRECISION_LOW),
        UNIFORM(sceneMap,       UT_SAMPLER_2D, PRECISION_HIGH),
        UNIFORM_AT(scene.waterLook, waterLook, UT_FLOAT_VEC2, PRECISION_HIGH),
        UNIFORM_AT(scene.waterArea, waterArea, UT_FLOAT_VEC4, PRECISION_HIGH),
        UNIFORM_AT(scene.surface.tint,  waterTint,  UT_FLOAT_VEC4, PRECISION_HIGH),
        UNIFORM_AT(scene.surface.shape, waterShape, UT_FLOAT_VEC4, PRECISION_HIGH),
        UNIFORM_AT(scene.surface.waves, waterWaves, UT_FLOAT_VEC4, PRECISION_HIGH),
        UNIFORM_AT(scene.fogBounds, fogBounds, UT_FLOAT_VEC4, PRECISION_HIGH),
        UNIFORM_AT(scene.fogTexels, fogTexels, UT_FLOAT_VEC2, PRECISION_HIGH),
        BZ_SCENE_UNIFORMS,
    },
    .Attributes = {
        ATTRIB(position, attrib_position, UT_FLOAT_VEC3),
        ATTRIB(texcoord, attrib_texcoord, UT_FLOAT_VEC2),
        ATTRIB(normal,   attrib_normal,   UT_FLOAT_VEC3),
        ATTRIB(color,    attrib_color,    UT_COLOR),
    },
    .Shared = {
        SHARED(texcoord,    UT_FLOAT_VEC2),
        SHARED(texcoord2,   UT_FLOAT_VEC2),
        SHARED(normal,      UT_FLOAT_VEC3),
        SHARED(worldPos,    UT_FLOAT_VEC3),
        SHARED(color,       UT_COLOR),
        SHARED(shadow,      UT_FLOAT_VEC4),
    },
    .VertexBody =
        BZ_SURFACES_GLSL
        BZ_HD_WATER_VERTEX_GLSL
        "vec4 vert() {\n"
        "  vec4 pos = u_model * vec4(a_position, 1.0);\n"
        "  if (u_surface == SURFACE_WATER && u_waterWaves.w != 0.0) pos.z += water_rise(pos.xy) * u_waterWaves.w;\n"
        "  v_texcoord = a_texcoord;\n"
        "  v_texcoord2 = (u_textureMatrix * pos).xy;\n"
        "  v_normal = normalize(u_normalMatrix * a_normal);\n"
        "  v_worldPos = pos.xyz;\n"
        "  v_shadow = u_lightMatrix * pos;\n"
        "  v_color = a_color;\n"
        "  return u_viewProjection * pos;\n"
        "}\n",
    .FragmentBody =
        BZ_ENHANCED_FOG_GLSL
        BZ_SURFACES_GLSL
        BZ_SHADOW_GLSL
        BZ_HD_GLSL(BZ_TERRAIN_LIGHT_MAX)
        BZ_GROUND_SHADE_GLSL
        BZ_FOW_BOUNDARY_GLSL
        BZ_FOW_TERRAIN_GLSL
        "const int HD_HAS_NORMAL = " R_GLSL_INT(BZ_HD_HAS_NORMAL) ";\n"
        "const int HD_HAS_ORM = " R_GLSL_INT(BZ_HD_HAS_ORM) ";\n"
        "#ifdef HD_LOOK\n"
        "const float HD_GROUND_RELIEF = HD_LOOK == HD_RPG ? 1.5 : 1.0;\n"
        "#else\n"
        "const float HD_GROUND_RELIEF = 1.0;\n"
        "const float HD_GROUND_GAIN = 1.4;\n" /* measured, the one constant of the light no file has: the same on every map */
        "#endif\n"
        BZ_HD_WATER_GLSL
        "vec4 frag() {\n"
        "  if (u_surface == SURFACE_WATER) return water_frag();\n"
        "  vec4 texel = texture(u_texture, v_texcoord, u_texelBias), col = texel * v_color * u_baseColor;\n"
        "  vec3 dx = dFdx(v_worldPos), dy = dFdy(v_worldPos);\n"
        "  vec2 ux = dFdx(v_texcoord), uy = dFdy(v_texcoord);\n"
        "  vec3 n = normalize(v_normal), view = normalize(u_eye - v_worldPos);\n"
        "  if (n.z > 0.0) n = normalize(vec3(n.xy, mix(n.z, pow(n.z, 8.0), n.z)));\n" /* slopes look steeper */
        "  vec3 orm = (u_material & HD_HAS_ORM) != 0 ? texture(u_ormMap, v_texcoord, u_texelBias).rgb : vec3(1.0, 0.9, 0.0);\n"
        "  if ((u_material & HD_HAS_NORMAL) != 0) {\n"
        "    float turn = ux.x * uy.y - uy.x * ux.y;\n" /* negative where the picture lies mirrored */
        "    vec3 t = (dx * uy.y - dy * ux.y) * sign(turn), down = (dy * ux.x - dx * uy.x) * sign(turn);\n"
        "    n = hd_normal(n, vec4(t, dot(cross(n, t), down) > 0.0 ? -1.0 : 1.0), texture(u_normalMap, v_texcoord, u_texelBias).rg, HD_GROUND_RELIEF);\n"
        "  }\n"
        "#ifdef HD_LOOK\n"
        "  hd_look_ground(orm);\n"
        "#endif\n"
        "  if ((u_material & " R_GLSL_INT(BZ_HD_LAID) ") != 0 && col.a <= 0.0) return vec4(0.0);\n"
        "  float visible = u_shadowMode == SHADOW_RECEIVE ? shadow_visibility(u_shadowmap, v_shadow) : 1.0;\n"
        "#ifdef HD_LOOK\n"
        "  vec3 land = hd_linear(col.rgb);\n"
        "  land *= u_groundGain.x / (1.0 + land * (u_groundGain.x - 1.0));\n" /* dark ground gains it all, white none */
        "#else\n"
        "  vec3 land = hd_linear(col.rgb) * HD_GROUND_GAIN;\n"
        "#endif\n"
        "  vec3 lit = hd_shade(land, orm, n, view, v_worldPos, visible,\n"
        "                      (u_material & HD_HAS_ORM) != 0, HD_GROUND_SHARE);\n"
        "#ifdef HD_LOOK\n"
        "  col.rgb = hd_display(hd_look_finish(hd_grade(lit), v_worldPos.xy));\n"
        "#else\n"
        "  col.rgb = hd_display(hd_grade(lit));\n"
        "#endif\n"
        "  if (u_shadowMode == SHADOW_BAKED) col.rgb = mix(col.rgb, u_shadeColor.rgb, u_shadeColor.a * ground_shade());\n"
        "#ifdef USE_FOGOFWAR\n"
        "  col.rgb = apply_fow_terrain(col.rgb, texture(u_fogOfWar, v_texcoord2).r, fow_boundary());\n"
        "#endif\n"
        BZ_SCENE_FOG_GLSL
        "  return col;\n"
        "}\n",
};
#undef SHADER_TYPE

static shaderProg_t ground_hd[QUENCHING_LOOKS];

/* Without a light it is the shadow map's cliff pass or a view that has none: the classic program's. */
shaderProg_t *R_HdGroundShader(defaultState_t const *state) {
    if (state->scene.mode != LIGHTING_HD || !state->lightCount || state->shadowMode == BZ_SHADOW_CAST) return NULL;
    shaderProg_t *hd = &ground_hd[state->scene.look];
    if (!hd->progid) {
        static defaultState_t units; /* too large for the stack; the units the loader hands out are not these */
        defaultState_t *own = &tr.shader_default.state;
        R_LoadShaderState(&(shaderLoad_t){ .desc = &sd_ground_hd, .defines = R_HdShaderDefines(false, state->scene.look), .prog = hd,
                                           .state = &units, .state_size = sizeof(units) });
        own->texture = units.texture, own->shadowmap = units.shadowmap, own->fogOfWar = units.fogOfWar;
        own->normalMap = HD_UNIT_NORMAL, own->ormMap = HD_UNIT_ORM, own->sceneMap = HD_UNIT_SCENE;
        own->pointShadows = HD_UNIT_POINT_SHADOWS, own->cloudMap = HD_UNIT_CLOUDS;
        own->environment = HD_UNIT_ENVIRONMENT, own->environmentNight = HD_UNIT_ENVIRONMENT_NIGHT;
        own->around = HD_UNIT_AROUND, own->aroundNight = HD_UNIT_AROUND_NIGHT;
    }
    return hd;
}

void R_ShutdownHdGroundShader(void) { FOR_LOOP(i, QUENCHING_LOOKS) R_DeleteShader(&ground_hd[i]); }
