/*
 * w3_blp.c - BLP1 images without the renderer (docs/editor/minimap.md). Reading takes a BLP1's first mipmap, JPEG or
 * paletted, as the minimap's colours need it. Writing makes the one layout World Editor 1.29.2 gives war3mapMap.blp:
 * every minimap it saved (the 16 maps of the 1.29.2 install whose w3i names editor 6060) carries the same 1024 bytes
 * after its 156-byte header (a 572-byte JPEG header: IJG's tables at quality 40, the standard Huffman tables; an EOI
 * the size leaves out; zeros) and one JPEG frame of four bands, blue, green, red and alpha, all coded with the
 * luminance tables. Older editors wrote a JFIF header and an Intel JPEG Library comment instead.
 */
#include "games/warcraft-3/common/w3_blp.h"
#include <math.h>
#include <stdlib.h>

/* stb_image is vendored with the renderer and also decodes the textures there (r_blp1.c); here a static copy decodes
 * JPEG. The band order is the renderer's (STBI_WARCRAFT3_BLP_JPEG_RGBA_BANDS). Of its API only stbi_load_from_memory
 * is called, so the rest is unused by design. PNG and GIF stay in because the header declares their entry points
 * static either way, and GCC's "declared static but never defined" check ignores the pragma below. */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_ONLY_GIF
#define STBI_NO_STDIO
#define STBI_WARCRAFT3_BLP_JPEG_RGBA_BANDS
#include "renderer/stb/stb_image.h"
#pragma GCC diagnostic pop

#define BLP1_MAGIC MAKEFOURCC('B', 'L', 'P', '1')
#define BLP_JPEG 0          // BLP1 compression: JPEG mipmaps behind a shared header
#define BLP_PALETTE 1       // BLP1 compression: 256 BGRA colours, then one index (and alpha) per pixel
#define BLP_OPAQUE 5        // picture type of a minimap without transparent pixels (the square maps')
#define BLP_ALPHA 3         // picture type of a minimap with transparent margins (the maps that are not square)
#define BLP_PALETTE_SIZE 1024 // bytes; 256 BGRA colours after the header of a paletted BLP1
#define JPG_BANDS 4         // JPEG components: blue, green, red, alpha
#define JPG_LEVEL 128       // JPEG level shift of 8-bit samples
#define JPG_CAP 65536       // bytes; first allocation of the encoder's output, grown by doubling

#pragma pack(push, 1)
typedef struct {
    uint32_t magic, compression, alphaBits, width, height, type, mipmaps;
    uint32_t offsets[16], sizes[16];
} blpHeader_t;
#pragma pack(pop)
_Static_assert(sizeof(blpHeader_t) == W3_BLP_HEADER, "BLP1 header layout");

/* The encoder's output: bytes and the entropy coder's pending bits. */
typedef struct {
    uint8_t *buf;
    uint32_t size, cap, nbits;
    uint64_t bits;
    bool ok;
} jpgOut_t;

/* One JPEG table class: Huffman code lengths and symbols (ITU T.81 Annex K.3), and its quantisation base (K.1, K.2)
 * in natural order. [0] is the luminance class, [1] the chrominance class. */
