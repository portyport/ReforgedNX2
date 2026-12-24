/*
 * s_flac.c - a FLAC decoder, written from RFC 9639: every subframe type, predictor order, residual coding, stereo
 * mode and block size, at 4 to 24 bits a sample. Frame headers and frames are checked by their CRCs. The STREAMINFO
 * block is trusted for nothing but the length: each frame says how large it is, and the blocks are allocated by that.
 */
#include "s_codec.h"
#include <stdlib.h>

#define FLAC_STREAMINFO 34 // bytes of the STREAMINFO metadata block (RFC 9639, 8.2)
#define FLAC_MAX_BITS 24   // bits; what 32-bit arithmetic holds with a side channel's extra one. 3.0.1 uses 16 and 24
#define FLAC_MAX_ORDER 32  // samples; the longest linear predictor

/* The bits of a frame from the most significant on: acc holds n of them at its top, and below those only bits of the
 * file that follow. */
typedef struct {
    uint8_t const *p, *end;
    uint64_t acc;
    uint32_t n;
    bool bad; /* read past the end */
} flacBits_t;

typedef struct {
    uint32_t length;              /* bytes of the header, its CRC included */
    uint32_t block, rate, bits;   /* samples a channel; rate and bits are 0 when the frame leaves them to STREAMINFO */
    uint32_t channels, stereo;    /* stereo: 0 none, 8 left and side, 9 side and right, 10 mid and side */
    uint64_t number;              /* the frame's number, or its first sample's with a variable block size */
    bool variable;
} flacHeader_t;

struct flacDecoder_s {
    audioInfo_t *info;
    uint8_t const *data, *p, *end; /* p: the next frame */
    uint32_t rate, bits, channels; /* STREAMINFO's */
    uint32_t fixed;                /* samples a block of a stream with one block size, for the frame numbers */
    uint64_t pos;                  /* the next frame's first sample */
    uint32_t capacity;             /* samples a channel in planes */
    int32_t *planes;
    uint8_t crc8[256];
    uint16_t crc16[256];
};

static void Flac_Tables(flacDecoder_t *d) {
    FOR_LOOP(i, 256) {
        uint32_t a = i, b = i << 8;
        FOR_LOOP(j, 8) a = a << 1 ^ (a & 0x80 ? 0x07 : 0), b = b << 1 ^ (b & 0x8000 ? 0x8005 : 0);
        d->crc8[i] = (uint8_t)a, d->crc16[i] = (uint16_t)b;
    }
}

/* ------------------------------------------------------------------------------------------------------- bits */

static inline void Flac_Fill(flacBits_t *b) {
    if (b->end - b->p >= 8) {
        uint64_t next;
        memcpy(&next, b->p, 8);
        b->acc |= __builtin_bswap64(next) >> b->n; /* n is at most 63 here: every caller wants more bits than it has */
        b->p += (63 - b->n) >> 3;
        b->n |= 56;
        return;
    }
    for (; b->n <= 56 && b->p < b->end; b->n += 8) b->acc |= (uint64_t)*b->p++ << (56 - b->n);
}

/* The next k bits, 0 to 32. */
static inline uint32_t Flac_Bits(flacBits_t *b, uint32_t k) {
    if (b->n < k) Flac_Fill(b);
    if (b->n < k) return b->bad = true, b->acc = 0, b->n = 0, 0;
    uint32_t const v = (uint32_t)(b->acc >> 1 >> (63 - k));
    b->acc <<= k, b->n -= k;
    return v;
}

static inline int32_t Flac_Signed(flacBits_t *b, uint32_t k) {
    return k ? (int32_t)(Flac_Bits(b, k) << (32 - k)) >> (32 - k) : 0;
}

/* The zeros before the next one. */
static uint32_t Flac_Unary(flacBits_t *b) {
    for (uint32_t zeros = 0;;) {
        if (!b->n) Flac_Fill(b);
        if (!b->n) return b->bad = true, 0;
        uint32_t const z = b->acc ? (uint32_t)__builtin_clzll(b->acc) : 64;
        if (z < b->n) return b->acc = b->acc << z << 1, b->n -= z + 1, zeros + z;
        zeros += b->n, b->acc = 0, b->n = 0;
    }
}

