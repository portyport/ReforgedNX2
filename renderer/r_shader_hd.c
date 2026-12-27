/* r_shader_hd.c - the model program of the Reforged and Definitive graphics (docs/nx/hd-graphics.md).
 *
 * It takes the classic program's state and stands in for it while the view's lighting is LIGHTING_HD (R_UploadShader),
 * so what draws models sets one state for both. A layer without the HD textures, a classic model's, is lit as a rough
 * surface with its own normals. */
#include "r_local.h"
#include "r_shader.h"
#include "r_hd_glsl.h"
#include <assert.h>

/* Valid until the next call. */
cstring_t R_HdShaderDefines(bool instancing, int look) {
    static char defines[288];
    int const n = snprintf(defines, sizeof(defines), "%s", R_ShaderDefines(instancing));
    if (look) snprintf(defines + n, sizeof(defines) - (size_t)n, "#define HD_LOOK %d\n", look);
    return defines;
}

#define SHADER_TYPE modelState_t
const shader_desc_t sd_model_hd = {
    .Name = "model_hd",
    .Uniforms = {
        UNIFORM(bones, UT_FLOAT_MAT4, PRECISION_HIGH, BZ_BONE_PALETTE_MAX, boneCount),
        UNIFORM(viewProjection,            UT_FLOAT_MAT4, PRECISION_HIGH),
        UNIFORM(lightMatrix,               UT_FLOAT_MAT4, PRECISION_HIGH),
        UNIFORM(textureMatrix,             UT_FLOAT_MAT4, PRECISION_HIGH),
        UNIFORM(lightCount,                UT_INT,        PRECISION_LOW),
        UNIFORM(firstBoneLookupIndex,      UT_FLOAT,      PRECISION_LOW),
        UNIFORM(lights,                    UT_FLOAT_MAT4, PRECISION_HIGH, BZ_MODEL_LIGHT_MAX),
        UNIFORM(model,                     UT_FLOAT_MAT4, PRECISION_HIGH),
        /* Samplers in the order of the units they read: hdUnit_t. */
        UNIFORM(texture,                   UT_SAMPLER_2D, PRECISION_LOW),
        UNIFORM(shadowmap,                 UT_SAMPLER_2D, PRECISION_LOW),
        UNIFORM(fogOfWar,                  UT_SAMPLER_2D, PRECISION_LOW),
        UNIFORM(instances,                 UT_SAMPLER_2D, PRECISION_HIGH),
        UNIFORM(normalMap,                 UT_SAMPLER_2D, PRECISION_HIGH),
        UNIFORM(ormMap,                    UT_SAMPLER_2D, PRECISION_LOW),
        UNIFORM(emissiveMap,               UT_SAMPLER_2D, PRECISION_LOW),
        UNIFORM(teamColor,                 UT_SAMPLER_2D, PRECISION_LOW),
        BZ_HD_UNIFORMS,
        UNIFORM(material,                  UT_INT,        PRECISION_LOW),
        UNIFORM(emissiveGain,              UT_FLOAT,      PRECISION_HIGH),
        UNIFORM(fresnel,                   UT_FLOAT_VEC4, PRECISION_LOW),
        UNIFORM(fresnelTeam,               UT_FLOAT,      PRECISION_LOW),
        UNIFORM(geosetColor,               UT_FLOAT_VEC4, PRECISION_LOW),
        UNIFORM(boundary,                  UT_FLOAT,      PRECISION_LOW),
        UNIFORM(uvMatrix,                  UT_FLOAT_MAT3, PRECISION_HIGH),
        UNIFORM(alphaCutoff,               UT_FLOAT,      PRECISION_LOW),
        UNIFORM(unshaded,                  UT_BOOL,       PRECISION_LOW),
        UNIFORM(fogEnable,                 UT_BOOL,       PRECISION_LOW),
        UNIFORM(fogColor,                  UT_FLOAT_VEC3, PRECISION_LOW),
        UNIFORM(fogParams,                 UT_FLOAT_VEC4, PRECISION_HIGH),
        UNIFORM(fogShape,                  UT_FLOAT_VEC4, PRECISION_HIGH),
        UNIFORM(shadowMode,                UT_INT,        PRECISION_LOW),
        UNIFORM(instanceBase,              UT_INT,        PRECISION_HIGH),
        BZ_SCENE_UNIFORMS,
    },
    .Attributes = {
        ATTRIB(position,     attrib_position,     UT_FLOAT_VEC3),
        ATTRIB(color,        attrib_color,        UT_COLOR),
        ATTRIB(texcoord,     attrib_texcoord,     UT_FLOAT_VEC2),
        ATTRIB(normal,       attrib_normal,       UT_FLOAT_VEC3),
        ATTRIB(skin1,        attrib_skin1,        UT_FLOAT_VEC4),
        ATTRIB(boneWeight1,  attrib_boneWeight1,  UT_FLOAT_VEC4),
        ATTRIB(tangent,      attrib_tangent,      UT_FLOAT_VEC4),
    },
    .Shared = {
        SHARED(color,       UT_COLOR),
        SHARED(shadow,      UT_FLOAT_VEC4),
        SHARED(texcoord,    UT_FLOAT_VEC2),
        SHARED(texcoord2,   UT_FLOAT_VEC3), /* the fog texture's coordinate; z the boundary weight */
        SHARED(normal,      UT_FLOAT_VEC3),
        SHARED(tangent,     UT_FLOAT_VEC4),
        SHARED(worldPos,    UT_FLOAT_VEC3),
    },
    .VertexBody =
        "#ifdef BZ_USE_INSTANCING\n"
        BZ_INSTANCE_GLSL
        "#endif\n"
        "vec3 direction(vec3 v) {\n"
        "  float size = dot(v, v);\n"
        "  return size > 1.0e-12 ? v * inversesqrt(size) : vec3(0.0);\n"
        "}\n"
        /* Who stands in the grass presses it down and outwards; weight 1 is how far a vertex gives (r_foliage.c). */
        "#ifndef BZ_USE_INSTANCING\n"
        "vec3 pushed(vec3 at, float gives) {\n"
        "  for (int i = 0; i < " R_GLSL_INT(BZ_PLANT_PUSHERS) "; ++i) {\n"
        "    vec4 by = u_bones[" R_GLSL_INT(BZ_PLANT_PUSHERS_AT) " + i / 4][i % 4];\n"
        "    if (by.w <= 0.0) break;\n"
        "    vec2 away = at.xy - by.xy;\n"
        "    float near = max(1.0 - length(away) / by.w, 0.0) * gives;\n"
        "    at += vec3(direction(vec3(away, 0.0)).xy * by.w * 0.4, by.z - at.z) * vec3(near, near, near * 0.8);\n"
        "  }\n"
        "  return at;\n"
        "}\n"
        "#endif\n"
        "vec4 vert() {\n"
        "  mat4 bone = mat4(0.0);\n"
        /* The records and palettes are the classic program's (r_shader.c). */
        "#ifdef BZ_USE_INSTANCING\n"
        "  int record = u_instanceBase + gl_InstanceID * 2;\n"
        "  vec4 tint = instance_texel(record);\n"
        "  vec3 where = instance_texel(record + 1).xyz;\n"
        "  int palette = int(where.y) + int(u_firstBoneLookupIndex) * 3;\n"
        "  for (int i = 0; i < 4; ++i) {\n"
        "    if (a_boneWeight1[i] <= 0.0) continue;\n"
        "    bone += instance_matrix(palette + int(a_skin1[i]) * 3) * a_boneWeight1[i];\n"
        "  }\n"
        "  mat4 model = instance_matrix(int(where.x));\n"
        "  float boundary = where.z;\n"
        "#else\n"
        "  for (int i = 0; i < 4; ++i) {\n"
        "    if (a_boneWeight1[i] <= 0.0) continue;\n"
        "    bone += u_bones[int(a_skin1[i]) + int(u_firstBoneLookupIndex)] * a_boneWeight1[i];\n"
        "  }\n"
        "  mat4 model = u_model;\n"
        "  vec4 tint = vec4(1.0);\n"
        "  float boundary = u_boundary;\n"
        "#endif\n"
        "  vec4 world = model * vec4((bone * vec4(a_position, 1.0)).xyz, 1.0);\n"
        "#ifndef BZ_USE_INSTANCING\n"
        "  if ((u_material & " R_GLSL_INT(BZ_HD_PLANT) ") != 0 && a_boneWeight1[1] > 0.0) world.xyz = pushed(world.xyz, a_boneWeight1[1]);\n"
        "#endif\n"
        "  mat3 turn = mat3(model) * mat3(bone);\n"
        "  mat3 cofactor = mat3(cross(turn[1], turn[2]), cross(turn[2], turn[0]), cross(turn[0], turn[1]));\n"
        "  v_normal = direction(cofactor * a_normal);\n"
        "  v_tangent = vec4(direction(turn * a_tangent.xyz), a_tangent.w);\n"
        "  v_worldPos = world.xyz;\n"
        "  v_color = a_color * tint;\n"
        "  v_texcoord = a_texcoord;\n"
        "  v_texcoord2 = vec3((u_textureMatrix * world).xy, boundary);\n"
        "  v_shadow = u_lightMatrix * world;\n"
        "  return u_viewProjection * world;\n"
        "}\n",
    .FragmentBody =
        BZ_FOW_OBJECT_GLSL
        BZ_ENHANCED_FOG_GLSL
        BZ_SHADOW_GLSL
        BZ_HD_GLSL(BZ_MODEL_LIGHT_MAX)
        "const int HD_HAS_NORMAL = " R_GLSL_INT(BZ_HD_HAS_NORMAL) ";\n"
        "const int HD_HAS_ORM = " R_GLSL_INT(BZ_HD_HAS_ORM) ";\n"
        "const int HD_HAS_EMISSIVE = " R_GLSL_INT(BZ_HD_HAS_EMISSIVE) ";\n"
        "const int HD_GLOSSY = " R_GLSL_INT(BZ_HD_GLOSSY) ";\n"
        "const int HD_PLANT = " R_GLSL_INT(BZ_HD_PLANT) ";\n"
        "const float HD_PLANT_GAIN = 2.0;\n" /* measured as HD_GROUND_GAIN is, on a retail picture's flowers */
        "const float HD_BLADE = 12.0;\n" /* texels across a blade of the grass pictures, all 512 wide */
        "#if defined(HD_LOOK) && HD_LOOK == 3\n"
        "const float HD_RELIEF = 1.8;\n"
        "#elif defined(HD_LOOK)\n"
        "const float HD_RELIEF = 1.2;\n"
        "#else\n"
        "const float HD_RELIEF = 0.8;\n" /* of the normal maps: PostProcessingConfig.txt, NormalMapStrength */
        "#endif\n"
        "const float HD_TEAM_BRIGHTER = 0.5, HD_TEAM_RIM = 0.3;\n" /* of Versus: what bears the team colour, and a unit's outline */
        "const float HD_LOWER = 0.69;\n" /* of the looks: the view is taken as if from lower down, for more of a rim */
        "const int HD_NO_TEAM = " R_GLSL_INT(BZ_HD_NO_TEAM) ";\n"
        "const int HD_UNIT = " R_GLSL_INT(BZ_HD_UNIT) ";\n"
        "const float HD_RIM_POWER = 3.0;\n" /* exponent of 1 - N.V of a layer's own rim light */
        "vec4 frag() {\n"
        "  vec2 uv = (u_uvMatrix * vec3(v_texcoord, 1.0)).xy;\n"
        "  vec4 col = texture(u_texture, uv, u_texelBias);\n"
        "  float alpha = col.a * u_geosetColor.a * v_color.a, cut = u_alphaCutoff;\n"
        /* A blade ends within a pixel. Where one is narrower than a pixel its texels are mixed with the clear ones beside
         * it, so it is cut lower there and keeps its width at a smaller render scale. */
        "  if ((u_material & HD_PLANT) != 0) {\n"
        "    vec2 size = vec2(textureSize(u_texture, 0)), across = dFdx(uv) * size, down = dFdy(uv) * size;\n"
        "    cut *= clamp(HD_BLADE * inversesqrt(max(min(dot(across, across), dot(down, down)), 1.0)), 0.8, 1.0);\n"
        "    alpha = clamp((alpha - cut) / clamp(fwidth(alpha), 0.02, 2.0 * cut) + 0.5, 0.0, 1.0), cut = 0.02;\n" /* clear stays clear */
        "  }\n"
        "  if (alpha < cut) discard;\n"
        "#ifdef USE_FOGOFWAR\n"
        "  float fog = texture(u_fogOfWar, v_texcoord2.xy).r;\n"
        "  if (fog <= 0.0 && (u_fogMask == 1 || u_fogMask == 3)) discard;\n"
        "#endif\n"
        "  vec4 orm = (u_material & HD_HAS_ORM) != 0 ? texture(u_ormMap, uv, u_texelBias) : vec4(1.0, 0.9, 0.0, 0.0);\n"
        "#ifdef HD_LOOK\n"
        "  if ((u_material & HD_NO_TEAM) != 0) orm.a = 0.0;\n"
        "#endif\n"
        "  vec3 team = texture(u_teamColor, vec2(0.5)).rgb;\n"
        "  vec3 surface = hd_linear(col.rgb * u_geosetColor.rgb * v_color.rgb);\n"
        "  if ((u_material & HD_PLANT) != 0) surface *= HD_PLANT_GAIN;\n"
        "  else surface = mix(surface, surface * hd_linear(team), orm.a);\n"
        "  vec3 view = normalize(u_eye - v_worldPos), lit = surface;\n"
        "#ifdef HD_LOOK\n"
        "  if ((u_material & HD_PLANT) != 0) hd_look_plant(orm.rgb);\n"
        "  else hd_look_model(surface, orm.rgb), view *= HD_LOWER;\n"
        "  if (HD_LOOK == HD_VERSUS) surface *= 1.0 + HD_TEAM_BRIGHTER * orm.a;\n"
        "#endif\n"
        "  vec3 n = dot(v_normal, v_normal) > 0.0 ? normalize(v_normal) : vec3(0.0, 0.0, 1.0);\n"
        "  if (!gl_FrontFacing && (u_material & HD_PLANT) == 0) n = -n;\n" /* a cape's other side; grass is lit from above on both */
        "  if ((u_material & HD_HAS_NORMAL) != 0) n = hd_normal(n, v_tangent, texture(u_normalMap, uv, u_texelBias).rg, HD_RELIEF);\n"
        "  if (!u_unshaded) {\n"
        "    float visible = u_shadowMode == SHADOW_RECEIVE ? shadow_visibility(u_shadowmap, v_shadow) : 1.0;\n"
        "    lit = hd_shade(surface, orm.rgb, n, view, v_worldPos, visible, (u_material & HD_GLOSSY) != 0,\n"
        "                   (u_material & HD_PLANT) != 0 ? HD_GROUND_SHARE : HD_MODEL_SHARE);\n"
        "  }\n"
        "  if ((u_material & HD_HAS_EMISSIVE) != 0) lit += hd_linear(texture(u_emissiveMap, uv, u_texelBias).rgb) * u_emissiveGain;\n"
        "  float rim = pow(1.0 - clamp(dot(n, view), 0.0, 1.0), HD_RIM_POWER) * u_fresnel.a;\n"
        "  lit += hd_linear(mix(u_fresnel.rgb, team, u_fresnelTeam)) * rim;\n"
        "#ifdef HD_LOOK\n"
        "  if ((u_material & HD_UNIT) != 0) lit += hd_linear(team) * (HD_TEAM_RIM * smoothstep(0.55, 0.95, 1.0 - dot(n, view) / HD_LOWER));\n"
        "  if ((u_material & HD_PLANT) == 0) lit = max(lit * vec3(1.24, 1.27, 1.22) - dot(lit, vec3(0.03, 0.06, 0.01)), 0.0);\n"
        "  lit = hd_look_finish(lit, v_worldPos.xy);\n"
        "#else\n"
        "  if ((u_material & HD_PLANT) == 0) lit = hd_grade(lit);\n"
        "#endif\n"
        "  col = vec4(hd_display(lit), alpha);\n"
        "#ifdef USE_FOGOFWAR\n"
        "  col.rgb = apply_fow_object(col.rgb, fog, v_texcoord2.z);\n"
        "#endif\n"
        BZ_SCENE_FOG_GLSL
        "  return col;\n"
        "}\n",
};
#undef SHADER_TYPE

static shaderProg_t model_hd[QUENCHING_LOOKS][2]; /* of each look; without and with instancing */

/* The depth pass and classic layers that light does not touch stay with the classic program. */
shaderProg_t *R_HdModelShader(bool instancing, modelState_t const *state) {
    if (state->scene.mode != LIGHTING_HD || state->shadowMode == BZ_SHADOW_CAST || (state->unshaded && !state->material))
        return NULL;
    shaderProg_t *hd = &model_hd[state->scene.look][instancing];
    if (!hd->progid) {
        modelState_t units;
        R_LoadShaderState(&(shaderLoad_t){ .desc = &sd_model_hd, .defines = R_HdShaderDefines(instancing, state->scene.look), .prog = hd,
                                           .state = &units, .state_size = sizeof(units) });
        assert(units.normalMap == HD_UNIT_NORMAL && units.pointShadows == HD_UNIT_POINT_SHADOWS);
    }
    return hd;
}

void R_ShutdownHdModelShader(void) { FOR_LOOP(i, QUENCHING_LOOKS * 2) R_DeleteShader(&model_hd[i / 2][i % 2]); }
