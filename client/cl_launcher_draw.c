/*
 * cl_launcher_draw.c - sculpted dark-glass surfaces, pixel-snapped rounded geometry, gradients, elevation shadows,
 * toggles, progress bars and crisp UI icons shared by the launcher (cl_launcher.c) and install chooser (cl_setup.c).
 * Engine code: it names no game rule or asset path.
 */
#include "client.h"
#include "client/cl_launcher.h"

#define LD_SHADE_BANDS 24   // bands; vertical/horizontal fades drawn as pixel-snapped strips so steps never stripe
#define LD_GRAD_BANDS 10    // bands; interior vertical gradient strips for sculpted buttons and elevated panels
#define LD_SHADOW_LAYERS 4  // layers; concentric soft drop-shadow passes under cards, dialogs and primary buttons
#define LD_R_BTN SETUP_PX(5)  // FDF units; corner radius of pills, edition tiles and primary buttons
#define LD_R_CARD SETUP_PX(6) // FDF units; corner radius of glass cards and modal dialogs (nests hero art cleanly)

/* The palette: text, secondary text, disabled text, attention (an update, a problem worth a look) and errors. */
color32_t const SETUP_YELLOW = { 255, 206, 74, 255 }, SETUP_WHITE = { 244, 246, 250, 255 };
color32_t const SETUP_GREY = { 148, 155, 168, 255 }, SETUP_OFF = { 90, 95, 104, 255 };
color32_t const SETUP_RED = { 255, 106, 92, 255 };
/* The surfaces: title bar, obsidian glass cards, recessed wells, subtle glass borders, pills and edition tiles. */
color32_t const SETUP_BAR = { 11, 13, 17, 255 }, SETUP_PAGE = { 18, 20, 26, 255 };
static color32_t const LD_CARD_TOP = { 22, 25, 34, 224 }, LD_CARD_BOT = { 13, 15, 22, 236 };
static color32_t const LD_DLG_TOP = { 25, 29, 39, 248 }, LD_DLG_BOT = { 16, 18, 25, 252 };
static color32_t const LD_WELL = { 12, 14, 20, 236 }, LD_BORDER = { 62, 69, 86, 220 };
static color32_t const LD_RAISED_TOP = { 42, 47, 59, 230 }, LD_RAISED_BOT = { 30, 34, 44, 236 };
static color32_t const LD_RAISED_HOV = { 56, 63, 78, 244 }, LD_PILL_TEXT = { 220, 225, 234, 255 };
static color32_t const LD_GHOST_HOVER = { 255, 255, 255, 22 };
static color32_t const LD_ROW = { 18, 21, 28, 204 }, LD_ROW_HOVER = { 31, 35, 46, 228 };
static color32_t const LD_ROW_TOP = { 41, 47, 61, 238 }, LD_ROW_BOT = { 29, 34, 45, 244 };
static color32_t const LD_FOCUS = { 196, 224, 255, 255 };

/* Linear RGBA interpolation between a and b at t in [0, 1]. */
color32_t CL_SetupMix(color32_t a, color32_t b, float t) {
    t = MAX(0.0f, MIN(1.0f, t));
    color32_t out;
    for (int i = 0; i < 4; i++) (&out.r)[i] = (uint8_t)roundf((&a.r)[i] + ((&b.r)[i] - (&a.r)[i]) * t);
    return out;
}

/* Scale RGB channels by factor (lighting/bevel shading) and assign alpha. */
color32_t CL_SetupScale(color32_t c, float factor, uint8_t alpha) {
    for (int i = 0; i < 3; i++) (&c.r)[i] = (uint8_t)MIN(255.0f, MAX(0.0f, roundf((&c.r)[i] * factor)));
    return c.a = alpha, c;
}

void CL_SetupFill(float x, float y, float w, float h, color32_t color) {
    re.DrawFill(&(rect_t){ x, y, w, h }, color);
}

void CL_SetupFrame(rect_t const *r, float t, color32_t color) {
    CL_SetupFill(r->x, r->y, r->w, t, color);
    CL_SetupFill(r->x, r->y + r->h - t, r->w, t, color);
    CL_SetupFill(r->x, r->y, t, r->h, color);
    CL_SetupFill(r->x + r->w - t, r->y, t, r->h, color);
}

/* Horizontal inset of a circle arc of radius n pixels at scanline i (0 at outer edge). */
static float LD_RoundInset(int n, int i) {
    float const dy = n - i - 0.5f;
    return (float)n - sqrtf(MAX(0.0f, (float)(n * n) - dy * dy));
}

/* Rounded filled rectangle with optional square left/right join edges (for split buttons like Play + Settings). */
static void LD_RoundFillJoin(rect_t const *r, float radius, color32_t color, bool join_l, bool join_r) {
    float const px = look.px > 0 ? look.px : SETUP_PX(1);
    int const n = (int)roundf(MIN(radius, MIN(r->w, r->h) * 0.5f) / px);
    if (n <= 1 || !color.a) { CL_SetupFill(r->x, r->y, r->w, r->h, color); return; }
    float const y0 = roundf(r->y / px) * px, y1 = roundf((r->y + r->h) / px) * px, mid = y1 - y0 - 2 * n * px;
    if (mid > 0) CL_SetupFill(r->x, y0 + n * px, r->w, mid, color);
    for (int i = 0; i < n; i++) {
        float const ins = LD_RoundInset(n, i) * px, il = join_l ? 0 : ins, ir = join_r ? 0 : ins;
        CL_SetupFill(r->x + il, y0 + i * px, r->w - il - ir, px, color);
        CL_SetupFill(r->x + il, y1 - (i + 1) * px, r->w - il - ir, px, color);
    }
}

void CL_SetupRoundFill(rect_t const *r, float radius, color32_t color) {
    LD_RoundFillJoin(r, radius, color, false, false);
}

/* Rounded outline of thickness t; straight edges stop at the corner arcs, which follow the circle scanlines. */
void CL_SetupRoundFrame(rect_t const *r, float radius, float t, color32_t color) {
    float const px = look.px > 0 ? look.px : SETUP_PX(1);
    int const n = (int)roundf(MIN(radius, MIN(r->w, r->h) * 0.5f) / px);
    if (n <= 1 || !color.a) { CL_SetupFrame(r, t, color); return; }
    float const y0 = roundf(r->y / px) * px, y1 = roundf((r->y + r->h) / px) * px, rad = n * px;
    CL_SetupFill(r->x + rad, y0, r->w - 2 * rad, t, color);
    CL_SetupFill(r->x + rad, y1 - t, r->w - 2 * rad, t, color);
    CL_SetupFill(r->x, y0 + rad, t, y1 - y0 - 2 * rad, color);
    CL_SetupFill(r->x + r->w - t, y0 + rad, t, y1 - y0 - 2 * rad, color);
    for (int i = 0; i < n; i++) {
        float const ins = LD_RoundInset(n, i) * px;
        float const nxt = i + 1 < n ? LD_RoundInset(n, i + 1) * px : 0;
        float const sw = MAX(t, ins - nxt + px * 0.5f);
        CL_SetupFill(r->x + ins, y0 + i * px, sw, px, color);
        CL_SetupFill(r->x + r->w - ins - sw, y0 + i * px, sw, px, color);
        CL_SetupFill(r->x + ins, y1 - (i + 1) * px, sw, px, color);
        CL_SetupFill(r->x + r->w - ins - sw, y1 - (i + 1) * px, sw, px, color);
    }
}

