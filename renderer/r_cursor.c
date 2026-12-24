/*
 * r_cursor.c - capture the game's default authored cursor into a straight-alpha RGBA image for a hardware OS cursor
 * (SDL_CreateColorCursor), so desktop UI windows (such as the launcher) move the pointer on the compositor's hardware
 * cursor plane at native display refresh rate with zero frame latency. Engine code: it names no game asset.
 */
#include "r_local.h"
#include "r_game.h"
#include "r_shader.h"

#include <SDL2/SDL.h>
#include <stdlib.h>

extern SDL_Window *window;
#ifndef __EMSCRIPTEN__
extern SDL_GLContext context;
#endif

#define CURSOR_CAPTURE_MIN 16u  // pixels; minimum square offscreen canvas side for R_CaptureCursor
#define CURSOR_CAPTURE_MAX 512u // pixels; safety cap on offscreen capture FBO dimensions

/* Recover exact straight-alpha RGBA pixels (top-to-bottom) from two bottom-to-top GL readbacks of the same cursor
 * rendered over opaque black (0,0,0) and opaque white (1,1,1), then crop tightly to the drawn bounds while keeping
 * (hot_x, hot_y) inside the cropped rectangle as SDL_CreateColorCursor requires. Difference matting recovers true
 * alpha even when the game's sprite shaders use glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA). */
bool R_CursorMatteCrop(cursorMatte_t const *matte, cursorImage_t *out) {
    if (!matte || !matte->black_gl || !matte->white_gl || !out || !out->pixels ||
        matte->dim < CURSOR_CAPTURE_MIN || matte->dim > out->max_size)
        return false;
    uint32_t const dim = matte->dim;
    uint32_t min_x = dim, min_y = dim, max_x = 0, max_y = 0;
    bool any = false;
    uint8_t *const dst = out->pixels;

    for (uint32_t y = 0; y < dim; y++) {
        uint32_t const gl_row = (dim - 1u - y) * dim * 4u;
        uint32_t const out_row = y * dim * 4u;
        for (uint32_t x = 0; x < dim; x++) {
            uint8_t const *const b = matte->black_gl + gl_row + x * 4u;
            uint8_t const *const w = matte->white_gl + gl_row + x * 4u;
            uint8_t *const p = dst + out_row + x * 4u;
            int const dr = (int)w[0] - (int)b[0], dg = (int)w[1] - (int)b[1], db = (int)w[2] - (int)b[2];
            int const inv_a = MAX(0, MIN(255, (dr + dg + db + 1) / 3));
            int a = 255 - inv_a;
            if (!a) a = MAX((int)b[0], MAX((int)b[1], (int)b[2])); /* pure additive glow stays visible */
            if (a > 0) {
                p[0] = (uint8_t)MIN(255, ((int)b[0] * 255 + a / 2) / a);
                p[1] = (uint8_t)MIN(255, ((int)b[1] * 255 + a / 2) / a);
                p[2] = (uint8_t)MIN(255, ((int)b[2] * 255 + a / 2) / a);
                p[3] = (uint8_t)a;
                if (!any || x < min_x) min_x = x;
                if (!any || y < min_y) min_y = y;
                if (!any || x > max_x) max_x = x;
                if (!any || y > max_y) max_y = y;
                any = true;
            } else {
                p[0] = p[1] = p[2] = p[3] = 0;
            }
        }
    }
    if (!any) return false;
    uint32_t const hx = (uint32_t)MAX(0, MIN((int32_t)dim - 1, matte->hot_x));
    uint32_t const hy = (uint32_t)MAX(0, MIN((int32_t)dim - 1, matte->hot_y));
    if (hx < min_x) min_x = hx;
    if (hx > max_x) max_x = hx;
    if (hy < min_y) min_y = hy;
    if (hy > max_y) max_y = hy;

    uint32_t const cw = max_x - min_x + 1u, ch = max_y - min_y + 1u;
    for (uint32_t y = 0; y < ch; y++)
        memmove(dst + y * cw * 4u, dst + ((min_y + y) * dim + min_x) * 4u, cw * 4u);
    out->width = cw, out->height = ch;
    out->hot_x = (int32_t)(hx - min_x), out->hot_y = (int32_t)(hy - min_y);
    return true;
}

/* Render the game's default cursor into a temporary offscreen FBO over black and white backgrounds and return the
 * cropped straight-alpha RGBA bitmap. Returns false when no GL context or authored cursor is available. */
