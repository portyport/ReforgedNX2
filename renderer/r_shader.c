#include "r_local.h"
#include "r_shader.h"
#include "r_hd_glsl.h"

_Static_assert(LIGHTING_ENHANCED == 1 && LIGHTING_HD == 2, "BZ_LIGHTING_MODES_GLSL writes lightingMode_t's values into GLSL");
_Static_assert(SURFACE_PLAIN == 0 && SURFACE_RELIEF == 1 && SURFACE_WATER == 2 &&
               SURFACE_ATLAS == 3 && WATER_ENHANCED == 1,
               "BZ_SURFACES_GLSL writes surfaceKind_t's and waterMode_t's values into GLSL");

/* -----------------------------------------------------------------------
 * Built-in renderer programs, described entirely as shader_desc_t.  Bodies
 * define vec4 vert()/frag(); the version prologue, declarations, and main()
 * are generated from the descriptor tables at load time.
 *
 * Each program owns GL handles plus a separate typed value state. Descriptor
 * offsets address values; R_ApplyShader submits them at the draw boundary.
 * ----------------------------------------------------------------------- */

/* --- unlit / ui: texture * vertex-color, no lighting ------------------- */
#define SHADER_TYPE spriteState_t
const shader_desc_t sd_unlit = {
    .Name = "unlit",
    .Uniforms = {
        UNIFORM(viewProjection, UT_FLOAT_MAT4, PRECISION_HIGH),
        UNIFORM(model,          UT_FLOAT_MAT4, PRECISION_HIGH),
        UNIFORM(texture,        UT_SAMPLER_2D, PRECISION_LOW),
    },
    .Attributes = {
        ATTRIB(position, attrib_position, UT_FLOAT_VEC3),
        ATTRIB(texcoord, attrib_texcoord, UT_FLOAT_VEC2),
        ATTRIB(color,    attrib_color,    UT_COLOR),
    },
    .Shared = {
        SHARED(texcoord, UT_FLOAT_VEC2),
        SHARED(color,    UT_COLOR),
    },
    .VertexBody =
        "vec4 vert() {\n"
        "  v_texcoord = a_texcoord;\n"
        "  v_color = a_color;\n"
        "  return u_viewProjection * u_model * vec4(a_position, 1.0);\n"
        "}\n",
    .FragmentBody =
        "vec4 frag() {\n"
        "  return texture(u_texture, v_texcoord) * v_color;\n"
        "}\n",
};
#undef SHADER_TYPE

/* --- minimap: circular mask applied to alpha ---------------------------- */
#define SHADER_TYPE spriteState_t
const shader_desc_t sd_minimap = {
    .Name = "minimap",
    .Uniforms = {
        UNIFORM(viewProjection, UT_FLOAT_MAT4, PRECISION_HIGH),
        UNIFORM(model,          UT_FLOAT_MAT4, PRECISION_HIGH),
        UNIFORM(texture,        UT_SAMPLER_2D, PRECISION_LOW),
    },
    .Attributes = {
        ATTRIB(position, attrib_position, UT_FLOAT_VEC3),
        ATTRIB(texcoord, attrib_texcoord, UT_FLOAT_VEC2),
        ATTRIB(color,    attrib_color,    UT_COLOR),
    },
    .Shared = {
        SHARED(texcoord, UT_FLOAT_VEC2),
        SHARED(color,    UT_COLOR),
    },
    .VertexBody =
        "vec4 vert() {\n"
        "  v_texcoord = a_texcoord;\n"
        "  v_color = a_color;\n"
        "  return u_viewProjection * u_model * vec4(a_position, 1.0);\n"
        "}\n",
    .FragmentBody =
        "vec4 frag() {\n"
        "  float mask = 1.0 - smoothstep(0.49, 0.5, length(v_color.rg - vec2(0.5)));\n"
        "  vec4 tex = texture(u_texture, v_texcoord);\n"
        "  return vec4(tex.rgb, tex.a * mask);\n"
        "}\n",
};
#undef SHADER_TYPE

/* --- splat: crop edges to [0,1] bounds ---------------------------------- */
#define SHADER_TYPE spriteState_t
const shader_desc_t sd_splat = {
    .Name = "splat",
    .Uniforms = {
        UNIFORM(viewProjection, UT_FLOAT_MAT4, PRECISION_HIGH),
        UNIFORM(model,          UT_FLOAT_MAT4, PRECISION_HIGH),
        UNIFORM(texture,        UT_SAMPLER_2D, PRECISION_LOW),
        UNIFORM(fogEnable,      UT_BOOL,       PRECISION_LOW),
        UNIFORM(fogColor,       UT_FLOAT_VEC3, PRECISION_LOW),
        UNIFORM(fogParams,      UT_FLOAT_VEC4, PRECISION_HIGH),
        UNIFORM(fogShape,       UT_FLOAT_VEC4, PRECISION_HIGH),
        BZ_SCENE_UNIFORMS,
    },
    .Attributes = {
        ATTRIB(position, attrib_position, UT_FLOAT_VEC3),
        ATTRIB(texcoord, attrib_texcoord, UT_FLOAT_VEC2),
        ATTRIB(color,    attrib_color,    UT_COLOR),
    },
    .Shared = {
        SHARED(texcoord, UT_FLOAT_VEC2),
        SHARED(color,    UT_COLOR),
        SHARED(worldPos, UT_FLOAT_VEC3),
    },
    .VertexBody =
        "vec4 vert() {\n"
        "  vec4 pos = u_model * vec4(a_position, 1.0);\n"
        "  v_texcoord = a_texcoord;\n"
        "  v_color = a_color;\n"
        "  v_worldPos = pos.xyz;\n"
        "  return u_viewProjection * pos;\n"
        "}\n",
    .FragmentBody =
        BZ_ENHANCED_FOG_GLSL
        "float crop_edges(vec2 tc) {\n"
        "  return step(abs(tc.x - 0.5), 0.5) * step(abs(tc.y - 0.5), 0.5);\n"
        "}\n"
        "vec4 frag() {\n"
        "  vec4 col = texture(u_texture, v_texcoord) * v_color;\n"
        "  col.a *= crop_edges(v_texcoord);\n"
        /* Fix (#3131): a selection ring stayed green in fog that had swallowed its unit; 1.29.2 fades both. */
        BZ_SCENE_FOG_GLSL
        "  return col;\n"
        "}\n",
};
#undef SHADER_TYPE

