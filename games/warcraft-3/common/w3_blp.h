#ifndef W3_BLP_H
#define W3_BLP_H

#include "common/shared.h"

/* BLP1 images read and written without the renderer (w3_blp.c): the minimap the editor writes (war3mapMap.blp) and the
 * textures it takes its colours from. The renderer keeps its own reader (renderer/r_blp1.c), which uploads to GL. Used
 * by w3_minimap.c, the editor and maptool -minimap. See docs/editor/minimap.md. */

#define W3_BLP_HEADER 156  // bytes; BLP1 header: magic, compression, alpha bits, size, picture type, mipmaps, 16 offsets
                           // and 16 sizes
#define W3_BLP_JPEG_BLOCK 1024 // bytes from the header to the first mipmap in every 1.29.2 minimap: the JPEG header's
                               // size word and the shared header, the rest zero

/* An image as RGBA bytes, row 0 at the top. */
typedef struct {
    uint32_t width, height;
    uint8_t rgba[];
} w3Image_t;

/* A BLP1's first mipmap, JPEG (its four bands blue, green, red, alpha) or paletted (no alpha, or 8-bit alpha),
 * malloc'ed; NULL for anything else, the reason in err. */
w3Image_t *W3_ReadBLP(uint8_t const *mem, size_t size, char *err, size_t errsz);
/* A BLP1 holding img as one JPEG mipmap at the given IJG quality, laid out as World Editor 1.29.2 writes a minimap:
 * alpha bits 0, picture type 3 when the image has transparent pixels and 5 when it has none, the tables in a header of
 * their own inside W3_BLP_JPEG_BLOCK, the frame after it. Every band uses the luminance tables; *out is malloc'ed. */
bool W3_WriteBLPJpeg(w3Image_t const *img, uint32_t quality, uint8_t **out, uint32_t *size);

#endif
