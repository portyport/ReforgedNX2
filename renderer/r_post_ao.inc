/* Private to r_post.c. Ambient occlusion (r_ambient_occlusion): where walls, trees and units stand close together less
 * of the sky's light gets in. Worked out from the depth of the solid surfaces at half the render size, smoothed, and
 * multiplied on to the picture before water, blended layers and particles are drawn (R_RenderView). The estimate is a
 * sum over points around the pixel, each counting by how far it rises over the surface's own plane. Reach, strength and
 * the rest are those 3.0.1's PostProcessingConfig.txt gives its own, which is Intel's ASSAO (MIT): that one takes its
 * ShadowMultiplier 4.3 times. */
#define AO_RADIUS 40.0f // world units a surface is darkened from; a footman is about 90 tall, a tree 250
#define AO_FAR 8192.0f // world units; the range of the distance kept beside the occlusion for the smoothing

#define SHADER_TYPE postState_t
static shader_desc_t const sd_post_ao = R_POST_DESC("post_ao",
    "const float AO_RADIUS = 40.0;\n" /* AO_RADIUS */
    "const int AO_POINTS = 10;\n"
    "const float AO_STRENGTH = 1.2 * 4.3, AO_POWER = 5.0;\n"
    "const float AO_PLANE = 0.5;\n" /* sine; what rises gentler over the surface takes no light from it */
    "const float AO_FULL = 1300.0;\n" /* world units from the eye, the shadows' full strength; none at the eye */
    "vec3 ao_at(vec2 uv) {\n" /* relative to the eye */
    "  vec4 p = u_inverse * vec4((uv - u_area.xy) / u_area.zw * 2.0 - 1.0, texture(u_texture, uv).r * 2.0 - 1.0, 1.0);\n"
    "  return p.xyz / p.w;\n"
    "}\n"
    "vec4 frag() {\n"
    "  vec3 p = ao_at(v_texcoord);\n"
    "  float away = dot(u_forward.xyz, p);\n"
    "  vec2 packed_away = vec2(floor(away / 8192.0 * 255.0) / 255.0, fract(away / 8192.0 * 255.0));\n" /* AO_FAR */
    /* The surface's direction from the nearer neighbour on each axis, so an edge does not bend it. */
    "  vec2 side = u_texel * 3.0;\n" /* the depth's own steps tilt the ground from a closer one */
    "  vec3 l = ao_at(v_texcoord - vec2(side.x, 0.0)) - p, r = ao_at(v_texcoord + vec2(side.x, 0.0)) - p;\n"
    "  vec3 d = ao_at(v_texcoord - vec2(0.0, side.y)) - p, u = ao_at(v_texcoord + vec2(0.0, side.y)) - p;\n"
    "  vec3 dx = dot(l, l) < dot(r, r) ? -l : r, dy = dot(d, d) < dot(u, u) ? -d : u;\n"
    "  vec3 n = normalize(cross(dx, dy));\n"
    "  vec2 cell = mod(floor(v_texcoord * u_size), 4.0);\n"
    "  float turn = (cell.x * 4.0 + mod(cell.x * 2.0 + cell.y * 5.0, 16.0)) * 0.3927;\n"
    "  vec2 reach = vec2(u_size.y / u_size.x, 1.0) * min(u_forward.w / max(away, 1.0), 0.25);\n"
    "  float sum = 0.0;\n"
    "  for (int i = 0; i < AO_POINTS; ++i) {\n"
    "    float part = (float(i) + 0.5) / float(AO_POINTS), angle = float(i) * 2.4 + turn;\n"
    "    vec3 v = ao_at(v_texcoord + vec2(cos(angle), sin(angle)) * part * reach) - p;\n"
    "    float far2 = dot(v, v), near = max(1.0 - far2 / (AO_RADIUS * AO_RADIUS), 0.0);\n"
    "    sum += near * max(dot(v, n) * inversesqrt(far2 + 1.0) - AO_PLANE, 0.0);\n"
    "  }\n"
    "  return vec4(pow(1.0 - min(sum * AO_STRENGTH / float(AO_POINTS), 1.0) * min(away / AO_FULL, 1.0), AO_POWER), packed_away, 1.0);\n"
    "}\n");

