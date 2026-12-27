#ifndef r_hd_glsl_h
#define r_hd_glsl_h

/* The GLSL of the Reforged and Definitive graphics (LIGHTING_HD, docs/nx/hd-graphics.md), shared by the model and the
 * ground programs. A surface is a colour, an "ORM" texel (occlusion, roughness, metal; alpha: where the team colour
 * goes), a normal and a glow. Textures and light colours are display values; the sums are linear. */

/* The model program's instance texture: one RGBA32F texel a row of an affine 3x4 matrix. */
#define BZ_INSTANCE_GLSL \
    "vec4 instance_texel(int index) {\n" \
    "  return texelFetch(u_instances, ivec2(index & " R_GLSL_INT(BZ_INSTANCE_ROW_MASK) ", index >> " \
    R_GLSL_INT(BZ_INSTANCE_ROW_SHIFT) "), 0);\n" \
    "}\n" \
    "mat4 instance_matrix(int index) {\n" \
    "  vec4 r0 = instance_texel(index), r1 = instance_texel(index + 1), r2 = instance_texel(index + 2);\n" \
    "  return mat4(r0.x, r1.x, r2.x, 0.0, r0.y, r1.y, r2.y, 0.0, r0.z, r1.z, r2.z, 0.0, r0.w, r1.w, r2.w, 1.0);\n" \
    "}\n"

/* hd_shade: what the sun, the surroundings and the lights near a surface make of it (docs/nx/hd-graphics.md#light).
 * The sun and the sky are one light with a lit and a shaded end: the sky's brightness gives its strength, the sun raises
 * it, and the lit end takes more of the sun's tint than the shaded one. One cube holds the light that falls on a normal
 * from all around, another the surroundings ever more blurred down its levels, for reflections. Karis' fit replaces the
 * usual table for a reflection's strength. */
#define POINT_SHADOW_SIDE 1024 // texels of the map, which holds two by two pictures
#define HD_LAMP_DARK 0.004f // a lamp's share from here down is left out
#define HD_LAMP_DARK_GLSL "0.004"
#define POINT_SHADOW_NEAR 6 // world units under the light where its picture starts; what stands higher casts from there down
#define POINT_SHADOW_FAR 1536
#define POINT_SHADOW_SPREAD_GLSL "6.0" // tangent of half the picture's angle: past it the light is too flat to matter
#define POINT_SHADOW_SPREAD 6.0f
#define CLOUD_CELLS 16 // cells of the largest noise along the clouds' picture, 1000 world units each
#define CLOUD_SIDE 512 // its texels
/* The Quenching Mod's looks (docs/nx/quenching.md#looks): HD_LOOK is the look's number, quenchingLook_t. Each has its own
 * programs, so without the mod nothing of this is in them and the names below are constants that fall away. */
