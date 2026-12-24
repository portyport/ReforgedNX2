/* Private to r_post.c. The same draw, target and shader machinery serves SDR post processing and HDR output. */
#define SHADER_TYPE postState_t
static shader_desc_t const sd_hdr = R_POST_DESC("post_hdr",
    R_HDR_TONE_GLSL
    /* A small patch to the left of the options window in absolute nits, bypassing shoulder and gamma. */
    "float hdr_patch(vec2 uv) {\n"
    "  if (u_pattern == 1) return u_nits.x;\n"
    "  if (u_pattern == 2) {\n"
    "    vec2 cell = floor(uv * vec2(6.0, 6.0));\n"
    "    return u_nits.y * mix(0.95, 1.0, mod(cell.x + cell.y, 2.0));\n"
    "  }\n"
    "  float band = floor(uv.x * 5.0);\n"
    "  return band < 1.0 ? 0.0 : (band < 2.0 ? 0.005 : (band < 3.0 ? 0.02 : (band < 4.0 ? 0.05 : 0.1)));\n"
    "}\n"
    "vec4 frag() {\n"
    "  if (u_pattern != 0) {\n"
    "    float width = clamp(0.5 - 0.26 * u_size.y / u_size.x, 0.10, 0.34);\n"
    "    vec2 patchUV = (v_texcoord - vec2(width * 0.5, 0.59)) / vec2(width * 0.8, 0.36) + 0.5;\n"
    "    if (all(greaterThanEqual(patchUV, vec2(0.0))) && all(lessThan(patchUV, vec2(1.0)))) {\n"
    "      vec3 patchNits = vec3(hdr_patch(patchUV));\n"
    "      if (u_capture != 0) return vec4(sqrt(patchNits / (u_pattern == 2 ? u_nits.y : u_nits.x)), 1.0);\n"
    "      return vec4(hdr_pq(patchNits), 1.0);\n"
    "    }\n"
    "    if (all(greaterThan(patchUV, vec2(-0.08))) && all(lessThan(patchUV, vec2(1.08))))\n"
    "      return vec4(0.0, 0.0, 0.0, 1.0);\n"
    "  }\n"
    "  vec3 frame = texture(u_texture, v_texcoord).rgb;\n"
    "  if (u_capture != 0) return vec4(frame, 1.0);\n"
    "  vec3 world = u_hasScene != 0 ? texture(u_sceneTex, v_texcoord).rgb : vec3(0.0);\n"
    "  vec3 c = hdr_base(frame, world, u_gamma);\n"
    "  if (u_preview != 0) {\n"
    "    float y = dot(c, vec3(0.2126, 0.7152, 0.0722));\n"
    "    bool hot = max(c.r, max(c.g, c.b)) > 1.0;\n"
    "    return vec4(hot ? vec3(1.0, 0.4, 0.0) : vec3(y * 0.65), 1.0);\n"
    "  }\n"
    "  return vec4(hdr_pq(hdr_nits(c, u_nits)), 1.0);\n"
    "}\n");
#undef SHADER_TYPE

static struct {
    postProg_t output;
    postTarget_t frame, scene;
    GLuint drawable, depth;
    bool failed, active;
} hdr_frame;

/* Allocate only on first use and resize. Depth belongs to the composed frame, never the scene copy. */
static bool R_HDRTargets(size2_t size) {
    postTarget_t *frame = &hdr_frame.frame;
    if (frame->fbo && frame->size.width == size.width && frame->size.height == size.height) return true;
    if (!R_PostTarget(&hdr_frame.scene, size, true) || !R_PostTarget(frame, size, true)) return false;
    if (hdr_frame.depth) R_Call(glDeleteRenderbuffers, 1, &hdr_frame.depth);
    R_Call(glGenRenderbuffers, 1, &hdr_frame.depth);
    R_Call(glBindRenderbuffer, GL_RENDERBUFFER, hdr_frame.depth);
    R_Call(glRenderbufferStorage, GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, size.width, size.height);
    R_Call(glFramebufferRenderbuffer, GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, hdr_frame.depth);
    return glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
}

static void R_HDRShutdown(void) {
    R_PostReleaseTarget(&hdr_frame.frame);
    R_PostReleaseTarget(&hdr_frame.scene);
    if (hdr_frame.depth) R_Call(glDeleteRenderbuffers, 1, &hdr_frame.depth);
    if (hdr_frame.output.prog.progid) R_DeleteShader(&hdr_frame.output.prog);
    memset(&hdr_frame, 0, sizeof(hdr_frame));
}

/* Never submit SDR under the HDR tag, including after display changes or a failed resize. */
static GLuint R_HDRBypass(GLuint drawable) {
    if (hdr_frame.active) {
        R_HDRSignal(false);
        fprintf(stderr, "HDR: returning to SDR\n");
        hdr_frame.active = false;
    }
    return drawable;
}

