#ifndef r_enhanced_h
#define r_enhanced_h

/* The Enhanced lighting GLSL (r_lighting 1): fog, light, materials, water and lit particles, pasted into the
 * programs by r_shader.h's BZ_ENHANCED_FOG_GLSL and by sd_default, sd_model and sd_particle
 * (docs/video-and-graphics-options.md#enhanced-lighting). A file of its own: r_shader.h reached the 400-line limit. */

/* An omni light's share at squared distance dist2 from it, in Classic's vertex light and Enhanced alike: 1.29.2's
 * gain * intensity * (AttenuationStart / d)^2, held at 1 near the light, with no cutoff at AttenuationEnd. Measured on
 * Sheep Tag's ground lit by one YOlb bolt at midnight (#1351, docs/architecture/environment-lighting.md#omni-lights). */
#define BZ_OMNI_GAIN 0.39 // ratio; fitted: retail's ground took 75000 / d^2 from intensity 30 and start 80
#define BZ_OMNI_STR_(x) #x
#define BZ_OMNI_STR(x) BZ_OMNI_STR_(x)
#define BZ_OMNI_ATTEN_GLSL(dist2) \
    "min(1.0, " BZ_OMNI_STR(BZ_OMNI_GAIN) " * light[2].a * light[1].w * light[1].w / max(" dist2 ", 1.0))"

/* Enhanced fog (docs/video-and-graphics-options.md#enhanced-lighting). Visibility is 1 to fog start, 0 from fog end,
 * (1 - t^2)^2 between: haze thickening from the start, flat at both ends where the linear ramp has corners. The haze
 * colour is the authored one plus sunlight scattered toward the eye, a cos^4 lobe around the sun screened on so it
 * only adds; a zero u_toSun gives none. */
#define BZ_ENHANCED_FOG_FUNCS \
    "const float ENH_FOG_STEP_RANGE = 0.0001;\n" /* world units; a shorter fog range is Classic's step at fog start */ \
    "const float ENH_GLOW_POWER = 4.0;\n" /* lobe exponent; halves the glow 33 degrees off the sun, no sun disc */ \
    "const float ENH_GLOW_MIN = 0.04;\n" /* display; peak glow in black fog under a white sun (10/255) */ \
    "const float ENH_GLOW_HAZE = 0.4;\n" /* display per fog luma; brighter fog scatters more (mid grey +0.12) */ \
    "const vec3 ENH_LUMA = vec3(0.299, 0.587, 0.114);\n" /* Rec. 601 luma of the display-space fog colour */ \
    "float enh_fog_visibility(float depth, vec2 fogParams) {\n" \
    "  float range = fogParams.y - fogParams.x;\n" \
    "  if (abs(range) <= ENH_FOG_STEP_RANGE) return depth <= fogParams.x ? 1.0 : 0.0;\n" \
    "  float t = clamp((depth - fogParams.x) / range, 0.0, 1.0);\n" \
    "  float clear = 1.0 - t * t;\n" \
    "  return clear * clear;\n" \
    "}\n" \
    "vec3 enh_fog_color(vec3 fogColor, vec3 viewDir, vec3 toSun, vec3 sunColor) {\n" \
    "  float lobe = pow(max(dot(viewDir, toSun), 0.0), ENH_GLOW_POWER);\n" \
    "  float amount = ENH_GLOW_MIN + ENH_GLOW_HAZE * dot(fogColor, ENH_LUMA);\n" \
    "  vec3 glow = clamp(sunColor, 0.0, 1.0) * (lobe * amount);\n" \
    "  return fogColor + max(1.0 - fogColor, 0.0) * glow;\n" \
    "}\n"

/* Identity up to start, then a shoulder that approaches start + range; slope 1 at start, so there is no crease. Shared
 * by the light, the tone curve and lit particles. */
#define BZ_ENHANCED_KNEE_GLSL \
    "vec3 enh_knee(vec3 x, float start, float range) {\n" \
    "  vec3 over = max(x - start, 0.0);\n" \
    "  return min(x, start) + range * over / (over + range);\n" \
    "}\n"