/* Rounded vertical gradient with optional square join edges so Play and Settings form one seamless split button. */
static void LD_GradFillJoin(rect_t const *r, float radius, color32_t top, color32_t bot, bool join_l, bool join_r) {
    float const px = look.px > 0 ? look.px : SETUP_PX(1);
    int const n = (int)roundf(MIN(radius, MIN(r->w, r->h) * 0.5f) / px);
    float const y0 = roundf(r->y / px) * px, y1 = roundf((r->y + r->h) / px) * px, h = MAX(px, y1 - y0);
    float const my0 = y0 + n * px, my1 = y1 - n * px;
    for (int i = 0; i < n; i++) {
        float const ins = LD_RoundInset(n, i) * px, il = join_l ? 0 : ins, ir = join_r ? 0 : ins;
        float const ty = (i + 0.5f) * px / h;
        CL_SetupFill(r->x + il, y0 + i * px, r->w - il - ir, px, CL_SetupMix(top, bot, ty));
        CL_SetupFill(r->x + il, y1 - (i + 1) * px, r->w - il - ir, px, CL_SetupMix(top, bot, 1.0f - ty));
    }
    if (my1 <= my0) return;
    for (int b = 0; b < LD_GRAD_BANDS; b++) {
        float const s0 = roundf((my0 + (my1 - my0) * b / LD_GRAD_BANDS) / px) * px;
        float const s1 = roundf((my0 + (my1 - my0) * (b + 1) / LD_GRAD_BANDS) / px) * px;
        if (s1 > s0) CL_SetupFill(r->x, s0, r->w, s1 - s0, CL_SetupMix(top, bot, ((s0 + s1) * 0.5f - y0) / h));
    }
}

void CL_SetupGradFill(rect_t const *r, float radius, color32_t top, color32_t bot) {
    LD_GradFillJoin(r, radius, top, bot, false, false);
}

/* Soft multi-layer ambient drop shadow offset slightly downward beneath an elevated card, dialog or primary button. */
void CL_SetupShadow(rect_t const *r, float radius, float spread, uint8_t alpha) {
    for (int i = LD_SHADOW_LAYERS - 1; i >= 0; i--) {
        float const f = (float)(i + 1) / LD_SHADOW_LAYERS, ex = spread * f, oy = spread * 0.32f * f;
        uint8_t const a = (uint8_t)roundf(alpha * (1.0f - 0.72f * f) / LD_SHADOW_LAYERS);
        CL_SetupRoundFill(&(rect_t){ r->x - ex, r->y - ex * 0.45f + oy, r->w + 2 * ex, r->h + 1.45f * ex },
                          radius + ex * 0.5f, (color32_t){ 0, 0, 0, a });
    }
}

/* Pill toggle switch (36 by 20 reference pixels) drawn beside a boolean setting's value text. */
void CL_SetupToggle(float x, float y, bool on, color32_t accent) {
    float const w = SETUP_PX(36), h = SETUP_PX(20), pad = SETUP_PX(3), knob = h - 2 * pad;
    rect_t const track = { x, y, w, h };
    if (on) CL_SetupGradFill(&track, h * 0.5f, CL_SetupScale(accent, 1.14f, 255), CL_SetupScale(accent, 0.82f, 255));
    else CL_SetupRoundFill(&track, h * 0.5f, (color32_t){ 36, 40, 50, 255 });
    CL_SetupRoundFrame(&track, h * 0.5f, look.px, on ? CL_SetupScale(accent, 1.35f, 185) : LD_BORDER);
    rect_t const thumb = { on ? x + w - pad - knob : x + pad, y + pad, knob, knob };
    CL_SetupRoundFill(&(rect_t){ thumb.x, thumb.y + look.px, thumb.w, thumb.h }, knob * 0.5f, (color32_t){ 0, 0, 0, 80 });
    CL_SetupRoundFill(&thumb, knob * 0.5f, on ? SETUP_WHITE : (color32_t){ 176, 183, 196, 255 });
}

/* Rounded progress bar with an animated light sheen across the completed portion. */
void CL_SetupProgressBar(rect_t const *r, float progress, color32_t accent, uint32_t time_ms) {
    float const rad = r->h * 0.5f, fill_w = r->w * MAX(0.0f, MIN(1.0f, progress));
    CL_SetupRoundFill(r, rad, (color32_t){ 28, 32, 42, 240 });
    CL_SetupRoundFrame(r, rad, look.px, (color32_t){ 255, 255, 255, 20 });
    if (fill_w < r->h * 0.5f) return;
    rect_t const bar = { r->x, r->y, fill_w, r->h };
    CL_SetupGradFill(&bar, rad, CL_SetupScale(accent, 1.25f, 255), CL_SetupScale(accent, 0.85f, 255));
    float const phase = (float)(time_ms % 1400) / 1400.0f, sw = MIN(fill_w * 0.45f, SETUP_PX(48));
    float const sx = r->x + (fill_w - sw) * phase;
    CL_SetupShadeH(&(rect_t){ sx, r->y + look.px, sw * 0.5f, r->h - 2 * look.px }, SETUP_WHITE, 0.0f, 0.32f);
    CL_SetupShadeH(&(rect_t){ sx + sw * 0.5f, r->y + look.px, sw * 0.5f, r->h - 2 * look.px }, SETUP_WHITE, 0.32f, 0.0f);
}

