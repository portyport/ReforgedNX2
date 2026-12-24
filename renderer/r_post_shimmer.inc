/* Private to r_post.c. Effects that bend the picture behind them: hot air, the rings of a shock wave (r_distortion).
 * Their quads draw into a picture of shifts at half the render size, and the part of the view they cover is drawn once
 * more with those shifts. A view without one costs nothing. Both formulas are those of 3.0.1's shaders. How the quads
 * lie over one another is not in them: alpha is taken to count once, since the weakest of the six strengths that the
 * artists made to choose from (Doodads\\Cinematic\\Distortion) would move nothing by a pixel otherwise. */
#define SHIMMER_QUADS 512u // in one view; Definitive's Thunder Clap has 3
#define SHIMMER_REACH 0.0175f // of the picture's size, the most that a shift of 1 moves a colour by

static struct {
    shimmerQuad_t quads[SHIMMER_QUADS];
    vertex_t vertices[SHIMMER_QUADS * 6];
    uint32_t count;
} shimmer;

#define SHADER_TYPE postState_t
static shader_desc_t const sd_post_shimmer = {
    .Name = "post_shimmer",
    .Uniforms = { R_POST_UNIFORMS },
    .Attributes = {
        ATTRIB(position, attrib_position, UT_FLOAT_VEC3),
        ATTRIB(texcoord, attrib_texcoord, UT_FLOAT_VEC2),
        ATTRIB(normal,   attrib_normal,   UT_FLOAT_VEC3), /* strength across and along with alpha, 1 / shimmerQuad_t.soft */
        ATTRIB(color,    attrib_color,    UT_COLOR),
    },
    .Shared = { SHARED(texcoord, UT_FLOAT_VEC2), SHARED(normal, UT_FLOAT_VEC3), SHARED(color, UT_COLOR) },
    .VertexBody =
        "vec4 vert() {\n"
        "  v_texcoord = a_texcoord;\n"
        "  v_normal = a_normal;\n"
        "  v_color = a_color;\n"
        "  return u_view * vec4(a_position, 1.0);\n"
        "}\n",
    .FragmentBody =
        "vec4 frag() {\n"
        "  vec2 away = texture(u_sceneTex, gl_FragCoord.xy * u_texel).rg;\n"
        "  float here = 1.0 / gl_FragCoord.w, room = (away.r + away.g / 255.0) * 8192.0 - here;\n" /* SOFT_FAR */
        "  if (room < 0.0) discard;\n"
        "  float fade = v_normal.z > 0.0 ? min(room * v_normal.z, 1.0) : 1.0;\n"
        "  vec2 shift = (texture(u_texture, v_texcoord).rg * 2.0 - 1.00392) * v_normal.xy * sqrt(1000.0 / here);\n"
        "  return vec4(clamp(shift * fade, -1.0, 1.0), 0.0, v_color.a * fade);\n" /* the game's holds no more either */
        "}\n",
};

/* The game's pictures start at the top, so a shift along goes the other way here. */
static shader_desc_t const sd_post_bend = R_POST_DESC("post_bend",
    "vec4 bent(vec2 d) { return texture(u_texture, clamp(v_texcoord + d, u_area.xy, u_area.xy + u_area.zw)); }\n"
    "vec4 frag() {\n"
    "  vec2 d = texture(u_sceneTex, v_texcoord).rg * vec2(1.0, -1.0);\n"
    "  if (dot(d, d) < 1e-6) return texture(u_texture, v_texcoord);\n"
    "  vec4 b = bent(d * 0.0125), c = bent(d * 0.015);\n"
    "  return vec4(0.5 * (bent(d * 0.01).r + b.r), 0.5 * (b.g + c.g), bent(d * 0.0175).b, 0.5 * (b.a + c.a));\n"
    "}\n");
#undef SHADER_TYPE

void R_AddShimmer(shimmerQuad_t const *quad) {
    if (shimmer.count < SHIMMER_QUADS) shimmer.quads[shimmer.count++] = *quad;
}

/* The pixels {left, bottom, right, top} that the view's quads reach, with those they fetch from; false: none. */
static bool R_LayOutShimmer(size2_t size, int all[4]) {
    static uint8_t const corner[6][2] = { {0,0}, {1,0}, {1,1}, {1,1}, {0,1}, {0,0} };
    float const *m = tr.viewDef.viewProjectionMatrix.v;
    float low[2] = { 1, 1 }, high[2] = { -1, -1 }, most = 0;
    FOR_LOOP(i, shimmer.count) {
        shimmerQuad_t const *quad = shimmer.quads + i;
        float near = INFINITY, strength[2] = { quad->strength[0] * quad->alpha, quad->strength[1] * quad->alpha };
        FOR_LOOP(k, 6) {
            float const x = corner[k][0], y = corner[k][1];
            vec3_t at = Vector3_mad(&quad->at, x - 0.5f, quad->sides);
            at = Vector3_mad(&at, y - 0.5f, quad->sides + 1);
            shimmer.vertices[i * 6 + k] = (vertex_t){
                .position = at, .texcoord = { quad->uv[x > 0 ? 2 : 0], quad->uv[y > 0 ? 3 : 1] },
                .normal = { strength[0], strength[1], quad->soft > 0 ? 1 / quad->soft : 0 },
                .color = { 255, 255, 255, (uint8_t)(MAX(0, MIN(quad->alpha, 1)) * 255 + 0.5f) },
            };
            float const w = m[3] * at.x + m[7] * at.y + m[11] * at.z + m[15];
            near = MIN(near, w);
            FOR_LOOP(axis, 2) {
                float const place = w > 1 ? (m[axis] * at.x + m[4 + axis] * at.y + m[8 + axis] * at.z + m[12 + axis]) / w : 0;
                low[axis] = MIN(low[axis], w > 1 ? place : -1), high[axis] = MAX(high[axis], w > 1 ? place : 1);
            }
        }
        most = MAX(most, MAX(fabsf(strength[0]), fabsf(strength[1])) * sqrtf(1000 / MAX(near, 1)));
    }
    float const reach = 2 * SHIMMER_REACH * MIN(most, 1);
    rect_t const *view = &tr.viewDef.viewport;
    float const from[2] = { view->x, view->y }, span[2] = { view->w, view->h }, pixels[2] = { size.width, size.height };
    FOR_LOOP(axis, 2) {
        if (low[axis] >= high[axis]) return false;
        float const a = MAX(low[axis] - reach, -1) * 0.5f + 0.5f, b = MIN(high[axis] + reach, 1) * 0.5f + 0.5f;
        all[axis] = MAX(0, (int)floorf((from[axis] + a * span[axis]) * pixels[axis]) - 2);
        all[axis + 2] = MIN((int)pixels[axis], (int)ceilf((from[axis] + b * span[axis]) * pixels[axis]) + 2);
        if (all[axis] >= all[axis + 2]) return false;
    }
    return true;
}