/* Accumulate two circular PCF kernels in one pass. Distances are from the actual receiver to texel centres,
 * so a tap enters at zero weight as the footprint crosses the grid. Only blockers determine the penumbra.
 * The fitted orthographic depth range changes with zoom, keeping the softness bounded in shadow texels. */
#define BZ_ENHANCED_SHADOW_GLSL \
    "const vec2 ENH_SHADOW_RADII = vec2(1.25, 2.5);\n" /* texels, contact and distant support radii */ \
    "const vec2 ENH_SHADOW_GAP = vec2(0.003, 0.045);\n" /* light depth, contact to overhead canopy */ \
    "float enh_shadow(sampler2D depths, vec3 p, float texel) {\n" \
    "  vec2 phase = fract(p.xy / texel) - 0.5;\n" \
    "  vec2 total = vec2(0.0), blocked = vec2(0.0);\n" \
    "  float gap = 0.0;\n" \
    "  for (int y = -2; y <= 2; ++y) for (int x = -2; x <= 2; ++x) {\n" \
    "    vec2 d = vec2(float(x), float(y)) - phase;\n" \
    "    vec2 w = max(1.0 - dot(d, d) / (ENH_SHADOW_RADII * ENH_SHADOW_RADII), 0.0);\n" \
    "    float dz = max(p.z - SHADOW_BIAS - texture(depths, p.xy + d * texel).r, 0.0);\n" \
    "    total += w;\n" \
    "    blocked += w * sign(dz);\n" \
    "    gap += w.y * dz;\n" \
    "  }\n" \
    "  float spread = smoothstep(ENH_SHADOW_GAP.x, ENH_SHADOW_GAP.y, gap / max(blocked.y, 0.0001));\n" \
    "  vec2 shade = blocked / total;\n" \
    "  return 1.0 - mix(shade.x, shade.y, spread);\n" \
    "}\n"

/* Enhanced lighting and materials, per pixel, for programs with u_lights/u_lightCount
 * (docs/video-and-graphics-options.md#enhanced-lighting). After BZ_ENHANCED_FOG_GLSL (ENH_LUMA, LIGHTING_ENHANCED).
 * - enh_lighting: the lights summed on the display scale they were authored on, as Classic sums them, with a soft
 *   terminator and a sky/ground fill. Light 0, the sun with the scene ambient folded in, trades fill for key: shade
 *   turns cooler and, on maps lit flatter than ENH_FILL_SHARE, up to 35 % deeper, and what the fill gave up goes into
 *   the key so flat lit ground keeps Classic's light. A steeper N.L ramp shapes slopes. The sum goes through a knee
 *   instead of Classic's clip and is decoded to linear once (squared).
 * - enh_tone: a little desaturation of bright pixels (the neon off sunlit grass), a hue-keeping shoulder, the encode.
 *   ACES and AgX darkened dusk and night by 30 to 60 % and were rejected.
 * - enh_material: a sky rim at grazing views and a broad sun sheen on pale, unsaturated texels (stone, metal, bone),
 *   none on grass, cloth or team colour. enh_relief: Mikkelsen's derivative bump from the texel's luma, read with a mip
 *   bias on models and cliffs. Atlas tiles use a shallower slope from the original sample to avoid adjacent cells.
 * Water is BZ_ENHANCED_WATER_GLSL. */