static uint8_t const jpg_dc_bits[2][16] = {
    { 0, 1, 5, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0 },
    { 0, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0 },
};
static uint8_t const jpg_dc_vals[12] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11 };
static uint8_t const jpg_ac_bits[2][16] = {
    { 0, 2, 1, 3, 3, 2, 4, 3, 5, 5, 4, 4, 0, 0, 1, 125 },
    { 0, 2, 1, 2, 4, 4, 3, 4, 7, 5, 4, 4, 0, 1, 2, 119 },
};
static uint8_t const jpg_ac_vals[2][162] = {
    { 0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12, 0x21, 0x31, 0x41, 0x06, 0x13, 0x51, 0x61, 0x07, 0x22, 0x71,
      0x14, 0x32, 0x81, 0x91, 0xa1, 0x08, 0x23, 0x42, 0xb1, 0xc1, 0x15, 0x52, 0xd1, 0xf0, 0x24, 0x33, 0x62, 0x72,
      0x82, 0x09, 0x0a, 0x16, 0x17, 0x18, 0x19, 0x1a, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2a, 0x34, 0x35, 0x36, 0x37,
      0x38, 0x39, 0x3a, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59,
      0x5a, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6a, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x83,
      0x84, 0x85, 0x86, 0x87, 0x88, 0x89, 0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9a, 0xa2, 0xa3,
      0xa4, 0xa5, 0xa6, 0xa7, 0xa8, 0xa9, 0xaa, 0xb2, 0xb3, 0xb4, 0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3,
      0xc4, 0xc5, 0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xd2, 0xd3, 0xd4, 0xd5, 0xd6, 0xd7, 0xd8, 0xd9, 0xda, 0xe1, 0xe2,
      0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea, 0xf1, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8, 0xf9, 0xfa },
    { 0x00, 0x01, 0x02, 0x03, 0x11, 0x04, 0x05, 0x21, 0x31, 0x06, 0x12, 0x41, 0x51, 0x07, 0x61, 0x71, 0x13, 0x22,
      0x32, 0x81, 0x08, 0x14, 0x42, 0x91, 0xa1, 0xb1, 0xc1, 0x09, 0x23, 0x33, 0x52, 0xf0, 0x15, 0x62, 0x72, 0xd1,
      0x0a, 0x16, 0x24, 0x34, 0xe1, 0x25, 0xf1, 0x17, 0x18, 0x19, 0x1a, 0x26, 0x27, 0x28, 0x29, 0x2a, 0x35, 0x36,
      0x37, 0x38, 0x39, 0x3a, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58,
      0x59, 0x5a, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6a, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a,
      0x82, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89, 0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9a,
      0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7, 0xa8, 0xa9, 0xaa, 0xb2, 0xb3, 0xb4, 0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba,
      0xc2, 0xc3, 0xc4, 0xc5, 0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xd2, 0xd3, 0xd4, 0xd5, 0xd6, 0xd7, 0xd8, 0xd9, 0xda,
      0xe2, 0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8, 0xf9, 0xfa },
};
static uint8_t const jpg_base[2][64] = {
    { 16, 11, 10, 16, 24, 40, 51, 61, 12, 12, 14, 19, 26, 58, 60, 55, 14, 13, 16, 24, 40, 57, 69, 56,
      14, 17, 22, 29, 51, 87, 80, 62, 18, 22, 37, 56, 68, 109, 103, 77, 24, 35, 55, 64, 81, 104, 113, 92,
      49, 64, 78, 87, 103, 121, 120, 101, 72, 92, 95, 98, 112, 100, 103, 99 },
    { 17, 18, 24, 47, 99, 99, 99, 99, 18, 21, 26, 66, 99, 99, 99, 99, 24, 26, 56, 99, 99, 99, 99, 99,
      47, 66, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99,
      99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99 },
};
/* The natural index of each coefficient in zigzag order. */
static uint8_t const jpg_zigzag[64] = {
    0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5, 12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6, 7, 14, 21,
    28,
    35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47,
    55, 62, 63,
};

/* ---- reading ---- */

static w3Image_t *W3_NewImage(uint32_t w, uint32_t h) {
    w3Image_t *img = w && h && w <= 4096 && h <= 4096 ? malloc(sizeof(*img) + (size_t)w * h * 4) : NULL;
    if (img) img->width = w, img->height = h;
    return img;
}

