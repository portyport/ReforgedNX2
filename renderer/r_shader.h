#ifndef r_shader_h
#define r_shader_h

#include "renderer/r_local.h"
#include "renderer/shader_desc.h"

/* sceneLight_t's uniforms (r_local.h), for a program whose state has a `scene` member. */
#define BZ_SCENE_UNIFORMS \
    UNIFORM_AT(scene.mode, lightMode, UT_INT, PRECISION_LOW), \
    UNIFORM_AT(scene.hdr, hdrScene, UT_INT, PRECISION_LOW), \
    UNIFORM_AT(scene.fogMask, fogMask, UT_INT, PRECISION_LOW), \
    UNIFORM_AT(scene.eye, eye, UT_FLOAT_VEC3, PRECISION_HIGH), \
    UNIFORM_AT(scene.texelBias, texelBias, UT_FLOAT, PRECISION_LOW), \
    UNIFORM_AT(scene.toSun, toSun, UT_FLOAT_VEC3, PRECISION_LOW), \
    UNIFORM_AT(scene.sunColor, sunColor, UT_FLOAT_VEC3, PRECISION_LOW)

/* lightingMode_t and surfaceKind_t in GLSL; C enums cannot be stringified, so the values are checked in r_shader.c. */
#define BZ_LIGHTING_MODES_GLSL "const int LIGHTING_ENHANCED = 1, LIGHTING_HD = 2;\n"
#define BZ_SURFACES_GLSL "const int SURFACE_PLAIN = 0;\nconst int SURFACE_RELIEF = 1;\nconst int SURFACE_WATER = 2;\n" \
    "const int SURFACE_ATLAS = 3;\nconst int WATER_ENHANCED = 1;\n"

#include "renderer/r_enhanced.h"

/* Enhanced fog: the haze colour and visibility of an aerial-perspective curve over the authored start, end and colour
 * (docs/video-and-graphics-options.md#enhanced-lighting). Before frag() in every program that uses BZ_SCENE_FOG_GLSL;
 * needs v_worldPos. */
#define BZ_ENHANCED_FOG_GLSL \
    BZ_LIGHTING_MODES_GLSL \
    "#ifndef BZ_CLASSIC_ONLY\n" \
    BZ_ENHANCED_FOG_FUNCS \
    "#endif\n"

/* One depth/colour equation keeps terrain, models and alpha-composited shadows in the same fog. Both modes keep the
 * form mix(haze, col, visibility) with haze and visibility independent of col: a shadow splat, drawn black after the
 * terrain, then lands on exactly the shadowed terrain's fogged colour. u_fogParams is (start, end, density, equation):
 * fogEquation_t 0 is linear from start to end, 1 exp(-density depth), 2 exp(-(density depth)^2), the curves 1.29.2
 * draws for SetTerrainFogEx styles 0, 1 and 2 at the same depth (fog-exp.j, #991). Enhanced reshapes the linear ramp's
 * corners only; the exponential curves have none. Fragment w is reciprocal eye depth. Multiplying by window z
 * made the fog depend on the clip planes (#1058). */