static void R_DrawShifts(GLuint distances, size2_t size) {
    postState_t *const state = &post.shimmer.state;
    R_Call(glDisable, GL_SCISSOR_TEST);
    R_Call(glBindFramebuffer, GL_FRAMEBUFFER, post.shifts.fbo);
    R_Call(glViewport, tr.viewDef.viewport.x * size.width, tr.viewDef.viewport.y * size.height,
           tr.viewDef.viewport.w * size.width, tr.viewDef.viewport.h * size.height);
    R_Call(glClearColor, 0, 0, 0, 0);
    R_Call(glClear, GL_COLOR_BUFFER_BIT);
    R_Call(glClearColor, 0, 0, 0, 1);
    R_ActiveTexture(GL_TEXTURE1);
    R_BindGLTexture(GL_TEXTURE_2D, distances);
    R_PostState(&post.shimmer, shimmer.quads->texture->texid, size);
    state->view = tr.viewDef.viewProjectionMatrix, state->sceneTex = 1;
    R_Call(glEnable, GL_BLEND);
    R_Call(glBlendFunc, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    R_Call(glBindVertexArray, tr.buffer[RBUF_TEMP1]->vao);
    R_Call(glBindBuffer, GL_ARRAY_BUFFER, tr.buffer[RBUF_TEMP1]->vbo);
    R_Call(glBufferData, GL_ARRAY_BUFFER, shimmer.count * 6 * sizeof(vertex_t), shimmer.vertices, GL_DYNAMIC_DRAW);
    R_ApplyShader(&post.shimmer);
    for (uint32_t first = 0, end; first < shimmer.count; first = end) {
        GLuint const texture = shimmer.quads[first].texture->texid;
        for (end = first + 1; end < shimmer.count && shimmer.quads[end].texture->texid == texture;) end++;
        R_BindGLTexture(GL_TEXTURE_2D, texture);
        R_StatsDraw(GL_TRIANGLES, (end - first) * 6, 1);
        R_Call(glDrawArrays, GL_TRIANGLES, first * 6, (end - first) * 6);
    }
}

/* Bends the picture of the framebuffer in use, whose textures `in` has, and forgets the view's quads. True when it drew:
 * the caller sets its state again. NULL: a view that has no textures to read. */
bool R_DrawShimmer(shimmerView_t const *in) {
    int all[4];
    bool const drawn = in && shimmer.count && R_PostCvar("r_distortion", "1") && R_LayOutShimmer(in->size, all);
    size2_t const half = in ? (size2_t){ MAX(in->size.width / 2, 1), MAX(in->size.height / 2, 1) } : (size2_t){ 1, 1 };
    GLuint distances = 0;
    if (!drawn || !R_PostLoad() || !R_PostTarget(&post.shifts, half, true) || !R_PostTarget(&post.straight, in->size, tr.hdr) ||
        !(distances = in->distances ? in->distances : R_CopyDistanceFrom(in->depth, in->size))) {
        shimmer.count = 0;
        return false;
    }
    R_DrawShifts(distances, half);
    R_Call(glEnable, GL_SCISSOR_TEST);
    R_Call(glScissor, all[0], all[1], all[2] - all[0], all[3] - all[1]);
    R_Call(glViewport, 0, 0, in->size.width, in->size.height);
    R_Call(glBindFramebuffer, GL_FRAMEBUFFER, post.straight.fbo);
    R_PostDraw(&post.copy, in->color, in->size);
    R_BindDefaultFramebuffer();
    R_ActiveTexture(GL_TEXTURE1);
    R_BindGLTexture(GL_TEXTURE_2D, post.shifts.tex);
    rect_t const *view = &tr.viewDef.viewport;
    float const x = 0.5f / in->size.width, y = 0.5f / in->size.height; /* to the middle of the outermost pixels */
    post.bend.state.sceneTex = 1;
    post.bend.state.area = (vec4_t){ view->x + x, view->y + y, view->w - 2 * x, view->h - 2 * y };
    R_PostDraw(&post.bend, post.straight.tex, in->size);
    R_BindGLTexture(GL_TEXTURE_2D, 0);
    R_SetupScissor(&tr.viewDef.scissor);
    R_SetupViewport(&tr.viewDef.viewport);
    shimmer.count = 0;
    return true;
}
