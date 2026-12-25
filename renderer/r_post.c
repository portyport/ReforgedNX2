/*
 * r_post.c — post-processing of the 3D view, and display gamma over the whole frame.
 *
 * R_BeginScaledView (r_main.c) renders the world into an offscreen texture when the view is scaled or filtered, and
 * R_PostComposite brings it to the drawable through up to three full-screen passes: FXAA (r_fxaa) at the render size,
 * then the upscale to the drawable (r_upscale: bilinear, or AMD FidelityFX Super Resolution 1's EASU), then FSR 1's
 * RCAS sharpener (r_sharpen). The UI is drawn after and stays untouched. R_PostGamma raises the finished frame, UI
 * included, to r_gamma before the swap (docs/video-and-graphics-options.md#post-processing).
 *
 * The EASU and RCAS passes are GLSL ports of AMD's ffx_fsr1.h (FidelityFX Super Resolution 1.0.2):
 *
 *   Copyright (c) 2021 Advanced Micro Devices, Inc. All rights reserved.
 *   Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated
 *   documentation files (the "Software"), to deal in the Software without restriction, including without limitation
 *   the rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and
 *   to permit persons to whom the Software is furnished to do so, subject to the following conditions: The above
 *   copyright notice and this permission notice shall be included in all copies or substantial portions of the
 *   Software. THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT
 *   LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT
 *   SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION
 *   OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 *   DEALINGS IN THE SOFTWARE.
 *
 * The FXAA pass is Timothy Lottes' FXAA with its search along the edge and without its blur below a pixel, since
 * grass and other fine textures are nothing but small edges. 3.0.1 has Intel's CMAA, which leaves those alone as well.
 */
#include "r_local.h"
#include "r_shader.h"
#include "renderer/r_post.h"
#include "r_hdr_display.h"
#include "r_hdr_tone.h"

#define R_POST_GAMMA_MIN 0.5f // r_gamma; darkest the frame may be made, a gamma curve's useful lower end
#define R_POST_GAMMA_MAX 3.0f // r_gamma; brightest, past which every colour washes out to white
#define R_POST_SHARPEN_STOPS 2.0f // stops; RCAS sharpness at r_sharpen 1, halving per stop down to 0 stops at 100

/* Uniforms every post program shares; each uses the ones it needs. */
typedef struct postState_s {
    int texture;
    vec2_t texel;           /* 1 / the source texture's size in pixels */
    vec2_t size;            /* the source texture's size in pixels (EASU's pixel grid) */
    float sharpness;        /* RCAS: exp2(-stops), 1 the strongest */
    float gamma;
    int sceneTex, hasScene, preview, pattern, capture;
    vec2_t nits;
    mat4_t inverse;         /* r_post_ao.inc: the view's clip space back to the world as seen from the eye */
    mat4_t view;            /* r_post_shimmer.inc: the world to the view's clip space */
    vec4_t area, forward;   /* the viewport in the texture; the view direction, and the radius on screen at distance 1 */
} postState_t;

typedef struct postProg_s {
    shaderProg_t prog;
    postState_t state;
} postProg_t;

/* An offscreen colour target a pass renders into. */
typedef struct {
    GLuint fbo, tex;
    size2_t size;
    bool hdr;
} postTarget_t;

#define SHADER_TYPE postState_t
#define R_POST_VERTEX \
    "vec4 vert() {\n" \
    "  v_texcoord = a_texcoord;\n" \
    "  return vec4(a_position.xy, 0.0, 1.0);\n" \
    "}\n"
#define R_POST_UNIFORMS \
        UNIFORM(texture,   UT_SAMPLER_2D, PRECISION_LOW), \
        UNIFORM(texel,     UT_FLOAT_VEC2, PRECISION_HIGH), \
        UNIFORM(size,      UT_FLOAT_VEC2, PRECISION_HIGH), \
        UNIFORM(sharpness, UT_FLOAT,      PRECISION_HIGH), \
        UNIFORM(gamma,     UT_FLOAT,      PRECISION_HIGH), \
        UNIFORM(sceneTex,  UT_SAMPLER_2D, PRECISION_HIGH), \
        UNIFORM(hasScene,  UT_INT,        PRECISION_LOW), \
        UNIFORM(preview,   UT_INT,        PRECISION_LOW), \
        UNIFORM(pattern,   UT_INT,        PRECISION_LOW), \
        UNIFORM(capture,   UT_INT,        PRECISION_LOW), \
        UNIFORM(nits,      UT_FLOAT_VEC2, PRECISION_HIGH), \
        UNIFORM(inverse,   UT_FLOAT_MAT4, PRECISION_HIGH), \
        UNIFORM(view,      UT_FLOAT_MAT4, PRECISION_HIGH), \
        UNIFORM(area,      UT_FLOAT_VEC4, PRECISION_HIGH), \
        UNIFORM(forward,   UT_FLOAT_VEC4, PRECISION_HIGH)