#define BZ_SCENE_FOG_GLSL \
    "  if (u_fogEnable) {\n" \
    "    float fogRange = u_fogParams.y - u_fogParams.x;\n" \
    "    float depth = 1.0 / gl_FragCoord.w;\n" \
    "    float fogFactor;\n" \
    "    if (u_fogParams.w > 2.5 && u_fogParams.w < 3.5) {\n" /* FOG_HEIGHT */ \
    "      float away = depth, deep = 0.0;\n" \
    "#ifndef BZ_CLASSIC_ONLY\n" /* which has no positions: by the depth alone */ \
    "      away = distance(v_worldPos.xy, u_eye.xy);\n" \
    "      deep = (u_fogShape.x - min(v_worldPos.z, u_eye.z)) / max(u_fogShape.x - u_fogShape.y, 0.001);\n" \
    "      deep = clamp(deep, 0.0, 1.0) * clamp((away - u_fogParams.x) / max(fogRange, 0.001), 0.0, 1.0);\n" \
    "#endif\n" \
    "      float even = clamp((away - u_fogShape.z) / max(u_fogShape.w - u_fogShape.z, 0.001), 0.0, 1.0);\n" \
    "      fogFactor = 1.0 - max(deep, even * clamp(u_fogParams.z, 0.0, 1.0));\n" \
    "    } else {\n" \
    "      float fogDense = u_fogParams.z *\n" \
    "        (u_fogParams.w > 3.5 ? clamp((depth - u_fogParams.x) / max(fogRange, 0.001), 0.0, 1.0) : depth);\n" \
    "      fogFactor = u_fogParams.w > 4.5 || (u_fogParams.w > 1.5 && u_fogParams.w < 2.5) ? exp(-fogDense * fogDense) :\n" \
    "        u_fogParams.w > 0.5 ? exp(-fogDense) :\n" \
    "        abs(fogRange) > 0.0001 ? clamp((u_fogParams.y - depth) / fogRange, 0.0, 1.0) :\n" \
    "        (depth <= u_fogParams.x ? 1.0 : 0.0);\n" \
    "      fogFactor += (1.0 - fogFactor) * u_fogShape.x;\n" \
    "    }\n" \
    "    vec3 haze = u_fogColor;\n" \
    "#ifndef BZ_CLASSIC_ONLY\n" \
    "    if (u_lightMode == LIGHTING_ENHANCED) {\n" \
    "      if (u_fogParams.w < 0.5) fogFactor = enh_fog_visibility(depth, u_fogParams.xy);\n" \
    "      haze = enh_fog_color(u_fogColor, normalize(v_worldPos - u_eye), u_toSun, u_sunColor);\n" \
    "    }\n" \
    "#endif\n" \
    /* The Reforged graphics thicken it with the square of the way in, and mix light, not display values. */ \
    "    if (u_lightMode == LIGHTING_HD) {\n" \
    "      fogFactor *= 2.0 - fogFactor;\n" \
    "      col.rgb = pow(mix(pow(max(haze, 0.0), vec3(2.2)), pow(max(col.rgb, 0.0), vec3(2.2)), fogFactor), vec3(1.0 / 2.2));\n" \
    "    } else col.rgb = mix(haze, col.rgb, fogFactor);\n" \
    "  }\n"

/* Three-state fog-of-war shading shared by terrain and objects. The R8 mask encodes 0 unexplored,
 * 0.5 explored and 1 visible; u_fogMask (fogMaskMode_t) picks unexplored: 0 as explored, 1 black, 2 dimmed. A 1.29.2
 * probe (issue #513) measured ground at 25/255 under the dark mask and at the explored colour under FogMaskEnable(false). */
/* edge is the boundary tint's weight, fow_boundary(): 1.29.2 draws ground that would be visible outside the playable
 * area as UI\MiscData.txt [FogOfWar] BoundaryTerrain=230,0,0,0 (25/255 left), and fogged or never explored there as
 * inside: FoggedBoundaryTerrain = FoggedTerrain (issue #1676). */
#define BZ_FOW_TERRAIN_GLSL \
    "#ifdef USE_FOGOFWAR\n" \
    "vec3 apply_fow_terrain(vec3 rgb, float fog, float edge) {\n" \
    "  float f = clamp(fog, 0.0, 1.0);\n" \
    "  vec3 lit = rgb * (1.0 - edge * 230.0 / 255.0);\n" \
    "  vec3 explored = u_fogMask >= 3 ? lit : mix(rgb, vec3(16.0, 16.0, 32.0) / 255.0, 170.0 / 255.0);\n" \
    "  vec3 masked = (u_fogMask == 1 || u_fogMask == 3) ? vec3(0.0) : (u_fogMask == 2 || u_fogMask == 4) ? rgb * (25.0 / 255.0) : explored;\n" \
    "  return f < 0.5 ? mix(masked, explored, f * 2.0) : mix(explored, lit, f * 2.0 - 1.0);\n" \
    "}\n" \
    "#endif\n"

/* edge is the model's boundary weight, one per model (R_W3BoundaryObject): 1.29.2 draws a model standing 64 or more
 * outside the playable area black where it would draw visible (UI\MiscData.txt [FogOfWar] BoundaryObject=255,0,0,0)
 * and fogged as inside (FoggedBoundaryObject = FoggedObject), issue #1766. Particles pass 0: not measured. */
