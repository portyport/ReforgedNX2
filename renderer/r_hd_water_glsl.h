#ifndef r_hd_water_glsl_h
#define r_hd_water_glsl_h

/* The GLSL of the Reforged and Definitive graphics' water (docs/nx/hd-graphics.md#water), for the ground's program.
 * The surface is drawn over a copy of the picture behind it: how far the look goes through water says how much of the
 * bed is left, the waves bend it, and what the water mirrors comes on top. */
#define BZ_HD_WATER_VERTEX_GLSL \
    /* The waves' picture, laid over the water once for so many tiles, drifting. */ \
    "vec2 water_slope(vec2 at) { return textureLod(u_normalMap, at, 0.0).rg * 2.0 - 1.0; }\n" \
    "float water_rise(vec2 world) {\n" \
    "  vec2 tile = world / 128.0;\n" \
    "  float drift = fract(u_waterLook.y * 0.0035);\n" \
    "  return -(water_slope(tile * 0.014 + drift).y + water_slope((tile + vec2(-0.5, 0.5)) * 0.014 - drift).y);\n" \
    "}\n"

#define BZ_HD_WATER_GLSL \
    "const float HD_WATER_SKY = 1.0, HD_WATER_AROUND = 3.0;\n" /* hdWater_t */ \
    "const float WATER_DEEP = 128.0;\n" /* units of water the look reaches through: a cliff's height, by the retail picture */ \
    "const float WATER_ROUGH = 0.1306;\n" /* 0.1675 after hd_shade's own range */ \
    "vec3 water_wave(vec2 at) {\n" \
    "  vec2 xy = texture(u_normalMap, at).rg * 2.0 - 1.0;\n" \
    "  return normalize(vec3(xy.x, -xy.y, sqrt(max(1.0 - dot(xy, xy), 0.0))));\n" \
    "}\n" \
    "vec3 water_normal(vec3 up, vec2 world, float strength) {\n" \
    "  vec2 tile = world / 128.0, back = tile + vec2(-0.5, 0.5), drift = fract(u_waterLook.yy * vec2(0.0035, 0.03));\n" \
    "  vec3 n = 0.5 * (water_wave(tile * 0.014 + drift.x) + water_wave(back * 0.014 - drift.x));\n" \
    "  n.xy += 0.5 * (water_wave(tile * 0.12 + drift.y).xy + water_wave(back * 0.12 - drift.y).xy);\n" \
    "  n = mix(vec3(0.0, 0.0, 1.0), normalize(n), strength);\n" \
    "  vec3 along = normalize(vec3(0.0, 1.0, 0.0) - up * up.y);\n" \
    "  return normalize(n.x * along + n.y * cross(up, along) + n.z * up);\n" \
    "}\n" \
    /* The copy at a place of the view: the colour there, and how far away what it shows is, from its height. A point
     * on the same line from the eye gives the scale. */ \
    "vec4 water_behind(vec2 at, vec3 on_line, float away) {\n" \
    "  vec4 there = textureLod(u_sceneMap, u_waterArea.xy + clamp(at, 0.0, 1.0) * u_waterArea.zw, 0.0);\n" \
    "  float fall = u_eye.z - on_line.z;\n" \
    "  return vec4(there.rgb, abs(fall) < 1.0 ? away : away * (u_eye.z - there.a) / fall);\n" \
    "}\n" \
    /* Follows the mirrored ray over the picture drawn so far until it goes behind something there. The colour, and how
     * sure it is: none where the ray leaves the picture, which knows nothing beyond its edge. */ \
    "vec4 water_around(vec3 from, vec3 way) {\n" \
    "  float reach = 10.0;\n" \
    /* Whole pixels: between something tall and the ground behind it, a mean of the two heights is a hit in the air. */ \
    "  vec2 whole = vec2(textureSize(u_sceneMap, 0)) * u_waterArea.zw;\n" \
    "  for (int i = 0; i < 18; ++i) {\n" \
    "    vec3 place = from + way * reach;\n" \
    "    vec4 clip = u_viewProjection * vec4(place, 1.0);\n" \
    "    vec2 at = clip.xy / clip.w * 0.5 + 0.5;\n" \
    "    if (at.x < 0.0 || at.y < 0.0 || at.x > 1.0 || at.y > 1.0) break;\n" \
    "    vec4 there = water_behind((floor(at * whole) + 0.5) / whole, place, clip.w);\n" \
    "    float behind = clip.w - there.a;\n" \
    "    if (behind > 4.0 && behind < 40.0 + reach * 0.35) {\n" \
    "      vec2 rim = min(at, 1.0 - at) * 10.0;\n" \
    "      return vec4(hd_linear(there.rgb), clamp(min(rim.x, rim.y), 0.0, 1.0));\n" \
    "    }\n" \
    "    reach *= 1.27;\n" \
    "  }\n" \
    "  return vec4(0.0);\n" \
    "}\n" \
    "vec3 water_mirrored(vec3 way) {\n" \
    "  vec3 turn = max(abs(dFdx(way)), abs(dFdy(way)));\n" \
    "  float level = u_environmentLevels - 1.0 + log2(max(max(turn.x, max(turn.y, turn.z)), 0.0001));\n" \
    "  return hd_mirrored(way, max(level, 0.0));\n" \
    "}\n" \
    "vec4 water_fogged(vec4 col) {\n" BZ_SCENE_FOG_GLSL "  return col;\n}\n" \
    "vec4 water_frag() {\n" \
    "  hd_upright = true;\n" \
    "  vec4 shape = u_waterShape, waves = u_waterWaves;\n" /* least, most, mirror, glow; edge, relief, surroundings, lift */ \
    "  bool own = u_waterTint.a > 0.5;\n" \
    "  vec3 view = normalize(u_eye - v_worldPos);\n" \
    "  float clear = v_color.a + 0.5 * (v_color.a * v_color.a - v_color.a);\n" \
    "  vec3 n = water_normal(normalize(v_normal), v_worldPos.xy, clamp(min(clear * clear + 0.4, 1.0) * waves.y, 0.0, 1.0));\n" \
    "  vec3 color = own ? hd_linear(u_waterTint.rgb) : hd_linear(textureLod(u_texture, vec2(0.5), 16.0).rgb);\n" \
    "  vec3 most = own ? vec3(1.0) : hd_linear(v_color.rgb), base = own ? color : hd_linear(u_baseColor.rgb);\n" \
    "  float visible = u_shadowMode == SHADOW_RECEIVE ? shadow_visibility(u_shadowmap, v_shadow) : 1.0;\n" \
    "  if (u_shadowMode == SHADOW_BAKED) visible *= 1.0 - u_shadeColor.a * ground_shade();\n" \
    "  vec3 lit = min(most, hd_shade(color, vec3(1.0, WATER_ROUGH, 0.0), n, view, v_worldPos, visible, true, HD_MODEL_SHARE));\n" \
    /* What fog of war and distance leave of the water's own light; the bed's picture has had both. */ \
    "  vec3 seen = vec3(1.0), haze = water_fogged(vec4(0.0)).rgb;\n" \
    "#ifdef USE_FOGOFWAR\n" \
    "  seen = apply_fow_terrain(seen, texture(u_fogOfWar, v_texcoord2).r, fow_boundary());\n" \
    "#endif\n" \
    "  float open = clamp(water_fogged(vec4(1.0)).r - haze.r, 0.0, 1.0);\n" \
    "  seen = hd_linear(seen);\n" \
    "  bool copied = u_waterLook.x >= HD_WATER_SKY;\n" \
    "  float away = 1.0 / gl_FragCoord.w, deep = v_color.a * (72.0 + 56.0 * v_color.a);\n" /* without a copy: the corner's own depth; at 72 units, the end of its range, it may be any deeper */ \
    "  vec3 bed = vec3(0.0);\n" \
    "  float through = deep;\n" \
    "  if (copied) {\n" \
    "    vec4 clip = u_viewProjection * vec4(v_worldPos, 1.0);\n" \
    "    vec2 at = clip.xy / clip.w * 0.5 + 0.5;\n" \
    "    vec4 straight = water_behind(at, v_worldPos, clip.w);\n" \
    "    deep = straight.a - clip.w;\n" \
    "    vec3 bent = refract(-view, n, 0.75188) + view;\n" \
    "    vec3 right = normalize(vec3(u_viewProjection[0][0], u_viewProjection[1][0], u_viewProjection[2][0]));\n" \
    "    vec3 up = normalize(vec3(u_viewProjection[0][1], u_viewProjection[1][1], u_viewProjection[2][1]));\n" \
    "    at += vec2(dot(bent, right) * 0.02, dot(bent, up) * 0.004) * clamp(deep / 45.0, 0.0, 1.0);\n" \
    "    vec4 moved = textureLod(u_sceneMap, u_waterArea.xy + clamp(at, 0.0, 1.0) * u_waterArea.zw, 0.0);\n" \
    "    float ratio = (u_eye.z - moved.a) / max(u_eye.z - v_worldPos.z, 1.0);\n" \
    "    bool nearer = ratio < 1.0;\n" /* something that stands out of the water: look straight down instead */ \
    "    bed = hd_linear(nearer ? straight.rgb : moved.rgb);\n" \
    "    through = (nearer ? deep : clip.w * (ratio - 1.0)) * 0.55;\n" \
    "  }\n" \
    "  float edge = clamp(clamp(deep / WATER_DEEP, 0.0, 1.0) / max(waves.x, 0.0001), 0.0, 1.0);\n" \
    "  edge *= edge * (3.0 - 2.0 * edge);\n" \
    "  float far = clamp(through / WATER_DEEP, 0.0, 1.0);\n" \
    "  bool limits = shape.x > 0.0 || shape.y < 1.0;\n" \
    "  float cover = limits ? min(edge, mix(shape.x, max(shape.x, shape.y), far)) : far + 0.25 * (far * far - far);\n" \
    /* `left` of the bed's picture, and what the water adds to it. */ \
    "  vec3 left = limits ? vec3(1.0) : mix(vec3(1.0), color * lit * seen, far);\n" \
    "  vec3 added = lit * min(color, base) * seen * cover;\n" \
    "  left *= 1.0 - cover;\n" \
    "  float mirror = edge * shape.z;\n" \
    "  vec3 way = reflect(-view, n), mirrored = water_mirrored(way) * waves.z;\n" \
    "  if (u_waterLook.x >= HD_WATER_AROUND) {\n" \
    "    vec4 around = water_around(v_worldPos, reflect(-view, normalize(mix(vec3(0.0, 0.0, 1.0), n, 0.45))));\n" \
    "    mirrored = mix(mirrored, around.rgb, around.a);\n" \
    "    mirror = max(mirror, around.a * 0.3 * edge);\n" /* seen from above it would hardly show */ \
    "  }\n" \
    "  added = mix(added, mirrored * seen, mirror) + color * shape.w * edge * seen;\n" \
    "  left *= 1.0 - mirror;\n" \
    "  added = hd_grade(added) * open + hd_linear(haze) * (1.0 - left);\n" \
    "  if (copied) return vec4(hd_display(bed * left + added), 1.0);\n" \
    "  float solid = 1.0 - dot(left, vec3(1.0 / 3.0));\n" \
    "  return vec4(hd_display(added / max(solid, 0.001)), solid);\n" \
    "}\n"

#endif
