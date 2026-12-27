/* r_clouds.c - the shadows of clouds in the Quenching Mod's looks (docs/nx/quenching.md#looks): smooth noise at three sizes
 * that drifts over the land. It was summed for every pixel, a tenth of a forest's frame. Now it is one picture that
 * repeats every CLOUD_CELLS cells, farther than a view reaches. */
#include "r_local.h"
#include "r_hd_glsl.h"

static texture_t *clouds;

/* The noise's value at a corner of its grid, 0 to 1; `period` corners on it begins again. */
static float R_CloudCorner(uint32_t x, uint32_t y, uint32_t period) {
    uint32_t h = x % period * 0x8DA6B343u ^ y % period * 0xD8163841u;
    h = (h ^ h >> 13) * 0x5BD1E995u;
    return (float)((h ^ h >> 15) & 0xFFFFu) / 65535.0f;
}

static float R_CloudNoise(float x, float y, uint32_t period) {
    uint32_t const left = (uint32_t)x, low = (uint32_t)y;
    float u = x - (float)left, v = y - (float)low;
    u *= u * (3.0f - 2.0f * u), v *= v * (3.0f - 2.0f * v);
    return LerpNumber(LerpNumber(R_CloudCorner(left, low, period), R_CloudCorner(left + 1, low, period), u),
                      LerpNumber(R_CloudCorner(left, low + 1, period), R_CloudCorner(left + 1, low + 1, period), u), v);
}

/* How much of the sky is covered, 0 to 255, over a place in the picture. */
uint8_t R_CloudCover(uint32_t x, uint32_t y) {
    float const u = ((float)x + 0.5f) * CLOUD_CELLS / CLOUD_SIDE, v = ((float)y + 0.5f) * CLOUD_CELLS / CLOUD_SIDE;
    float const n = R_CloudNoise(u, v, CLOUD_CELLS) * 0.6f + R_CloudNoise(u * 2 + 17.3f, v * 2 + 9.7f, CLOUD_CELLS * 2) * 0.3f +
        R_CloudNoise(u * 4 + 5.1f, v * 4 + 31.9f, CLOUD_CELLS * 4) * 0.1f;
    float const s = MIN(MAX((n - 0.26f) / (0.74f - 0.26f), 0.0f), 1.0f);
    return (uint8_t)lroundf(s * s * (3.0f - 2.0f * s) * 255.0f);
}

/* For a view that has a look with clouds. */
void R_BindClouds(void) {
    if (!clouds) {
        uint8_t *cover = ri.MemAlloc(CLOUD_SIDE * CLOUD_SIDE);
        FOR_LOOP(y, CLOUD_SIDE) FOR_LOOP(x, CLOUD_SIDE) cover[y * CLOUD_SIDE + x] = R_CloudCover(x, y);
        clouds = R_AllocateTexture(CLOUD_SIDE, CLOUD_SIDE);
        R_BindGLTexture(GL_TEXTURE_2D, clouds->texid);
        R_Call(glTexImage2D, GL_TEXTURE_2D, 0, GL_R8, CLOUD_SIDE, CLOUD_SIDE, 0, GL_RED, GL_UNSIGNED_BYTE, cover);
        R_Call(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
        R_Call(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
        R_Call(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        R_Call(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        ri.MemFree(cover);
    }
    R_BindTexture(clouds, HD_UNIT_CLOUDS);
    /* What is uploaded next goes to the unit in use: a change of the fog of war took the clouds' place for a frame, and
     * the whole land flashed. */
    R_ActiveTexture(GL_TEXTURE0);
}

void R_ShutdownClouds(void) { if (clouds) R_ReleaseTexture(clouds); clouds = NULL; }
