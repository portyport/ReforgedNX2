/* The loading spinner (re.DrawLoadingIndicator; the launcher's busy marks): a ring whose alpha ramps once around it,
 * turning every SPIN_PERIOD. A 128-pixel texture shrunk to the 7-22 screen pixels the launcher draws and turned as a
 * quad was resampled every frame and shimmered. The ring is rasterized here texel for pixel at the size it is drawn,
 * with the turn baked in, and drawn unrotated on whole pixels, so nothing resamples it at any size or angle
 * (docs/renderer-backend.md#loading-spinner). */
#include "r_local.h"

#define SPIN_OUTER 0.92f // fraction of the half side; the ring's outer radius, as the 128-pixel texture had it
#define SPIN_INNER 0.68f // fraction of the outer radius; the ring's inner edge, as the 128-pixel texture had it
#define SPIN_PERIOD 900 // milliseconds per turn
#define SPIN_SCALE 0.11f // of the rect's shorter side; the spinner's side in a large rect
#define SPIN_MIN 0.006f // FDF units; the smallest side, what the launcher's 14-20 px rects draw (7 px at 720p)

static uint32_t spin_time; // the time the texture was last baked for, so a second draw in a frame reuses it

static float spin_clamp(float x) { return MAX(0.0f, MIN(1.0f, x)); }

/* Bakes the ring at px x px pixels turned for time: each pixel's alpha is its coverage of the ring (a one-pixel box
 * across each edge) times the ramp, 0 behind the head rising to 1 at it. The quad used to turn by -360 * time / 900
 * degrees on the y-down screen, so a pixel shows the unturned ring at its own position turned back by that angle. */
static void spin_bake(texture_t *tex, uint32_t px, uint32_t time) {
    color32_t *pixels = ri.MemAlloc(sizeof(*pixels) * px * px);
    float const turn = (float)(M_PI * 2.0) * (float)(time % SPIN_PERIOD) / SPIN_PERIOD, c = cosf(turn), s = sinf(turn);
    float const half = px * 0.5f, out = half * SPIN_OUTER, in = out * SPIN_INNER;
    FOR_LOOP(y, px) FOR_LOOP(x, px) {
        float const u = x + 0.5f - half, v = y + 0.5f - half, qx = u * c - v * s, qy = u * s + v * c;
        float const d = sqrtf(qx * qx + qy * qy), ring = spin_clamp(d - in + 0.5f) * spin_clamp(out - d + 0.5f);
        float ramp = atan2f(qy, -qx) / (float)(M_PI * 2.0);
        ramp += ramp < 0.0f;
        /* The head's hard edge (ramp 1 to 0) crosses this pixel: blend the ramp half a pixel either side of it by the
         * pixel's share of each side, which meets the plain ramp where the pixel stops crossing. */
        if (qx < 0.0f && fabsf(qy) < 0.5f)
            ramp = atan2f(0.5f, -qx) / (float)(M_PI * 2.0), ramp += (1.0f - 2.0f * ramp) * (0.5f - qy);
        pixels[y * px + x] = MAKE(color32_t, 255, 255, 255, (uint8_t)(255.0f * ring * ramp + 0.5f));
    }
    R_LoadTextureMipLevel(tex, &(texMip_t){ pixels, px, px, 0, PIXEL_RGBA });
    ri.MemFree(pixels);
    tex->width = tex->height = px, spin_time = time;
}

/* Sizes the spinner in device pixels (the UI scene spans the whole drawable), re-bakes when its side or the time
 * changed, and draws it on whole pixels so every texel covers exactly one pixel. */
void R_DrawLoadingIndicator(rect_t const *rect, uint32_t time, color32_t color) {
    texture_t *tex = tr.texture[TEX_LOADING_INDICATOR];
    rect_t const scene = R_UISceneRect();
    float const sx = tr.drawableSize.width / scene.w, sy = tr.drawableSize.height / scene.h;
    uint32_t const px = MAX(1, (uint32_t)roundf(MAX(MIN(rect->w, rect->h) * SPIN_SCALE, SPIN_MIN) * sx));
    float const x = roundf((rect->x + rect->w * 0.5f - scene.x) * sx - px * 0.5f);
    float const y = roundf((rect->y + rect->h * 0.5f - scene.y) * sy - px * 0.5f);
    if (tex->width != px || spin_time != time)
        spin_bake(tex, px, time);
    R_DrawImageEx(&MAKE(drawImage_t, .texture = tex, .screen = { scene.x + x / sx, scene.y + y / sy, px / sx, px / sy }, .uv = { 0, 0, 1, 1 }, .color = color.a ? color : MAKE(color32_t, 235, 220, 180, 255), .shader = SHADER_UI));
}