#define R_POST_DESC(NAME, BODY) { \
    .Name = NAME, \
    .Uniforms = { R_POST_UNIFORMS }, \
    .Attributes = { \
        ATTRIB(position, attrib_position, UT_FLOAT_VEC3), \
        ATTRIB(texcoord, attrib_texcoord, UT_FLOAT_VEC2), \
    }, \
    .Shared = { SHARED(texcoord, UT_FLOAT_VEC2) }, \
    .VertexBody = R_POST_VERTEX, \
    .FragmentBody = BODY }

static shader_desc_t const sd_post_copy = R_POST_DESC("post_copy",
    "vec4 frag() { return texture(u_texture, v_texcoord); }\n");

static shader_desc_t const sd_post_gamma = R_POST_DESC("post_gamma",
    "vec4 frag() {\n"
    "  vec4 c = texture(u_texture, v_texcoord);\n"
    "  return vec4(pow(c.rgb, vec3(1.0 / u_gamma)), 1.0);\n"
    "}\n");

/* r_gpu_test 1: 2,048 multiplications and additions a pixel, each waiting for the last. */
static shader_desc_t const sd_post_work = R_POST_DESC("post_work",
    "vec4 frag() {\n"
    "  vec4 v = vec4(v_texcoord, v_texcoord.yx + 0.25);\n"
    "  for (int i = 0; i < 128; ++i) { v = v * v.yzwx + 0.125; v = v * v.zwxy + 0.0625; v = v * v.wxyz + 0.25; v = v * v.yxwz + 0.03125; }\n"
    "  return v;\n"
    "}\n");

static shader_desc_t const sd_post_fxaa = R_POST_DESC("post_fxaa",
    "const float AA_LEAST = 0.05, AA_SHARE = 0.15;\n" /* contrast an edge has at least, alone and of the brightest beside it */
    "const int AA_STEPS = 9;\n"
    "float aa_luma(vec2 at) { return dot(texture(u_texture, at).rgb, vec3(0.299, 0.587, 0.114)); }\n"
    "float aa_near(float x, float y) { return aa_luma(v_texcoord + vec2(x, y) * u_texel); }\n"
    "float aa_stride(int i) { return i < 3 ? 1.0 : i < 7 ? 2.0 : 4.0; }\n"
    "vec4 frag() {\n"
    "  vec4 mid = texture(u_texture, v_texcoord);\n"
    "  float m = aa_near(0.0, 0.0), d = aa_near(0.0, -1.0), u = aa_near(0.0, 1.0), l = aa_near(-1.0, 0.0), r = aa_near(1.0, 0.0);\n"
    "  float most = max(m, max(max(d, u), max(l, r))), contrast = most - min(m, min(min(d, u), min(l, r)));\n"
    "  if (contrast < max(AA_LEAST, most * AA_SHARE)) return mid;\n"
    "  float dl = aa_near(-1.0, -1.0), dr = aa_near(1.0, -1.0), ul = aa_near(-1.0, 1.0), ur = aa_near(1.0, 1.0);\n"
    "  float level = abs(ul + dl - 2.0 * l) + 2.0 * abs(u + d - 2.0 * m) + abs(ur + dr - 2.0 * r);\n"
    "  float upright = abs(ul + ur - 2.0 * u) + 2.0 * abs(l + r - 2.0 * m) + abs(dl + dr - 2.0 * d);\n"
    "  bool flat_edge = level >= upright;\n"
    "  vec2 along = flat_edge ? vec2(u_texel.x, 0.0) : vec2(0.0, u_texel.y), across = flat_edge ? vec2(0.0, u_texel.y) : vec2(u_texel.x, 0.0);\n"
    "  float before = flat_edge ? d : l, after = flat_edge ? u : r;\n"
    "  if (abs(before - m) >= abs(after - m)) { across = -across; after = before; }\n"
    "  float mean = (m + after) * 0.5, drop = abs(after - m) * 0.25;\n"
    "  vec2 edge = v_texcoord + across * 0.5;\n"
    /* Along the edge both ways, to where its brightness is no longer the mean of its two sides. */
    "  float back = 0.0, on = 0.0, back_end = 0.0, on_end = 0.0;\n"
    "  bool back_done = false, on_done = false;\n"
    "  for (int i = 0; i < AA_STEPS; ++i) {\n"
    "    if (!back_done) { back += aa_stride(i); back_end = aa_luma(edge - along * back) - mean; back_done = abs(back_end) >= drop; }\n"
    "    if (!on_done) { on += aa_stride(i); on_end = aa_luma(edge + along * on) - mean; on_done = abs(on_end) >= drop; }\n"
    "    if (back_done && on_done) break;\n"
    "  }\n"
    /* Nearer to the end where the other side steps in, the pixel takes more of it: up to half. */
    "  bool other = ((back < on ? back_end : on_end) < 0.0) != (m < mean);\n"
    "  float shift = other ? 0.5 - min(back, on) / (back + on) : 0.0;\n"
    "  return vec4(texture(u_texture, v_texcoord + across * shift).rgb, mid.a);\n"
    "}\n");