w3Image_t *W3_ReadBLP(uint8_t const *mem, size_t size, char *err, size_t errsz) {
    blpHeader_t h;
    if (!mem || size < sizeof(h)) return snprintf(err, errsz, "shorter than a BLP header"), NULL;
    memcpy(&h, mem, sizeof(h));
    if (h.magic != BLP1_MAGIC) return snprintf(err, errsz, "not a BLP1"), NULL;
    if ((uint64_t)h.offsets[0] + h.sizes[0] > size || !h.sizes[0])
        return snprintf(err, errsz, "its first mipmap lies outside the file"), NULL;
    if (h.compression == BLP_JPEG) {
        uint32_t head;
        if (size < sizeof(h) + 4) return snprintf(err, errsz, "no JPEG header size"), NULL;
        memcpy(&head, mem + sizeof(h), 4);
        if ((uint64_t)sizeof(h) + 4 + head > size) return snprintf(err, errsz, "its JPEG header lies outside"), NULL;
        uint8_t *jpg = malloc((size_t)head + h.sizes[0]);
        int w = 0, ht = 0;
        if (jpg) memcpy(jpg, mem + sizeof(h) + 4, head), memcpy(jpg + head, mem + h.offsets[0], h.sizes[0]);
        stbi_uc *px = jpg ? stbi_load_from_memory(jpg, (int)(head + h.sizes[0]), &w, &ht, NULL, 4) : NULL;
        w3Image_t *img = px ? W3_NewImage((uint32_t)w, (uint32_t)ht) : NULL;
        if (img) memcpy(img->rgba, px, (size_t)w * ht * 4);
        if (!img) snprintf(err, errsz, "its JPEG does not decode: %s", jpg ? stbi_failure_reason() : "out of memory");
        free(jpg), stbi_image_free(px);
        return img;
    }
    size_t const n = (size_t)h.width * h.height;
    if (h.compression != BLP_PALETTE || (h.alphaBits != 0 && h.alphaBits != 8))
        return snprintf(err, errsz, "compression %u with %u alpha bits is not read", h.compression, h.alphaBits), NULL;
    if (size < sizeof(h) + BLP_PALETTE_SIZE || h.sizes[0] < n * (h.alphaBits ? 2 : 1))
        return snprintf(err, errsz, "its palette or pixels are cut short"), NULL;
    w3Image_t *img = W3_NewImage(h.width, h.height);
    if (!img) return snprintf(err, errsz, "out of memory or larger than 4096"), NULL;
    uint8_t const *pal = mem + sizeof(h), *idx = mem + h.offsets[0];
    FOR_LOOP(i, n) {
        uint8_t const *c = pal + idx[i] * 4;
        uint8_t *o = img->rgba + i * 4;
        o[0] = c[2], o[1] = c[1], o[2] = c[0], o[3] = h.alphaBits ? idx[n + i] : 0xff;
    }
    return img;
}

/* ---- writing ---- */

static void J_Byte(jpgOut_t *o, uint8_t b) {
    if (o->size == o->cap) {
        uint8_t *grown = o->ok ? realloc(o->buf, o->cap ? o->cap * 2 : JPG_CAP) : NULL;
        if (!grown) {
            o->ok = false;
            return;
        }
        o->buf = grown, o->cap = o->cap ? o->cap * 2 : JPG_CAP;
    }
    o->buf[o->size++] = b;
}

static void J_Word(jpgOut_t *o, uint32_t w) { J_Byte(o, (uint8_t)(w >> 8)), J_Byte(o, (uint8_t)w); }

/* Entropy-coded bits, most significant first; a 0xFF byte is followed by a stuffed zero. */
static void J_Bits(jpgOut_t *o, uint32_t code, uint32_t len) {
    o->bits = (o->bits << len) | (code & ((1u << len) - 1)), o->nbits += len;
    while (o->nbits >= 8) {
        uint8_t const b = (uint8_t)(o->bits >> (o->nbits -= 8));
        J_Byte(o, b);
        if (b == 0xff) J_Byte(o, 0);
    }
}