/* ------------------------------------------------------------------------------------------------- subframes */

/* One partition's Rice codes of parameter k, zigzag folded. */
static void Flac_Rice(flacBits_t *bits, int32_t *out, uint32_t count, uint32_t k) {
    flacBits_t b = *bits;
    FOR_LOOP(i, count) {
        uint32_t v;
        if (b.n < 32) Flac_Fill(&b);
        uint32_t const z = b.acc ? (uint32_t)__builtin_clzll(b.acc) : 64;
        if (z + 1 + k <= b.n) {
            b.acc = b.acc << z << 1;
            v = z << k | (uint32_t)(b.acc >> 1 >> (63 - k));
            b.acc <<= k, b.n -= z + 1 + k;
        } else {
            uint32_t const high = Flac_Unary(&b);
            v = high << k | Flac_Bits(&b, k);
            if (b.bad) break;
        }
        out[i] = (int32_t)(v >> 1 ^ (0u - (v & 1)));
    }
    *bits = b;
}

/* The residual of a predicted subframe, after its `order` first samples (RFC 9639, 9.2.7). */
static bool Flac_Residual(flacBits_t *b, int32_t *out, uint32_t block, uint32_t order) {
    uint32_t const method = Flac_Bits(b, 2), split = Flac_Bits(b, 4), width = 4 + method, escape = (1u << width) - 1;
    uint32_t const part = block >> split;

    if (method > 1 || part << split != block || part < order) return false;
    FOR_LOOP(i, 1u << split) {
        uint32_t const skip = i ? 0 : order, k = Flac_Bits(b, width);
        int32_t *to = out + i * part + skip;
        if (k < escape) Flac_Rice(b, to, part - skip, k);
        else {
            uint32_t const raw = Flac_Bits(b, 5);
            FOR_LOOP(j, part - skip) to[j] = Flac_Signed(b, raw);
        }
        if (b->bad) return false;
    }
    return true;
}

/* The five fixed predictors: the residual is the order-th difference. Unsigned, so a damaged file only wraps. */
static void Flac_Fixed(int32_t *samples, uint32_t block, uint32_t order) {
    uint32_t *s = (uint32_t *)samples;
    if (order == 1) for (uint32_t i = 1; i < block; i++) s[i] += s[i - 1];
    else if (order == 2) for (uint32_t i = 2; i < block; i++) s[i] += 2 * s[i - 1] - s[i - 2];
    else if (order == 3) for (uint32_t i = 3; i < block; i++) s[i] += 3 * (s[i - 1] - s[i - 2]) + s[i - 3];
    else if (order == 4)
        for (uint32_t i = 4; i < block; i++) s[i] += 4 * (s[i - 1] + s[i - 3]) - 6 * s[i - 2] - s[i - 4];
}

/* A linear predictor: coef runs from the oldest sample to the newest. The narrow loop is twice as fast and holds when
 * the largest sum the coefficients can make fits 32 bits, as with most 16-bit audio. */
static void Flac_Predict(int32_t *s, uint32_t block, int32_t const *coef, uint32_t order, uint32_t shift, bool narrow) {
    for (uint32_t i = order; i < block; i++) {
        int32_t const *past = s + i - order;
        if (narrow) {
            uint32_t sum = 0;
            FOR_LOOP(j, order) sum += (uint32_t)coef[j] * (uint32_t)past[j];
            s[i] = (int32_t)((uint32_t)s[i] + (uint32_t)((int32_t)sum >> shift));
        } else {
            int64_t sum = 0;
            FOR_LOOP(j, order) sum += (int64_t)coef[j] * past[j];
            s[i] = (int32_t)((uint32_t)s[i] + (uint32_t)(sum >> shift));
        }
    }
}