/* The turn of the points repeats every 4 pixels; a 4x4 mean over the same surface takes it out again. */
static shader_desc_t const sd_post_ao_smooth = R_POST_DESC("post_ao_smooth",
    "float ao_away(vec4 t) { return (t.g + t.b / 255.0) * 8192.0; }\n" /* AO_FAR */
    "vec4 frag() {\n"
    "  vec4 mid = texture(u_texture, v_texcoord);\n"
    "  float away = ao_away(mid), sum = 0.0, total = 0.0;\n"
    "  for (int y = -2; y < 2; ++y) for (int x = -2; x < 2; ++x) {\n"
    "    vec4 t = texture(u_texture, v_texcoord + vec2(float(x), float(y)) * u_texel);\n"
    "    float weight = max(1.0 - abs(ao_away(t) - away) / 60.0, 0.001);\n" /* world units of the same surface */
    "    sum += t.r * weight; total += weight;\n"
    "  }\n"
    "  return vec4(vec3(sum / total), 1.0);\n"
    "}\n");
/* How far from the eye each pixel's solid surface is, packed as above: what soft particles fade against. */
static shader_desc_t const sd_post_distance = R_POST_DESC("post_distance",
    "vec4 frag() {\n"
    "  vec4 p = u_inverse * vec4((v_texcoord - u_area.xy) / u_area.zw * 2.0 - 1.0, texture(u_texture, v_texcoord).r * 2.0 - 1.0, 1.0);\n"
    "  float away = clamp(dot(u_forward.xyz, p.xyz / p.w), 0.0, 8191.0) / 8192.0 * 255.0;\n" /* SOFT_FAR */
    "  return vec4(floor(away) / 255.0, fract(away), 0.0, 1.0);\n"
    "}\n");
/* The solid picture and the height of what each pixel shows, for the water drawn over it. A height keeps its precision
 * in 16 bits where a distance would not. */
static shader_desc_t const sd_post_scene = R_POST_DESC("post_scene",
    "vec4 frag() {\n"
    "  vec4 p = u_inverse * vec4((v_texcoord - u_area.xy) / u_area.zw * 2.0 - 1.0, texture(u_sceneTex, v_texcoord).r * 2.0 - 1.0, 1.0);\n"
    "  return vec4(texture(u_texture, v_texcoord).rgb, clamp(p.z / p.w + u_forward.w, -30000.0, 30000.0));\n"
    "}\n");
#undef SHADER_TYPE

/* 3.0.1 locks its row, as those of the plants and the shadow quality, while the Classic graphics are chosen. */
bool R_AmbientOcclusionWanted(void) { return R_PostCvar("fs_graphics", "0") && R_PostCvar("r_ambient_occlusion", "0"); }

hdWater_t R_HdWater(void) {
    if (!R_PostCvar("fs_graphics", "0")) return HD_WATER_LIT;
    int const level = R_PostCvar("r_water_quality", "2");
    return level < 0 || level >= HD_WATER_COUNT ? HD_WATER_WAVES : (hdWater_t)level;
}

/* The uniforms that take a pixel and its depth back to a place seen from the eye. There the numbers stay small: a map's
 * far corner costs a float the bits this needs. `rise`: how much of the picture's height a unit covers at distance 1.
 * False: no perspective. */
static bool R_PostView(postState_t *state, float *rise) {
    viewDef_t const *const view = &tr.viewDef;
    mat4_t from_eye, clip;
    Matrix4_identity(&from_eye);
    from_eye.v[12] = tr.scene.eye.x, from_eye.v[13] = tr.scene.eye.y, from_eye.v[14] = tr.scene.eye.z;
    Matrix4_multiply(&view->viewProjectionMatrix, &from_eye, &clip);
    vec3_t const up = { clip.v[1], clip.v[5], clip.v[9] }, forward = { clip.v[3], clip.v[7], clip.v[11] };
    if (Vector3_lengthsq(&forward) < 1e-6f) return false;
    Matrix4_inverse(&clip, &state->inverse);
    state->area = (vec4_t){ view->viewport.x, view->viewport.y, view->viewport.w, view->viewport.h };
    state->forward = (vec4_t){ forward.x, forward.y, forward.z, 0 };
    *rise = 0.5f * Vector3_len(&up) * view->viewport.h;
    return true;
}