/* Canonical Huffman codes from code lengths and symbols (ITU T.81 Annex C). */
static void J_Codes(uint8_t const bits[16], uint8_t const *vals, uint16_t code[256], uint8_t len[256]) {
    uint32_t c = 0, k = 0;
    FOR_LOOP(l, 16) {
        FOR_LOOP(i, bits[l]) code[vals[k]] = (uint16_t)c++, len[vals[k++]] = (uint8_t)(l + 1);
        c <<= 1;
    }
}

static void J_Huffman(jpgOut_t *o, uint32_t cls, uint8_t const bits[16], uint8_t const *vals) {
    uint32_t n = 0;
    FOR_LOOP(i, 16) n += bits[i];
    J_Word(o, 0xffc4), J_Word(o, 2 + 1 + 16 + n), J_Byte(o, (uint8_t)cls);
    FOR_LOOP(i, 16) J_Byte(o, bits[i]);
    FOR_LOOP(i, n) J_Byte(o, vals[i]);
}

/* The size category of a coefficient and its extra bits (negative values as their one's complement). */
static uint32_t J_Category(int32_t v, uint32_t *extra) {
    uint32_t const a = (uint32_t)(v < 0 ? -v : v);
    uint32_t n = 0;
    while (a >> n) n++;
    *extra = v < 0 ? (uint32_t)(v - 1) & ((1u << n) - 1) : (uint32_t)v;
    return n;
}

/* One 8x8 block of one band: forward DCT, quantisation, then its DC difference and AC run lengths. */
static void J_Block(jpgOut_t *o, float const in[64], uint16_t const q[64], int32_t *dc, uint16_t const *code,
                    uint8_t const *len) {
    static float cosine[8][8];
    float tmp[64], coef[64];
    uint32_t extra, cat;
    if (!cosine[0][0]) FOR_LOOP(u, 8) FOR_LOOP(x, 8)
        cosine[u][x] = (u ? 0.5f : 0.5f / sqrtf(2.0f)) * cosf((2.0f * x + 1.0f) * u * (float)M_PI / 16.0f);
    FOR_LOOP(y, 8) FOR_LOOP(u, 8) {
        float s = 0;
        FOR_LOOP(x, 8) s += cosine[u][x] * in[y * 8 + x];
        tmp[y * 8 + u] = s;
    }
    FOR_LOOP(v, 8) FOR_LOOP(u, 8) {
        float s = 0;
        FOR_LOOP(y, 8) s += cosine[v][y] * tmp[y * 8 + u];
        coef[v * 8 + u] = s;
    }
    int32_t z[64];
    FOR_LOOP(k, 64) z[k] = (int32_t)lroundf(coef[jpg_zigzag[k]] / q[k]);
    cat = J_Category(z[0] - *dc, &extra), *dc = z[0];
    J_Bits(o, code[cat], len[cat]), J_Bits(o, extra, cat);
    uint32_t run = 0;
    for (uint32_t k = 1; k < 64; k++) {
        if (!z[k]) {
            run++;
            continue;
        }
        for (; run > 15; run -= 16) J_Bits(o, code[256 + 0xf0], len[256 + 0xf0]);
        cat = J_Category(z[k], &extra);
        uint32_t const sym = 256 + (run << 4 | cat);
        J_Bits(o, code[sym], len[sym]), J_Bits(o, extra, cat);
        run = 0;
    }
    if (run) J_Bits(o, code[256], len[256]);
}

