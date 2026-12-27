#include "r_local.h"

#define GL_COMPRESSED_RGB_S3TC_DXT1_EXT  0x83F0
#define GL_COMPRESSED_RGBA_S3TC_DXT1_EXT 0x83F1
#define GL_COMPRESSED_RGBA_S3TC_DXT3_EXT 0x83F2
#define GL_COMPRESSED_RGBA_S3TC_DXT5_EXT 0x83F3
#ifndef GL_COMPRESSED_RG_RGTC2
#define GL_COMPRESSED_RG_RGTC2 0x8DBD
#endif
#define DDS_DX10_BYTES 20 // the header that follows when the format is named "DX10"
#define DDS_KEPT_SIDE 512 // texels; r_texture_quality leaves a texture no smaller than this alone
#define DDS_FOURCC(a, b, c, d) ((uint32_t)(a) | (uint32_t)(b) << 8 | (uint32_t)(c) << 16 | (uint32_t)(d) << 24)

texture_t const *dds = NULL;

static uint32_t DDS_U32(uint8_t const *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

static void DDS_ParseHeader(uint8_t const *buf, uint32_t *headerSize, uint32_t *width, uint32_t *height, uint32_t *mipMapCount) {
    *headerSize = DDS_U32(buf + 4);
    *height = DDS_U32(buf + 12);
    *width = DDS_U32(buf + 16);
    uint32_t const flags = DDS_U32(buf + 8), count = DDS_U32(buf + 28);
    /* DDSD_MIPMAPCOUNT is optional. A single-level DDS still has level zero. */
    *mipMapCount=(flags & 0x20000) && count ? count : 1;
}

static void DDS_ParsePixelFormat(uint8_t const *buf, uint32_t *flags, uint32_t *fourcc, uint32_t *rgbBitCount,
                                  uint32_t *rMask, uint32_t *gMask, uint32_t *bMask, uint32_t *aMask) {
    /* Pixel format struct begins at header offset 76. */
    uint32_t *const fields[] = { flags, fourcc, rgbBitCount, rMask, gMask, bMask, aMask };
    FOR_LOOP(i, 7) *fields[i] = DDS_U32(buf + 76 + 4 + i * 4);
}

static void DDS_UnsupportedOnce(void) {
    static bool warned;
    if (!warned) {
        fprintf(stderr, "BC4U/BC4S/R8G8_B8G8/G8R8_G8B8/UYVY-packed/YUY2-packed unsupported\n");
        warned = true;
    }
}

/* The block format of a four-letter code and a block's size in bytes, 0 for one we do not take. */
static uint32_t DDS_BlockFormat(uint32_t fourcc, uint32_t *bytes) {
    *bytes = 16;
    switch (fourcc) {
        case DDS_FOURCC('D', 'X', 'T', '1'): *bytes = 8; return GL_COMPRESSED_RGB_S3TC_DXT1_EXT;
        case DDS_FOURCC('D', 'X', 'T', '3'): return GL_COMPRESSED_RGBA_S3TC_DXT3_EXT;
        case DDS_FOURCC('D', 'X', 'T', '5'): return GL_COMPRESSED_RGBA_S3TC_DXT5_EXT;
        case DDS_FOURCC('A', 'T', 'I', '2'): return GL_COMPRESSED_RG_RGTC2; /* normal maps: two channels */
        default: return 0;
    }
}

/* What a three-bit code of a BC3 block with the ends a and b stands for. */
static uint32_t DDS_Alpha(uint32_t a, uint32_t b, uint32_t code) {
    if (code < 2) return code ? b : a;
    if (a > b) return ((8 - code) * a + (code - 1) * b) / 7;
    return code == 6 ? 0 : code == 7 ? 255 : ((6 - code) * a + (code - 1) * b) / 5;
}

#define DDS_CODES 0x249249249249ull // the lowest bit of each of a block's 16 three-bit codes

/* The least alpha of the 16 texels of a BC3 block, or any value from `enough` up when it is not below that. Of most
 * blocks the two ends tell it: none is less than both, but for code 6 of a block that has 0 of its own. */
static uint8_t DDS_BlockAlpha(uint8_t const *block, uint8_t enough) {
    uint64_t word;
    uint32_t least = 255;
    memcpy(&word, block, 8); /* two ends, then the codes from the lowest bit on */
    uint32_t const a = word & 255, b = word >> 8 & 255;
    uint64_t const bits = word >> 16;
    if (a <= b && (bits >> 2 & bits >> 1 & ~bits & DDS_CODES)) return 0;
    if (MIN(a, b) >= enough) return enough;
    FOR_LOOP(i, 16) {
        uint32_t const alpha = DDS_Alpha(a, b, (uint32_t)(bits >> (3 * i)) & 7);
        least = MIN(least, alpha);
    }
    return (uint8_t)least;
}

/* texture_t.least_alpha of a level. A picture without holes is one block's alpha over and over; one with holes ends it early. */
static uint8_t DDS_LeastAlpha(uint8_t const *at, uint64_t size, uint32_t format) {
    uint8_t least = 255;
    if (format == GL_COMPRESSED_RGB_S3TC_DXT1_EXT) return 255;
    if (format != GL_COMPRESSED_RGBA_S3TC_DXT5_EXT) return 0;
    for (uint64_t i = 0; i < size && least; i += 16)
        if (!i || memcmp(at + i, at + i - 16, 8)) least = MIN(least, DDS_BlockAlpha(at + i, least));
    return least;
}

#define DDS_SOLID 245 // alpha from which a tile of ground is taken as solid: what a 25th part of would show is not seen

/* texture_t.whole_cells, by the largest level. */
static uint32_t DDS_WholeCells(uint8_t const *at, uint32_t width, uint32_t height, uint32_t format) {
    uint32_t const wide = width / 4, high = height / 4;
    uint32_t cells = ~0u;
    if (format == GL_COMPRESSED_RGB_S3TC_DXT1_EXT) return cells;
    if (format != GL_COMPRESSED_RGBA_S3TC_DXT5_EXT || (width != height && width != height * 2) || wide < 8 || high < 4) return 0;
    FOR_LOOP(y, high) FOR_LOOP(x, wide) {
        uint32_t const cell = 1u << (y * 4 / high * 8 + x * 8 / wide);
        if ((cells & cell) && DDS_BlockAlpha(at + ((size_t)y * wide + x) * 16, DDS_SOLID) < DDS_SOLID) cells &= ~cell;
    }
    return cells;
}

/* The texels of a BC3 level, as the GPU would unpack them. Asking it held the frame up for 3 ms and more, once for each
 * kind of building with a shadow picture. */
static color32_t *DDS_Unpack(uint8_t const *at, uint32_t width, uint32_t height) {
    color32_t *texels = ri.MemAlloc((long)((size_t)width * height * sizeof(*texels)));
    FOR_LOOP(y, height) FOR_LOOP(x, width) {
        uint8_t const *block = at + ((size_t)(y / 4) * ((width + 3) / 4) + x / 4) * 16;
        uint32_t const i = y % 4 * 4 + x % 4, code = block[12 + y % 4] >> (x % 4 * 2) & 3;
        uint32_t const p = block[8] | block[9] << 8, q = block[10] | block[11] << 8; /* the two colours, 5, 6 and 5 bits */
        uint32_t const share = (uint32_t[]){ 3, 0, 2, 1 }[code]; /* thirds of the first */
        uint64_t word;
        memcpy(&word, block, 8);
#define PART(shift, bits) (((p >> shift & ((1 << bits) - 1)) * share + (q >> shift & ((1 << bits) - 1)) * (3 - share)) * 255 / (3 * ((1 << bits) - 1)))
        texels[(size_t)y * width + x] = (color32_t){ .r = (uint8_t)PART(11, 5), .g = (uint8_t)PART(5, 6), .b = (uint8_t)PART(0, 5),
                                                     .a = (uint8_t)DDS_Alpha(word & 255, word >> 8 & 255, (uint32_t)(word >> (16 + 3 * i)) & 7) };
#undef PART
    }
    return texels;
}

/* r_texture_quality: 2 (High) takes every level, 1 leaves out the largest, 0 the two largest. Read on the thread that
 * uploads, so a change shows with the next textures loaded. */
static uint32_t DDS_SkippedLevels(uint32_t width, uint32_t height, uint32_t levels) {
    int const quality = ri.CvarString ? atoi(ri.CvarString("r_texture_quality", "2")) : 2;
    uint32_t skip = 0;
    while ((int)skip < 2 - quality && skip + 1 < levels && MAX(width, height) >> (skip + 1) >= DDS_KEPT_SIDE) skip++;
    return skip;
}

#define DDS_DIFFUSE_SIDE 64u // texels; the diffuse light is smooth, its finer levels tell nothing more

/* One BC1 cube of a file, from its level `first` on. */
static uint32_t DDS_UploadCube(uint8_t const *at, uint32_t side, uint32_t levels, uint32_t first) {
    uint32_t name;
    R_Call(glGenTextures, 1, &name);
    R_BindGLTexture(GL_TEXTURE_CUBE_MAP, name);
    FOR_LOOP(f, 6) FOR_LOOP(i, levels) {
        uint32_t const s = MAX(side >> i, 1u), size = (s + 3) / 4 * ((s + 3) / 4) * 8;
        if (i >= first) R_Call(glCompressedTexImage2D, GL_TEXTURE_CUBE_MAP_POSITIVE_X + f, i - first,
                               GL_COMPRESSED_RGB_S3TC_DXT1_EXT, s, s, 0, size, at);
        at += size;
    }
    R_Call(glTexParameteri, GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MAX_LEVEL, (GLint)(levels - first) - 1);
    R_Call(glTexParameteri, GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    R_Call(glTexParameteri, GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    R_Call(glTexParameteri, GL_TEXTURE_CUBE_MAP, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    R_Call(glTexParameteri, GL_TEXTURE_CUBE_MAP, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    return name;
}

/* An environment map: BC1 cubes, face after face with its levels. The game's hold two: the diffuse light by normal,
 * then the surroundings by direction, blurred further down the levels. The colours are display values whatever the
 * header says; the shaders make them linear. */
static texture_t *DDS_LoadCube(uint8_t const *buf, uint32_t filesize, uint32_t side, uint32_t levels) {
    uint8_t const *at = buf + 128 + DDS_DX10_BYTES;
    uint32_t const cubes = DDS_U32(buf + 140);
    uint64_t cube = 0;
    FOR_LOOP(i, levels) { uint64_t const blocks = (MAX(side >> i, 1u) + 3) / 4; cube += blocks * blocks * 8 * 6; }
    if (!cubes || 128 + DDS_DX10_BYTES + cube * MIN(cubes, 2u) > filesize) { fprintf(stderr, "DDS: truncated cube map\n"); return NULL; }
    texture_t *texture = ri.MemAlloc(sizeof(texture_t));
    texture->cube = true, texture->width = texture->height = side, texture->levels = (uint8_t)levels;
    if (cubes >= 2) {
        uint32_t first = 0;
        while (first + 1 < levels && side >> first > DDS_DIFFUSE_SIDE) first++;
        texture->diffuse_cube = DDS_UploadCube(at, side, levels, first);
        at += cube;
    }
    texture->texid = DDS_UploadCube(at, side, levels, 0);
    texture->bytes = (uint32_t)cube;
    return texture;
}

texture_t *R_LoadTextureDDS(handle_t data, uint32_t filesize) {
    uint8_t const *buf = data;
    if (!buf || filesize<128) { fprintf(stderr,"DDS: truncated header\n"); return NULL; }

    uint32_t headerSize, width, height, mipMapCount;
    DDS_ParseHeader(buf, &headerSize, &width, &height, &mipMapCount);

    uint32_t flags, fourcc, rgbBitCount, rMask, gMask, bMask, aMask;
    DDS_ParsePixelFormat(buf, &flags, &fourcc, &rgbBitCount, &rMask, &gMask, &bMask, &aMask);

    bool const isFourCC = (flags & 0x4) != 0;
    bool const isRGB    = (flags & 0x40) != 0;

    uint64_t const pixelOffset = (uint64_t)headerSize + 4;

    if (isFourCC && fourcc == DDS_FOURCC('D', 'X', '1', '0') && filesize > 128 + DDS_DX10_BYTES) {
        uint32_t const format = DDS_U32(buf + 128), misc = DDS_U32(buf + 136);
        if ((format == 71 || format == 72) && (misc & 4) && width == height && mipMapCount <= 15) /* BC1, BC1 sRGB */
            return DDS_LoadCube(buf, filesize, width, mipMapCount);
    }

    texture_t *texture = ri.MemAlloc(sizeof(texture_t));
    R_Call(glGenTextures, 1, &texture->texid);
    R_BindGLTexture(GL_TEXTURE_2D, texture->texid);
    R_Call(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    R_Call(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    R_Call(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);

    if (isFourCC && fourcc != 0) {
        uint32_t blockSize;
        uint32_t const format = DDS_BlockFormat(fourcc, &blockSize);
        if (!format) {
            DDS_UnsupportedOnce();
            R_DeleteGLTextures(1, &texture->texid);
            ri.MemFree(texture);
            return NULL;
        }
        uint32_t const skip = DDS_SkippedLevels(width, height, mipMapCount);
        uint32_t offset = 0, w = width, h = height;
        texture->least_alpha = 255, texture->no_alpha = format == GL_COMPRESSED_RGB_S3TC_DXT1_EXT;
        R_Call(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
        for (uint32_t i = 0; i < mipMapCount; i++) {
            uint64_t const size = ((w + 3ull) / 4) * ((h + 3ull) / 4) * blockSize;
            if (pixelOffset + offset + size > filesize) {
                fprintf(stderr,"DDS: truncated compressed level %u (%ux%u)\n",i,w,h);
                R_DeleteGLTextures(1,&texture->texid); SAFE_DELETE(texture->texels, ri.MemFree); ri.MemFree(texture); return NULL;
            }
            if (i >= skip) {
                R_Call(glCompressedTexImage2D, GL_TEXTURE_2D, i - skip, format, w, h, 0, size, buf + pixelOffset + offset);
                texture->bytes += (uint32_t)size;
                texture->least_alpha = MIN(texture->least_alpha, DDS_LeastAlpha(buf + pixelOffset + offset, size, format));
                if (i == skip) texture->whole_cells = DDS_WholeCells(buf + pixelOffset + offset, w, h, format);
                if (!i && MAX(w, h) <= KEPT_SIDE && format == GL_COMPRESSED_RGBA_S3TC_DXT5_EXT)
                    texture->texels = DDS_Unpack(buf + pixelOffset + offset, w, h);
            }
            offset += size;
            w=MAX(1,w/2); h=MAX(1,h/2);
        }
        R_SetMipChain(texture, mipMapCount - skip);
    } else if (isRGB || (flags & 0x20000)) { /* RGB or luminance */
        GLint internalFormat;
        GLenum format;
        GLenum type = GL_UNSIGNED_BYTE;
        uint32_t bpp = rgbBitCount / 8;
        bool swap_rb = false;

        if (rgbBitCount == 32 && rMask == 0x00FF0000 && gMask == 0x0000FF00 &&
            bMask == 0x000000FF && aMask == 0xFF000000) {
            internalFormat = GL_RGBA;
            format = BZ_GL_BGRA;
        } else if (rgbBitCount == 24 && rMask == 0xFF0000 && gMask == 0x00FF00 && bMask == 0x0000FF) {
            internalFormat = GL_RGB;
#ifdef BZ_GL_ES3
            format = GL_RGB; swap_rb = true;
#else
            format = GL_BGR;
#endif
        } else if (rgbBitCount == 32 && rMask == 0x000000FF && gMask == 0x0000FF00 &&
                   bMask == 0x00FF0000 && aMask == 0xFF000000) {
            internalFormat = GL_RGBA;
            format = GL_RGBA;
        } else if (rgbBitCount == 24 && rMask == 0x000000FF && gMask == 0x0000FF00 && bMask == 0x00FF0000) {
            internalFormat = GL_RGB;
            format = GL_RGB;
        } else {
            DDS_UnsupportedOnce();
            R_DeleteGLTextures(1, &texture->texid);
            ri.MemFree(texture);
            return NULL;
        }

        R_Call(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);

        uint32_t offset = 0, w = width, h = height;
        uint32_t levels = mipMapCount > 0 ? mipMapCount : 1;
        for (uint32_t i = 0; i < levels; i++) {
            uint8_t *pixels = NULL;
            if (w == 0 || h == 0) { levels--; continue; }
            uint64_t const pitch = (uint64_t)w * bpp;
            /* Only compressed levels were checked: the driver read a cut off picture past its file. */
            if (pitch > filesize || pixelOffset + offset + pitch * h > filesize) {
                fprintf(stderr, "DDS: truncated level %u (%ux%u)\n", i, w, h);
                R_DeleteGLTextures(1, &texture->texid);
                ri.MemFree(texture);
                return NULL;
            }
            if (swap_rb) {
                pixels = ri.MemAlloc(pitch * h); memcpy(pixels, buf + pixelOffset + offset, pitch * h);
                R_SwapRedBlue(pixels, w * h, bpp);
            }
            /* 32-bit DDS masks describe source bytes; share BLP's capability-aware upload policy. */
            if (bpp == 4) {
                R_LoadTextureMipLevel(texture, &(texMip_t){ buf + pixelOffset + offset, w, h, i, format == BZ_GL_BGRA ? PIXEL_BGRA : PIXEL_RGBA });
            } else {
                R_Call(glTexImage2D, GL_TEXTURE_2D, i, internalFormat, w, h, 0, format, type, pixels ? pixels : buf + pixelOffset + offset);
            }
            SAFE_DELETE(pixels, ri.MemFree);
            offset += pitch * h;
            w = MAX(w / 2, 1);
            h = MAX(h / 2, 1);
        }
        R_SetMipChain(texture, levels);
    } else {
        DDS_UnsupportedOnce();
        R_DeleteGLTextures(1, &texture->texid);
        ri.MemFree(texture);
        return NULL;
    }

    if (!dds) dds = texture;
    texture->width = width;
    texture->height = height;
    return texture;
}

#ifdef BZ_TESTS
#include "shared/test.h"
TEST(renderer_dds, retail_single_level_without_mipmap_flag) {
    /* Liberty btn-command-move.dds header: 76x76 DXT5, flags 0x81007,
     * dwMipMapCount=0; 19*19*16=5776 bytes follow its 128-byte header. */
    uint8_t header[128]={ 'D','D','S',' ',124,0,0,0,7,16,8,0,76,0,0,0,76 };
    uint32_t bytes,width,height,count;
    DDS_ParseHeader(header,&bytes,&width,&height,&count);
    T_EQ(bytes,124); T_EQ(width,76); T_EQ(height,76); T_EQ(count,1);
    header[10]|=2; header[28]=3;
    DDS_ParseHeader(header,&bytes,&width,&height,&count); T_EQ(count,3);
}

TEST(renderer_dds, a_blocks_least_alpha_by_its_ends) {
    uint8_t block[16] = { 0 };
    uint32_t seed = 1, wrong = 0;
    FOR_LOOP(n, 200000) {
        uint32_t least = 255;
        uint64_t bits = 0;
        FOR_LOOP(i, 8) {
            seed = seed * 1103515245 + 12345, block[i] = (uint8_t)(seed >> 16);
            /* ends near each other and near solid, and blocks of few codes, as pictures have them */
            if (i < 2 && n % 3) block[i] = (uint8_t)(250 + block[i] % 6);
            if (i >= 2 && n % 5 == 0) block[i] = n % 2 ? 0x00 : 0xff;
            if (i >= 2) bits |= (uint64_t)block[i] << (8 * (i - 2));
        }
        uint32_t const a = block[0], b = block[1];
        FOR_LOOP(i, 16) {
            uint32_t const code = (uint32_t)(bits >> (3 * i)) & 7;
            uint32_t const table[8] = { a, b, a > b ? (6 * a + b) / 7 : (4 * a + b) / 5, a > b ? (5 * a + 2 * b) / 7 : (3 * a + 2 * b) / 5,
                                        a > b ? (4 * a + 3 * b) / 7 : (2 * a + 3 * b) / 5, a > b ? (3 * a + 4 * b) / 7 : (a + 4 * b) / 5,
                                        a > b ? (2 * a + 5 * b) / 7 : 0, a > b ? (a + 6 * b) / 7 : 255 };
            least = MIN(least, table[code]);
        }
        wrong += DDS_BlockAlpha(block, 255) != least;
        wrong += (DDS_BlockAlpha(block, DDS_SOLID) < DDS_SOLID) != (least < DDS_SOLID);
    }
    T_EQ(wrong, 0);
}
#endif