#define BZ_ENHANCED_LIGHT_GLSL_MAX(max_lights) \
    BZ_ENHANCED_KNEE_GLSL \
    "const int ENH_LIGHT_OMNI = 0;\n" /* light[0].w of a point light (R_MODEL_LIGHT_OMNI) */ \
    "const int ENH_LIGHT_DIRECT = 1;\n" /* light[0].w of a directional light; any other is ambient */ \
    "const float ENH_TINY = 0.000001;\n" /* guards divisions by a length or a luma that can be zero */ \
    "const float ENH_WRAP = 0.25;\n" /* N.L; half-width of the soft terminator, shadow-map acne stays Classic's */ \
    "const float ENH_GROUND = 0.5;\n" /* share of the fill facing straight down; walls 0.75, flat ground 1 */ \
    "const float ENH_FILL_SHARE = 0.22;\n" /* target ambient share of flat lit ground; flatter maps are deepened */ \
    "const float ENH_FILL_MIN = 0.65;\n" /* shade is never deepened by more than 35 % */ \
    "const vec3 ENH_SKY_TINT = vec3(0.8, 1.0, 1.45);\n" /* cool fill of luma 1: same brightness, bluer shade */ \
    "const vec3 ENH_BOUNCE = vec3(1.2, 0.95, 0.75);\n" /* warm ground reflection on downward faces */ \
    "const float ENH_INDIRECT = 0.28;\n" /* share of flat sunlight scattered into full shade */ \
    "const float ENH_SUN_MIN_Z = 0.25;\n" /* lowest sun height the calibration follows; keeps the key gain < 2 */ \
    "const float ENH_KEY_CONTRAST = 1.5;\n" /* N.L exponent around flat ground: sun-facing brighter, grazing darker */ \
    "const float ENH_KNEE_START = 0.85;\n" /* display light sum where Classic's clip becomes a shoulder */ \
    "const float ENH_KNEE_RANGE = 0.4;\n" /* headroom (asymptote 1.25): flat 1.0 -> 0.96, sun-facing 1.5 -> 1.10 */ \
    "const float ENH_EXPOSURE = 1.0;\n" /* linear gain; keeps night and shade where the light model put them */ \
    "const float ENH_DESATURATE = 0.12;\n" /* share of a bright pixel's colour replaced by its luminance */ \
    "const float ENH_DESATURATE_FULL = 0.25;\n" /* linear luminance where it is reached (0.5 on screen) */ \
    "const float ENH_SHOULDER_START = 0.7;\n" /* linear (0.84 on screen); brighter pixels roll off, hue kept */ \
    "const float ENH_RIM = 0.5;\n" /* extra light at a grazing view of an up-facing face, share of the light */ \
    "const float ENH_RIM_POWER = 3.0;\n" /* exponent of 1 - |N.V|: 0.005 on ground from the game camera */ \
    "const float ENH_SHEEN = 0.12;\n" /* linear light of a full sheen under a white sun (+0.06 on white stone) */ \
    "const float ENH_SHEEN_POWER = 12.0;\n" /* Blinn-Phong exponent; half 19 degrees off the mirror: no hotspot */ \
    "const float ENH_SHEEN_LOW = 0.3;\n" /* darkest texel channel where the sheen starts: team colour stays 0 */ \
    "const float ENH_SHEEN_HIGH = 0.7;\n" /* darkest channel where it is full: pale stone, metal, bone */ \
    "const float ENH_RELIEF_BIAS = 1.5;\n" /* mip bias of the height tap: smooth over ~3 pixels, no flicker */ \
    "const float ENH_RELIEF_HEIGHT = 2.0;\n" /* world units of height per unit of texel luma */ \
    "const float ENH_ATLAS_RELIEF = 0.65;\n" /* finer detail without mip bias needs less height */ \
    "const float ENH_RELIEF_SLOPE = 0.4;\n" /* steepest relief (22 degrees): one hard texel edge cannot flip it */ \
    "const vec3 ENH_LUMINANCE = vec3(0.2126, 0.7152, 0.0722);\n" /* Rec. 709 weights, for linear light */ \
    "float enh_wrap(float ndl) {\n" \
    "  float t = clamp(ndl + ENH_WRAP, 0.0, 2.0 * ENH_WRAP);\n" \
    "  return t * t / (4.0 * ENH_WRAP) + max(ndl - ENH_WRAP, 0.0);\n" \
    "}\n" \
    "vec3 enh_lighting(vec3 n, vec3 worldPos, float shadow) {\n" \
    "  float up = n.z * 0.5 + 0.5;\n" \
    "  vec3 sum = vec3(0.0);\n" \
    "  for (int i = 0; i < " R_GLSL_INT(max_lights) "; ++i) {\n" \
    "    if (i >= u_lightCount) break;\n" \
    "    mat4 light = u_lights[i];\n" \
    "    int type = int(light[0].w + 0.5);\n" \
    "    vec3 direct = max(light[2].rgb * light[2].a, 0.0);\n" \
    "    vec3 ambient = max(light[3].rgb * light[3].a, 0.0);\n" \
    "    vec3 fill = ambient * mix(ENH_GROUND, 1.0, up);\n" \
    "    float lobe = 0.0;\n" \
    "    float atten = 1.0;\n" \
    "    if (type == ENH_LIGHT_DIRECT) {\n" \
    "      vec3 toLight = normalize(-light[1].xyz);\n" \
    "      lobe = enh_wrap(dot(n, toLight));\n" \
    "      if (i == 0) {\n" \
    "        float level = max(toLight.z, ENH_SUN_MIN_Z);\n" \
    "        float sun = min(dot(direct, ENH_LUMA), 1.0);\n" \
    "        float share = dot(ambient, ENH_LUMA) / max(dot(ambient + direct * level, ENH_LUMA), ENH_TINY);\n" \
    "        float deep = mix(1.0, clamp(ENH_FILL_SHARE / max(share, ENH_TINY), ENH_FILL_MIN, 1.0), sun);\n" \
    "        vec3 sky = ambient * deep * mix(vec3(1.0), ENH_SKY_TINT, sun);\n" \
    "        fill = mix(ambient * (deep * ENH_GROUND), sky, up);\n" \
    "        direct = max(direct + (ambient - sky) / level, 0.0);\n" \
    "        lobe = level * pow(lobe / level, ENH_KEY_CONTRAST) * shadow;\n" \
    /* Return daylight to the unlit side. Multiplying by sun again limits the lift under moonlight. */ \
    "        vec3 bounce = mix(ENH_BOUNCE, ENH_SKY_TINT, up);\n" \
    "        fill += bounce * direct * (ENH_INDIRECT * sun * max(level - lobe, 0.0));\n" \
    "      }\n" \
    "    } else if (type == ENH_LIGHT_OMNI) {\n" \
    "      vec3 delta = light[0].xyz - worldPos;\n" \
    "      float dist = length(delta);\n" \
    /* The falloff carries the intensity, so the colour goes in unscaled. */ \
    "      atten = " BZ_OMNI_ATTEN_GLSL("dist * dist") ";\n" \
    "      direct = max(light[2].rgb, 0.0);\n" \
    "      lobe = enh_wrap(dot(n, delta) / max(dist, ENH_TINY));\n" \
    "    } else {\n" \
    "      fill += direct * mix(ENH_GROUND, 1.0, up);\n" \
    "    }\n" \
    "    sum += (fill + direct * lobe) * atten;\n" \
    "  }\n" \
    "  vec3 lit = enh_knee(sum, ENH_KNEE_START, ENH_KNEE_RANGE);\n" \
    "  return lit * lit;\n" \
    "}\n" \
    "vec3 enh_tone(vec3 c) {\n" \
    "  float luminance = dot(c, ENH_LUMINANCE);\n" \
    "  c = mix(c, vec3(luminance), ENH_DESATURATE * smoothstep(0.0, ENH_DESATURATE_FULL, luminance));\n" \
    "  float peak = max(c.r, max(c.g, c.b));\n" \
    "  if (peak > ENH_SHOULDER_START) {\n" \
    "    float mapped = enh_knee(vec3(peak), ENH_SHOULDER_START, 1.0 - ENH_SHOULDER_START).x;\n" \
    "    if (u_hdrScene != 0) mapped = mix(mapped, peak, smoothstep(0.8, 1.15, peak));\n" \
    "    c *= mapped / peak;\n" \
    "  }\n" \
    "  return sqrt(c);\n" \
    "}\n" \
    "float enh_height(vec4 texel) {\n" \
    "  return dot(texel.rgb, ENH_LUMA) * texel.a;\n" \
    "}\n" \
    "vec3 enh_relief(vec3 n, vec3 worldPos, float height, float amount) {\n" \
    "  vec3 dpx = dFdx(worldPos);\n" \
    "  vec3 dpy = dFdy(worldPos);\n" \
    "  vec3 r1 = cross(dpy, n);\n" \
    "  vec3 r2 = cross(n, dpx);\n" \
    "  float det = dot(dpx, r1);\n" \
    "  float area = abs(det);\n" \
    "  vec3 grad = (dFdx(height) * r1 + dFdy(height) * r2) * (sign(det) * ENH_RELIEF_HEIGHT * amount);\n" \
    "  if (area < ENH_TINY) return n;\n" \
    "  return normalize(area * n - grad * min(1.0, ENH_RELIEF_SLOPE * area / max(length(grad), ENH_TINY)));\n" \
    "}\n" \
    "vec3 enh_material(vec3 albedo, vec3 n, vec3 viewDir, vec3 toSun, vec3 sunColor, vec3 irradiance,\n" \
    "                  float shadow) {\n" \
    "  float pale = smoothstep(ENH_SHEEN_LOW, ENH_SHEEN_HIGH, min(albedo.r, min(albedo.g, albedo.b)));\n" \
    "  float rim = ENH_RIM * pow(1.0 - abs(dot(n, viewDir)), ENH_RIM_POWER) * (n.z * 0.5 + 0.5);\n" \
    "  float ndh = max(dot(n, normalize(toSun - viewDir + vec3(0.0, 0.0, ENH_TINY))), 0.0);\n" \
    "  float facing = clamp(dot(n, toSun) / ENH_WRAP, 0.0, 1.0);\n" \
    "  float sheen = ENH_SHEEN * pow(ndh, ENH_SHEEN_POWER) * pale * shadow * facing;\n" \
    "  vec3 sun = max(sunColor, 0.0);\n" \
    "  return enh_tone(albedo * albedo * irradiance * (1.0 + rim) * ENH_EXPOSURE + sun * sun * sheen);\n" \
    "}\n" \
    /* The sun the material terms use: light 0 when directional, so a unit follows its own environment light. */ \
    "void enh_key(out vec3 toSun, out vec3 sunColor) {\n" \
    "  bool sun = u_lightCount > 0 && int(u_lights[0][0].w + 0.5) == ENH_LIGHT_DIRECT;\n" \
    "  toSun = sun ? normalize(-u_lights[0][1].xyz) : vec3(0.0);\n" \
    "  sunColor = sun ? u_lights[0][2].rgb * u_lights[0][2].a : vec3(0.0);\n" \
    "}\n"

