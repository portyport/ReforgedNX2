/* r_portrait.c - smooth edges for the faces of the HUD in the Reforged and Definitive graphics (docs/nx/hd-graphics.md).
 *
 * The post effects work on the world's offscreen picture; a face is drawn after them, straight into the frame, and had
 * jagged edges. It is drawn at twice its size beside the frame instead, over a copy of what lies behind it, and comes back
 * with each pixel the mean of four. */
#include "r_local.h"

#define PORTRAIT_FINER 2 // pixels drawn along one of the frame's; the linear filter of the way back takes the mean of two

static struct {
    GLuint framebuffer, color, depth, drawable;
    size2_t size, native;
    int at[4], shown[4]; /* x, y, width and height in the frame: of the face, and of the part of it that is shown */
    bool hdr;
} portrait;

void R_ShutdownPortraits(void) {
    if (portrait.framebuffer) glDeleteFramebuffers(1, &portrait.framebuffer);
    if (portrait.color) R_DeleteGLTextures(1, &portrait.color);
    if (portrait.depth) glDeleteRenderbuffers(1, &portrait.depth);
    memset(&portrait, 0, sizeof(portrait));
}

static bool R_PortraitTarget(size2_t size) {
    if (portrait.framebuffer && portrait.hdr == tr.hdr && portrait.size.width >= size.width && portrait.size.height >= size.height)
        return true;
    size = (size2_t){ MAX(size.width, portrait.size.width), MAX(size.height, portrait.size.height) };
    R_ShutdownPortraits();
    glGenFramebuffers(1, &portrait.framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, portrait.framebuffer);
    glGenTextures(1, &portrait.color);
    R_BindGLTexture(GL_TEXTURE_2D, portrait.color);
    glTexImage2D(GL_TEXTURE_2D, 0, tr.hdr ? GL_RGBA16F : GL_RGBA8, size.width, size.height, 0, GL_RGBA,
                 tr.hdr ? GL_HALF_FLOAT : GL_UNSIGNED_BYTE, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, portrait.color, 0);
    glGenRenderbuffers(1, &portrait.depth);
    glBindRenderbuffer(GL_RENDERBUFFER, portrait.depth);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, size.width, size.height);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, portrait.depth);
    portrait.size = size, portrait.hdr = tr.hdr;
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE) return true;
    R_BindDefaultFramebuffer();
    R_ShutdownPortraits();
    fprintf(stderr, "Portraits: no target of %ux%u; their edges stay jagged\n", size.width, size.height);
    return false;
}

/* The pixels of a share of the frame, as R_SetupViewport rounds them. */
static void R_PortraitPixels(rect_t const *share, int out[4]) {
    out[0] = (int)(share->x * tr.drawableSize.width), out[1] = (int)(share->y * tr.drawableSize.height);
    out[2] = (int)(share->w * tr.drawableSize.width), out[3] = (int)(share->h * tr.drawableSize.height);
}

/* Pixels of the target as a share of it that rounds back to them. */
static rect_t R_PortraitShare(int x, int y, int w, int h) {
    float const across = (float)portrait.size.width, up = (float)portrait.size.height, whole = 0.25f;
    return (rect_t){ (x * PORTRAIT_FINER + whole) / across, (y * PORTRAIT_FINER + whole) / up,
                     (w * PORTRAIT_FINER + whole) / across, (h * PORTRAIT_FINER + whole) / up };
}

bool R_BeginPortrait(viewDef_t *view) {
    int *const at = portrait.at, *const shown = portrait.shown;
    int area[4], clip[4];
    if (!(view->rdflags & RDF_PORTRAIT) || tr.msaa_samples || !atoi(ri.CvarString("fs_graphics", "0"))) return false;
    if (!R_CvarEnabled("r_fxaa", "0")) return false; /* the player's word on smooth edges */
    R_PortraitPixels(&view->viewport, area), R_PortraitPixels(&view->scissor, clip);
    int const left = MAX(MAX(area[0], clip[0]), 0), low = MAX(MAX(area[1], clip[1]), 0);
    int const right = MIN(MIN(area[0] + area[2], clip[0] + clip[2]), (int)tr.drawableSize.width);
    int const top = MIN(MIN(area[1] + area[3], clip[1] + clip[3]), (int)tr.drawableSize.height);
    if (right <= left || top <= low) return false;
    if (!R_PortraitTarget((size2_t){ area[2] * PORTRAIT_FINER, area[3] * PORTRAIT_FINER })) return false;
    memcpy(at, area, sizeof(area));
    shown[0] = left, shown[1] = low, shown[2] = right - left, shown[3] = top - low;
    int const x = (left - at[0]) * PORTRAIT_FINER, y = (low - at[1]) * PORTRAIT_FINER;
    portrait.native = tr.drawableSize, portrait.drawable = R_DefaultFramebuffer();
    glDisable(GL_SCISSOR_TEST);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, portrait.drawable);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, portrait.framebuffer);
    glBlitFramebuffer(left, low, right, top, x, y, x + shown[2] * PORTRAIT_FINER, y + shown[3] * PORTRAIT_FINER,
                      GL_COLOR_BUFFER_BIT, GL_NEAREST);
    R_SetDefaultFramebuffer(portrait.framebuffer);
    R_BindDefaultFramebuffer();
    tr.drawableSize = portrait.size;
    view->viewport = R_PortraitShare(0, 0, at[2], at[3]);
    view->scissor = R_PortraitShare(left - at[0], low - at[1], shown[2], shown[3]);
    return true;
}

void R_EndPortrait(void) {
    int const *const at = portrait.at, *const shown = portrait.shown;
    int const x = (shown[0] - at[0]) * PORTRAIT_FINER, y = (shown[1] - at[1]) * PORTRAIT_FINER;
    tr.drawableSize = portrait.native;
    R_SetDefaultFramebuffer(portrait.drawable);
    glDisable(GL_SCISSOR_TEST);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, portrait.framebuffer);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, portrait.drawable);
    glBlitFramebuffer(x, y, x + shown[2] * PORTRAIT_FINER, y + shown[3] * PORTRAIT_FINER,
                      shown[0], shown[1], shown[0] + shown[2], shown[1] + shown[3], GL_COLOR_BUFFER_BIT, GL_LINEAR);
    R_BindDefaultFramebuffer();
    R_RevertSettings();
}