bool R_CaptureCursor(cursorImage_t *out) {
#ifdef __EMSCRIPTEN__
    (void)out;
    return false;
#else
    if (!out || !out->pixels || !out->ref_height || out->max_size < CURSOR_CAPTURE_MIN ||
        out->max_size > CURSOR_CAPTURE_MAX || !window || !context || !tr.drawableSize.width || !tr.drawableSize.height)
        return false;

    uint32_t ref_h = out->ref_height;
#ifdef _WIN32
    /* With SDL_HINT_WINDOWS_DPI_SCALING, SDL_GetWindowSize is in logical points while CreateIconIndirect expects
     * physical pixels; scale ref_h by the drawable-to-window ratio so the hardware cursor matches desktop DPI. */
    int ww = 0, wh = 0;
    SDL_GetWindowSize(window, &ww, &wh);
    if (wh > 0 && tr.drawableSize.height > (uint32_t)wh)
        ref_h = (uint32_t)((uint64_t)ref_h * tr.drawableSize.height / (uint32_t)wh);
#endif

    uint32_t const dim = out->max_size;
    int32_t const hx = (int32_t)(dim / 4u), hy = (int32_t)(dim / 4u);
    float const px = 0.6f / (float)ref_h;
    size_t const bytes = (size_t)dim * dim * 4u;
    uint8_t *const black = malloc(bytes), *const white = malloc(bytes);
    if (!black || !white) {
        free(black), free(white);
        return false;
    }

    size2_t const saved_drawable = tr.drawableSize;
    GLuint const saved_fbo = R_DefaultFramebuffer();
    uint32_t const saved_msaa = tr.msaa_samples;
    rect_t const saved_scene = R_UISceneRect();
    viewDef_t const saved_view = tr.viewDef;
    GLuint fbo = 0, color = 0, depth = 0;
    bool ok = false;

    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glGenTextures(1, &color);
    R_BindGLTexture(GL_TEXTURE_2D, color);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, (GLsizei)dim, (GLsizei)dim, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, color, 0);
    glGenRenderbuffers(1, &depth);
    glBindRenderbuffer(GL_RENDERBUFFER, depth);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, (GLsizei)dim, (GLsizei)dim);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth);

    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE) {
        R_SetDefaultFramebuffer(fbo);
        tr.drawableSize = (size2_t){ dim, dim };
        tr.msaa_samples = 0;
        R_SetUIScene(&(rect_t){ 0, 0, dim * px, dim * px });
        R_InvalidateTextureBindingCache();
        R_ResetShaderBinding(true);
        glViewport(0, 0, (GLsizei)dim, (GLsizei)dim);
        glDisable(GL_SCISSOR_TEST);
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(GL_LEQUAL);
        glDepthMask(GL_TRUE);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);

        drawCursor_t const req = { .origin = { hx * px, hy * px }, .tint = { 255, 255, 255, 255 }, .time = saved_view.time };
        glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        if (R_DrawCursor(&req)) {
            glReadPixels(0, 0, (GLsizei)dim, (GLsizei)dim, GL_RGBA, GL_UNSIGNED_BYTE, black);
            glClearColor(1.0f, 1.0f, 1.0f, 1.0f);
            glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
            if (R_DrawCursor(&req)) {
                glReadPixels(0, 0, (GLsizei)dim, (GLsizei)dim, GL_RGBA, GL_UNSIGNED_BYTE, white);
                ok = true;
            }
        }
    }

    R_SetDefaultFramebuffer(saved_fbo);
    R_BindDefaultFramebuffer();
    tr.drawableSize = saved_drawable;
    tr.msaa_samples = saved_msaa;
    R_SetUIScene(&saved_scene);
    tr.viewDef = saved_view;
    glViewport(0, 0, (GLsizei)saved_drawable.width, (GLsizei)saved_drawable.height);
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    R_InvalidateTextureBindingCache();
    R_ResetShaderBinding(true);
    if (fbo) glDeleteFramebuffers(1, &fbo);
    if (color) R_DeleteGLTextures(1, &color);
    if (depth) glDeleteRenderbuffers(1, &depth);

    if (ok) ok = R_CursorMatteCrop(&(cursorMatte_t){ black, white, dim, hx, hy }, out);
    free(black), free(white);
    return ok;
#endif
}