/* Crisp geometric icons drawn in FDF coordinates so pills, Play and status indicators read at a glance. */
void CL_SetupIcon(launcherIcon_t icon, float cx, float cy, float size, color32_t color) {
    float const t = MAX(look.px, SETUP_PX(1.4f)), h = size * 0.5f;
    switch (icon) {
    case LUI_ICON_PLAY: {
        int const cols = MAX(5, (int)roundf(size * 0.85f / MAX(look.px, SETUP_PX(1))));
        float const x0 = cx - size * 0.36f, w = size * 0.82f;
        for (int i = 0; i < cols; i++) {
            float const f = (i + 0.5f) / cols, sh = size * (1.0f - f);
            CL_SetupFill(x0 + w * i / cols, cy - sh * 0.5f, w / cols + look.px * 0.35f, sh, color);
        }
        break;
    }
    case LUI_ICON_SLIDERS: {
        static float const kx[3] = { -0.18f, 0.22f, -0.06f };
        for (int i = -1; i <= 1; i++) {
            float const y = cy + i * size * 0.34f;
            CL_SetupFill(cx - h, y - t * 0.5f, size, t, (color32_t){ color.r, color.g, color.b, (uint8_t)(color.a * 0.65f) });
            CL_SetupRoundFill(&(rect_t){ cx + kx[i + 1] * size - SETUP_PX(2.2f), y - SETUP_PX(2.2f), SETUP_PX(4.4f),
                                         SETUP_PX(4.4f) }, SETUP_PX(2.2f), color);
        }
        break;
    }
    case LUI_ICON_EDITOR: {
        float const g = SETUP_PX(2), cell = (size - g) * 0.5f;
        for (int i = 0; i < 4; i++)
            CL_SetupRoundFill(&(rect_t){ cx - h + (i & 1) * (cell + g), cy - h + (i >> 1) * (cell + g), cell, cell },
                              SETUP_PX(1.2f), i == 3 ? CL_SkinLiveAccent() : color);
        break;
    }
    case LUI_ICON_FOLDER:
        CL_SetupRoundFill(&(rect_t){ cx - h, cy - h * 0.72f, size * 0.46f, size * 0.28f }, SETUP_PX(1.2f), color);
        CL_SetupRoundFill(&(rect_t){ cx - h, cy - h * 0.44f, size, size * 0.76f }, SETUP_PX(1.8f), color);
        CL_SetupFill(cx - h + t, cy - h * 0.14f, size - 2 * t, size * 0.38f, (color32_t){ 18, 21, 28, 130 });
        break;
    case LUI_ICON_LINK:
        CL_SetupFill(cx - h, cy - h * 0.35f, t, size * 0.85f, color);
        CL_SetupFill(cx - h, cy + h - t, size * 0.85f, t, color);
        CL_SetupFill(cx - h, cy - h * 0.35f, size * 0.35f, t, color);
        CL_SetupFill(cx + h * 0.85f - t, cy + h * 0.15f, t, h * 0.85f, color);
        CL_SetupFill(cx + h * 0.15f, cy - h, h * 0.85f, t, color);
        CL_SetupFill(cx + h - t, cy - h, t, h * 0.85f, color);
        for (int i = 0; i < 6; i++) {
            float const f = (float)i / 5.0f;
            CL_SetupFill(cx - h * 0.1f + f * h * 0.9f, cy + h * 0.1f - f * h * 0.9f, t, t, color);
        }
        break;
    case LUI_ICON_PIP:
        CL_SetupRoundFill(&(rect_t){ cx - size, cy - size, size * 2, size * 2 }, size,
                          (color32_t){ color.r, color.g, color.b, (uint8_t)(color.a * 0.28f) });
        CL_SetupRoundFill(&(rect_t){ cx - h, cy - h, size, size }, h, color);
        break;
    case LUI_ICON_AUDIO_ON:
    case LUI_ICON_AUDIO_OFF: {
        /* Speaker body + flared cone on the left, paired with curved sound waves (on) or a clear red X (off) so
         * muted vs unmuted reads by both silhouette and contrast. */
        float const bx = cx - h, bh = size * 0.34f, bw = size * 0.24f;
        float const x0 = bx + bw * 0.85f, cw = size * 0.28f;
        int const cols = MAX(5, (int)roundf(cw / MAX(look.px, SETUP_PX(0.8f))));
        CL_SetupFill(bx, cy - bh * 0.5f, bw, bh, color);
        for (int i = 0; i < cols; i++) {
            float const f = (i + 0.5f) / cols, sh = bh + (size * 0.78f - bh) * f;
            CL_SetupFill(x0 + cw * i / cols, cy - sh * 0.5f, cw / cols + look.px * 0.35f, sh, color);
        }
        if (icon == LUI_ICON_AUDIO_ON) {
            float const ox = x0 + cw * 0.85f, r1 = size * 0.22f, r2 = size * 0.42f;
            for (int i = 0; i < 7; i++) {
                float const a = -0.82f + 1.64f * i / 6.0f;
                CL_SetupFill(ox + cosf(a) * r1 - t * 0.5f, cy + sinf(a) * r1 - t * 0.5f, t, t, color);
            }
            for (int i = 0; i < 11; i++) {
                float const a = -0.92f + 1.84f * i / 10.0f;
                CL_SetupFill(ox + cosf(a) * r2 - t * 0.5f, cy + sinf(a) * r2 - t * 0.5f, t, t, color);
            }
        } else {
            float const xc = cx + size * 0.28f, xs = size * 0.19f;
            color32_t const slash = CL_SetupMix(SETUP_RED, SETUP_WHITE, 0.12f);
            for (int i = 0; i < 9; i++) {
                float const d = -xs + 2.0f * xs * i / 8.0f;
                CL_SetupFill(xc + d - t * 0.55f, cy + d - t * 0.55f, t * 1.1f, t * 1.1f, slash);
                CL_SetupFill(xc - d - t * 0.55f, cy + d - t * 0.55f, t * 1.1f, t * 1.1f, slash);
            }
        }
        break;
    }
    }
}

/* Elevated surfaces: a modal dialog with a glowing accent crown, a translucent obsidian glass card, or a recessed well. */
void CL_SetupPanel(rect_t const *r, int panel) {
    if (panel == PANEL_BOX) {
        CL_SetupRoundFill(r, SETUP_PX(6), LD_WELL);
        CL_SetupShade(&(rect_t){ r->x + look.px, r->y + look.px, r->w - 2 * look.px, SETUP_PX(10) },
                      (color32_t){ 0, 0, 0, 255 }, 0.35f, 0.0f);
        CL_SetupRoundFrame(r, SETUP_PX(6), look.px, (color32_t){ 48, 54, 66, 220 });
        return;
    }
    bool const dlg = panel == PANEL_DIALOG;
    color32_t const accent = CL_SkinLiveAccent();
    CL_SetupShadow(r, LD_R_CARD, SETUP_PX(dlg ? 24 : 18), dlg ? 155 : 125);
    CL_SetupGradFill(r, LD_R_CARD, dlg ? LD_DLG_TOP : LD_CARD_TOP, dlg ? LD_DLG_BOT : LD_CARD_BOT);
    CL_SetupRoundFrame(r, LD_R_CARD, look.px, dlg ? LD_BORDER : (color32_t){ 255, 255, 255, 26 });
    CL_SetupFill(r->x + LD_R_CARD, r->y + look.px, r->w - 2 * LD_R_CARD, look.px, (color32_t){ 255, 255, 255, 34 });
    if (dlg) {
        CL_SetupFill(r->x + LD_R_CARD, r->y, r->w - 2 * LD_R_CARD, SETUP_PX(2), accent);
        CL_SetupShade(&(rect_t){ r->x + look.px, r->y + SETUP_PX(2), r->w - 2 * look.px, SETUP_PX(36) }, accent, 0.14f, 0.0f);
    }
}

/* A vertical shade over r, from alpha a0 at the top to a1 at its foot, in pixel-snapped bands so strips never stripe. */
void CL_SetupShade(rect_t const *r, color32_t color, float a0, float a1) {
    float const px = look.px > 0 ? look.px : SETUP_PX(1);
    for (int i = 0; i < LD_SHADE_BANDS; i++) {
        float const t = (i + 0.5f) / LD_SHADE_BANDS;
        float const y0 = roundf((r->y + r->h * i / LD_SHADE_BANDS) / px) * px;
        float const y1 = roundf((r->y + r->h * (i + 1) / LD_SHADE_BANDS) / px) * px;
        color.a = (uint8_t)roundf(255 * (a0 + (a1 - a0) * t));
        if (y1 > y0) CL_SetupFill(r->x, y0, r->w, y1 - y0, color);
    }
}