/* Freeze the output decision for the entire frame. The diagnostic has no path to a PQ surface. */
GLuint R_HDRBegin(GLuint drawable, float displayPeak) {
    postState_t *state = &hdr_frame.output.state;
    bool const preview = R_PostCvar("r_hdr_preview", "0") != 0;
    float const peak = preview ? 10000 : displayPeak;
    if (!peak || tr.msaa_samples || hdr_frame.failed || !tr.drawableSize.width || !tr.drawableSize.height)
        return R_HDRBypass(drawable);
    int white = R_PostCvar("r_hdr_white", "160");
    int limit = R_PostCvar("r_hdr_peak", "0");
    state->nits = MAKE(vec2_t, MAX(80, MIN(250, white)), HDR_Peak(peak, limit));
    if (!preview && state->nits.y <= state->nits.x) return R_HDRBypass(drawable);
    if (!hdr_frame.output.prog.progid)
        R_TryLoadShaderState(&(shaderLoad_t){ &sd_hdr, R_ShaderDefines(false), &hdr_frame.output.prog, state, sizeof(*state) });
    if (!hdr_frame.output.prog.progid || !R_HDRTargets(tr.drawableSize)) {
        fprintf(stderr, "HDR: shader or floating-point target unavailable. Using SDR\n");
        R_Call(glBindFramebuffer, GL_FRAMEBUFFER, drawable);
        R_HDRBypass(drawable);
        R_HDRShutdown();
        hdr_frame.failed = true;
        return drawable;
    }
    hdr_frame.drawable = drawable;
    state->sceneTex = 1;
    state->hasScene = 0;
    state->pattern = 0;
    state->preview = preview;
    if (preview) R_HDRBypass(drawable);
    return hdr_frame.frame.fbo;
}

/* Calibrate only a live, tagged output. A failed float target and the SDR diagnostic are never eligible. */
int R_HDRPeak(void) { return hdr_frame.active ? (int)R_HDRDisplayPeak() : 0; }

void R_CalibrateHDR(hdrCalibration_t const *preview) {
    postState_t *state = &hdr_frame.output.state;
    if (state->preview) return;
    state->nits = MAKE(vec2_t, preview->white, preview->peak);
    state->pattern = (int)preview->page;
}

/* Record the world after scaling and filtering. Later portraits, additive UI and menus cannot add headroom. */
void R_HDRCaptureScene(void) {
    size2_t const size = hdr_frame.frame.size;
    GLboolean const scissor = glIsEnabled(GL_SCISSOR_TEST);
    R_Call(glDisable, GL_SCISSOR_TEST);
    R_Call(glBindFramebuffer, GL_READ_FRAMEBUFFER, hdr_frame.frame.fbo);
    R_Call(glBindFramebuffer, GL_DRAW_FRAMEBUFFER, hdr_frame.scene.fbo);
    R_Call(glBlitFramebuffer, 0, 0, size.width, size.height, 0, 0, size.width, size.height, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    R_Call(glBindFramebuffer, GL_FRAMEBUFFER, hdr_frame.frame.fbo);
    if (scissor) R_Call(glEnable, GL_SCISSOR_TEST);
    hdr_frame.output.state.hasScene = 1;
}

static void R_HDRPresent(void) {
    size2_t const size = hdr_frame.frame.size;
    float const gamma = (float)atof(ri.CvarString("r_gamma", "1"));
    hdr_frame.output.state.gamma = MAX(R_POST_GAMMA_MIN, MIN(R_POST_GAMMA_MAX, gamma));
    R_Call(glBindFramebuffer, GL_FRAMEBUFFER, hdr_frame.drawable);
    R_Call(glDisable, GL_SCISSOR_TEST);
    R_Call(glViewport, 0, 0, size.width, size.height);
    R_ActiveTexture(GL_TEXTURE1);
    R_BindGLTexture(GL_TEXTURE_2D, hdr_frame.scene.tex);
    R_PostDraw(&hdr_frame.output, hdr_frame.frame.tex, size);
}

/* JPEG reads SDR from the working frame. Show the shape of the diagnostic and calibration patches in screenshots,
 * normalized to SDR white. The swap always redraws the absolute PQ levels. */
void R_HDRScreenshot(void) {
    postState_t *state = &hdr_frame.output.state;
    if (!state->preview && !state->pattern) return;
    state->capture = state->pattern != 0;
    R_HDRPresent();
    state->capture = 0;
}

GLuint R_HDREnd(void) {
    R_HDRPresent();
    if (!hdr_frame.output.state.preview && !hdr_frame.active) {
        vec2_t const nits = hdr_frame.output.state.nits;
        R_HDRSignal(true);
        hdr_frame.active = true;
        fprintf(stderr, "HDR: Rec.2020 PQ, paper white %.0f nits, peak %.0f nits\n", nits.x, nits.y);
    }
    return hdr_frame.drawable;
}