#define BZ_ENHANCED_LIGHT_GLSL BZ_ENHANCED_LIGHT_GLSL_MAX(BZ_MODEL_LIGHT_MAX)

/* Enhanced water, stylised to read at the RTS camera, after BZ_ENHANCED_LIGHT_GLSL. enh_water returns the display
 * colour and the blend alpha over the bed. albedo is texel * v_color * u_baseColor, texel the frame's own sample, mean
 * the luma of the same frame read at ENH_WATER_MEAN_BIAS (its smallest mip: the frame's mean), depth v_color.a (the
 * Water.slk depth tint's alpha, 0 at the dry rim), n the geometric normal, ripple enh_relief's with ENH_WATER_RELIEF,
 * irradiance enh_lighting(ripple, ...).
 * - Shallows are lighter, lift green toward the tint's brightest channel (blue turns turquoise, red lava orange) and
 *   clearer; deep water is darker, more saturated and more opaque.
 * - Every facet mirrors a sky made from light 0 (the cool ambient's hue and half the sun's colour, as bright as the
 *   light: 0.9 by day, about 0.2 under the moon), linearly more as the ripple tilts away from the eye: 0.27 on flat
 *   water at the game camera. The fog colour is not used, so black-fog maps reflect too and night does not light up.
 * - The frame's painted highlights (30 to 55 % above its mean luma, the brightest 1 to 5 % of a Lordaeron frame)
 *   sparkle in the sun wherever it stands, moving with the animated frames; a foam band follows the rim.
 * Thresholds are tuned on Lordaeron's frames; a frame without mips has mean == texel, so sparkle and foam flecks
 * vanish while reflection and depth shading stay. */