/* A horizontal shade over r, from alpha a0 at the left edge to a1 at the right, in pixel-snapped columns. */
void CL_SetupShadeH(rect_t const *r, color32_t color, float a0, float a1) {
    float const px = look.px > 0 ? look.px : SETUP_PX(1);
    for (int i = 0; i < LD_SHADE_BANDS; i++) {
        float const t = (i + 0.5f) / LD_SHADE_BANDS;
        float const x0 = roundf((r->x + r->w * i / LD_SHADE_BANDS) / px) * px;
        float const x1 = roundf((r->x + r->w * (i + 1) / LD_SHADE_BANDS) / px) * px;
        color.a = (uint8_t)roundf(255 * (a0 + (a1 - a0) * t));
        if (x1 > x0) CL_SetupFill(x0, r->y, x1 - x0, r->h, color);
    }
}

/* The keyboard and controller focus: a two-pixel rounded ring just inside the control, in light blue. */
static void LD_FocusRing(rect_t const *r) {
    float const o = SETUP_PX(2);
    CL_SetupRoundFrame(&(rect_t){ r->x + o, r->y + o, r->w - 2 * o, r->h - 2 * o }, SETUP_PX(4), SETUP_PX(2), LD_FOCUS);
}

/* A list row's focus (lit with an accent wash and border) or mouse-over. */
void CL_SetupHighlight(rect_t const *r, bool focus) {
    color32_t const accent = CL_SkinLiveAccent();
    CL_SetupRoundFill(r, SETUP_PX(5), focus ? (color32_t){ accent.r, accent.g, accent.b, 46 } : LD_GHOST_HOVER);
    if (focus) CL_SetupRoundFrame(r, SETUP_PX(5), look.px, CL_SetupMix(accent, LD_FOCUS, 0.55f));
}

/* A sculpted control with continuous hover (0..1) and press (0..1) animation values. Disabled controls keep SETUP_OFF
 * text and still draw the keyboard/controller focus ring so navigation never loses its place. */
void CL_SetupButtonEx(rect_t const *r, cstring_t label, uint32_t state, float hover, float press) {
    bool const on = state & SB_ON, big = state & SB_BIG, row = state & SB_SEGMENT, acc = state & SB_ACCENT;
    bool const jl = (state & SB_JOIN_L) != 0, jr = (state & SB_JOIN_R) != 0;
    bool const ghost = (state & SB_GHOST) != 0;
    float const h = on ? MAX(0.0f, MIN(1.0f, hover)) : 0.0f, p = on ? MAX(0.0f, MIN(1.0f, press)) : 0.0f;
    font_t const *font = big ? look.title : ghost ? look.small : row ? look.body : look.heading;
    float const inset = row ? SETUP_PX(16) : 0;
    float const ty = r->y + r->h * 0.5f - CL_SetupLineMid(font) + p * SETUP_PX(1);
    color32_t const accent = CL_SkinLiveAccent();
    color32_t text = on ? SETUP_WHITE : SETUP_OFF;

    if (big || acc) {
        float const hl = jl ? 0 : LD_R_BTN, hr = jr ? 0 : LD_R_BTN;
        if (!on) {
            LD_RoundFillJoin(r, LD_R_BTN, LD_RAISED_BOT, jl, jr);
            CL_SetupRoundFrame(r, LD_R_BTN, look.px, (color32_t){ 255, 255, 255, 16 });
        } else {
            bool const dark = (state & SB_DARK) != 0;
            float const lift = (dark ? 0.88f : 1.0f) + 0.16f * h - 0.12f * p;
            if (big && !dark) {
                for (int i = 0; i < 3; i++) {
                    float const ex = SETUP_PX(3 + 4 * i);
                    uint8_t const ga = (uint8_t)roundf((26 + 32 * h) * (1.0f - i * 0.3f));
                    CL_SetupRoundFill(&(rect_t){ r->x - ex, r->y - ex * 0.5f + SETUP_PX(3), r->w + 2 * ex,
                                                 r->h + ex * 1.3f }, LD_R_BTN + ex * 0.5f,
                                      (color32_t){ accent.r, accent.g, accent.b, ga });
                }
            }
            LD_GradFillJoin(r, LD_R_BTN, CL_SetupScale(accent, 1.20f * lift, 255),
                            CL_SetupScale(accent, 0.78f * lift, 255), jl, jr);
            if (big && !dark && h > 0.02f) {
                float const sw = r->w * 0.42f, sx = r->x + (r->w - sw) * (0.15f + 0.7f * h);
                CL_SetupShadeH(&(rect_t){ sx, r->y + look.px, sw * 0.5f, r->h - 2 * look.px }, SETUP_WHITE, 0.0f, 0.14f * h);
                CL_SetupShadeH(&(rect_t){ sx + sw * 0.5f, r->y + look.px, sw * 0.5f, r->h - 2 * look.px }, SETUP_WHITE, 0.14f * h, 0.0f);
            }
            CL_SetupFill(r->x + hl, r->y + look.px, r->w - hl - hr, look.px,
                         (color32_t){ 255, 255, 255, (uint8_t)(72 + 46 * h) });
            CL_SetupFill(r->x + hl, r->y + r->h - look.px, r->w - hl - hr, look.px, (color32_t){ 0, 0, 0, 95 });
            if (dark) {
                CL_SetupFill(r->x, r->y + SETUP_PX(6), look.px, r->h - SETUP_PX(12), (color32_t){ 0, 0, 0, 110 });
                CL_SetupFill(r->x + look.px, r->y + SETUP_PX(6), look.px, r->h - SETUP_PX(12),
                             (color32_t){ 255, 255, 255, 30 });
            }
        }
    } else if (row) {
        if (state & SB_DOWN) {
            CL_SetupGradFill(r, LD_R_BTN, LD_ROW_TOP, LD_ROW_BOT);
            CL_SetupShadeH(&(rect_t){ r->x + SETUP_PX(3), r->y + look.px, r->w * 0.55f, r->h - 2 * look.px }, accent,
                           0.24f + 0.08f * h, 0.0f);
            CL_SetupRoundFrame(r, LD_R_BTN, look.px, CL_SetupScale(accent, 1.18f, 130));
            CL_SetupFill(r->x, r->y + SETUP_PX(4), SETUP_PX(3), r->h - SETUP_PX(8), on ? accent : SETUP_OFF);
        } else {
            CL_SetupRoundFill(r, LD_R_BTN, CL_SetupMix(LD_ROW, LD_ROW_HOVER, h));
            if (h > 0.01f) CL_SetupRoundFrame(r, LD_R_BTN, look.px, (color32_t){ 255, 255, 255, (uint8_t)(38 * h) });
            if (on) text = CL_SetupMix(SETUP_GREY, SETUP_WHITE, h);
        }
    } else if (ghost) {
        if (h > 0.01f) {
            CL_SetupRoundFill(r, SETUP_PX(4), (color32_t){ 255, 255, 255, (uint8_t)(24 * h) });
            CL_SetupRoundFrame(r, SETUP_PX(4), look.px, (color32_t){ 255, 255, 255, (uint8_t)(42 * h) });
        }
        if (on) text = CL_SetupMix(SETUP_GREY, SETUP_WHITE, h);
    } else {
        CL_SetupGradFill(r, LD_R_BTN, CL_SetupMix(LD_RAISED_TOP, LD_RAISED_HOV, h),
                         CL_SetupMix(LD_RAISED_BOT, LD_RAISED_TOP, h));
        CL_SetupRoundFrame(r, LD_R_BTN, look.px,
                           CL_SetupMix((color32_t){ 255, 255, 255, 26 }, CL_SetupScale(accent, 1.32f, 170), h * 0.75f));
        CL_SetupFill(r->x + LD_R_BTN, r->y + look.px, r->w - 2 * LD_R_BTN, look.px,
                     (color32_t){ 255, 255, 255, (uint8_t)(30 + 28 * h) });
        if (on) text = CL_SetupMix(LD_PILL_TEXT, SETUP_WHITE, h);
    }
    if (state & SB_FOCUS) LD_FocusRing(r);
    if (label && *label)
        CL_SetupText(&(setupText_t){ font, label, r->x + inset, ty, r->w - inset, text,
                                     row ? FONT_JUSTIFYLEFT : FONT_JUSTIFYCENTER, false, big || acc });
}