#define BZ_FOW_OBJECT_GLSL \
    "#ifdef USE_FOGOFWAR\n" \
    "vec3 apply_fow_object(vec3 rgb, float fog, float edge) {\n" \
    "  float f = clamp(fog, 0.0, 1.0);\n" \
    "  vec3 lit = rgb * (1.0 - edge);\n" \
    "  vec3 explored = u_fogMask >= 3 ? lit : rgb * (vec3(64.0, 64.0, 96.0) / 255.0);\n" \
    "  vec3 masked = (u_fogMask == 1 || u_fogMask == 3) ? vec3(0.0) : (u_fogMask == 2 || u_fogMask == 4) ? rgb * (vec3(32.0, 32.0, 48.0) / 255.0) : explored;\n" \
    "  return f < 0.5 ? mix(masked, explored, f * 2.0) : mix(explored, lit, f * 2.0 - 1.0);\n" \
    "}\n" \
    "#endif\n"

/* The boundary tint's weight at this fragment: 0 inside the playable area, 1 outside, ramping over one fog cell
 * centred on the edge as 1.29.2's filtered fog grid does (12 px at its default camera). u_fogBounds is zero where the
 * tint is off (RDF_NOFOGBOUNDARY, views without the world). Needs v_texcoord2, the fog texture's coordinate, and the
 * scene's fogBounds and fogTexels uniforms. */
#define BZ_FOW_BOUNDARY_GLSL \
    "#ifdef USE_FOGOFWAR\n" \
    "float fow_boundary() {\n" \
    "  vec2 d = max(u_fogBounds.xy - v_texcoord2, v_texcoord2 - u_fogBounds.zw) * u_fogTexels;\n" \
    "  return u_fogBounds.z > u_fogBounds.x ? clamp(max(d.x, d.y) + 0.5, 0.0, 1.0) : 0.0;\n" \
    "}\n" \
    "#endif\n"

/* Built-in renderer programs (descriptors live in r_shader.c). */
extern const shader_desc_t sd_unlit;        /* UI / unlit sprite */
extern const shader_desc_t sd_minimap;      /* circular alpha mask */
extern const shader_desc_t sd_splat;        /* crop edges to [0,1] */
extern const shader_desc_t sd_shadow_splat; /* black silhouette with texture alpha */
extern const shader_desc_t sd_commandbutton;/* generic clockwise radial shade */
extern const shader_desc_t sd_minimap_fog;  /* fog-of-war overlay with y-flip */
extern const shader_desc_t sd_default;      /* ground/world per-vertex lighting */
extern const shader_desc_t sd_model;        /* shared skinned model (MDX/M2/M3) */
extern const shader_desc_t sd_ground_hd;    /* sd_default's draws in the Reforged graphics */
extern const shader_desc_t sd_model_hd;     /* the same models with the Reforged graphics' materials */
cstring_t R_ShaderDefines(bool instancing);
cstring_t R_HdShaderDefines(bool instancing, int look); /* look: quenchingLook_t */
/* The program that draws a classic program's state while the view is lit as Reforged, or NULL for the classic one. */
shaderProg_t *R_HdModelShader(bool instancing, modelState_t const *state);
shaderProg_t *R_HdGroundShader(defaultState_t const *state);
/* The program that draws the depth alone (r_shader_caster.c), or NULL when the state asks for colour. */
cstring_t R_CasterDefines(bool instancing, bool cutout);
shaderProg_t *R_GroundCaster(defaultState_t const *state);
shaderProg_t *R_ModelCaster(bool instancing, modelState_t const *state);
void R_ShutdownCasters(void);
void R_ShutdownHdModelShader(void);
void R_ShutdownHdGroundShader(void);

typedef struct { uint32_t requests, binds; } shaderBindStats_t;
void R_ResetShaderBinding(bool cache);
void R_ForgetGLBindings(void);
shaderBindStats_t R_GetShaderBindStats(void);

/* How deep a point of the ground lies in the shadow grid the terrain keeps (r_war3map_shade.c). */
#define BZ_GROUND_SHADE_GLSL \
    "float ground_shade() {\n" \
    "  vec2 cell = clamp(v_texcoord2, 0.0, 1.0) * u_shadeGrid.xy;\n" \
    "  vec2 piece = min(floor(cell / u_shadeGrid.z) * u_shadeGrid.z, u_shadeGrid.xy - 1.0);\n" \
    "  vec2 at = piece + 0.5 + (cell - piece) * (u_shadeGrid.z - 1.0) / u_shadeGrid.z;\n" \
    "  return texture(u_shadowmap, at / u_shadeGrid.xy).a;\n" \
    "}\n"