#define BZ_ENHANCED_WATER_GLSL \
    "const float ENH_WATER_RELIEF = 2.0;\n" /* enh_relief amount for water: ripples twice the painted relief */ \
    "const float ENH_WATER_MEAN_BIAS = 8.0;\n" /* mip bias of the second tap: the smallest mip, the frame's mean */ \
    "const float ENH_WATER_DEEP = 0.9;\n" /* depth alpha from which water counts as deep (shallow ends 0.86) */ \
    "const float ENH_WATER_EDGE = 0.04;\n" /* depth alpha over which reflection, sparkle, cover fade in at the rim */ \
    "const float ENH_WATER_SHALLOW_GREEN = 0.35;\n" /* share the shallows lift green toward the brightest channel */ \
    "const float ENH_WATER_SHALLOW_GAIN = 1.15;\n" /* display gain of the body colour at the rim: lighter */ \
    "const float ENH_WATER_DEEP_GAIN = 0.8;\n" /* display gain of the body colour in deep water: darker */ \
    "const float ENH_WATER_DEEP_SATURATION = 1.3;\n" /* saturation of the body colour in deep water */ \
    "const float ENH_WATER_SHALLOW_ALPHA = 0.7;\n" /* share of the authored alpha kept at the rim: clearer */ \
    "const float ENH_WATER_DEEP_OPACITY = 0.5;\n" /* share of the remaining transparency closed in the deepest */ \
    "const float ENH_WATER_SKY = 0.9;\n" /* brightest sky channel per unit of light luma (sun + ambient / 2) */ \
    "const float ENH_WATER_SKY_SUN = 0.5;\n" /* share of the sun's colour in the sky's hue: warm at dusk */ \
    "const float ENH_WATER_SKY_BODY = 0.75;\n" /* share of the water's own hue in the sky: red water stays red */ \
    "const float ENH_WATER_MIRROR = 0.1;\n" /* sky share of a facet seen straight on */ \
    "const float ENH_WATER_FRESNEL = 1.0;\n" /* sky share per unit of 1 - |N.V|, linear: 0.12 to 0.54 on ripples */ \
    "const float ENH_WATER_SHADOW_SKY = 0.4;\n" /* sky share kept in a cast shadow: ship shadows stay readable */ \
    "const float ENH_WATER_SKY_CREST = 0.5;\n" /* how much of a highlight's brightness the sky takes on */ \
    "const float ENH_WATER_MIRROR_COVER = 0.5;\n" /* share of the mirrored sky that also covers the bed when deep */ \
    "const float ENH_WATER_SPARKLE = 0.7;\n" /* linear light of a full sparkle under a white sun */ \
    "const float ENH_WATER_SPARKLE_LOW = 0.3;\n" /* luma above the mean (share of it) where sparkle starts */ \
    "const float ENH_WATER_SPARKLE_HIGH = 0.55;\n" /* where it is full: the brightest 1 % */ \
    "const float ENH_WATER_FOAM_PEAK = 0.06;\n" /* depth alpha where the shore foam is strongest */ \
    "const float ENH_WATER_FOAM_END = 0.3;\n" /* depth alpha where it has faded out */ \
    "const float ENH_WATER_FOAM_VEIL = 0.2;\n" /* foam cover of an average texel in the band */ \
    "const float ENH_WATER_FOAM = 1.2;\n" /* foam cover per unit a texel is above the mean: it moves with them */ \
    "const float ENH_WATER_FOAM_WHITE = 0.8;\n" /* linear albedo of foam, lit like any surface */ \
    "vec4 enh_water(vec4 albedo, vec4 texel, float mean, float depth, vec3 n, vec3 ripple, vec3 viewDir,\n" \
    "               vec3 toSun, vec3 sunColor, vec3 irradiance, float shadow) {\n" \
    "  float deep = smoothstep(0.0, ENH_WATER_DEEP, depth);\n" \
    "  float edge = smoothstep(0.0, ENH_WATER_EDGE, depth);\n" \
    "  float peak = max(albedo.r, max(albedo.g, albedo.b));\n" \
    "  float crest = dot(texel.rgb, ENH_LUMA) / max(mean, ENH_TINY) - 1.0;\n" \
    "  vec3 body = albedo.rgb;\n" \
    "  body.g = mix(body.g, peak, ENH_WATER_SHALLOW_GREEN * (1.0 - deep));\n" \
    "  body *= mix(ENH_WATER_SHALLOW_GAIN, ENH_WATER_DEEP_GAIN, deep);\n" \
    "  body = max(mix(vec3(dot(body, ENH_LUMA)), body, mix(1.0, ENH_WATER_DEEP_SATURATION, deep)), 0.0);\n" \
    "  vec3 c = body * body * irradiance * ENH_EXPOSURE;\n" \
    "  vec3 sun = max(sunColor, 0.0);\n" \
    "  vec3 ambient = max(u_lights[0][3].rgb * u_lights[0][3].a, 0.0);\n" \
    "  vec3 sky = ambient * ENH_SKY_TINT + sun * ENH_WATER_SKY_SUN;\n" \
    "  sky *= min(ENH_WATER_SKY * dot(sun + 0.5 * ambient, ENH_LUMA), 1.0) / max(max(sky.r, max(sky.g, sky.b)),\n" \
    "    ENH_TINY);\n" \
    "  sky *= mix(vec3(1.0), albedo.rgb / max(peak, ENH_TINY), ENH_WATER_SKY_BODY)\n" \
    "    * (1.0 + ENH_WATER_SKY_CREST * crest);\n" \
    "  float mirror = min(ENH_WATER_MIRROR + ENH_WATER_FRESNEL * (1.0 - abs(dot(ripple, viewDir))), 1.0) * edge\n" \
    "    * mix(ENH_WATER_SHADOW_SKY, 1.0, shadow);\n" \
    "  c = mix(c, sky * sky, mirror);\n" \
    "  float facing = clamp(dot(n, toSun) / ENH_WRAP, 0.0, 1.0);\n" \
    "  float sparkle = smoothstep(ENH_WATER_SPARKLE_LOW, ENH_WATER_SPARKLE_HIGH, crest) * shadow * edge * facing;\n" \
    "  c += sun * sun * (ENH_WATER_SPARKLE * sparkle);\n" \
    "  float band = smoothstep(0.0, ENH_WATER_FOAM_PEAK, depth)\n" \
    "    * (1.0 - smoothstep(ENH_WATER_FOAM_PEAK, ENH_WATER_FOAM_END, depth));\n" \
    "  float foam = band * clamp(ENH_WATER_FOAM_VEIL + ENH_WATER_FOAM * crest, 0.0, 1.0);\n" \
    "  c = mix(c, irradiance * ENH_WATER_FOAM_WHITE, foam);\n" \
    "  float cover = albedo.a * mix(ENH_WATER_SHALLOW_ALPHA, 1.0, deep);\n" \
    "  cover += (1.0 - cover) * ENH_WATER_DEEP_OPACITY * deep * deep;\n" \
    "  cover += (1.0 - cover) * clamp(mirror * ENH_WATER_MIRROR_COVER * deep * deep + sparkle + foam, 0.0, 1.0);\n" \
    "  return vec4(enh_tone(c), cover);\n" \
    "}\n"