void CL_SetupButton(rect_t const *r, cstring_t label, uint32_t state) {
    CL_SetupButtonEx(r, label, state, (state & SB_HOVER) ? 1.0f : 0.0f, 0.0f);
}

/* A floating rounded tooltip naming an icon-only control (Play's settings, window controls), kept inside the window. */
void CL_SetupTip(rect_t const *r, cstring_t text, bool above) {
    float const w = CL_SetupWidth(look.small, text) + SETUP_PX(18), h = SETUP_PX(26);
    float const x = MAX(SETUP_PX(6), MIN(look.wf - w - SETUP_PX(6), r->x + (r->w - w) / 2));
    float const y = above ? r->y - h - SETUP_PX(8) : r->y + r->h + SETUP_PX(6);
    rect_t const box = { x, y, w, h };
    CL_SetupShadow(&box, SETUP_PX(4), SETUP_PX(8), 115);
    CL_SetupRoundFill(&box, SETUP_PX(4), (color32_t){ 17, 20, 28, 248 });
    CL_SetupRoundFrame(&box, SETUP_PX(4), look.px, (color32_t){ 74, 82, 98, 220 });
    CL_SetupText(&(setupText_t){ look.small, text, x, y + h * 0.5f - CL_SetupLineMid(look.small), w, SETUP_WHITE,
                                 FONT_JUSTIFYCENTER });
}

/* An accent-tinted capsule eyebrow tag ("OPEN WORK WORK 0.4.1" or "WHAT'S NEW"); returns the y under it. */
float CL_SetupBadge(cstring_t text, float x, float y) {
    float const h = SETUP_PX(22), w = CL_SetupWidth(look.label, text) + SETUP_PX(18);
    color32_t const acc = CL_SkinLiveAccent();
    rect_t const r = { x, y, w, h };
    CL_SetupRoundFill(&r, SETUP_PX(4), (color32_t){ acc.r, acc.g, acc.b, 46 });
    CL_SetupRoundFrame(&r, SETUP_PX(4), look.px, CL_SetupScale(acc, 1.35f, 165));
    CL_SetupText(&(setupText_t){ look.label, text, x, y + h * 0.5f - CL_SetupLineMid(look.label), w,
                                 CL_SetupMix(acc, SETUP_WHITE, 0.65f), FONT_JUSTIFYCENTER });
    return y + h + SETUP_PX(12);
}

/* One title-bar window control's mark (0=close, 1=maximize/restore, 2=minimize). */
void CL_SetupWindowMark(int wc, rect_t const *r, color32_t color) {
    float const s = SETUP_PX(10), t = MAX(look.px, SETUP_PX(1.1f)), cx = r->x + r->w / 2, cy = r->y + r->h / 2;
    if (wc == 2) CL_SetupFill(cx - s / 2, cy, s, t, color);
    else if (wc == 1 && re.GetWindowState() == WINDOW_MAXIMIZED) {
        CL_SetupFill(cx - s / 2 + 2 * t, cy - s / 2 - 2 * t, s - 2 * t, t, color);
        CL_SetupFill(cx + s / 2, cy - s / 2 - 2 * t, t, s - 2 * t, color);
        CL_SetupFrame(&(rect_t){ cx - s / 2, cy - s / 2 + t, s - 2 * t, s - 2 * t }, t, color);
    } else if (wc == 1) CL_SetupFrame(&(rect_t){ cx - s / 2, cy - s / 2, s, s }, t, color);
    else
        for (int i = 0; i < 20; i++) {
            float const d = s * i / 19.0f - s / 2;
            CL_SetupFill(cx + d - t * 0.55f, cy + d - t * 0.55f, t * 1.1f, t * 1.1f, color);
            CL_SetupFill(cx - d - t * 0.55f, cy + d - t * 0.55f, t * 1.1f, t * 1.1f, color);
        }
}

/* The title bar: sleek obsidian chrome with app emblem, title, drag handle and animated window controls. */
void CL_SetupTitleBar(launcherTitleBar_t const *tb) {
    float const W = tb->w, bar_h = tb->bar_h, art_w = tb->art_w, wc_w = tb->wc_w;
    float const k = 1.0f / look.px, icon_s = SETUP_PX(24);
    color32_t const accent = CL_SkinLiveAccent();
    CL_SetupFill(0, 0, W, bar_h, (color32_t){ 10, 12, 16, 244 });
    CL_SetupFill(0, bar_h - look.px, W, look.px, (color32_t){ 255, 255, 255, 18 });
    CL_SetupShadeH(&(rect_t){ 0, bar_h - look.px, art_w * 1.35f, look.px }, accent, 0.72f, 0.0f);

    float tx = SETUP_PX(12);
    if (tb->emblem) {
        rect_t const er = { tx, (bar_h - icon_s) * 0.5f, icon_s, icon_s };
        re.DrawImageEx(&(drawImage_t){ .texture = tb->emblem, .shader = SHADER_UI, .screen = er, .uv = { 0, 0, 1, 1 },
                                       .color = { 255, 255, 255, 255 } });
        tx += icon_s + SETUP_PX(9);
    } else {
        CL_SetupIcon(LUI_ICON_PIP, tx + SETUP_PX(5), bar_h * 0.5f, SETUP_PX(6), accent);
        tx += SETUP_PX(18);
    }
    CL_SetupText(&(setupText_t){ look.heading, "Open Work Work", tx, bar_h * 0.5f - CL_SetupLineMid(look.heading),
                                 SETUP_PX(220), (color32_t){ 214, 220, 232, 255 }, FONT_JUSTIFYLEFT, false, true });

    for (int wc = 0; wc < 3; wc++) {
        rect_t const r = tb->wrects[wc] = (rect_t){ W - (wc + 1) * wc_w, 0, wc_w, bar_h };
        float const h = tb->wanim[wc];
        if (h > 0.01f)
            CL_SetupFill(r.x, r.y, r.w, r.h, wc == 0 ? (color32_t){ 220, 38, 38, (uint8_t)(240 * h) }
                                                     : (color32_t){ 255, 255, 255, (uint8_t)(28 * h) });
        CL_SetupWindowMark(wc, &r, CL_SetupMix(SETUP_GREY, SETUP_WHITE, h));
    }
    if (tb->whover >= 0)
        CL_SetupTip(&tb->wrects[tb->whover], tb->whover == 0 ? "Close" : tb->whover == 2 ? "Minimize"
                    : re.GetWindowState() == WINDOW_MAXIMIZED ? "Restore" : "Maximize", false);
    re.SetWindowChrome(&(windowChrome_t){ .drag = { { 0, 0, (W - 3 * wc_w) * k, bar_h * k } }, .num_drag = 1,
                                          .border = (uint32_t)MAX(6.0f, roundf(SETUP_PX(6) * k)) });
}