/* --- shadow splat: black silhouette with texture alpha ------------------ */
#define SHADER_TYPE spriteState_t
const shader_desc_t sd_shadow_splat = {
    .Name = "shadow_splat",
    .Uniforms = {
        UNIFORM(viewProjection, UT_FLOAT_MAT4, PRECISION_HIGH),
        UNIFORM(model,          UT_FLOAT_MAT4, PRECISION_HIGH),
        UNIFORM(texture,        UT_SAMPLER_2D, PRECISION_LOW),
        UNIFORM(fogEnable,      UT_BOOL,       PRECISION_LOW),
        UNIFORM(fogColor,       UT_FLOAT_VEC3, PRECISION_LOW),
        UNIFORM(fogParams,      UT_FLOAT_VEC4, PRECISION_HIGH),
        UNIFORM(fogShape,       UT_FLOAT_VEC4, PRECISION_HIGH),
        BZ_SCENE_UNIFORMS,
    },
    .Attributes = {
        ATTRIB(position, attrib_position, UT_FLOAT_VEC3),
        ATTRIB(texcoord, attrib_texcoord, UT_FLOAT_VEC2),
        ATTRIB(color,    attrib_color,    UT_COLOR),
    },
    .Shared = {
        SHARED(texcoord, UT_FLOAT_VEC2),
        SHARED(color,    UT_COLOR),
        SHARED(worldPos, UT_FLOAT_VEC3),
    },
    .VertexBody =
        "vec4 vert() {\n"
        "  vec4 pos = u_model * vec4(a_position, 1.0);\n"
        "  v_texcoord = a_texcoord;\n"
        "  v_color = a_color;\n"
        "#ifndef BZ_CLASSIC_ONLY\n"
        "  v_worldPos = pos.xyz;\n"
        "#endif\n"
        "  return u_viewProjection * pos;\n"
        "}\n",
    .FragmentBody =
        BZ_ENHANCED_FOG_GLSL
        "float crop_edges(vec2 tc) {\n"
        "  return step(abs(tc.x - 0.5), 0.5) * step(abs(tc.y - 0.5), 0.5);\n"
        "}\n"
        "vec4 frag() {\n"
        "  vec4 tex = texture(u_texture, v_texcoord);\n"
        "  vec4 col = vec4(0.0, 0.0, 0.0, tex.a * v_color.a * crop_edges(v_texcoord));\n"
        /* Fog the shadow colour before blending, so it no longer darkens already-fogged terrain. */
        BZ_SCENE_FOG_GLSL
        "  return col;\n"
        "}\n",
};
#undef SHADER_TYPE

/* --- commandbutton: clockwise cooldown shade by u_radialShade ----------- */
#define SHADER_TYPE spriteState_t
const shader_desc_t sd_commandbutton = {
    .Name = "commandbutton",
    .Uniforms = {
        UNIFORM(viewProjection, UT_FLOAT_MAT4, PRECISION_HIGH),
        UNIFORM(model,          UT_FLOAT_MAT4, PRECISION_HIGH),
        UNIFORM(texture,        UT_SAMPLER_2D, PRECISION_LOW),
        UNIFORM(radialShade,    UT_FLOAT,      PRECISION_LOW),
    },
    .Attributes = {
        ATTRIB(position, attrib_position, UT_FLOAT_VEC3),
        ATTRIB(texcoord, attrib_texcoord, UT_FLOAT_VEC2),
        ATTRIB(color,    attrib_color,    UT_COLOR),
    },
    .Shared = {
        SHARED(texcoord, UT_FLOAT_VEC2),
        SHARED(color,    UT_COLOR),
    },
    .VertexBody =
        "vec4 vert() {\n"
        "  v_texcoord = a_texcoord;\n"
        "  v_color = a_color;\n"
        "  return u_viewProjection * u_model * vec4(a_position, 1.0);\n"
        "}\n",
    .FragmentBody =
        "vec4 frag() {\n"
        "  vec4 col = texture(u_texture, v_texcoord) * v_color;\n"
        "  vec2 radial = v_texcoord - vec2(0.5);\n"
        "  float angle = atan(radial.x, -radial.y) / 6.28318530718;\n"
        "  angle = angle < 0.0 ? angle + 1.0 : angle;\n"
        "  float elapsed = 1.0 - clamp(u_radialShade, 0.0, 1.0);\n"
        "  float shade = step(elapsed, angle) * step(0.000001, u_radialShade);\n"
        /* 1.29.2 leaves 0.38 to 0.41 of eight sold-out wares' enabled icons (#2941); this was 0.35. */
        "  col.rgb *= mix(1.0, 0.4, shade);\n"
        "  float crop = step(abs(v_texcoord.x - 0.5), 0.5) * step(abs(v_texcoord.y - 0.5), 0.5);\n"
        "  col.a *= crop;\n"
        "  return col;\n"
        "}\n",
};
#undef SHADER_TYPE

/* --- minimap fog: fog-of-war overlay with y-flip ------------------------ */
#define SHADER_TYPE spriteState_t
const shader_desc_t sd_minimap_fog = {
    .Name = "minimap_fog",
    .Uniforms = {
        UNIFORM(viewProjection, UT_FLOAT_MAT4, PRECISION_HIGH),
        UNIFORM(model,          UT_FLOAT_MAT4, PRECISION_HIGH),
        UNIFORM(texture,        UT_SAMPLER_2D, PRECISION_LOW),
        UNIFORM_AT(scene.fogMask, fogMask, UT_INT, PRECISION_LOW),
    },
    .Attributes = {
        ATTRIB(position, attrib_position, UT_FLOAT_VEC3),
        ATTRIB(texcoord, attrib_texcoord, UT_FLOAT_VEC2),
        ATTRIB(color,    attrib_color,    UT_COLOR),
    },
    .Shared = {
        SHARED(texcoord, UT_FLOAT_VEC2),
        SHARED(color,    UT_COLOR),
    },
    .VertexBody =
        "vec4 vert() {\n"
        "  v_texcoord = a_texcoord;\n"
        "  v_color = a_color;\n"
        "  return u_viewProjection * u_model * vec4(a_position, 1.0);\n"
        "}\n",
    .FragmentBody =
        "vec4 frag() {\n"
        /* The mask holds 0 unexplored, 0.5 explored and 1 visible (CL_UpdateFogTextureRows); the alpha is the
         * cover. A 1.29.2 probe over a magenta picture (issue #513) left 192 of 255 on fogged ground, 96 on
         * never-explored ground under the dark mask (u_fogMask 2), 0 under the black mask (1), and drew it as fogged
         * under FogMaskEnable(false) (0). The fogged cover was 163 before: it was calibrated on dark-masked ground. */
        "  float visibility = clamp(texture(u_texture, vec2(v_texcoord.x, 1.0 - v_texcoord.y)).r, 0.0, 1.0);\n"
        "  float fogged = u_fogMask >= 3 ? 0.0 : 63.0 / 255.0;\n"
        "  float unexp = (u_fogMask == 1 || u_fogMask == 3) ? 1.0 : (u_fogMask == 2 || u_fogMask == 4) ? 159.0 / 255.0 : fogged;\n"
        "  float alpha = visibility < 0.5 ? mix(unexp, fogged, visibility * 2.0)\n"
        "                                 : mix(fogged, 0.0, visibility * 2.0 - 1.0);\n"
        "  return vec4(v_color.rgb, alpha);\n"
        "}\n",
};
#undef SHADER_TYPE