/* Enhanced light for alpha-blended particles (smoke, dust, blood): a quad has no normal, so the sun share depends on
 * where the sun is relative to the view, and a puff's opaque core gets less of it than its thin edge. Never above
 * the texture's own colour, so effects stay recognisable; additive and modulated ones stay emissive. After
 * BZ_ENHANCED_FOG_GLSL, which declares LIGHTING_ENHANCED. */
#define BZ_ENHANCED_PARTICLE_GLSL \
    BZ_ENHANCED_KNEE_GLSL \
    "const float ENH_PARTICLE_SUN = 0.7;\n" /* share of the sun a puff scatters to the eye from any side */ \
    "const float ENH_PARTICLE_FORWARD = 0.3;\n" /* extra share with the sun behind the puff (cos^2 lobe) */ \
    "const float ENH_PARTICLE_CORE = 0.35;\n" /* sunlight lost in a puff's opaque middle */ \
    "const float ENH_PARTICLE_KNEE = 0.8;\n" /* display light where a particle's light rolls off toward 1 */ \
    "vec3 enh_particle_light(vec3 albedo, vec3 viewDir, vec3 toSun, vec3 sunColor, vec3 ambient, float density,\n" \
    "                        float shadow) {\n" \
    "  float toward = max(dot(viewDir, toSun), 0.0);\n" \
    "  float share = (ENH_PARTICLE_SUN + ENH_PARTICLE_FORWARD * toward * toward)\n" \
    "    * (1.0 - ENH_PARTICLE_CORE * density) * shadow;\n" \
    "  return albedo * enh_knee(max(ambient, 0.0) + max(sunColor, 0.0) * share, ENH_PARTICLE_KNEE,\n" \
    "    1.0 - ENH_PARTICLE_KNEE);\n" \
    "}\n"

#endif