/* One edition tile in the left column: sculpted card surface, edition crest icon, label and active indicator pip. */
void CL_SetupEditionTile(launcherEditionTile_t const *tile) {
    rect_t const *r = tile->rect;
    bool const enabled = (tile->state & SB_ON) != 0, chosen = (tile->state & SB_DOWN) != 0;
    CL_SetupButtonEx(r, "", tile->state, tile->hover, tile->press);
    float const ix = r->x + SETUP_PX(12), is = SETUP_PX(26), iy = r->y + (r->h - is) * 0.5f;
    float const tx = tile->icon ? ix + is + SETUP_PX(10) : r->x + SETUP_PX(16);
    if (tile->icon) {
        uint8_t const a = enabled ? (chosen ? 255 : (uint8_t)(175 + 80 * tile->hover)) : 85;
        re.DrawImageEx(&(drawImage_t){ .texture = tile->icon, .shader = SHADER_UI, .screen = { ix, iy, is, is },
                                       .uv = { 0, 0, 1, 1 }, .color = { 255, 255, 255, a } });
        CL_SetupFrame(&(rect_t){ ix, iy, is, is }, look.px,
                      chosen ? CL_SetupScale(CL_SkinLiveAccent(), 1.3f, 190) : (color32_t){ 255, 255, 255, 36 });
    }
    color32_t const tcol = !enabled ? SETUP_OFF : chosen ? SETUP_WHITE
                         : CL_SetupMix(SETUP_GREY, SETUP_WHITE, tile->hover);
    float const ty = r->y + r->h * 0.5f - CL_SetupLineMid(look.body) + tile->press * SETUP_PX(1);
    CL_SetupText(&(setupText_t){ look.body, tile->label, tx, ty, r->x + r->w - tx - SETUP_PX(22), tcol,
                                 FONT_JUSTIFYLEFT, false, chosen });
    if (chosen && enabled)
        CL_SetupIcon(LUI_ICON_PIP, r->x + r->w - SETUP_PX(14), r->y + r->h * 0.5f, SETUP_PX(5), CL_SkinLiveAccent());
}

/* A glass action pill with an optional leading or trailing geometric icon; writes out_rect and returns its right edge. */
float CL_SetupPillIcon(launcherPill_t const *pill) {
    float const pad = SETUP_PX(16), iw = pill->has_icon ? SETUP_PX(20) : 0;
    float const lw = CL_SetupWidth(look.heading, pill->label), w = lw + 2 * pad + iw, h = SETUP_PX(36);
    rect_t const r = *pill->out_rect = (rect_t){ pill->x, pill->y, w, h };
    CL_SetupButtonEx(&r, "", pill->state, pill->hover, pill->press);
    bool const on = (pill->state & SB_ON) != 0;
    color32_t const tc = !on ? SETUP_OFF : CL_SetupMix((color32_t){ 220, 225, 234, 255 }, SETUP_WHITE, pill->hover);
    float const ty = pill->y + h * 0.5f - CL_SetupLineMid(look.heading) + pill->press * SETUP_PX(1);
    float const tx = pill->has_icon && !pill->icon_right ? pill->x + pad + iw : pill->x + pad;
    CL_SetupText(&(setupText_t){ look.heading, pill->label, tx, ty, lw + SETUP_PX(4), tc, FONT_JUSTIFYLEFT });
    if (pill->has_icon) {
        float const icx = pill->icon_right ? pill->x + w - pad - SETUP_PX(5) : pill->x + pad + SETUP_PX(6);
        CL_SetupIcon(pill->icon, icx, pill->y + h * 0.5f + pill->press * SETUP_PX(1), SETUP_PX(12), tc);
    }
    return pill->x + w;
}

/* 1-click mute/unmute icon pill beside Change Folder, matching the 36 px utility-bar pills; returns its right edge. */
float CL_SetupMuteButton(launcherMuteButton_t const *mb) {
    float const s = SETUP_PX(36);
    *mb->out_rect = (rect_t){ mb->x, mb->y, s, s };
    CL_SetupButtonEx(mb->out_rect, "", mb->state, mb->hover, mb->press);
    color32_t const col = mb->unmuted ? CL_SetupMix((color32_t){ 220, 225, 234, 255 }, SETUP_WHITE, mb->hover)
                                      : CL_SetupMix(SETUP_GREY, SETUP_WHITE, mb->hover * 0.55f);
    CL_SetupIcon(mb->unmuted ? LUI_ICON_AUDIO_ON : LUI_ICON_AUDIO_OFF, mb->x + s * 0.5f,
                 mb->y + s * 0.5f + mb->press * SETUP_PX(1), SETUP_PX(16), col);
    return mb->x + s;
}