#define BZ_HD_LOOK_GLSL \
    "#ifdef HD_LOOK\n" \
    "const int HD_VERSUS = 1, HD_RPG = 3;\n" \
    "float hd_edge = 0.5, hd_dark = 0.6, hd_mirroring = 0.75, hd_open = 1.0, hd_diffuse = 1.0, hd_lift = 0.0;\n" \
    /* What hd_shade makes of a texel's roughness ends at texel * 0.7 + 0.25. */ \
    "vec3 hd_look_orm(vec3 orm, float rough) {\n" \
    "  return vec3(orm.r, (clamp(rough, 0.0, 1.0) * 0.7 + 0.2) / 0.9, orm.b * 0.75);\n" \
    "}\n" \
    "void hd_look_ground(inout vec3 orm) {\n" \
    "  orm = hd_look_orm(orm, HD_LOOK == HD_VERSUS ? (orm.g + 0.05) * 1.1 : (orm.g - 0.1) * 0.9);\n" \
    "  hd_diffuse = (HD_LOOK == HD_VERSUS ? 1.6 : HD_LOOK == HD_RPG ? 1.25 : 1.0);\n" \
    "  hd_lift = u_groundGain.y;\n" \
    "}\n" \
    "void hd_look_plant(inout vec3 orm) {\n" \
    "  orm = hd_look_orm(orm, orm.g);\n" \
    "  hd_open = 4.0;\n" \
    "  hd_diffuse = HD_LOOK == HD_VERSUS ? 1.6 : 1.0;\n" \
    "}\n" \
    "void hd_look_model(inout vec3 color, inout vec3 orm) {\n" \
    "  color += 0.034 * smoothstep(0.02, 0.04, max(color.r, max(color.g, color.b)));\n" /* black cloth and metal keep a shape */ \
    "  color *= HD_LOOK == HD_VERSUS ? 0.95 : 0.75;\n" \
    "  orm = hd_look_orm(orm, HD_LOOK == HD_VERSUS ? (orm.g + 0.05) * 1.1 : HD_LOOK == HD_RPG ? (orm.g - 0.1) * 0.95 : orm.g);\n" \
    "  if (HD_LOOK == HD_VERSUS) hd_edge = 1.0, hd_dark = 1.0, hd_mirroring = 1.0, hd_diffuse = 1.25, hd_lift = 0.01;\n" \
    "  if (HD_LOOK == HD_RPG) hd_diffuse = 1.25, hd_lift = 0.05;\n" \
    "}\n" \
    /* Shadows of clouds that drift over the land: r_clouds.c. */ \
    "float hd_clouds(vec2 world) {\n" \
    "  vec2 at = world - vec2(80.0, 60.0) * u_clouds;\n" \
    "  at = vec2(at.x * 0.8 - at.y * 0.6, at.x * 0.6 + at.y * 0.8) * 0.001;\n" /* turned, or its rows run along the tiles */ \
    "  float covered = textureLod(u_cloudMap, at / " R_GLSL_INT(CLOUD_CELLS) ".0, 0.0).r;\n" \
    "  return HD_LOOK == HD_RPG ? 1.5 - covered : 1.4 - 0.7 * covered;\n" \
    "}\n" \
    /* From the sums to a colour within 0 to 1: the look's exposure, and what is bright bends toward white by its brightest part. */ \
    "vec3 hd_look_finish(vec3 c, vec2 world) {\n" \
    "  if (HD_LOOK != HD_VERSUS) c *= hd_clouds(world);\n" \
    "  float grey = dot(c, vec3(0.2126, 0.7152, 0.0722));\n" \
    "  if (HD_LOOK == HD_RPG) c = mix(vec3(grey), c, 0.95) * 0.85;\n" \
    "  if (HD_LOOK == HD_VERSUS) c = mix(vec3(grey), c, 0.94);\n" \
    "  c = max(c * (HD_LOOK == HD_VERSUS ? 1.4 : HD_LOOK == HD_RPG ? 1.2 : 1.5), 0.0);\n" \
    "  float top = max(c.r, max(c.g, c.b));\n" \
    "  return top > 0.7 ? c * ((0.7 + 0.3 * (top - 0.7) / (top - 0.4)) / top) : c;\n" \
    "}\n" \
    "#else\n" \
    "const float hd_edge = 1.0, hd_dark = 1.0, hd_mirroring = 1.0, hd_open = 1.0, hd_diffuse = 1.0, hd_lift = 0.0;\n" \
    "#endif\n"

