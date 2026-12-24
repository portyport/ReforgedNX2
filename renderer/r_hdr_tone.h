#ifndef r_hdr_tone_h
#define r_hdr_tone_h

/* Preserve the game's display-referred blending. Only a value already present in the world before the UI can
 * exceed paper white. A menu has no world. Apply the player's gamma up to white, then decode extended sRGB. */
#define R_HDR_TONE_GLSL \
    "vec3 hdr_base(vec3 frame, vec3 world, float gamma) {\n" \
    "  vec3 c = clamp(frame, vec3(0.0), clamp(world, 1.0, 16.0));\n" \
    "  return pow(min(c, 1.0), vec3(1.0 / gamma)) + max(c - 1.0, 0.0);\n" \
    "}\n" \
    "vec3 hdr_nits(vec3 c, vec2 limits) {\n" \
    "  vec3 linear = mix(c / 12.92, pow((c + 0.055) / 1.055, vec3(2.4)), step(vec3(0.04045), c));\n" \
    /* A unit slope at white and a horizontal asymptote at the peak. Scale all channels together to keep hue. */ \
    "  float peak = max(linear.r, max(linear.g, linear.b));\n" \
    "  if (peak > 1.0) {\n" \
    "    float room = limits.y / limits.x - 1.0;\n" \
    "    linear *= (1.0 + room * (peak - 1.0) / (room + peak - 1.0)) / peak;\n" \
    "  }\n" \
    "  return linear * limits.x;\n" \
    "}\n" \
    /* D65 Rec.709 to Rec.2020, then the BT.2100 inverse PQ EOTF. The PQ scale is always 10,000 cd/m². */ \
    "vec3 hdr_pq(vec3 nits) {\n" \
    "  vec3 rgb = vec3(dot(nits, vec3(0.627404, 0.329283, 0.043313)),\n" \
    "                  dot(nits, vec3(0.069097, 0.919540, 0.011363)),\n" \
    "                  dot(nits, vec3(0.016391, 0.088013, 0.895596)));\n" \
    "  vec3 p = pow(rgb / 10000.0, vec3(2610.0 / 16384.0));\n" \
    "  vec3 v = (3424.0 / 4096.0 + (2413.0 / 128.0) * p) / (1.0 + (2392.0 / 128.0) * p);\n" \
    "  return pow(v, vec3(2523.0 / 32.0)) * sign(rgb);\n" \
    "}\n"

#endif