#define BZ_HD_HAS_NORMAL 1 // bits of the model state's material: which of a layer's HD textures it has
#define BZ_HD_HAS_ORM 2
#define BZ_HD_HAS_EMISSIVE 4
#define BZ_HD_GLOSSY 8 // it shines: not a classic layer, nor one added onto the scene, whose black must stay black
#define BZ_PLANT_PUSHERS_AT 16 // the bone matrix from which a BZ_HD_PLANT draw holds what pushes plants aside, four a matrix
#define BZ_PLANT_PUSHERS 32 // columns there: x, y, z and reach in world units; the first without a reach ends the list
#define BZ_HD_NO_TEAM 128 // the ORM map has no alpha, so nothing bears the team colour; looked at by the Quenching Mod's looks
#define BZ_HD_UNIT 64 // a unit in the Quenching Mod's Versus look, which outlines it in its owner's colour
#define BZ_HD_LAID 32 // ground blended over other ground: where its picture is clear there is nothing to light
#define BZ_HD_PLANT 16 // grass on the ground: both sides of a blade are lit as its normal says, from above

#define R_GLSL_STR(x) #x
#define R_GLSL_INT(x) R_GLSL_STR(x) /* expands a C integer macro into GLSL source text */

/* u_shadowMode of the default and model programs: what this draw does with the shadow texture on unit 1, the
 * real-time depth map or (terrain in classic mode) the map's baked shadows. Off for portraits and UI. */
#define BZ_SHADOW_NONE 0 // shadowMode value; draw ignores the depth map
#define BZ_SHADOW_RECEIVE 1 // shadowMode value; colour pass removes the occluded part of the first directional light
#define BZ_SHADOW_CAST 2 // shadowMode value; depth pass: only depth and the alpha-key cutout matter
/* shadowMode value (terrain only); u_shadeColor, lit, covers the ground by the alpha of the map on unit 1. u_shadeGrid holds
 * that map's width, height and the side of the pieces it is drawn in, each stretched until its outer texels lie on its edges. */
#define BZ_SHADOW_BAKED 3

/* Shared comparison/PCF contract; callers supply the shadow sampler (unit 1) and light-space position.
 * Nearest taps: GLES 3 cannot linearly filter depth textures, and GLSL 1.20 has no textureSize. */
#ifdef BZ_GLSL_120
#define BZ_SHADOW_TEXEL_GLSL "1.0 / " R_GLSL_INT(SHADOW_TEXSIZE) ".0" /* R_ShadowSize is this there */
#else
#define BZ_SHADOW_TEXEL_GLSL "1.0 / float(textureSize(depths, 0).x)"
#endif
/* sd_model's fragment under BZ_CASTER (r_shader_caster.c). GLSL 1.20 cannot name a level. */
#ifdef BZ_GLSL_120
#define BZ_CASTER_ALPHA_GLSL "  float alpha = texture(u_texture, uv).a;\n"
#else
#define BZ_CASTER_ALPHA_GLSL \
    "  vec2 size = vec2(textureSize(u_texture, 0)), dx = dFdx(uv) * size, dy = dFdy(uv) * size;\n" \
    "  float alpha = textureLod(u_texture, uv, 0.5 * log2(max(dot(dx, dx), dot(dy, dy)))).a;\n"
#endif
#define BZ_CASTER_GLSL \
    "vec4 frag() {\n" \
    "#ifdef BZ_CASTER_CUTOUT\n" \
    "  vec2 uv = (u_uvMatrix * vec3(v_texcoord, 1.0)).xy;\n" \
    BZ_CASTER_ALPHA_GLSL \
    "  if (alpha * u_geosetColor.a * v_color.a < u_alphaCutoff) discard;\n" \
    "#endif\n" \
    "  return vec4(1.0);\n" \
    "}\n"