bool W3_WriteBLPJpeg(w3Image_t const *img, uint32_t quality, uint8_t **out, uint32_t *size) {
    jpgOut_t o = { .ok = true };
    uint16_t q[2][64], code[512] = { 0 };
    uint8_t len[512] = { 0 };
    uint32_t const qa = MIN(MAX(quality, 1u), 100u), scale = qa < 50 ? 5000 / qa : 200 - qa * 2;
    bool alpha = false;
    *out = NULL, *size = 0;
    FOR_LOOP(t, 2) FOR_LOOP(k, 64)
        q[t][k] = (uint16_t)MIN(MAX((jpg_base[t][jpg_zigzag[k]] * scale + 50) / 100, 1u), 255u);
    FOR_LOOP(i, img->width * img->height) alpha |= img->rgba[i * 4 + 3] != 0xff;
    blpHeader_t const h = { .magic = BLP1_MAGIC, .compression = BLP_JPEG, .width = img->width, .height = img->height,
                            .type = alpha ? BLP_ALPHA : BLP_OPAQUE, .offsets = { W3_BLP_HEADER + W3_BLP_JPEG_BLOCK } };
    FOR_LOOP(i, sizeof(h) + W3_BLP_JPEG_BLOCK) J_Byte(&o, 0);
    /* The shared header: the tables, as an abbreviated stream whose EOI the size word leaves out. */
    o.size = sizeof(h) + 4;
    J_Word(&o, 0xffd8);
    FOR_LOOP(t, 2) {
        J_Word(&o, 0xffdb), J_Word(&o, 2 + 65), J_Byte(&o, (uint8_t)t);
        FOR_LOOP(k, 64) J_Byte(&o, (uint8_t)q[t][k]);
    }
    FOR_LOOP(t, 2) {
        J_Huffman(&o, t, jpg_dc_bits[t], jpg_dc_vals);
        J_Huffman(&o, 0x10 | t, jpg_ac_bits[t], jpg_ac_vals[t]);
    }
    uint32_t const head = o.size - (uint32_t)sizeof(h) - 4;
    J_Word(&o, 0xffd9);
    if (!o.ok || o.size > sizeof(h) + W3_BLP_JPEG_BLOCK) return free(o.buf), false;
    memcpy(o.buf + sizeof(h), &head, 4);
    /* The frame: four bands at full resolution, each quantised and coded with the luminance tables. */
    o.size = sizeof(h) + W3_BLP_JPEG_BLOCK;
    J_Word(&o, 0xffc0), J_Word(&o, 8 + 3 * JPG_BANDS), J_Byte(&o, 8);
    J_Word(&o, img->height), J_Word(&o, img->width), J_Byte(&o, JPG_BANDS);
    FOR_LOOP(c, JPG_BANDS) J_Byte(&o, (uint8_t)c), J_Byte(&o, 0x11), J_Byte(&o, 0);
    J_Word(&o, 0xffda), J_Word(&o, 6 + 2 * JPG_BANDS), J_Byte(&o, JPG_BANDS);
    FOR_LOOP(c, JPG_BANDS) J_Byte(&o, (uint8_t)c), J_Byte(&o, 0);
    J_Byte(&o, 0), J_Byte(&o, 63), J_Byte(&o, 0);
    J_Codes(jpg_dc_bits[0], jpg_dc_vals, code, len), J_Codes(jpg_ac_bits[0], jpg_ac_vals[0], code + 256, len + 256);
    static uint8_t const band[JPG_BANDS] = { 2, 1, 0, 3 }; /* blue, green, red, alpha from the image's RGBA */
    int32_t dc[JPG_BANDS] = { 0 };
    for (uint32_t by = 0; by < img->height; by += 8) for (uint32_t bx = 0; bx < img->width; bx += 8) {
        FOR_LOOP(c, JPG_BANDS) {
            float block[64];
            FOR_LOOP(y, 8) FOR_LOOP(x, 8) {
                uint32_t const px = MIN(bx + x, img->width - 1), py = MIN(by + y, img->height - 1);
                block[y * 8 + x] = (float)img->rgba[((size_t)py * img->width + px) * 4 + band[c]] - JPG_LEVEL;
            }
            J_Block(&o, block, q[0], &dc[c], code, len);
        }
    }
    if (o.nbits) J_Bits(&o, 0x7f, 8 - o.nbits);
    J_Word(&o, 0xffd9);
    if (!o.ok) return free(o.buf), false;
    blpHeader_t done = h;
    done.sizes[0] = o.size - done.offsets[0];
    memcpy(o.buf, &done, sizeof(done));
    *out = o.buf, *size = o.size;
    return true;
}