static bool Flac_Linear(flacBits_t *b, int32_t *out, uint32_t block, uint32_t order, uint32_t bits) {
    int32_t coef[FLAC_MAX_ORDER];
    uint32_t const precision = Flac_Bits(b, 4) + 1;
    int32_t const shift = Flac_Signed(b, 5);
    uint64_t largest = 0;

    if (precision == 16 || shift < 0) return false; /* both are forbidden */
    FOR_LOOP(i, order) coef[order - 1 - i] = Flac_Signed(b, precision), largest += (uint64_t)abs(coef[order - 1 - i]);
    if (!Flac_Residual(b, out, block, order)) return false;
    Flac_Predict(out, block, coef, order, (uint32_t)shift, largest << (bits - 1) < 1ull << 31);
    return true;
}

static bool Flac_Subframe(flacBits_t *b, int32_t *out, uint32_t block, uint32_t bits) {
    uint32_t const head = Flac_Bits(b, 8), type = head >> 1 & 63, wasted = head & 1 ? Flac_Unary(b) + 1 : 0;
    bool const fixed = type >= 8 && type <= 12, linear = type >= 32;
    uint32_t const order = fixed ? type - 8 : linear ? type - 31 : 0;

    if (b->bad || head & 0x80 || wasted >= bits || order > block) return false;
    bits -= wasted;
    if (type == 0) {
        int32_t const v = Flac_Signed(b, bits);
        FOR_LOOP(i, block) out[i] = v;
    } else if (type == 1) {
        FOR_LOOP(i, block) out[i] = Flac_Signed(b, bits);
    } else if (fixed || linear) {
        FOR_LOOP(i, order) out[i] = Flac_Signed(b, bits);
        if (!(linear ? Flac_Linear(b, out, block, order, bits) : Flac_Residual(b, out, block, order))) return false;
        if (fixed) Flac_Fixed(out, block, order);
    } else return false;
    if (wasted) FOR_LOOP(i, block) out[i] = (int32_t)((uint32_t)out[i] << wasted);
    return !b->bad;
}

/* ---------------------------------------------------------------------------------------------------- frames */

/* The frame's number, coded as UTF-8 codes a character but up to 36 bits; false when it is no such code. */
static bool Flac_Number(flacBits_t *b, uint64_t *number) {
    uint32_t const first = Flac_Bits(b, 8);
    uint32_t const ones = (uint32_t)__builtin_clz(~(first << 24));
    if (ones == 1 || ones > 7) return false;
    *number = ones ? first & (0x7fu >> ones) : first;
    for (uint32_t i = 1; i < ones; i++) {
        uint32_t const next = Flac_Bits(b, 8);
        if (next >> 6 != 2) return false;
        *number = *number << 6 | (next & 63);
    }
    return true;
}

/* A frame header at p, or false when none is there: its sync code, no reserved value, and its CRC-8. */
static bool Flac_Header(flacDecoder_t const *d, uint8_t const *p, flacHeader_t *h) {
    static uint32_t const rates[12] = { 0, 88200, 176400, 192000, 8000, 16000, 22050, 24000, 32000, 44100, 48000, 96000 };
    static uint8_t const depths[8] = { 0, 8, 12, 0, 16, 20, 24, 32 };
    flacBits_t b = { .p = p, .end = d->end };
    uint32_t const sync = Flac_Bits(&b, 15);
    uint8_t crc = 0;

    *h = (flacHeader_t){ .variable = Flac_Bits(&b, 1) };
    uint32_t const block = Flac_Bits(&b, 4), rate = Flac_Bits(&b, 4), channels = Flac_Bits(&b, 4), depth = Flac_Bits(&b, 3);
    if (sync != 0x7ffc || !block || rate == 15 || channels > 10 || depth == 3 || Flac_Bits(&b, 1)) return false;
    if (!Flac_Number(&b, &h->number)) return false;
    h->block = block == 1 ? 192 : block < 6 ? 144u << block : block == 6 ? Flac_Bits(&b, 8) + 1
             : block == 7 ? Flac_Bits(&b, 16) + 1 : 1u << block;
    h->rate = rate < 12 ? rates[rate] : rate == 12 ? Flac_Bits(&b, 8) * 1000
            : rate == 13 ? Flac_Bits(&b, 16) : Flac_Bits(&b, 16) * 10;
    h->bits = depths[depth];
    h->channels = channels < 8 ? channels + 1 : 2, h->stereo = channels < 8 ? 0 : channels;
    uint32_t const want = Flac_Bits(&b, 8);
    h->length = (uint32_t)(b.p - p) - b.n / 8;
    if (b.bad) return false;
    FOR_LOOP(i, h->length - 1) crc = d->crc8[crc ^ p[i]];
#ifndef AUDIO_FUZZ /* the fuzzer (tools/nx/snd_check.c) damages frames past these checks */
    if (crc != want) return false;
#endif
    return true;
}