/* From the offscreen view's own textures into the one bound where the ground's program looks for it. */
bool R_CopySceneFrom(GLuint color, GLuint depth, size2_t size) {
    size2_t half = size;
    if (R_HdWater() == HD_WATER_SKY) half = (size2_t){ MAX(size.width / 2, 1), MAX(size.height / 2, 1) };
    float rise;
    if (!R_PostLoad() || !R_PostView(&post.scene_copy.state, &rise) || !R_PostTarget(&post.scene, half, true)) return false;
    post.scene_copy.state.forward.w = tr.scene.eye.z;
    R_Call(glDisable, GL_SCISSOR_TEST);
    R_Call(glViewport, 0, 0, half.width, half.height);
    R_Call(glBindFramebuffer, GL_FRAMEBUFFER, post.scene.fbo);
    post.scene_copy.state.sceneTex = 1;
    R_ActiveTexture(GL_TEXTURE1);
    R_BindGLTexture(GL_TEXTURE_2D, depth);
    R_PostDraw(&post.scene_copy, color, size);
    R_BindGLTexture(GL_TEXTURE_2D, 0);
    R_ActiveTexture(GL_TEXTURE1);
    R_BindGLTexture(GL_TEXTURE_2D, 0);
    R_ActiveTexture(GL_TEXTURE0 + HD_UNIT_SCENE);
    R_BindGLTexture(GL_TEXTURE_2D, post.scene.tex);
    R_ActiveTexture(GL_TEXTURE0);
    R_BindDefaultFramebuffer();
    R_SetupScissor(&tr.viewDef.scissor);
    R_SetupViewport(&tr.viewDef.viewport);
    return true;
}

/* The distances of the view so far, in a texture of the view's size; 0 when there are none. The caller sets its state again. */
GLuint R_CopyDistanceFrom(GLuint depth, size2_t size) {
    float rise;
    if (!R_PostLoad() || !R_PostView(&post.distance_copy.state, &rise) || !R_PostTarget(&post.distance, size, false)) return 0;
    R_Call(glDisable, GL_SCISSOR_TEST);
    R_Call(glViewport, 0, 0, size.width, size.height);
    R_Call(glBindFramebuffer, GL_FRAMEBUFFER, post.distance.fbo);
    R_PostDraw(&post.distance_copy, depth, size);
    R_BindGLTexture(GL_TEXTURE_2D, 0);
    R_BindDefaultFramebuffer();
    R_SetupScissor(&tr.viewDef.scissor);
    R_SetupViewport(&tr.viewDef.viewport);
    return post.distance.tex;
}

/* `depth`: the texture behind the framebuffer in use, `size` pixels, whose picture is darkened. The caller sets its
 * viewport and scissor again. */
void R_DrawAmbientOcclusion(GLuint depth, size2_t size) {
    size2_t const half = { MAX(size.width / 2, 1), MAX(size.height / 2, 1) };
    float rise;
    if (!R_PostLoad() || !R_PostView(&post.occlude.state, &rise)) return;
    if (!R_PostTarget(&post.ao[0], half, false) || !R_PostTarget(&post.ao[1], half, false)) return;
    post.occlude.state.forward.w = AO_RADIUS * rise;
    R_Call(glDisable, GL_SCISSOR_TEST);
    R_Call(glViewport, 0, 0, half.width, half.height);
    R_Call(glBindFramebuffer, GL_FRAMEBUFFER, post.ao[0].fbo);
    R_PostDraw(&post.occlude, depth, half);
    R_Call(glBindFramebuffer, GL_FRAMEBUFFER, post.ao[1].fbo);
    R_PostDraw(&post.smooth, post.ao[0].tex, half);
    R_BindDefaultFramebuffer();
    R_Call(glViewport, 0, 0, size.width, size.height);
    R_SetupScissor(&tr.viewDef.scissor);
    R_PostState(&post.copy, post.ao[1].tex, half);
    R_Call(glEnable, GL_BLEND);
    bool const alone = R_PostCvar("r_ambient_occlusion", "0") == 2; /* to look at */
    R_Call(glBlendFunc, alone ? GL_ONE : GL_ZERO, alone ? GL_ZERO : GL_SRC_COLOR);
    R_PostQuad(&post.copy);
    R_BindGLTexture(GL_TEXTURE_2D, 0);
}