/* EASU: a 12-tap, edge-directed Lanczos-like kernel. The taps around the output pixel's source position are
 *      b c
 *    e f g h
 *    i j k l
 *      n o
 * The luma gradients of the four quads f, g, j, k (bilinearly weighted) give the edge direction and length that
 * stretch and rotate the kernel; the result is clamped to f, g, j, k to keep ringing out. */
static shader_desc_t const sd_post_easu = R_POST_DESC("post_easu",
    "vec3 easu_tap(vec2 tc, float x, float y) { return texture(u_texture, tc + vec2(x, y) * u_texel).rgb; }\n"
    "float easu_luma(vec3 c) { return c.b * 0.5 + (c.r * 0.5 + c.g); }\n"
    "void easu_set(inout vec2 dir, inout float len, float w, float la, float lb, float lc, float ld, float le) {\n"
    "  float lx = max(abs(ld - lc), abs(lc - lb));\n"
    "  float dx = ld - lb;\n"
    "  dir.x += dx * w;\n"
    "  lx = lx > 0.0 ? clamp(abs(dx) / lx, 0.0, 1.0) : 0.0;\n"
    "  len += lx * lx * w;\n"
    "  float ly = max(abs(le - lc), abs(lc - la));\n"
    "  float dy = le - la;\n"
    "  dir.y += dy * w;\n"
    "  ly = ly > 0.0 ? clamp(abs(dy) / ly, 0.0, 1.0) : 0.0;\n"
    "  len += ly * ly * w;\n"
    "}\n"
    "void easu_add(inout vec3 ac, inout float aw, vec2 off, vec2 dir, vec2 len2, float lob, float clp, vec3 c) {\n"
    "  vec2 v = vec2(dot(off, dir), dot(off, vec2(-dir.y, dir.x))) * len2;\n"
    "  float d2 = min(dot(v, v), clp);\n"
    "  float wb = 0.4 * d2 - 1.0, wa = lob * d2 - 1.0;\n"
    "  wb *= wb; wa *= wa;\n"
    "  float w = (1.5625 * wb - 0.5625) * wa;\n"
    "  ac += c * w; aw += w;\n"
    "}\n"
    "vec4 frag() {\n"
    "  vec2 pp = v_texcoord * u_size - 0.5;\n"
    "  vec2 fp = floor(pp);\n"
    "  pp -= fp;\n"
    "  vec2 tc = (fp + 0.5) * u_texel;\n"
    "  vec3 b = easu_tap(tc, 0.0, -1.0), c = easu_tap(tc, 1.0, -1.0);\n"
    "  vec3 e = easu_tap(tc, -1.0, 0.0), f = easu_tap(tc, 0.0, 0.0), g = easu_tap(tc, 1.0, 0.0), h = easu_tap(tc, 2.0, 0.0);\n"
    "  vec3 i = easu_tap(tc, -1.0, 1.0), j = easu_tap(tc, 0.0, 1.0), k = easu_tap(tc, 1.0, 1.0), l = easu_tap(tc, 2.0, 1.0);\n"
    "  vec3 n = easu_tap(tc, 0.0, 2.0), o = easu_tap(tc, 1.0, 2.0);\n"
    "  float bl = easu_luma(b), cl = easu_luma(c), el = easu_luma(e), fl = easu_luma(f), gl = easu_luma(g);\n"
    "  float hl = easu_luma(h), il = easu_luma(i), jl = easu_luma(j), kl = easu_luma(k), ll = easu_luma(l);\n"
    "  float nl = easu_luma(n), ol = easu_luma(o);\n"
    "  vec2 dir = vec2(0.0);\n"
    "  float len = 0.0;\n"
    "  easu_set(dir, len, (1.0 - pp.x) * (1.0 - pp.y), bl, el, fl, gl, jl);\n"
    "  easu_set(dir, len, pp.x * (1.0 - pp.y), cl, fl, gl, hl, kl);\n"
    "  easu_set(dir, len, (1.0 - pp.x) * pp.y, fl, il, jl, kl, nl);\n"
    "  easu_set(dir, len, pp.x * pp.y, gl, jl, kl, ll, ol);\n"
    "  float dr = dot(dir, dir);\n"
    "  bool zro = dr < 1.0 / 32768.0;\n"
    "  dir = vec2(zro ? 1.0 : dir.x, dir.y) * (zro ? 1.0 : inversesqrt(dr));\n"
    "  len = len * 0.5;\n"
    "  len *= len;\n"
    "  float stretch = dot(dir, dir) / max(abs(dir.x), abs(dir.y));\n"
    "  vec2 len2 = vec2(1.0 + (stretch - 1.0) * len, 1.0 - 0.5 * len);\n"
    "  float lob = 0.5 + (0.25 - 0.04 - 0.5) * len;\n"
    "  float clp = 1.0 / lob;\n"
    "  vec3 ac = vec3(0.0);\n"
    "  float aw = 0.0;\n"
    "  easu_add(ac, aw, vec2(0.0, -1.0) - pp, dir, len2, lob, clp, b);\n"
    "  easu_add(ac, aw, vec2(1.0, -1.0) - pp, dir, len2, lob, clp, c);\n"
    "  easu_add(ac, aw, vec2(-1.0, 1.0) - pp, dir, len2, lob, clp, i);\n"
    "  easu_add(ac, aw, vec2(0.0, 1.0) - pp, dir, len2, lob, clp, j);\n"
    "  easu_add(ac, aw, vec2(0.0, 0.0) - pp, dir, len2, lob, clp, f);\n"
    "  easu_add(ac, aw, vec2(-1.0, 0.0) - pp, dir, len2, lob, clp, e);\n"
    "  easu_add(ac, aw, vec2(1.0, 1.0) - pp, dir, len2, lob, clp, k);\n"
    "  easu_add(ac, aw, vec2(2.0, 1.0) - pp, dir, len2, lob, clp, l);\n"
    "  easu_add(ac, aw, vec2(2.0, 0.0) - pp, dir, len2, lob, clp, h);\n"
    "  easu_add(ac, aw, vec2(1.0, 0.0) - pp, dir, len2, lob, clp, g);\n"
    "  easu_add(ac, aw, vec2(1.0, 2.0) - pp, dir, len2, lob, clp, o);\n"
    "  easu_add(ac, aw, vec2(0.0, 2.0) - pp, dir, len2, lob, clp, n);\n"
    "  vec3 mn = min(min(f, g), min(j, k)), mx = max(max(f, g), max(j, k));\n"
    "  return vec4(clamp(ac / aw, mn, mx), 1.0);\n"
    "}\n");

