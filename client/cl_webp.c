/*
 * cl_webp.c — WebP pictures through the system's libwebp, loaded at run time (docs/map-browser.md).
 *
 * The library is not linked: a system without it still runs, and the map browser then says "No preview". Only the
 * map browser's thread decodes, so the library is loaded on that thread without a lock.
 */
#include "client/cl_webp.h"

#include <SDL2/SDL.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* libwebp's decoder, once loaded (decode.h; unchanged since libwebp 0.5, 2016) */
static struct {
    void *lib;
    uint8_t *(*decode)(uint8_t const *data, size_t len, int *width, int *height); /* WebPDecodeBGRA */
    void (*release)(void *ptr);                                                     /* WebPFree */
} webp;

static bool WEBP_Load(void) {
#if defined(_WIN32)
    static char const *const names[] = { "libwebp-7.dll", "libwebp.dll" }; /* MSYS2's name, then vcpkg's */
#elif defined(__APPLE__)
    static char const *const names[] = { "libwebp.7.dylib", "/opt/homebrew/lib/libwebp.7.dylib", "/usr/local/lib/libwebp.7.dylib" };
#else
    static char const *const names[] = { "libwebp.so.7", "libwebp.so.6" }; /* libwebp 1.x, then 0.6 */
#endif
    static bool tried;
    if (tried) return webp.decode != NULL;
    tried = true;
    for (size_t i = 0; i < sizeof(names) / sizeof(*names) && !webp.lib; i++) webp.lib = SDL_LoadObject(names[i]);
    if (!webp.lib) return fprintf(stderr, "webp: no libwebp on this system, so no map previews without FFmpeg\n"), false;
    webp.decode = (uint8_t *(*)(uint8_t const *, size_t, int *, int *))SDL_LoadFunction(webp.lib, "WebPDecodeBGRA");
    webp.release = (void (*)(void *))SDL_LoadFunction(webp.lib, "WebPFree");
    if (webp.decode && webp.release) return true;
    fprintf(stderr, "webp: libwebp lacks WebPDecodeBGRA or WebPFree\n");
    SDL_UnloadObject(webp.lib);
    webp.lib = NULL, webp.decode = NULL;
    return false;
}

/* The picture as rows of blue, green, red and alpha from the top, in memory the caller frees; NULL when this system
 * has no libwebp or the data is no WebP. */
uint8_t *WEBP_DecodeBGRA(uint8_t const *data, size_t len, int *width, int *height) {
    uint8_t *pixels, *out = NULL;
    if (!WEBP_Load() || !(pixels = webp.decode(data, len, width, height))) return NULL;
    if (*width > 0 && *height > 0 && (out = malloc((size_t)*width * (size_t)*height * 4)))
        memcpy(out, pixels, (size_t)*width * (size_t)*height * 4);
    webp.release(pixels);
    return out;
}