/* --- default: ground/world sprite with per-vertex lighting --------------- */
#define SHADER_TYPE defaultState_t
const shader_desc_t sd_default = {
    .Name = "default",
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
        UNIFORM(fogEnable,      UT_BOOL,       PRECISION_LOW),
        UNIFORM(fogColor,       UT_FLOAT_VEC3, PRECISION_LOW),
        UNIFORM(fogParams,      UT_FLOAT_VEC4, PRECISION_HIGH),
        UNIFORM(fogShape,       UT_FLOAT_VEC4, PRECISION_HIGH),
        UNIFORM(baseColor,      UT_FLOAT_VEC4, PRECISION_LOW),
        UNIFORM(shadowMode,     UT_INT,        PRECISION_LOW),
        UNIFORM(shadeColor,     UT_FLOAT_VEC4, PRECISION_LOW),
        UNIFORM(shadeGrid,      UT_FLOAT_VEC3, PRECISION_HIGH),
        UNIFORM(surface,        UT_INT,        PRECISION_LOW),
        UNIFORM_AT(scene.water, waterMode, UT_INT, PRECISION_LOW),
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
        SHARED(lighting,    UT_FLOAT_VEC3),
        SHARED(shadowlight, UT_FLOAT_VEC3),
        SHARED(color,       UT_COLOR),
        SHARED(shadow,      UT_FLOAT_VEC4),
    },
    .VertexBody =
        "const int MODEL_LIGHT_OMNI = 0;\n"
        "const int MODEL_LIGHT_DIRECT = 1;\n"
        "const int MODEL_LIGHT_AMBIENT = 2;\n"
        "vec3 apply_environment_light(mat4 light, vec3 n, vec3 worldPos) {\n"
        "  int type = int(light[0].w + 0.5);\n"
        "  vec3 color = light[2].rgb * light[2].a;\n"
        "  vec3 ambient = light[3].rgb * light[3].a;\n"
        "  if (type == MODEL_LIGHT_AMBIENT) return color + ambient;\n"
        "  if (type == MODEL_LIGHT_DIRECT) {\n"
        "    vec3 l = normalize(-light[1].xyz);\n"
        "    return clamp(color * max(dot(n, l), 0.0), vec3(0.0), vec3(1.0)) + ambient;\n"
        "  }\n"
        "  vec3 delta = light[0].xyz - worldPos;\n"
        "  vec3 l = normalize(delta);\n"
        "  float atten = " BZ_OMNI_ATTEN_GLSL("dot(delta, delta)") ";\n"
        "  return clamp(light[2].rgb * atten * max(dot(n, l), 0.0), vec3(0.0), vec3(1.0)) + ambient * atten;\n"
        "}\n"
        "vec3 environment_lighting(vec3 normal, vec3 worldPos) {\n"
        "  vec3 n = normalize(normal);\n"
        "  vec3 result = vec3(0.0);\n"
        "#ifndef BZ_CLASSIC_ONLY\n"
        "  v_shadowlight = vec3(0.0);\n"
        "#endif\n"
        "  for (int i = 0; i < " R_GLSL_INT(BZ_TERRAIN_LIGHT_MAX) "; ++i) {\n"
        "    if (i >= u_lightCount) break;\n"
        "    vec3 contribution = apply_environment_light(u_lights[i], n, worldPos);\n"
        "    result += contribution;\n"
        "#ifndef BZ_CLASSIC_ONLY\n"
        "    if (i == 0 && int(u_lights[i][0].w + 0.5) == MODEL_LIGHT_DIRECT)\n"
        "      v_shadowlight = contribution - u_lights[i][3].rgb * u_lights[i][3].a;\n"
        "#endif\n"
        "  }\n"
        "  return result;\n"
        "}\n"
        BZ_LIGHTING_MODES_GLSL
        "#ifdef BZ_CASTER\n"
        "vec4 vert() { return u_viewProjection * (u_model * vec4(a_position, 1.0)); }\n"
        "#else\n"
        "vec4 vert() {\n"
        "  vec4 pos = u_model * vec4(a_position, 1.0);\n"
        "  v_texcoord = a_texcoord;\n"
        "  v_texcoord2 = (u_textureMatrix * pos).xy;\n"
        "#ifdef BZ_CLASSIC_ONLY\n"
        "  vec3 norm = normalize(u_normalMatrix * a_normal);\n"
        "  v_lighting = environment_lighting(norm, pos.xyz);\n"
        "#else\n"
        "  v_normal = normalize(u_normalMatrix * a_normal);\n"
        "  v_worldPos = pos.xyz;\n"
        "  v_shadowlight = vec3(0.0);\n"
        /* Enhanced lights each pixel (enh_lighting); the per-vertex sum is Classic's. */
        "  v_lighting = u_lightCount > 0 && u_lightMode != LIGHTING_ENHANCED ?\n"
        "    environment_lighting(v_normal, pos.xyz) : vec3(0.0);\n"
        "  v_shadow = u_lightMatrix * pos;\n"
        "#endif\n"
        "  v_color = a_color;\n"
        "  return u_viewProjection * pos;\n"
        "}\n"
        "#endif\n",
    .FragmentBody =
        "#ifdef BZ_CASTER\n"
        "vec4 frag() { return vec4(1.0); }\n"
        "#else\n"
        BZ_ENHANCED_FOG_GLSL
        "#ifndef BZ_CLASSIC_ONLY\n"
        BZ_ENHANCED_LIGHT_GLSL_MAX(BZ_TERRAIN_LIGHT_MAX)
        BZ_ENHANCED_WATER_GLSL
        BZ_SURFACES_GLSL
        /* The fixed light without an environment light: toward the shadow map's light, which the varying v_lightDir
         * once carried from the vertex stage; it depends on uniforms only, and Enhanced needed the varying slot. */
        "float get_light() {\n"
        "  vec3 toLight = -normalize(vec3(u_lightMatrix[0][2], u_lightMatrix[1][2], u_lightMatrix[2][2]));\n"
        "  return dot(v_normal, toLight * 1.2);\n"
        "}\n"
        "#endif\n"
        BZ_SHADOW_GLSL
        "#ifndef BZ_CLASSIC_ONLY\n"
        "float get_shadow() {\n"
        "  return u_shadowMode == SHADOW_RECEIVE ? shadow_visibility(u_shadowmap, v_shadow) : 1.0;\n"
        "}\n"
        "vec3 get_lighting() {\n"
        "  if (u_lightCount > 0) return clamp(v_lighting - v_shadowlight * (1.0 - get_shadow()), vec3(0.0), vec3(1.0));\n"
        "  return vec3(min(1.0, mix(0.35, 1.0, get_shadow() * get_light()) * 1.1));\n"
        "}\n"
        "#endif\n"
        "#ifdef USE_FOGOFWAR\n"
        "float get_fogofwar() {\n"
        "  return texture(u_fogOfWar, v_texcoord2).r;\n"
        "}\n"
        "#endif\n"
        BZ_FOW_BOUNDARY_GLSL
        BZ_FOW_TERRAIN_GLSL
        BZ_GROUND_SHADE_GLSL
        "vec4 frag() {\n"
        "  vec4 texel = texture(u_texture, v_texcoord, u_texelBias);\n"
        "  vec4 col = texel * v_color * u_baseColor;\n"
        "  vec3 light;\n"
        "#ifdef BZ_CLASSIC_ONLY\n"
        "  light = clamp(v_lighting, vec3(0.0), vec3(1.0));\n"
        "  col.rgb *= light;\n"
        "#else\n"
        /* r_water is its own setting: Enhanced water also runs under Classic lighting, and Classic water under
         * Enhanced lighting is the plain surface lit like the rest. */
        "  bool water = u_surface == SURFACE_WATER && u_waterMode == WATER_ENHANCED;\n"
        "  if ((u_lightMode == LIGHTING_ENHANCED || water) && u_lightCount > 0) {\n"
        "    vec3 n = normalize(v_normal), view = normalize(v_worldPos - u_eye), toSun, sunColor;\n"
        "    float shadow = get_shadow();\n"
        "    enh_key(toSun, sunColor);\n"
        "    vec3 bump = n;\n"
        /* Atlas tiles cannot take a wider mip tap. Differentiate the paint already sampled, keeping the
         * blend mask out of the height and fading the slope where a neighbour is transparent. */
        "    if (u_surface == SURFACE_ATLAS) {\n"
        "      float opaque = clamp(texel.a - fwidth(texel.a), 0.0, 1.0);\n"
        "      bump = enh_relief(n, v_worldPos, dot(texel.rgb, ENH_LUMA), opaque * ENH_ATLAS_RELIEF);\n"
        "    } else if (water || u_surface == SURFACE_RELIEF) {\n"
        "      float height = enh_height(texture(u_texture, v_texcoord, ENH_RELIEF_BIAS));\n"
        "      bump = enh_relief(n, v_worldPos, height, water ? ENH_WATER_RELIEF : 1.0);\n"
        "    }\n"
        "    light = enh_lighting(bump, v_worldPos, shadow);\n"
        "    if (water) {\n"
        /* v_color.a is the Water.slk depth tint's alpha: 0 at the dry rim, rising with depth. */
        "      float mean = enh_height(texture(u_texture, v_texcoord, ENH_WATER_MEAN_BIAS));\n"
        "      col = enh_water(col, texel, mean, v_color.a, n, bump, view, toSun, sunColor, light, shadow);\n"
        "    } else {\n"
        "      col.rgb = enh_material(col.rgb, n, view, toSun, sunColor, light, shadow);\n"
        "    }\n"
        "  } else {\n"
        "    light = get_lighting();\n"
        "    col.rgb *= light;\n"
        "  }\n"
        "#endif\n"
        /* Baked map texels cover the whole map like the fog-of-war texture; apply before fog shading. */
        "  if (u_shadowMode == SHADOW_BAKED) col.rgb = mix(col.rgb, u_shadeColor.rgb * light, u_shadeColor.a * ground_shade());\n"
        "#ifdef USE_FOGOFWAR\n"
        "  col.rgb = apply_fow_terrain(col.rgb, get_fogofwar(), fow_boundary());\n"
        "#endif\n"
        BZ_SCENE_FOG_GLSL
        "  return col;\n"
        "}\n"
        "#endif\n",
};
#undef SHADER_TYPE


