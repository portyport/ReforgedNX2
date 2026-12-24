/*
 * cl_webp.h — WebP pictures through the system's libwebp, loaded at run time (docs/map-browser.md).
 *
 * epicwar.com serves every map preview as WebP. A build with FFmpeg decodes it with FFmpeg; a build without (the
 * Linux debug build's default) still shows previews where libwebp is installed, as cl_http.c finds libcurl.
 */
#ifndef cl_webp_h
#define cl_webp_h

#include <stddef.h>
#include <stdint.h>

uint8_t *WEBP_DecodeBGRA(uint8_t const *data, size_t len, int *width, int *height);

#endif