#define BZ_SHADOW_GLSL \
    "const int SHADOW_RECEIVE = " R_GLSL_INT(BZ_SHADOW_RECEIVE) ";\n" \
    "const int SHADOW_BAKED = " R_GLSL_INT(BZ_SHADOW_BAKED) ";\n" \
    "#ifndef BZ_CLASSIC_ONLY\n" \
    "const float SHADOW_BIAS = 0.0005;\n" /* depth offset in the fitted light volume, shared by both filters */ \
    BZ_ENHANCED_SHADOW_GLSL \
    "float shadow_visibility(sampler2D depths, vec4 lightpos) {\n" \
    "    vec3 p = lightpos.xyz / lightpos.w * 0.5 + 0.5;\n" \
    "    if (any(lessThan(p, vec3(0.0))) || any(greaterThan(p, vec3(1.0)))) return 1.0;\n" \
    "    float texel = " BZ_SHADOW_TEXEL_GLSL ";\n" \
    "    if (u_lightMode == LIGHTING_ENHANCED) return enh_shadow(depths, p, texel);\n" \
    "    float lit = 0.0;\n" \
    /* The same nine texels, four at a time. A gather's order: upper left, upper right, lower right, lower left. */ \
    "#if __VERSION__ >= 400 && !defined(GL_ES)\n" \
    "    vec2 low = (floor(p.xy / texel)) * texel, high = low + texel;\n" \
    "    vec4 near = vec4(p.z - SHADOW_BIAS);\n" \
    "    lit = dot(step(near, textureGather(depths, low)), vec4(1.0));\n" \
    "    lit += dot(step(near, textureGather(depths, vec2(high.x, low.y))), vec4(0.0, 1.0, 1.0, 0.0));\n" \
    "    lit += dot(step(near, textureGather(depths, vec2(low.x, high.y))), vec4(1.0, 1.0, 0.0, 0.0));\n" \
    "    lit += step(near.x, textureGather(depths, high).y);\n" \
    "#else\n" \
    "    for (int y = -1; y <= 1; y++) for (int x = -1; x <= 1; x++)\n" \
    "        lit += step(p.z - SHADOW_BIAS, texture(depths, p.xy + vec2(float(x), float(y)) * texel).r);\n" \
    "#endif\n" \
    "    return lit / 9.0;\n" \
    "}\n" \
    "#endif\n"

typedef enum {
    R_MODEL_LIGHT_OMNI,
    R_MODEL_LIGHT_DIRECT,
    R_MODEL_LIGHT_AMBIENT,
} RMODELLIGHTTYPE;

typedef struct rmodellight_s {
    vec3_t pos, dir, color, ambient;
    float atten_start, intensity, ambient_intensity;
    RMODELLIGHTTYPE type;
    int owner;                       /* an omni light collected for the view: the scene entity it hangs on */
    int shadow_tile;                 /* an omni light's place in the point shadows' map, from 1; 0 without shadows */
    float shadow_strength;           /* how dark they are, 0 to 1 */
    float falloff[3];                /* an omni light's under LIGHTING_HD: per squared unit, the same in the exponent, per unit */
    float shade;                     /* a sun's: the light in its shade over full sunlight (LIGHTING_HD) */
} rModelLight_t;



typedef struct modelLighting_s {
    rModelLight_t lights[BZ_MODEL_LIGHT_MAX];
    vec3_t ambient;
    uint32_t count;
} modelLighting_t;

/* Terrain lighting state: same schema as modelLighting_t with room for per-chunk omni lights. */
typedef struct terrainLighting_s {
    rModelLight_t lights[BZ_TERRAIN_LIGHT_MAX];
    vec3_t ambient;
    uint32_t count;
} terrainLighting_t;

/* Translate semantic fixed-pipeline-style state into the private shader mat4 schema. */
static inline void R_PackLights(mat4_t *out, rModelLight_t const *lights, vec3_t ambient_add, uint32_t count) {
    FOR_LOOP(i, count) {
        rModelLight_t const *light = &lights[i];
        /* An omni light has no direction; there the Reforged programs find its shadows. */
        bool const hd = light->type == R_MODEL_LIGHT_OMNI && light->falloff[0] > 0.0f;
        vec3_t const way = light->type == R_MODEL_LIGHT_OMNI
            ? (vec3_t){ (float)light->shadow_tile, light->shadow_strength, hd ? light->falloff[0] : 0 } : Vector3_unm(&light->dir);
        out[i] = (mat4_t){ .v = {
            light->pos.x, light->pos.y, light->pos.z, (float)light->type,
            way.x, way.y, way.z, hd ? light->falloff[1] : light->type == R_MODEL_LIGHT_DIRECT ? light->shade : light->atten_start,
            light->color.x, light->color.y, light->color.z, light->intensity,
            light->ambient.x, light->ambient.y, light->ambient.z, light->ambient_intensity,
        }};
    }
    for (uint32_t i = 1; i < count; i++) if (lights[i].falloff[0] > 0.0f) out[i].v[12] = lights[i].falloff[2];
    if (count > 0) {
        float const ambient[3] = { ambient_add.x, ambient_add.y, ambient_add.z };
        FOR_LOOP(i, 3) out[0].v[12 + i] = out[0].v[12 + i] * out[0].v[15] + ambient[i];
        out[0].v[15] = 1.0f;
    }
}