/* --- model: shared skinned shader for MDX, compiled twice -----------------
 * (normal + BZ_USE_INSTANCING).  USE_FOGOFWAR/BZ_USE_MSAA are
 * injected as GLSL defines from the matching C preprocessor macros. The
 * instanced variant reads each instance's matrix and bone palette from a float
 * texture (u_instances): GL 3.1 and GLES 3.0 have no texture buffers on both,
 * and a 16 KB uniform block holds one footman's palette, not a crowd's. That
 * is why bones have two representations; see docs/architecture/model-shader.md. */
#define SHADER_TYPE modelState_t
const shader_desc_t sd_model = {
    .Name = "model",
    .Uniforms = {
        UNIFORM(bones, UT_FLOAT_MAT4, PRECISION_HIGH, BZ_BONE_PALETTE_MAX, boneCount),
        UNIFORM(viewProjection,            UT_FLOAT_MAT4, PRECISION_HIGH),
        UNIFORM(lightMatrix,               UT_FLOAT_MAT4, PRECISION_HIGH),
        UNIFORM(textureMatrix,             UT_FLOAT_MAT4, PRECISION_HIGH),
        UNIFORM(lightCount,                UT_INT,        PRECISION_LOW),
        UNIFORM(firstBoneLookupIndex,      UT_FLOAT,      PRECISION_LOW),
        UNIFORM(manyGroups,                UT_BOOL,       PRECISION_LOW),
        UNIFORM(lights,                    UT_FLOAT_MAT4, PRECISION_HIGH, BZ_MODEL_LIGHT_MAX),
        UNIFORM(model,                     UT_FLOAT_MAT4, PRECISION_HIGH),
        UNIFORM(normalMatrix,       UT_FLOAT_MAT3_TRANSPOSE, PRECISION_HIGH),
        UNIFORM(texture,                   UT_SAMPLER_2D, PRECISION_LOW),
        UNIFORM(shadowmap,                 UT_SAMPLER_2D, PRECISION_LOW),
        UNIFORM(fogOfWar,                  UT_SAMPLER_2D, PRECISION_LOW),
        UNIFORM(geosetColor,               UT_FLOAT_VEC4, PRECISION_LOW),
        UNIFORM(boundary,                  UT_FLOAT,      PRECISION_LOW),
        UNIFORM(uvMatrix,                  UT_FLOAT_MAT3, PRECISION_HIGH),
        UNIFORM(alphaKey,                  UT_BOOL,       PRECISION_LOW),
        UNIFORM(alphaCutoff,               UT_FLOAT,      PRECISION_LOW),
        UNIFORM(unshaded,                  UT_BOOL,       PRECISION_LOW),
        UNIFORM(fogEnable,                 UT_BOOL,       PRECISION_LOW),
        UNIFORM(fogColor,                  UT_FLOAT_VEC3, PRECISION_LOW),
        UNIFORM(fogParams,                 UT_FLOAT_VEC4, PRECISION_HIGH),
        UNIFORM(fogShape,                  UT_FLOAT_VEC4, PRECISION_HIGH),
        UNIFORM(shadowMode,                UT_INT,        PRECISION_LOW),
        /* Instanced variant only: float32 matrices need a highp sampler on GLES (the prologue's default is lowp). */
        UNIFORM(instances,                 UT_SAMPLER_2D, PRECISION_HIGH),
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
    },
    .Shared = {
        SHARED(color,       UT_COLOR),
        SHARED(shadow,      UT_FLOAT_VEC4),
        SHARED(shadowlight, UT_FLOAT_VEC3),
        SHARED(texcoord,    UT_FLOAT_VEC2),
        SHARED(texcoord2,   UT_FLOAT_VEC3), /* the fog texture's coordinate; z the boundary weight (u_boundary) */
        SHARED(lighting,    UT_FLOAT_VEC3),
        SHARED(normal,      UT_FLOAT_VEC3),
        SHARED(worldPos,    UT_FLOAT_VEC3),
    },
    .VertexBody =
        BZ_LIGHTING_MODES_GLSL
        "const int MODEL_LIGHT_OMNI = 0;\n"
        "const int MODEL_LIGHT_DIRECT = 1;\n"
        "const int MODEL_LIGHT_AMBIENT = 2;\n"
        "vec3 apply_light(mat4 light, vec3 n, vec3 worldPos) {\n"
        "  int type = int(light[0].w + 0.5);\n"
        "  vec3 color = light[2].rgb * light[2].a;\n"
        "  vec3 ambient = light[3].rgb * light[3].a;\n"
        "  if (type == MODEL_LIGHT_AMBIENT) return color + ambient;\n"
        "  if (type == MODEL_LIGHT_DIRECT) {\n"
        "    vec3 l = normalize(-light[1].xyz);\n"
        "    return color * max(dot(n, l), 0.0) + ambient;\n"
        "  }\n"
        "  vec3 delta = light[0].xyz - worldPos;\n"
        "  vec3 l = normalize(delta);\n"
        "  float atten = " BZ_OMNI_ATTEN_GLSL("dot(delta, delta)") ";\n"
        "  return (light[2].rgb * max(dot(n, l), 0.0) + ambient) * atten;\n"
        "}\n"
        /* A vertex's normal after its bones (the weighted average of their matrices), not normalised: 1.29.2 lights with
         * its length (#3105, docs/games/warcraft-3/mdx-materials.md). A mesh of several matrix groups takes the matrix
         * itself, so a bone at half its size halves the light of the sun and a bent joint is darker. A mesh of one group
         * takes the inverse transpose, so that bone doubles it. */
        "vec3 bone_normal(mat3 bone, vec3 n) {\n"
        "  if (u_manyGroups) return bone * n;\n"
        "  mat3 cofactor = mat3(cross(bone[1], bone[2]), cross(bone[2], bone[0]), cross(bone[0], bone[1]));\n"
        "  float det = dot(bone[0], cofactor[0]);\n"
        "  return cofactor * n / (abs(det) > 1.0e-9 ? det : 1.0e-9);\n"
        "}\n"
        /* Into the world: the entity's own turn and scale give the direction alone. */
        "vec3 world_normal(mat3 entity, vec3 n) {\n"
        "  float size = length(n);\n"
        "  return size > 0.0 ? normalize(entity * n) * size : vec3(0.0);\n"
        "}\n"
        /* Classic lights each vertex; Enhanced passes the normal and position on and lights each pixel. */
        "vec3 vertex_lighting(vec3 n, vec3 worldPos) {\n"
        "  vec3 lighting = vec3(0.0);\n"
        "#ifndef BZ_CLASSIC_ONLY\n"
        "  v_shadowlight = vec3(0.0);\n"
        "  v_normal = n == vec3(0.0) ? n : normalize(n);\n"
        "  v_worldPos = worldPos;\n"
        "  if (u_lightMode == LIGHTING_ENHANCED) return lighting;\n"
        "#endif\n"
        "  for (int i = 0; i < " R_GLSL_INT(BZ_MODEL_LIGHT_MAX) "; ++i) {\n"
        "    if (i >= u_lightCount) break;\n"
        "    vec3 contribution = apply_light(u_lights[i], n, worldPos);\n"
        "    lighting += contribution;\n"
        "#ifndef BZ_CLASSIC_ONLY\n"
        "    if (i == 0 && int(u_lights[i][0].w + 0.5) == MODEL_LIGHT_DIRECT)\n"
        "      v_shadowlight = contribution - u_lights[i][3].rgb * u_lights[i][3].a;\n"
        "#endif\n"
        "  }\n"
        "  return lighting;\n"
        "}\n"
        /* One RGBA32F texel per row of an affine 3x4 matrix, BZ_INSTANCE_ROW_TEXELS texels per texture row. */
        "#ifdef BZ_USE_INSTANCING\n"
        BZ_INSTANCE_GLSL
        "#endif\n"
        "vec4 vert() {\n"
        "  vec4 pos4 = vec4(a_position, 1.0);\n"
        "  mat4 bone = mat4(0.0);\n"
        /* A draw record is two texels: colour multiplier, then the texel indices of the instance's model matrix
         * and of its bone palette (shared by instances of one pose) and its boundary weight (u_boundary's value);
         * u_firstBoneLookupIndex is the geoset's first palette entry. */
        "#ifdef BZ_USE_INSTANCING\n"
        "  int record = u_instanceBase + gl_InstanceID * 2;\n"
        "  vec4 tint = instance_texel(record);\n"
        "  vec3 where = instance_texel(record + 1).xyz;\n"
        "  int base = int(where.x);\n"
        "  int palette = int(where.y) + int(u_firstBoneLookupIndex) * 3;\n"
        "  if (a_boneWeight1.x >= 0.999) {\n"
        "    bone = instance_matrix(palette + int(a_skin1.x) * 3);\n"
        "  } else {\n"
        "    for (int i = 0; i < 4; ++i) {\n"
        "      if (a_boneWeight1[i] <= 0.0) continue;\n"
        "      bone += instance_matrix(palette + int(a_skin1[i]) * 3) * a_boneWeight1[i];\n"
        "    }\n"
        "  }\n"
        "  vec4 position = vec4((bone * pos4).xyz, 1.0);\n"
        "  mat4 model = instance_matrix(base);\n"
        "  vec4 worldPos4 = model * position;\n"
        "  v_color = a_color * tint;\n"
        "  v_texcoord = a_texcoord;\n"
        "#ifndef BZ_CASTER\n"
        /* The cofactor matrix is det(M) * inverse(M)^T: after normalize, the same normal as u_normalMatrix. */
        "  mat3 basis = mat3(model);\n"
        "  mat3 normalMatrix = mat3(cross(basis[1], basis[2]), cross(basis[2], basis[0]), cross(basis[0], basis[1]));\n"
        "  v_texcoord2 = vec3((u_textureMatrix * worldPos4).xy, where.z);\n"
        "  v_lighting = vertex_lighting(world_normal(normalMatrix, bone_normal(mat3(bone), a_normal)), worldPos4.xyz);\n"
        "#ifndef BZ_CLASSIC_ONLY\n"
        "  v_shadow = u_lightMatrix * worldPos4;\n"
        "#endif\n"
        "#endif\n"
        "#else\n"
        "  if (a_boneWeight1.x >= 0.999) {\n"
        "    bone = u_bones[int(a_skin1.x) + int(u_firstBoneLookupIndex)];\n"
        "  } else {\n"
        "    for (int i = 0; i < 4; ++i) {\n"
        "      if (a_boneWeight1[i] <= 0.0) continue;\n"
        "      bone += u_bones[int(a_skin1[i]) + int(u_firstBoneLookupIndex)] * a_boneWeight1[i];\n"
        "    }\n"
        "  }\n"
        "  vec4 position = vec4((bone * pos4).xyz, 1.0);\n"
        "  vec4 worldPos4 = u_model * position;\n"
        "  v_color = a_color;\n"
        "  v_texcoord = a_texcoord;\n"
        "#ifndef BZ_CASTER\n"
        "  v_texcoord2 = vec3((u_textureMatrix * worldPos4).xy, u_boundary);\n"
        "  v_lighting = vertex_lighting(world_normal(u_normalMatrix, bone_normal(mat3(bone), a_normal)), worldPos4.xyz);\n"
        "#ifndef BZ_CLASSIC_ONLY\n"
        "  v_shadow = u_lightMatrix * worldPos4;\n"
        "#endif\n"
        "#endif\n"
        "#endif\n"
        "  return u_viewProjection * worldPos4;\n"
        "}\n",
    .FragmentBody =
        "#ifdef BZ_CASTER\n"
        BZ_CASTER_GLSL
        "#else\n"
        "#ifdef USE_FOGOFWAR\n"
        "float get_fogofwar() {\n"
        "  return texture(u_fogOfWar, v_texcoord2.xy).r;\n"
        "}\n"
        "#endif\n"
        BZ_FOW_OBJECT_GLSL
        BZ_ENHANCED_FOG_GLSL
        BZ_SHADOW_GLSL
        "#ifndef BZ_CLASSIC_ONLY\n"
        BZ_ENHANCED_LIGHT_GLSL
        "#endif\n"
        "vec4 frag() {\n"
        "  vec2 uv = (u_uvMatrix * vec3(v_texcoord, 1.0)).xy;\n"
        "  vec4 col = texture(u_texture, uv, u_texelBias);\n"
        "  vec4 tint = u_geosetColor * v_color;\n"
        "#ifdef BZ_CLASSIC_ONLY\n"
        /* As 3.0.1's sd program: the lights add up, and the sum has its limit after the tint, so that a dark unit by a
         * strong fire still shows the fire. */
        "  if (!u_unshaded) tint.rgb = min(tint.rgb * v_lighting, vec3(1.0));\n"
        "  col *= tint;\n"
        "#else\n"
        "  bool vertexLit = !u_unshaded && u_lightMode != LIGHTING_ENHANCED;\n"
        "  float visible = !u_unshaded && u_shadowMode == SHADOW_RECEIVE ? shadow_visibility(u_shadowmap, v_shadow) : 1.0;\n"
        "  if (vertexLit) tint.rgb = min(tint.rgb * (v_lighting - v_shadowlight * (1.0 - visible)), vec3(1.0));\n"
        "  col *= tint;\n"
        "  if (!u_unshaded && u_lightMode == LIGHTING_ENHANCED) {\n"
        "    vec3 n = normalize(v_normal), view = normalize(v_worldPos - u_eye), toSun, sunColor;\n"
        "    vec3 bump = enh_relief(n, v_worldPos, enh_height(texture(u_texture, uv, ENH_RELIEF_BIAS)), 1.0);\n"
        "    enh_key(toSun, sunColor);\n"
        "    vec3 light = enh_lighting(bump, v_worldPos, visible);\n"
        "    col.rgb = enh_material(col.rgb, n, view, toSun, sunColor, light, visible);\n"
        "  }\n"
        "#endif\n"
        "#ifdef USE_FOGOFWAR\n"
        "  float fog = get_fogofwar();\n"
        "  if (fog <= 0.0 && (u_fogMask == 1 || u_fogMask == 3)) discard;\n"
        "  col.rgb = apply_fow_object(col.rgb, fog, v_texcoord2.z);\n"
        "#endif\n"
        BZ_SCENE_FOG_GLSL
        "#ifdef BZ_USE_MSAA\n"
        "  if (u_alphaKey) {\n"
        "    float edge = max(fwidth(col.a), 1.0 / 255.0);\n"
        "    col.a = smoothstep(u_alphaCutoff - edge, u_alphaCutoff + edge, col.a);\n"
        "  } else\n"
        "#endif\n"
        "  if (col.a < u_alphaCutoff) discard;\n"
        "  return col;\n"
        "}\n"
        "#endif\n",
};
#undef SHADER_TYPE