/* RCAS: sharpen by the largest negative lobe that keeps the cross of b, d, f, h from clipping. */
static shader_desc_t const sd_post_rcas = R_POST_DESC("post_rcas",
    "const float RCAS_LIMIT = 0.25 - 1.0 / 16.0;\n"
    "vec3 rcas_tap(float x, float y) { return texture(u_texture, v_texcoord + vec2(x, y) * u_texel).rgb; }\n"
    "vec4 frag() {\n"
    "  vec3 b = rcas_tap(0.0, -1.0), d = rcas_tap(-1.0, 0.0), e = rcas_tap(0.0, 0.0);\n"
    "  vec3 f = rcas_tap(1.0, 0.0), h = rcas_tap(0.0, 1.0);\n"
    "  vec3 mn = min(min(min(b, d), min(f, h)), e), mx = max(max(max(b, d), max(f, h)), e);\n"
    "  vec3 hit_min = mn / max(4.0 * mx, vec3(1.0 / 65536.0));\n"
    "  vec3 hit_max = (1.0 - mx) / min(4.0 * mn - 4.0, vec3(-1.0 / 65536.0));\n"
    "  vec3 lobes = max(-hit_min, hit_max);\n"
    "  float lobe = max(-RCAS_LIMIT, min(max(lobes.r, max(lobes.g, lobes.b)), 0.0)) * u_sharpness;\n"
    "  return vec4((lobe * (b + d + f + h) + e) / (4.0 * lobe + 1.0), 1.0);\n"
    "}\n");