/* The first sample of the frame `h` heads. */
static uint64_t Flac_Start(flacDecoder_t const *d, flacHeader_t const *h) {
    return h->variable ? h->number : h->number * (d->fixed ? d->fixed : h->block);
}

static bool Flac_Reserve(flacDecoder_t *d, uint32_t block) {
    if (block <= d->capacity) return true;
    free(d->planes);
    d->planes = malloc((size_t)block * d->channels * sizeof(int32_t));
    d->capacity = d->planes ? block : 0;
    return d->planes != NULL;
}

/* Undo the stereo modes: the side channel is left minus right, and the mid one lost the bit the side one still has. */
static void Flac_Stereo(int32_t *a, int32_t *b, uint32_t block, uint32_t mode) {
    uint32_t *l = (uint32_t *)a, *r = (uint32_t *)b;
    if (mode == 8) FOR_LOOP(i, block) r[i] = l[i] - r[i];
    else if (mode == 9) FOR_LOOP(i, block) l[i] += r[i];
    else FOR_LOOP(i, block) {
        uint32_t const side = r[i], mid = l[i] << 1 | (side & 1);
        l[i] = (uint32_t)((int32_t)(mid + side) >> 1), r[i] = (uint32_t)((int32_t)(mid - side) >> 1);
    }
}

static int Flac_Fail(flacDecoder_t *d, cstring_t why) {
    d->info->why = why, d->p = d->end;
    return -1;
}

int Flac_Block(flacDecoder_t *d, int32_t const *planes[AUDIO_CHANNELS]) {
    flacHeader_t h;
    uint16_t crc = 0;

    if (d->info->frames && d->pos >= d->info->frames) return 0;
    if (!Flac_Header(d, d->p, &h)) {
        /* Without a length the audio ends where no frame follows: at the end, or before a tag. */
        if (!d->info->frames) return 0;
        return Flac_Fail(d, d->end - d->p < 16 ? "the FLAC file is cut short" : "damaged FLAC frame header");
    }
    if (h.channels != d->channels || (h.bits && h.bits != d->bits) || (h.rate && h.rate != d->rate))
        return Flac_Fail(d, "the FLAC format changes in the file");
    if (!Flac_Reserve(d, h.block)) return Flac_Fail(d, "out of memory");
    flacBits_t b = { .p = d->p + h.length, .end = d->end };
    FOR_LOOP(c, h.channels) {
        bool const side = (h.stereo == 9 && c == 0) || ((h.stereo == 8 || h.stereo == 10) && c == 1);
        planes[c] = d->planes + (size_t)c * d->capacity;
        if (!Flac_Subframe(&b, d->planes + (size_t)c * d->capacity, h.block, d->bits + side))
            return Flac_Fail(d, b.bad ? "the FLAC file is cut short" : "damaged FLAC frame");
    }
    Flac_Bits(&b, b.n & 7);
    uint8_t const *stop = b.p - b.n / 8;
    uint32_t const want = Flac_Bits(&b, 16);
    if (b.bad) return Flac_Fail(d, "the FLAC file is cut short");
#ifndef AUDIO_FUZZ
    for (uint8_t const *p = d->p; p < stop; p++) crc = (uint16_t)(crc << 8 ^ d->crc16[crc >> 8 ^ *p]);
    if (crc != want) return Flac_Fail(d, "damaged FLAC frame");
#else
    (void)crc, (void)want;
#endif
    if (h.stereo) Flac_Stereo(d->planes, d->planes + d->capacity, h.block, h.stereo);
    d->p = stop + 2;
    d->pos += h.block;
    /* The last block may be padded past the length. */
    return d->info->frames && d->pos > d->info->frames ? (int)(h.block - (d->pos - d->info->frames)) : (int)h.block;
}