/* Compile-time GLSL defines derived from C build macros; prepended to every
   built-in program.  Extra per-variant defines (e.g. BZ_USE_INSTANCING) are
   added by the callers. */
static char shader_defines_buf[256];
static cstring_t R_ShaderDefinesVariant(bool instancing, bool classic) {
    int n = 0;
    /* Each variant owns its defines; the old retained instancing after the grass program compiled first. */
    shader_defines_buf[0] = '\0';
    if (instancing)
        n += snprintf(shader_defines_buf + n, sizeof(shader_defines_buf) - n, "#define BZ_USE_INSTANCING 1\n");
    if (classic)
        n += snprintf(shader_defines_buf + n, sizeof(shader_defines_buf) - n, "#define BZ_CLASSIC_ONLY 1\n");
#ifdef USE_FOGOFWAR
    n += snprintf(shader_defines_buf + n, sizeof(shader_defines_buf) - n, "#define USE_FOGOFWAR 1\n");
#endif
#ifdef BZ_USE_MSAA
    n += snprintf(shader_defines_buf + n, sizeof(shader_defines_buf) - n, "#define BZ_USE_MSAA 1\n");
#endif
    (void)n;
    return shader_defines_buf;
}

cstring_t R_ShaderDefines(bool instancing) {
    return R_ShaderDefinesVariant(instancing, false);
}

