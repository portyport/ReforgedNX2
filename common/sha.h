/*
 * sha.h — the SHA family's shared message stream and SHA-1 (FIPS 180-4).
 *
 * SHA-1 and SHA-256 feed 64-byte blocks and end with the same padding (0x80, zeros, the bit length big-endian); only
 * the block function and the digest's width differ. common/update.c hashes downloads with SHA-256 through it;
 * common/mpq.c hashes maps with SHA-1 for Blizzard's strong signature (docs/fs-loading-architecture.md).
 */
#ifndef SHA_H
#define SHA_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define SHA1_SIZE 20 // bytes; a SHA-1 digest, the hash Blizzard's strong signature signs

#define SHA_ROL(x, n) (((x) << (n)) | ((x) >> (32 - (n))))

/* One hash in progress: the chaining words (5 for SHA-1, 8 for SHA-256), the bytes fed so far and the partial block. */
typedef struct {
    uint32_t h[8];
    uint64_t len;
    uint8_t buf[64];
    uint32_t fill;
} shaState_t;

/* Folds one 64-byte block into the chaining words. */
typedef void (*shaBlock_t)(uint32_t *h, uint8_t const *p);

static inline void Sha_Update(shaState_t *s, shaBlock_t block, void const *data, size_t size) {
    uint8_t const *p = data;
    s->len += size;
    while (size) {
        size_t const take = size < 64 - s->fill ? size : 64 - s->fill;
        memcpy(s->buf + s->fill, p, take);
        s->fill += (uint32_t)take, p += take, size -= take;
        if (s->fill == 64) block(s->h, s->buf), s->fill = 0;
    }
}

/* Pads the message and writes the first `words` chaining words big-endian: 5 for SHA-1, 8 for SHA-256. */
static inline void Sha_Final(shaState_t *s, shaBlock_t block, uint8_t *out, uint32_t words) {
    uint64_t const bits = s->len * 8;
    uint8_t const one = 0x80, zero = 0;
    uint8_t length[8];
    Sha_Update(s, block, &one, 1);
    while (s->fill != 56) Sha_Update(s, block, &zero, 1);
    for (int i = 0; i < 8; i++) length[i] = (uint8_t)(bits >> (56 - 8 * i));
    Sha_Update(s, block, length, sizeof(length));
    for (uint32_t i = 0; i < words * 4; i++) out[i] = (uint8_t)(s->h[i / 4] >> (24 - 8 * (i % 4)));
}

static inline void Sha1_Block(uint32_t *h, uint8_t const *p) {
    static uint32_t const k[4] = { 0x5a827999, 0x6ed9eba1, 0x8f1bbcdc, 0xca62c1d6 };
    uint32_t w[80], a[5];
    for (int i = 0; i < 16; i++)
        w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)(p[4 * i + 1] << 16 | p[4 * i + 2] << 8 | p[4 * i + 3]);
    for (int i = 16; i < 80; i++) w[i] = SHA_ROL(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    memcpy(a, h, sizeof(a));
    for (int i = 0; i < 80; i++) {
        uint32_t const f = i < 20 ? (a[1] & a[2]) | (~a[1] & a[3])
                         : i >= 40 && i < 60 ? (a[1] & a[2]) | (a[1] & a[3]) | (a[2] & a[3])
                         : a[1] ^ a[2] ^ a[3];
        uint32_t const t = SHA_ROL(a[0], 5) + f + a[4] + k[i / 20] + w[i];
        a[4] = a[3], a[3] = a[2], a[2] = SHA_ROL(a[1], 30), a[1] = a[0], a[0] = t;
    }
    for (int i = 0; i < 5; i++) h[i] += a[i];
}

static inline void Sha1_Init(shaState_t *s) {
    *s = (shaState_t){ .h = { 0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476, 0xc3d2e1f0 } };
}

#endif