/* A frame does not say how long it is, so the next one is looked for: a header with a good CRC whose number continues
 * this one's. No residual is decoded, so a song's end is found in milliseconds. */
uint64_t Flac_Skip(flacDecoder_t *d, uint64_t frame) {
    flacHeader_t h, next;
    if (frame < d->pos) d->p = d->data, d->pos = 0;
    while (Flac_Header(d, d->p, &h) && d->pos + h.block <= frame) {
        uint8_t const *p = d->p + h.length;
        for (; p < d->end && (p = memchr(p, 0xff, d->end - p)); p++)
            if (Flac_Header(d, p, &next) && next.variable == h.variable && next.channels == d->channels &&
                Flac_Start(d, &next) == Flac_Start(d, &h) + h.block) break;
        if (!p || p >= d->end) break;
        d->p = p, d->pos += h.block;
    }
    return d->pos;
}

/* The metadata blocks up to the first frame; only STREAMINFO is read, and a file without it takes the first frame's
 * word. */
static cstring_t Flac_Metadata(flacDecoder_t *d) {
    flacHeader_t h;
    bool last = false;
    if (d->end - d->p < 4 || memcmp(d->p, "fLaC", 4)) return "no FLAC file";
    for (d->p += 4; !last;) {
        if (d->end - d->p < 4) return "the FLAC file is cut short";
        uint32_t const length = d->p[1] << 16 | d->p[2] << 8 | d->p[3], type = d->p[0] & 127;
        last = d->p[0] >> 7;
        d->p += 4;
        if (length > (size_t)(d->end - d->p)) return "the FLAC file is cut short";
        if (!type && length >= FLAC_STREAMINFO) {
            flacBits_t b = { .p = d->p, .end = d->end };
            uint32_t const least = Flac_Bits(&b, 16), most = Flac_Bits(&b, 16);
            Flac_Bits(&b, 24), Flac_Bits(&b, 24);
            d->fixed = least == most ? most : 0;
            d->rate = Flac_Bits(&b, 20), d->channels = Flac_Bits(&b, 3) + 1, d->bits = Flac_Bits(&b, 5) + 1;
            uint64_t const high = Flac_Bits(&b, 4);
            d->info->frames = high << 32 | Flac_Bits(&b, 32);
        }
        d->p += length;
    }
    d->data = d->p;
    if (!Flac_Header(d, d->p, &h)) return "no FLAC frame after the metadata";
    if (h.rate) d->rate = h.rate;
    if (h.bits) d->bits = h.bits;
    d->channels = h.channels;
    if (!d->fixed) d->fixed = h.block;
    if (!d->rate) return "the FLAC file names no sample rate";
    return d->bits >= 4 && d->bits <= FLAC_MAX_BITS ? NULL : "FLAC of that many bits a sample is not supported";
}

flacDecoder_t *Flac_Open(uint8_t const *data, uint32_t size, audioInfo_t *info) {
    flacDecoder_t *d = calloc(1, sizeof(*d));
    *info = (audioInfo_t){ .why = "out of memory" };
    if (!d) return NULL;
    d->info = info, d->p = data, d->end = data + size;
    Flac_Tables(d);
    if ((info->why = Flac_Metadata(d))) return Flac_Close(d), NULL;
    info->rate = d->rate, info->channels = d->channels, info->bits = d->bits;
    return d;
}

void Flac_Close(flacDecoder_t *d) {
    if (d) free(d->planes);
    free(d);
}