/* The Settings modal dialog: toggle rows with pill switches, explanatory note and accent Done button. */
void CL_SetupSettingsModal(launcherSettingsDraw_t const *sd) {
    float const row_h = 0.040f, dh = 0.24f + sd->num_rows * row_h;
    rect_t const dialog = *sd->dialog = (rect_t){ sd->w / 2 - 0.24f, (0.6f - dh) * 0.5f + SETUP_PX(12), 0.48f, dh };
    float const x = dialog.x + 0.036f, w = dialog.w - 0.072f;
    float y = dialog.y + 0.036f;
    color32_t const accent = CL_SkinLiveAccent();

    CL_SetupPanel(&dialog, PANEL_DIALOG);
    y += CL_SetupText(&(setupText_t){ look.title, "Settings", dialog.x, y, dialog.w, SETUP_WHITE, FONT_JUSTIFYCENTER,
                                      false, true }) + 0.016f;
    CL_SetupFill(x, y - 0.006f, w, look.px, (color32_t){ 255, 255, 255, 18 });
    for (int r = 0; r < sd->num_rows; r++) {
        rect_t const rect = sd->rects[r] = (rect_t){ x, y + r * row_h, w, row_h - 0.006f };
        CL_SetupRoundFill(&rect, SETUP_PX(5),
                          CL_SetupMix((color32_t){ 22, 25, 33, 185 }, (color32_t){ 34, 39, 51, 225 }, sd->anim[r]));
        if (sd->focus == r) CL_SetupHighlight(&rect, true);
        else CL_SetupRoundFrame(&rect, SETUP_PX(5), look.px, (color32_t){ 255, 255, 255, (uint8_t)(16 + 24 * sd->anim[r]) });
        float const cy = rect.y + rect.h * 0.5f;
        CL_SetupText(&(setupText_t){ look.body, sd->names[r], rect.x + SETUP_PX(14),
                                     cy - CL_SetupLineMid(look.body), rect.w * 0.58f,
                                     sd->focus == r || sd->hover == r ? SETUP_WHITE : (color32_t){ 214, 220, 232, 255 },
                                     FONT_JUSTIFYLEFT });
        CL_SetupText(&(setupText_t){ look.small, sd->values[r], rect.x, cy - CL_SetupLineMid(look.small),
                                     rect.w - SETUP_PX(58), sd->on[r] ? SETUP_WHITE : SETUP_GREY, FONT_JUSTIFYRIGHT });
        CL_SetupToggle(rect.x + rect.w - SETUP_PX(48), cy - SETUP_PX(10), sd->on[r], accent);
    }
    CL_SetupText(&(setupText_t){ look.small, sd->hint, x, y + sd->num_rows * row_h + 0.012f, w, SETUP_GREY,
                                 FONT_JUSTIFYLEFT, true });
    int const done = sd->num_rows;
    sd->rects[done] = (rect_t){ dialog.x + (dialog.w - 0.14f) / 2, dialog.y + dialog.h - 0.062f, 0.14f, 0.032f };
    CL_SetupButtonEx(&sd->rects[done], sd->done_label,
                     SB_ON | SB_ACCENT | (sd->focus == done ? SB_FOCUS : 0) | (sd->hover == done ? SB_HOVER : 0),
                     sd->anim[done], 0.0f);
}

/* Sculpted atmospheric scrim over the live 3D scene on the right stage, plus its translucent top utility bar. */
void CL_SetupStageScrim(float art_w, float bar_h, float header_h, float W) {
    float const rw = W - art_w;
    color32_t const accent = CL_SkinLiveAccent();
    if (!CL_SkinHasScene()) {
        CL_SetupGradFill(&(rect_t){ art_w, bar_h, rw, 0.6f - bar_h }, 0,
                         (color32_t){ 20, 23, 31, 255 }, (color32_t){ 12, 14, 19, 255 });
    } else {
        CL_SetupShadeH(&(rect_t){ art_w, bar_h, MIN(rw, SETUP_PX(260)), 0.6f - bar_h }, SETUP_BAR, 0.84f, 0.40f);
        if (rw > SETUP_PX(260))
            CL_SetupShadeH(&(rect_t){ art_w + SETUP_PX(260), bar_h, rw - SETUP_PX(260), 0.6f - bar_h },
                           SETUP_BAR, 0.40f, 0.62f);
        CL_SetupShade(&(rect_t){ art_w, bar_h, rw, SETUP_PX(140) }, SETUP_BAR, 0.44f, 0.04f);
        CL_SetupShade(&(rect_t){ art_w, 0.6f - SETUP_PX(290), rw, SETUP_PX(290) }, SETUP_BAR, 0.04f, 0.72f);
    }
    CL_SetupShadeH(&(rect_t){ art_w, bar_h, MIN(rw, SETUP_PX(340)), SETUP_PX(180) }, accent, 0.11f, 0.0f);
    CL_SetupFill(art_w, bar_h, rw, header_h, (color32_t){ 12, 14, 20, 145 });
    CL_SetupFill(art_w, bar_h + header_h - look.px, rw, look.px, (color32_t){ 255, 255, 255, 16 });
}

/* Framed hero artwork nested cleanly inside a rounded glass card with vignette, bottom dissolve and glowing accent crown. */
void CL_SetupCardArt(rect_t const *card, float art_h) {
    color32_t const accent = CL_SkinLiveAccent();
    float const inset = SETUP_PX(8);
    rect_t const band = { card->x + inset, card->y + inset, card->w - 2 * inset, art_h };
    if (CL_SkinHasArt() && CL_SkinArt(&band)) {
        CL_SetupShade(&(rect_t){ band.x, band.y, band.w, SETUP_PX(28) }, (color32_t){ 12, 14, 20, 255 }, 0.36f, 0.0f);
        CL_SetupShadeH(&(rect_t){ band.x, band.y, band.w * 0.34f, band.h }, (color32_t){ 14, 16, 22, 255 }, 0.44f, 0.0f);
        CL_SetupShade(&(rect_t){ band.x, band.y + band.h * 0.28f, band.w, band.h * 0.72f },
                      (color32_t){ 17, 20, 28, 255 }, 0.0f, 0.98f);
        CL_SetupFrame(&band, look.px, (color32_t){ 255, 255, 255, 26 });
        CL_SetupShadeH(&(rect_t){ band.x, band.y + band.h - SETUP_PX(2), band.w, SETUP_PX(2) }, accent, 0.85f, 0.0f);
    }
    CL_SetupFill(card->x + LD_R_CARD, card->y, card->w - 2 * LD_R_CARD, SETUP_PX(2), accent);
}