#undef SHADER_TYPE

static struct {
    postProg_t copy, gamma, work, fxaa, easu, rcas, occlude, smooth, scene_copy, distance_copy, shimmer, bend;
    postTarget_t ao[2], scene, distance, shifts, straight, tests[2];
    postTarget_t pass[R_POST_MAX_PASSES - 1], frame; /* passes alternate between two targets; the last writes the drawable */
    bool loaded, failed;
    char chain[64];           /* the chain last logged, so a change is logged once */
} post;

static void R_PostDraw(postProg_t *prog, GLuint src, size2_t size);
static void R_PostState(postProg_t *prog, GLuint src, size2_t size);
static void R_PostQuad(postProg_t *prog);
static bool R_PostLoad(void);
static bool R_PostTarget(postTarget_t *t, size2_t size, bool hdr);
static int R_PostCvar(cstring_t name, cstring_t fallback) { return ri.CvarString ? atoi(ri.CvarString(name, fallback)) : 0; }
#include "r_post_ao.inc"
#include "r_post_shimmer.inc"

/* The programs compile the first time a post effect is asked for, so a frame without one costs nothing. */
static bool R_PostLoad(void) {
    struct { shader_desc_t const *desc; postProg_t *prog; } const progs[] = {
        { &sd_post_copy, &post.copy },
        { &sd_post_gamma, &post.gamma },
        { &sd_post_work, &post.work },
        { &sd_post_fxaa, &post.fxaa },
        { &sd_post_easu, &post.easu },
        { &sd_post_rcas, &post.rcas },
        { &sd_post_ao, &post.occlude },
        { &sd_post_ao_smooth, &post.smooth },
        { &sd_post_scene, &post.scene_copy },
        { &sd_post_distance, &post.distance_copy },
        { &sd_post_shimmer, &post.shimmer },
        { &sd_post_bend, &post.bend },
    };
    if (post.loaded || post.failed) return post.loaded;
    FOR_LOOP(i, sizeof(progs) / sizeof(*progs)) {
        memset(progs[i].prog, 0, sizeof(*progs[i].prog));
        R_LoadShader(progs[i].desc, R_ShaderDefines(false), progs[i].prog);
        if (!progs[i].prog->prog.progid) {
            fprintf(stderr, "Post: %s did not compile; the 3D view is copied unfiltered and gamma is off\n", progs[i].desc->Name);
            post.failed = true;
            return false;
        }
    }
    return post.loaded = true;
}

static void R_PostReleaseTarget(postTarget_t *t) {
    if (t->fbo) R_Call(glDeleteFramebuffers, 1, &t->fbo);
    if (t->tex) R_DeleteGLTextures(1, &t->tex);
    *t = (postTarget_t){0};
}