static GLuint r_bound_program;
static bool r_program_known;
static bool r_program_cache = true;
static shaderBindStats_t r_program_stats;

/* A new frame/context must not inherit the binding last observed in another GL owner. */
void R_ResetShaderBinding(bool cache) {
    r_program_known = false;
    r_program_cache = cache;
    r_program_stats = (shaderBindStats_t){0};
}

/* Another GL owner, the editor's UI (games/warcraft-3/editor/ed_gl.c), binds its own program and textures between two
 * views of one frame; R_BeginFrame's reset alone let the second view draw with that program. */
void R_ForgetGLBindings(void) { r_program_known = false; R_InvalidateTextureBindingCache(); }

shaderBindStats_t R_GetShaderBindStats(void) { return r_program_stats; }

/* Uniform validation stays in gs_apply; only an unchanged context binding is elided. */
static void R_BindShaderProgram(GLuint program) {
    r_program_stats.requests++;
    if (r_program_cache && r_program_known && r_bound_program == program) return;
    glUseProgram(program);
    r_bound_program = program; r_program_known = true; r_program_stats.binds++;
}

/* GL names may be reused immediately after deletion; a recycled name must bind again. */
static void R_DeleteShaderProgram(GLuint program) {
    if (r_program_known && r_bound_program == program) r_program_known = false;
    glDeleteProgram(program);
}