#define BZ_HD_GLSL(max_lights) \
    BZ_HD_LOOK_GLSL \
    "const float HD_BLUR_LEVELS = 4.0;\n" /* levels at the end too small to serve as reflections */ \
    "const float HD_GROUND_SHARE = 0.4, HD_MODEL_SHARE = 1.0;\n" /* of the sky's brightness, what each of them gets */ \
    "const float HD_LIT_TINT = 0.675, HD_SHADE_TINT = 0.325;\n" /* the sun's share of the light's colour */ \
    "const float HD_PI = 3.14159265;\n" \
    "vec3 hd_linear(vec3 c) { return c * (c * (c * 0.305306 + 0.682171) + 0.012523); }\n" /* Chilliant's fit of sRGB */ \
    "vec3 hd_display(vec3 c) { return max(1.055 * pow(clamp(c, 0.0, 1.0), vec3(0.4166667)) - 0.055, 0.0); }\n" \
    /* A little more saturated than the sums, as the retail picture is; greys stay grey. */ \
    "vec3 hd_grade(vec3 c) {\n" \
    "  return max(mix(vec3(dot(c, vec3(0.3, 0.6, 0.1))), c, 1.1), 0.0);\n" \
    "}\n" \
    "vec3 hd_normal(vec3 n, vec4 tangent, vec2 texel, float relief) {\n" \
    "  vec2 xy = texel * 2.0 - 1.0;\n" \
    "  vec3 t = tangent.xyz - n * dot(n, tangent.xyz);\n" \
    "  float size = dot(t, t);\n" \
    "  if (size < 1.0e-8) return n;\n" \
    "  t *= inversesqrt(size);\n" \
    "  vec3 b = cross(n, t) * (tangent.w < 0.0 ? -1.0 : 1.0);\n" \
    "  return normalize((t * xy.x + b * xy.y) * relief + n * sqrt(max(1.0 - dot(xy, xy), 0.0)));\n" \
    "}\n" \
    /* The cubes stand with their +Z toward the sun, whatever way that is, and +Y as near to up as that leaves it. The
     * water's are pictures of a land and its sky and stand upright. */ \
    "bool hd_upright = false;\n" \
    "vec3 hd_sunward(vec3 dir) {\n" \
    "  if (hd_upright) return vec3(dir.x, dir.z, -dir.y);\n" \
    "  if (u_lightCount < 1 || int(u_lights[0][0].w + 0.5) != 1) return dir;\n" \
    "  vec3 sun = normalize(-u_lights[0][1].xyz), right = vec3(-sun.y, sun.x, 0.0);\n" \
    "  float size = dot(right, right);\n" \
    "  right = size < 0.0001 ? vec3(1.0, 0.0, 0.0) : right * inversesqrt(size);\n" \
    "  return vec3(dot(dir, right), dot(dir, cross(sun, right)), dot(dir, sun));\n" \
    "}\n" \
    "vec3 hd_mirrored(vec3 way, float level) {\n" \
    "  vec3 dir = hd_sunward(way);\n" \
    "  vec3 day = hd_linear(textureLod(u_environment, dir, level).rgb);\n" \
    "  if (u_night <= 0.0) return day;\n" \
    "  return mix(day, hd_linear(textureLod(u_environmentNight, dir, level).rgb), u_night);\n" \
    "}\n" \
    "vec3 hd_around(vec3 normal) {\n" \
    "  vec3 n = hd_sunward(normal);\n" \
    "  vec3 day = hd_linear(textureLod(u_around, n, 0.0).rgb);\n" \
    "  return u_night <= 0.0 ? day : mix(day, hd_linear(textureLod(u_aroundNight, n, 0.0).rgb), u_night);\n" \
    "}\n" \
    /* A surface's mirror image of one light, over the light and N.L: GGX, Smith's visibility, Schlick's Fresnel. */ \
    "vec3 hd_glint(vec3 toLight, float nl, vec3 n, vec3 view, vec3 mirror, float rough) {\n" \
    "  vec3 h = normalize(toLight + view);\n" \
    "  float nv = max(dot(n, view), 0.0), nh = dot(n, h), a2 = rough * rough * rough * rough;\n" \
    "  float k = (rough + 1.0) * (rough + 1.0) * 0.125, d = nh * nh * (a2 - 1.0) + 1.0;\n" \
    "  float seen = min(0.25 * hd_open / ((nl * (1.0 - k) + k) * (nv * (1.0 - k) + k)), 1.0);\n" \
    "  vec3 f = mirror + (hd_edge - mirror) * pow(1.0 - clamp(dot(view, h), 0.0, 1.0), 5.0);\n" \
    "  return f * min(a2 / max(d * d, 1.0e-7) * seen, 64.0);\n" \
    "}\n" \
    /* What a point light's picture of the ground under it says of a place: R_RenderPointShadows. */ \
    "float hd_point_visible(vec3 light, vec4 mark, vec3 worldPos, vec3 n) {\n" \
    "  vec3 down = worldPos + n * 5.0 - light;\n" \
    "  float deep = -down.z - 4.0;\n" \
    "  if (deep <= " R_GLSL_INT(POINT_SHADOW_NEAR) ".0) return 1.0;\n" \
    "  vec2 at = down.xy / (-down.z * " POINT_SHADOW_SPREAD_GLSL ");\n" \
    "  float rim = max(abs(at.x), abs(at.y));\n" \
    "  if (rim >= 0.97) return 1.0;\n" \
    "  float tile = mark.x - 1.0;\n" \
    "  vec2 from = (vec2(mod(tile, 2.0), floor(tile * 0.5)) + at * 0.5 + 0.5) * 0.5;\n" \
    "  const float NEAR = " R_GLSL_INT(POINT_SHADOW_NEAR) ".0, FAR = " R_GLSL_INT(POINT_SHADOW_FAR) ".0;\n" \
    "  float stored = (FAR + NEAR - 2.0 * FAR * NEAR / min(deep, FAR)) / (FAR - NEAR) * 0.5 + 0.5, lit = 0.0;\n" \
    "  for (int y = -1; y <= 1; ++y) for (int x = -1; x <= 1; ++x)\n" \
    "    lit += step(stored, texture(u_pointShadows, from + vec2(float(x), float(y)) * 1.5 / " R_GLSL_INT(POINT_SHADOW_SIDE) ".0).r);\n" \
    "  return mix(1.0, lit / 9.0, mark.y * clamp((0.97 - rim) * 5.0, 0.0, 1.0));\n" \
    "}\n" \
    "vec3 hd_shade(vec3 color, vec3 orm, vec3 n, vec3 view, vec3 worldPos, float shadow, bool glossy, float share) {\n" \
    "  float rough = clamp(orm.g, 0.0, 1.0) * 0.9 + 0.05, metal = orm.b;\n" \
    "  vec3 diffuse = min((color * hd_diffuse + hd_lift) * (1.0 - metal), 1.0), mirror = color * metal, sum = vec3(0.0), sun = vec3(0.0), fill = vec3(0.0);\n" \
    "  vec3 toSun = vec3(0.0, 0.0, 1.0);\n" \
    "  float shaded = 0.4;\n" /* the shaded end's strength over the lit one's */ \
    "  for (int i = 0; i < " R_GLSL_INT(max_lights) "; ++i) {\n" \
    "    if (i >= u_lightCount) break;\n" \
    "    mat4 light = u_lights[i];\n" \
    "    int type = int(light[0].w + 0.5);\n" \
    "    vec3 radiance = max(light[2].rgb, 0.0), way;\n" \
    "    if (type == 0) {\n" \
    "      vec3 delta = light[0].xyz - worldPos;\n" \
    "      float dist2 = max(dot(delta, delta), 1.0), atten = light[2].a * exp(-dist2 * light[1].w) / (1.0 + dist2 * light[1].z + sqrt(dist2) * light[3].x);\n" \
    "      if (atten < " HD_LAMP_DARK_GLSL ") continue;\n" \
    "      way = delta * inversesqrt(dist2);\n" \
    "      radiance *= atten;\n" \
    "      if (light[1].x > 0.5) radiance *= hd_point_visible(light[0].xyz, light[1], worldPos, n);\n" \
    "    } else {\n" \
    "      radiance *= light[2].a;\n" \
    "      fill += light[3].rgb * light[3].a;\n" \
    "      if (type != 1) { fill += radiance; continue; }\n" \
    "      way = normalize(-light[1].xyz);\n" \
    "      if (i == 0) { sun = radiance; toSun = way; shaded = light[1].w * hd_dark; continue; }\n" \
    "    }\n" \
    "    float nl = max(dot(n, way), 0.0);\n" \
    "    if (nl <= 0.0) continue;\n" \
    "    sum += radiance * nl * (glossy ? diffuse + hd_glint(way, nl, n, view, mirror, rough) : diffuse);\n" \
    "  }\n" \
    "  vec3 sky = hd_around(n);\n" \
    "  float bright = max(sky.r, max(sky.g, sky.b)), power = max(sun.r, max(sun.g, sun.b));\n" \
    "  vec3 skyTint = sky / (bright + 0.001), sunTint = power > 0.0 ? sun / (power + 0.001) : skyTint;\n" \
    "  float strength = 1.0 + power, nl = max(dot(n, toSun), 0.0) * shadow;\n" \
    "  vec3 lit = mix(skyTint, sunTint, HD_LIT_TINT), shade = mix(skyTint, sunTint, HD_SHADE_TINT) * shaded;\n" \
    "  sum += diffuse * (mix(shade, lit, nl) * (bright * share * strength) + fill);\n" \
    "  if (!glossy) return sum;\n" \
    "  vec4 r = rough * vec4(-1.0, -0.0275, -0.572, 0.022) + vec4(1.0, 0.0425, 1.04, -0.04);\n" \
    "  float k = min(r.x * r.x, exp2(-9.28 * max(dot(n, view), 0.0))) * r.x + r.y;\n" \
    "  vec2 reflects = max(vec2(-1.04, 1.04) * k + r.zw, 0.0);\n" \
    "  vec3 mirrored = hd_mirrored(reflect(-view, n), rough * max(u_environmentLevels - HD_BLUR_LEVELS, 0.0));\n" \
    /* The sun's highlight is a picture in what lies around, as the reflection is: dark where that is dark. */ \
    "  vec3 seen = (mirror * reflects.x + reflects.y * hd_edge) * (HD_PI * shaded * strength * hd_mirroring);\n" \
    "  if (nl > 0.0) seen += sun * (strength * nl) * hd_glint(toSun, nl, n, view, mirror, rough);\n" \
    "  return sum + mirrored * seen;\n" \
    "}\n"

#define BZ_HD_UNIFORMS \
    UNIFORM(environment,       UT_SAMPLER_CUBE, PRECISION_HIGH), \
    UNIFORM(environmentNight,  UT_SAMPLER_CUBE, PRECISION_HIGH), \
    UNIFORM(around,            UT_SAMPLER_CUBE, PRECISION_HIGH), \
    UNIFORM(aroundNight,       UT_SAMPLER_CUBE, PRECISION_HIGH), \
    UNIFORM(pointShadows,      UT_SAMPLER_2D,   PRECISION_HIGH), \
    UNIFORM(cloudMap,          UT_SAMPLER_2D,   PRECISION_LOW), \
    UNIFORM(night,             UT_FLOAT,        PRECISION_LOW), \
    UNIFORM_AT(scene.clouds, clouds, UT_FLOAT,  PRECISION_HIGH), \
    UNIFORM_AT(scene.groundGain, groundGain, UT_FLOAT_VEC2, PRECISION_LOW), \
    UNIFORM(environmentLevels, UT_FLOAT,        PRECISION_LOW)

#endif