static inline void R_PackModelLighting(mat4_t *out, modelLighting_t const *in) {
    R_PackLights(out, in->lights, in->ambient, in->count);
}

/* An omni light's share at `point`, as BZ_OMNI_ATTEN_GLSL lights it: what decides whether the light reaches a model. */
static inline float R_OmniLightShare(rModelLight_t const *light, vec3_t const *point) {
    vec3_t const d = Vector3_sub(&light->pos, point);
    if (light->falloff[0] > 0.0f) { /* as hd_shade */
        float const d2 = Vector3_lengthsq(&d);
        return MIN(1.0f, light->intensity * expf(-d2 * light->falloff[1]) /
            (1.0f + d2 * light->falloff[0] + sqrtf(d2) * light->falloff[2]));
    }
    float const share = (float)BZ_OMNI_GAIN * light->intensity * light->atten_start * light->atten_start;
    return MIN(1.0f, share / MAX(Vector3_lengthsq(&d), 1.0f));
}

/* Peak omni-light share anywhere inside an axis-aligned terrain chunk box. */
static inline float R_OmniLightBoxShare(rModelLight_t const *light, box3_t const *box) {
    vec3_t const closest = {
        MIN(MAX(light->pos.x, box->min.x), box->max.x),
        MIN(MAX(light->pos.y, box->min.y), box->max.y),
        MIN(MAX(light->pos.z, box->min.z), box->max.z),
    };
    return R_OmniLightShare(light, &closest);
}

/* World-space reach radius at which an omni light's share falls to `min_share`. */
static inline float R_OmniLightReachRadius(rModelLight_t const *light, float min_share) {
    float const numer = (float)BZ_OMNI_GAIN * light->intensity * light->atten_start * light->atten_start;
    if (light->falloff[0] > 0.0f) return sqrtf(MAX(light->intensity / MAX(min_share, 0.0001f) - 1.0f, 0.0f) / light->falloff[0]);
    if (numer <= 0.0f) return 0.0f;
    return sqrtf(numer / MAX(min_share, 0.0001f));
}

static inline environLight_t R_EnvironLightFromModel(rModelLight_t const *in) {
    if (!in) return (environLight_t){0};
    return (environLight_t){
        .dir = in->dir, .color = in->color, .ambient = in->ambient,
        .intensity = in->intensity, .ambient_intensity = in->ambient_intensity,
        .type = (uint32_t)in->type, .shade = in->shade, .valid = true,
    };
}

static inline bool R_LightingFromEnviron(environLight_t const *in, modelLighting_t *out) {
    if (!out) return false;
    *out = (modelLighting_t){0};
    if (!in || !in->valid) return false;
    out->count = 1;
    out->lights[0] = (rModelLight_t){
        .dir = in->dir, .color = in->color, .ambient = in->ambient,
        .intensity = in->intensity, .ambient_intensity = in->ambient_intensity,
        .type = (RMODELLIGHTTYPE)in->type, .shade = in->shade,
    };
    return true;
}

static inline bool R_TerrainLightingFromEnviron(environLight_t const *in, terrainLighting_t *out) {
    if (!out) return false;
    *out = (terrainLighting_t){0};
    if (!in || !in->valid) return false;
    out->count = 1;
    out->lights[0] = (rModelLight_t){
        .dir = in->dir, .color = in->color, .ambient = in->ambient,
        .intensity = in->intensity, .ambient_intensity = in->ambient_intensity,
        .type = (RMODELLIGHTTYPE)in->type, .shade = in->shade,
    };
    return true;
}

void R_SetDefaultLighting(defaultProg_t *shader, modelLighting_t const *lighting);
void R_SetTerrainLighting(defaultProg_t *shader, terrainLighting_t const *lighting);
void R_SetModelLighting(modelProg_t *shader, modelLighting_t const *lighting);

#endif