/* Contextual right-stage update banner: full-width glass bar shown only when an update needs attention or is active. */
void CL_SetupUpdateBanner(launcherUpdateBanner_t const *ub) {
    static color32_t const ok_col = { 62, 214, 152, 255 };
    rect_t const *r = ub->rect;
    color32_t const tone = ub->state == UPDATE_FAILED ? SETUP_RED
                         : ub->state == UPDATE_READY ? ok_col
                         : ub->state == UPDATE_DOWNLOADING ? CL_SkinLiveAccent() : SETUP_YELLOW;
    char fit[288];
    CL_SetupShadow(r, LD_R_CARD, SETUP_PX(12), 100);
    CL_SetupGradFill(r, LD_R_CARD, LD_CARD_TOP, LD_CARD_BOT);
    CL_SetupShadeH(&(rect_t){ r->x + SETUP_PX(3), r->y + look.px, MIN(r->w * 0.45f, SETUP_PX(280)), r->h - 2 * look.px },
                   tone, 0.16f, 0.0f);
    CL_SetupRoundFrame(r, LD_R_CARD, look.px, CL_SetupScale(tone, 1.0f, 115));
    CL_SetupFill(r->x, r->y + SETUP_PX(5), SETUP_PX(3), r->h - SETUP_PX(10), tone);

    float const pad = SETUP_PX(16), bh = SETUP_PX(32);
    float bw = 0;
    if (ub->has_button) {
        bw = MAX(SETUP_PX(88), CL_SetupWidth(look.heading, ub->button_label) + SETUP_PX(28));
        *ub->button_rect = (rect_t){ r->x + r->w - pad - bw, r->y + (r->h - bh) * 0.5f, bw, bh };
        CL_SetupButtonEx(ub->button_rect, ub->button_label, ub->button_state, ub->button_hover, ub->button_press);
    } else if (ub->button_rect) *ub->button_rect = (rect_t){ 0 };

    float const cy = r->y + (ub->progress >= 0 ? (r->h - SETUP_PX(6)) * 0.5f : r->h * 0.5f);
    float const ix = r->x + pad + SETUP_PX(4);
    if (ub->state == UPDATE_DOWNLOADING)
        re.DrawLoadingIndicator(&(rect_t){ ix - SETUP_PX(7), cy - SETUP_PX(8), SETUP_PX(16), SETUP_PX(16) },
                                ub->time_ms, tone);
    else CL_SetupIcon(LUI_ICON_PIP, ix, cy, SETUP_PX(5), tone);

    float const tx = ix + SETUP_PX(18), tw = MAX(SETUP_PX(80), r->x + r->w - pad - (bw > 0 ? bw + SETUP_PX(14) : 0) - tx);
    cstring_t const line = CL_SetupFit(look.body, ub->text, tw, fit, sizeof(fit));
    CL_SetupText(&(setupText_t){ look.body, line, tx, cy - CL_SetupLineMid(look.body), tw, SETUP_WHITE,
                                 FONT_JUSTIFYLEFT, false, true });
    if (ub->progress >= 0)
        CL_SetupProgressBar(&(rect_t){ r->x + SETUP_PX(12), r->y + r->h - SETUP_PX(9), r->w - SETUP_PX(24), SETUP_PX(4) },
                            ub->progress, tone, ub->time_ms);
}

/* Quiet single-line left-rail footer below Play: hairline divider, pip/spinner, version or run status, and ghost Check. */
void CL_SetupFooter(launcherFooter_t const *ft) {
    float const fh = SETUP_PX(24), cy = ft->y + fh * 0.5f, pad = SETUP_PX(6);
    float const lead = ft->busy ? SETUP_PX(18) : ft->show_pip ? SETUP_PX(13) : 0;
    char fit[96];

    CL_SetupFill(ft->x, ft->y - SETUP_PX(10), ft->w, look.px, (color32_t){ 255, 255, 255, 16 });
    if (ft->busy)
        re.DrawLoadingIndicator(&(rect_t){ ft->x - SETUP_PX(1), cy - SETUP_PX(7), SETUP_PX(14), SETUP_PX(14) },
                                ft->time_ms, ft->pip_color);
    else if (ft->show_pip)
        CL_SetupIcon(LUI_ICON_PIP, ft->x + SETUP_PX(4), cy, SETUP_PX(4.5f), ft->pip_color);

    float bw = 0;
    if (ft->has_button && ft->button_rect) {
        bw = CL_SetupWidth(look.small, ft->button_label) + 2 * pad;
        *ft->button_rect = (rect_t){ ft->x + ft->w - bw + pad, ft->y, bw, fh };
        CL_SetupButtonEx(ft->button_rect, ft->button_label, ft->button_state, ft->button_hover, ft->button_press);
        if (ft->button_hover_tip) CL_SetupTip(ft->button_rect, "Check for updates (F5)", true);
    } else if (ft->button_rect) *ft->button_rect = (rect_t){ 0 };

    float const tw = MAX(SETUP_PX(40), ft->w - lead - (bw > 0 ? bw : 0));
    cstring_t const shown = CL_SetupFit(look.small, ft->text, tw, fit, sizeof(fit));
    CL_SetupText(&(setupText_t){ look.small, shown, ft->x + lead, cy - CL_SetupLineMid(look.small), tw,
                                 ft->text_color, FONT_JUSTIFYLEFT });
}

/* Format this build's short version tag: "v0.5.0" for releases, "Dev build" for development builds. */
static void LD_BuildTag(cstring_t current, string_t out, size_t size, bool *is_release) {
    updVersion_t v;
    if ((*is_release = UPD_ParseVersion(current, &v))) snprintf(out, size, "v%s", current);
    else snprintf(out, size, "Dev build");
}

/* The update status for one updater state: concise copy, action button, progress, and whether it elevates to a banner. */
void CL_LauncherUpdateView(updateStatus_t const *s, launcherUpdateView_t *out) {
    char tag[40];
    bool rel = false;
    LD_BuildTag(s->current, tag, sizeof(tag), &rel);
    *out = (launcherUpdateView_t){ .button = "Check", .action = s->can_look ? LU_CHECK : LU_NONE, .progress = -1 };
    switch (s->state) {
    case UPDATE_AVAILABLE:
        out->banner = true;
        if (s->can_install)
            snprintf(out->text, sizeof(out->text), "Open Work Work %s is available%s", s->version,
                     s->lan_differs ? " — required for LAN play" : "");
        else snprintf(out->text, sizeof(out->text), "Open Work Work %s is available (%s)", s->version, s->why_not);
        out->button = s->can_install ? "Update" : "Releases", out->action = s->can_install ? LU_INSTALL : LU_RELEASES;
        break;
    case UPDATE_DOWNLOADING:
        out->banner = true;
        snprintf(out->text, sizeof(out->text), "Downloading Open Work Work %s — %u%%", s->version, s->percent);
        out->button = "Update", out->action = LU_NONE, out->progress = s->percent / 100.0f;
        break;
    case UPDATE_READY:
        out->banner = true;
        snprintf(out->text, sizeof(out->text), "Open Work Work %s is ready — restart to apply", s->version);
        out->button = "Restart", out->action = LU_RESTART;
        break;
    case UPDATE_FAILED:
        out->banner = true;
        snprintf(out->text, sizeof(out->text), "Update failed: %s", s->error);
        out->button = s->can_retry ? "Try Again" : "Releases", out->action = s->can_retry ? LU_INSTALL : LU_RELEASES;
        break;
    case UPDATE_NONE:
        if (s->looking) snprintf(out->text, sizeof(out->text), "%s · Checking...", tag), out->action = LU_NONE;
        else if (s->answered && rel) snprintf(out->text, sizeof(out->text), "%s · Up to date", tag);
        else if (s->answered) snprintf(out->text, sizeof(out->text), "Dev build");
        else if (s->skipped[0] && !strcmp(s->skipped, "cl_update_check is 0"))
            snprintf(out->text, sizeof(out->text), "%s · Updates off", tag);
        else if (s->skipped[0] && !strcmp(s->skipped, "a dev build"))
            snprintf(out->text, sizeof(out->text), "Development build");
        else if (s->skipped[0] && strstr(s->skipped, "RecompLauncher"))
            snprintf(out->text, sizeof(out->text), "%s · Managed", tag);
        else if (s->skipped[0]) snprintf(out->text, sizeof(out->text), "%s", tag);
        else snprintf(out->text, sizeof(out->text), "%s · Offline", tag);
        break;
    }
}