/* A target of this size, made again only when the size changes. */
static bool R_PostTarget(postTarget_t *t, size2_t size, bool hdr) {
    if (t->fbo && t->hdr == hdr && t->size.width == size.width && t->size.height == size.height) return true;
    R_PostReleaseTarget(t);
    R_Call(glGenTextures, 1, &t->tex);
    R_BindGLTexture(GL_TEXTURE_2D, t->tex);
    R_Call(glTexImage2D, GL_TEXTURE_2D, 0, hdr ? GL_RGBA16F : GL_RGBA8, size.width, size.height, 0, GL_RGBA,
           hdr ? GL_HALF_FLOAT : GL_UNSIGNED_BYTE, NULL);
    R_Call(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    R_Call(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    R_Call(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    R_Call(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    R_Call(glGenFramebuffers, 1, &t->fbo);
    R_Call(glBindFramebuffer, GL_FRAMEBUFFER, t->fbo);
    R_Call(glFramebufferTexture2D, GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t->tex, 0);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        fprintf(stderr, "Post: %ux%u target unavailable\n", size.width, size.height);
        R_PostReleaseTarget(t);
        return false;
    }
    t->size = size;
    t->hdr = hdr;
    return true;
}

/* What a pass from `src` needs: every pixel replaced, whatever its depth. */
static void R_PostState(postProg_t *prog, GLuint src, size2_t size) {
    prog->state.texture = 0;
    prog->state.texel = MAKE(vec2_t, 1.0f / size.width, 1.0f / size.height);
    prog->state.size = MAKE(vec2_t, size.width, size.height);
    R_Call(glDisable, GL_BLEND);
    R_Call(glDisable, GL_DEPTH_TEST);
    R_Call(glDisable, GL_CULL_FACE);
    R_Call(glDepthMask, GL_FALSE);
    R_ActiveTexture(GL_TEXTURE0);
    R_BindGLTexture(GL_TEXTURE_2D, src);
}

static void R_PostQuad(postProg_t *prog) {
    static vertex_t quad[6];
    rect_t const all = { -1, -1, 2, 2 }, uv = { 0, 0, 1, 1 };
    R_AddQuad(quad, &all, &uv, COLOR32_WHITE, 0);
    R_Call(glBindVertexArray, tr.buffer[RBUF_TEMP1]->vao);
    R_Call(glBindBuffer, GL_ARRAY_BUFFER, tr.buffer[RBUF_TEMP1]->vbo);
    R_Call(glBufferData, GL_ARRAY_BUFFER, sizeof(quad), quad, GL_DYNAMIC_DRAW);
    R_ApplyShader(prog);
    R_StatsDraw(GL_TRIANGLES, 6, 1);
    R_Call(glDrawArrays, GL_TRIANGLES, 0, 6);
    R_Call(glEnable, GL_BLEND);
    R_Call(glBlendFunc, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
}

/* One full-screen pass from `src` into the bound framebuffer, whose viewport the caller set. */
static void R_PostDraw(postProg_t *prog, GLuint src, size2_t size) {
    R_PostState(prog, src, size);
    R_PostQuad(prog);
}

#include "r_hdr_frame.inc"

bool R_PostWanted(void) { return R_PostCvar("r_fxaa", "0") || R_PostCvar("r_sharpen", "0") > 0 || R_AmbientOcclusionWanted() ||
    R_HdWater() > HD_WATER_LIT; }


static postSettings_t R_PostSettings(void) {
    return (postSettings_t){ R_PostCvar("r_fxaa", "0") != 0, R_PostCvar("r_upscale", "0") || R_PostCvar("r_auto_scale", "0"), MIN(100, R_PostCvar("r_sharpen", "0")) };
}

/* Bring the offscreen 3D view to the drawable through the passes R_PostPlan picks; false when none applies, so the
 * caller blits as before. The last pass keeps to the view's clip rectangle; the UI is drawn after it. */
bool R_PostComposite(postComposite_t const *in) {
    static cstring_t const names[] = { "fxaa", "fsr1-easu", "fsr1-rcas", "copy" };
    postProg_t *const progs[] = { &post.fxaa, &post.easu, &post.rcas, &post.copy };
    postSettings_t const set = R_PostSettings();
    postPass_t pass[R_POST_MAX_PASSES];
    size2_t sizes[R_POST_MAX_PASSES], size = in->size;
    GLuint src = in->tex;
    uint32_t const n = R_PostPlan(set, in->size, in->native, pass, sizes);
    char text[sizeof(post.chain)] = "";

    if (!n || !R_PostLoad()) return false;
    FOR_LOOP(i, n) snprintf(text + strlen(text), sizeof(text) - strlen(text), "%s ", names[pass[i]]);
    if (strcmp(text, post.chain)) fprintf(stderr, "Post: %s%ux%u -> %ux%u\n", text, in->size.width, in->size.height, in->native.width, in->native.height), snprintf(post.chain, sizeof(post.chain), "%s", text);
    post.rcas.state.sharpness = exp2f(-R_POST_SHARPEN_STOPS * (100 - MAX(1, set.sharpen)) / 99.0f);
    FOR_LOOP(i, n) {
        bool const last = i == n - 1;
        postTarget_t *const target = &post.pass[i % (R_POST_MAX_PASSES - 1)];
        if (!last && !R_PostTarget(target, sizes[i], tr.hdr)) return false;
        R_Call(glBindFramebuffer, GL_FRAMEBUFFER, last ? in->drawable : target->fbo);
        R_Call(glViewport, 0, 0, sizes[i].width, sizes[i].height);
        if (last) R_SetupScissor(&in->clip);
        else R_Call(glDisable, GL_SCISSOR_TEST);
        R_PostDraw(progs[pass[i]], src, size);
        if (!last) src = target->tex, size = sizes[i];
    }
    return true;
}

/* r_gpu_test: work of a known size, whose share of the chip's time says how fast the chip is. 1: 2^20 pixels of 2,048
 * multiplications; 2: a picture of 8 MB copied 16 times. */
void R_PostTest(void) {
    int const test = R_PostCvar("r_gpu_test", "0");
    size2_t const small = { 1024, 1024 }, large = { 1920, 1080 };
    if (!test || !R_PostLoad()) return;
    R_ProfileStage(RP_OTHER); /* not the pass drawn last */
    R_Call(glDisable, GL_SCISSOR_TEST);
    if (test == 1 && R_PostTarget(&post.tests[0], small, false)) {
        R_Call(glBindFramebuffer, GL_FRAMEBUFFER, post.tests[0].fbo);
        R_Call(glViewport, 0, 0, small.width, small.height);
        R_PostDraw(&post.work, tr.texture[TEX_WHITE]->texid, small);
    } else if (test == 2 && R_PostTarget(&post.tests[0], large, false) && R_PostTarget(&post.tests[1], large, false)) FOR_LOOP(i, 16) {
        R_Call(glBindFramebuffer, GL_READ_FRAMEBUFFER, post.tests[i & 1].fbo);
        R_Call(glBindFramebuffer, GL_DRAW_FRAMEBUFFER, post.tests[!(i & 1)].fbo);
        R_Call(glBlitFramebuffer, 0, 0, large.width, large.height, 0, 0, large.width, large.height, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    }
}

/* r_gamma over the finished frame: the drawable is copied out and drawn back through the gamma curve. */
void R_PostGamma(GLuint drawable, size2_t size) {
    float const gamma = ri.CvarString ? (float)atof(ri.CvarString("r_gamma", "1")) : 1.0f;
    if (fabsf(gamma - 1.0f) < 0.005f || !size.width || !size.height || !R_PostLoad()) return;
    if (!R_PostTarget(&post.frame, size, false)) return;
    R_Call(glDisable, GL_SCISSOR_TEST);
    R_Call(glBindFramebuffer, GL_READ_FRAMEBUFFER, drawable);
    R_Call(glBindFramebuffer, GL_DRAW_FRAMEBUFFER, post.frame.fbo);
    R_Call(glBlitFramebuffer, 0, 0, size.width, size.height, 0, 0, size.width, size.height, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    R_Call(glBindFramebuffer, GL_FRAMEBUFFER, drawable);
    R_Call(glViewport, 0, 0, size.width, size.height);
    post.gamma.state.gamma = MAX(R_POST_GAMMA_MIN, MIN(R_POST_GAMMA_MAX, gamma));
    R_PostDraw(&post.gamma, post.frame.tex, size);
}

void R_ShutdownPost(void) {
    postProg_t *const progs[] = { &post.copy, &post.gamma, &post.work, &post.fxaa, &post.easu, &post.rcas,
                                  &post.occlude, &post.smooth, &post.scene_copy, &post.distance_copy, &post.shimmer, &post.bend };
    R_HDRShutdown();
    FOR_LOOP(i, 2) R_PostReleaseTarget(&post.ao[i]);
    FOR_LOOP(i, 2) R_PostReleaseTarget(&post.tests[i]);
    R_PostReleaseTarget(&post.scene);
    R_PostReleaseTarget(&post.distance);
    R_PostReleaseTarget(&post.shifts);
    R_PostReleaseTarget(&post.straight);
    FOR_LOOP(i, sizeof(post.pass) / sizeof(*post.pass)) R_PostReleaseTarget(&post.pass[i]);
    R_PostReleaseTarget(&post.frame);
    if (post.loaded) FOR_LOOP(i, sizeof(progs) / sizeof(*progs)) R_DeleteShader(&progs[i]->prog);
    memset(&post, 0, sizeof(post));
}