/* Keep the shared module byte-identical; only this renderer context owns a binding cache.
 * Restore loader/test GL macros after its implementation has compiled. */
#pragma push_macro("glUseProgram")
#pragma push_macro("glDeleteProgram")
#undef glUseProgram
#undef glDeleteProgram
#define glUseProgram R_BindShaderProgram
#define glDeleteProgram R_DeleteShaderProgram
#include "vendor/gl_shader/gl_shader.c"
#pragma pop_macro("glDeleteProgram")
#pragma pop_macro("glUseProgram")

static gs_options_t R_ShaderOptions(char const *defines) {
    return (gs_options_t){ .dialect =
#ifdef BZ_GL_ES3
        GLSL_DIALECT_ES3,
#elif defined(BZ_GLSL_120)
        GLSL_DIALECT_120,
#elif defined(BZ_GLSL_150)
        GLSL_DIALECT_150,
#else
        GLSL_DIALECT_140,
#endif
        .defines = defines,
    };
}

/* Public source inspection uses the same generator as compilation. */
int R_BuildShaderDeclarations(char *buf, int size, shader_desc_t const *desc, bool vertex, glsl_dialect_t dialect) {
    return gs_declarations(buf, size > 0 ? (size_t)size : 0, desc, vertex, dialect);
}
int R_BuildShaderMain(char *buf, int size, bool vertex, glsl_dialect_t dialect) {
    return gs_main(buf, size > 0 ? (size_t)size : 0, vertex, dialect);
}

/* The reusable module returns failure; the engine retains its fatal built-in shader policy. */
bool R_TryLoadShaderState(shaderLoad_t const *load) {
    gs_options_t options = R_ShaderOptions(load->defines);
    return gs_load(load->prog, load->desc, load->state, load->state_size, &options);
}
void R_LoadShaderState(shaderLoad_t const *load) { if (!R_TryLoadShaderState(load)) Sys_Exit(EXIT_FAILURE); }
void R_DeleteShader(shaderProg_t *prog) { gs_delete(prog); }
static void R_EnsureBuiltinShader(shaderProg_t *prog);

static modelProg_t model_shader;
static modelProg_t instanced_shader;
static bool model_shader_loaded;
static bool instanced_shader_loaded;

/* Classic-only compiled programs: strip Enhanced PBR, relief derivatives, Enhanced water, and PCF
 * shadows so default Classic draws keep low VGPR pressure and skip unused uniforms in gs_apply. */
static shaderProg_t default_shader_classic;
static shaderProg_t shadow_splat_classic;
static shaderProg_t model_shader_classic;
static shaderProg_t instanced_shader_classic;

static shaderProg_t *R_SelectHdShader(shaderProg_t *prog, void const *state) {
    bool const instancing = prog == &instanced_shader.prog;
    shaderProg_t *caster;
    if (prog == &tr.shader_default.prog) return (caster = R_GroundCaster(state)) ? caster : R_HdGroundShader(state);
    if (prog != &model_shader.prog && !instancing) return NULL;
    return (caster = R_ModelCaster(instancing, state)) ? caster : R_HdModelShader(instancing, state);
}

static shaderProg_t *R_SelectClassicShader(shaderProg_t *prog, void const *state) {
    if (prog == &tr.shader_default.prog) {
        defaultState_t const *s = state;
        if (s->lightCount > 0 && s->scene.mode != LIGHTING_ENHANCED && s->scene.water != WATER_ENHANCED &&
            s->shadowMode != BZ_SHADOW_RECEIVE) {
            if (!default_shader_classic.progid) {
                R_LoadShaderState(&(shaderLoad_t){ .desc = &sd_default,
                    .defines = R_ShaderDefinesVariant(false, true), .prog = &default_shader_classic,
                    .state = &tr.shader_default.state, .state_size = sizeof(tr.shader_default.state) });
            }
            return &default_shader_classic;
        }
    } else if (prog == &tr.shader_shadowSplat.prog) {
        spriteState_t const *s = state;
        if (s->scene.mode != LIGHTING_ENHANCED) {
            if (!shadow_splat_classic.progid) {
                R_LoadShaderState(&(shaderLoad_t){ .desc = &sd_shadow_splat,
                    .defines = R_ShaderDefinesVariant(false, true), .prog = &shadow_splat_classic,
                    .state = &tr.shader_shadowSplat.state, .state_size = sizeof(tr.shader_shadowSplat.state) });
            }
            return &shadow_splat_classic;
        }
    } else if (prog == &model_shader.prog || prog == &instanced_shader.prog) {
        modelState_t const *s = state;
        if (s->scene.mode != LIGHTING_ENHANCED && s->shadowMode == BZ_SHADOW_NONE) {
            bool const instancing = prog == &instanced_shader.prog;
            shaderProg_t *classic = instancing ? &instanced_shader_classic : &model_shader_classic;
            if (!classic->progid) {
                modelState_t dummy;
                R_LoadShaderState(&(shaderLoad_t){ .desc = &sd_model,
                    .defines = R_ShaderDefinesVariant(instancing, true), .prog = classic,
                    .state = &dummy, .state_size = sizeof(dummy) });
            }
            return classic;
        }
    }
    return NULL;
}

void R_UploadShader(shaderProg_t *prog, void const *state) {
    shaderProg_t *classic = R_SelectHdShader(prog, state);
    if (!classic) classic = R_SelectClassicShader(prog, state);
    if (classic) {
        if (!gs_apply(classic, state)) Sys_Exit(EXIT_FAILURE);
        return;
    }
    R_EnsureBuiltinShader(prog);
    if (!gs_apply(prog, state)) Sys_Exit(EXIT_FAILURE);
}

static void R_LoadModelShader(modelProg_t *out, bool instancing) {
    memset(out, 0, sizeof(*out));
    R_LoadShader(&sd_model, R_ShaderDefines(instancing), out);

    out->state.alphaCutoff = ALPHA_CUT_KEY;
    out->state.normalMap = HD_UNIT_NORMAL, out->state.ormMap = HD_UNIT_ORM, out->state.emissiveMap = HD_UNIT_EMISSIVE;
    out->state.teamColor = HD_UNIT_TEAM, out->state.environment = HD_UNIT_ENVIRONMENT;
    out->state.environmentNight = HD_UNIT_ENVIRONMENT_NIGHT;
    out->state.pointShadows = HD_UNIT_POINT_SHADOWS, out->state.cloudMap = HD_UNIT_CLOUDS;
    out->state.around = HD_UNIT_AROUND, out->state.aroundNight = HD_UNIT_AROUND_NIGHT;
}

/* Returns the shared model shader, compiling it on first call. All three model
   formats (MDX/M2/M3) use this single shader; per-format data is normalised at
   load time so the GPU path is identical. */
modelProg_t *R_ModelShader(void) {
    if (!model_shader_loaded) {
        R_LoadModelShader(&model_shader, false);
        model_shader_loaded = true;
    }
    return &model_shader;
}

/* Instanced skinned models: the variant compiled with BZ_USE_INSTANCING reads each
   instance's model matrix and bone palette from the u_instances texture, so the
   uniform palette goes unused. One identity entry keeps the counted upload valid. */
modelProg_t *R_ModelShaderInstanced(void) {
    if (!instanced_shader_loaded) {
        R_LoadModelShader(&instanced_shader, true);
        Matrix4_identity(&instanced_shader.state.bones[0]);
        instanced_shader.state.boneCount = 1;
        instanced_shader_loaded = true;
    }
    return &instanced_shader;
}

/* Ground/world callers use the same semantic light schema as models. A zero
 * count explicitly selects the legacy fixed terrain light so games without an
 * environment-light model retain their existing appearance. */
void R_SetDefaultLighting(defaultProg_t *shader, modelLighting_t const *lighting) {
    if (!shader) return;
    if (!lighting || lighting->count == 0) {
        shader->state.lightCount = 0;
        return;
    }
    if (lighting->count > BZ_MODEL_LIGHT_MAX) {
        ri.error("R_SetDefaultLighting: light count must be 0..%u, got %u", BZ_MODEL_LIGHT_MAX,
                 lighting->count);
        return;
    }
    R_PackModelLighting(shader->state.lights, lighting);
    shader->state.lightCount = lighting->count;
}

void R_SetTerrainLighting(defaultProg_t *shader, terrainLighting_t const *lighting) {
    if (!shader) return;
    if (!lighting || lighting->count == 0) {
        shader->state.lightCount = 0;
        return;
    }
    if (lighting->count > BZ_TERRAIN_LIGHT_MAX) {
        ri.error("R_SetTerrainLighting: light count must be 0..%u, got %u", BZ_TERRAIN_LIGHT_MAX,
                 lighting->count);
        return;
    }
    R_PackLights(shader->state.lights, lighting->lights, lighting->ambient, lighting->count);
    shader->state.lightCount = lighting->count;
}

/* Model callers submit one semantic lighting state; only this proxy knows the uniform packing contract. */
void R_SetModelLighting(modelProg_t *shader, modelLighting_t const *lighting) {
    if (!lighting || lighting->count < 1 || lighting->count > BZ_MODEL_LIGHT_MAX) {
        ri.error("R_SetModelLighting: light count must be 1..%u, got %u", BZ_MODEL_LIGHT_MAX,
                 lighting ? lighting->count : 0);
        return;
    }
    R_PackModelLighting(shader->state.lights, lighting);
    shader->state.lightCount = lighting->count;
}

void R_ShutdownModelShader(void) {
    R_DeleteShader(&model_shader.prog);
    R_DeleteShader(&instanced_shader.prog);
    R_DeleteShader(&model_shader_classic);
    R_DeleteShader(&instanced_shader_classic);
    R_ShutdownCasters();
    R_ShutdownHdModelShader();
    model_shader_loaded = instanced_shader_loaded = false;
}

/* Builtin lifetime is renderer-owned; this table is shared by load, lazy ensure and shutdown. */
static struct { shader_desc_t const *desc; spriteProg_t *shader; } builtin_shaders[] = {
    { &sd_unlit, &tr.shader_ui }, { &sd_splat, &tr.shader_splat },
    { &sd_shadow_splat, &tr.shader_shadowSplat }, { &sd_commandbutton, &tr.shader_commandButton },
    { &sd_minimap, &tr.shader_minimap }, { &sd_minimap_fog, &tr.shader_minimapFog },
    { &sd_unlit, &tr.shader_unlit },
};

/* Compile a builtin program on first use so UI-only starts (the launcher) skip terrain, water, splat and minimap
 * shader compilation altogether. gs_load populates only sampler units, leaving caller-filled state intact. */
static void R_EnsureBuiltinShader(shaderProg_t *prog) {
    if (!prog || prog->progid) return;
    if (prog == &tr.shader_default.prog) {
        R_LoadShader(&sd_default, R_ShaderDefines(false), &tr.shader_default);
        return;
    }
    FOR_LOOP(i, sizeof(builtin_shaders) / sizeof(*builtin_shaders)) {
        if (prog == &builtin_shaders[i].shader->prog) {
            R_LoadShader(builtin_shaders[i].desc, R_ShaderDefines(false), builtin_shaders[i].shader);
            return;
        }
    }
}

/* Map the public SHADERTYPE selector to the matching sprite program, compiling it on first use. */
spriteProg_t *R_SpriteShader(SHADERTYPE type) {
    spriteProg_t *shader;
    switch (type) {
        case SHADER_SPLAT:         shader = &tr.shader_splat; break;
        case SHADER_SHADOWSPLAT:   shader = &tr.shader_shadowSplat; break;
        case SHADER_COMMANDBUTTON: shader = &tr.shader_commandButton; break;
        case SHADER_MINIMAP:       shader = &tr.shader_minimap; break;
        case SHADER_MINIMAP_FOG:   shader = &tr.shader_minimapFog; break;
        case SHADER_UNLIT:         shader = &tr.shader_unlit; break;
        default:                   shader = &tr.shader_ui; break;
    }
    R_EnsureBuiltinShader(&shader->prog);
    return shader;
}

void R_LoadBuiltinShaders(void) {
    FOR_LOOP(i, sizeof(builtin_shaders) / sizeof(*builtin_shaders))
        memset(builtin_shaders[i].shader, 0, sizeof(*builtin_shaders[i].shader));
    memset(&tr.shader_default, 0, sizeof(tr.shader_default));
    memset(&default_shader_classic, 0, sizeof(default_shader_classic));
    memset(&shadow_splat_classic, 0, sizeof(shadow_splat_classic));
    /* Only the UI shader is compiled eagerly; every other builtin compiles lazily on first draw. */
    R_LoadShader(&sd_unlit, R_ShaderDefines(false), &tr.shader_ui);
}

void R_ShutdownBuiltinShaders(void) {
    FOR_LOOP(i, sizeof(builtin_shaders) / sizeof(*builtin_shaders))
        R_DeleteShader(&builtin_shaders[i].shader->prog);
    R_DeleteShader(&tr.shader_default.prog);
    R_ShutdownHdGroundShader();
    R_DeleteShader(&default_shader_classic);
    R_DeleteShader(&shadow_splat_classic);
}
