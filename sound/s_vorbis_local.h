#ifndef s_vorbis_local_h
#define s_vorbis_local_h

#include "s_codec.h"

/* What the parts of the Vorbis decoder share: s_ogg.c takes the packets out of the pages, s_vorbis_setup.c reads the
 * three header packets into the tables below, s_mdct.c is the transform, and s_vorbis.c decodes the audio packets. */

#define VORBIS_FAST_BITS 10    // bits; codewords up to this long are found by one table read, longer ones by a search
#define VORBIS_FLOOR_POINTS 65 // points of a floor 1 curve, the format's limit
#define VORBIS_MAX_VALUES (1u << 20) // codewords and floats all codebooks may hold together; 3.0.1's files need up to 73067

/* ------------------------------------------------------------------------------------------------------ bits */

/* A packet's bits from the least significant on. Reading past the end answers 0 and sets eof, which is no error in an
 * audio packet: what it had not said by then is silence. */
typedef struct {
    uint8_t const *p, *end;
    uint64_t acc;
    uint32_t n;
    bool eof;
} vorbisBits_t;

static inline void Vorbis_Fill(vorbisBits_t *b) {
    if (b->end - b->p >= 8) {
        uint64_t next;
        memcpy(&next, b->p, 8); /* both targets are little-endian */
        b->acc |= next << b->n;  /* n is below 64: every caller has fewer than 32 bits */
        b->p += (63 - b->n) >> 3;
        b->n |= 56;
        return;
    }
    for (; b->n <= 56 && b->p < b->end; b->n += 8) b->acc |= (uint64_t)*b->p++ << b->n;
}

/* The next k bits, 0 to 32. */
static inline uint32_t Vorbis_Bits(vorbisBits_t *b, uint32_t k) {
    if (b->n < k) Vorbis_Fill(b);
    if (b->n < k) return b->eof = true, b->p = b->end, b->acc = 0, b->n = 0, 0;
    uint32_t const v = (uint32_t)(b->acc & ((1ull << k) - 1));
    b->acc >>= k, b->n -= k;
    return v;
}

/* The bits a number up to v takes: 0 for 0, 3 for 4 to 7. */
static inline uint32_t Vorbis_Log(uint32_t v) { return v ? 32 - (uint32_t)__builtin_clz(v) : 0; }

/* ------------------------------------------------------------------------------------------------------- ogg */

typedef struct {
    uint8_t const *next, *end;  /* next: where to look for the next page */
    uint8_t const *lacing, *body; /* the page being read: its segment lengths and the bytes not taken yet */
    uint32_t segments, segment, last; /* last: the segment its last whole packet ends on, or none (UINT32_MAX) */
    uint32_t serial, sequence;
    int64_t granule;
    bool begins, continues, ends;     /* the page's flags: first of its stream, starts inside a packet, last */
    uint8_t *join;                    /* a packet that spans pages, put together */
    uint32_t joined, capacity;
    bool spent;                       /* join was handed out and starts over */
    bool torn;                        /* bytes were passed over that were no good page */
    uint32_t const *crc;
} oggReader_t;

typedef struct {
    uint8_t const *data; /* valid until the next packet is read */
    uint32_t size;
    int64_t granule;     /* of the page when this is the last packet to end on it, else -1 */
    bool last;           /* the stream ends with it */
} oggPacket_t;

void Ogg_MakeCrc(uint32_t table[256]);
/* The next page with a good checksum, of any stream. */
bool Ogg_ReadPage(oggReader_t *r);
/* The next packet of the stream r->serial. */
bool Ogg_ReadPacket(oggReader_t *r, oggPacket_t *out);
/* Forget the page and the packet being read and go on at `at`. */
void Ogg_Restart(oggReader_t *r, uint8_t const *at);
/* A page's bytes when a whole one of the stream r->serial starts at p, its granule position with it; 0 when not. Not
 * checked against its checksum: for a walk along the file. */
uint32_t Ogg_PageAt(oggReader_t const *r, uint8_t const *p, bool *ours, int64_t *granule);

/* ----------------------------------------------------------------------------------------------------- setup */

/* A codebook: a prefix code for the numbers 0 to entries - 1, and for a vector book `dims` floats for each. A code is
 * packed as the entry << 6 | its length. */
typedef struct {
    uint32_t dims, entries, bits; /* bits: what `fast` is indexed by, at most VORBIS_FAST_BITS */
    uint32_t *fast;               /* the codes by the next bits; 0 for one longer than that */
    uint32_t *codes, *longer;     /* the longer codewords, first bit on top, ascending; and the codes they stand for */
    uint32_t num_longer;
    float *values;                /* NULL for a book of numbers only */
} vorbisBook_t;

typedef struct {
    uint8_t partitions, multiplier;
    uint8_t part_class[31];
    struct { uint8_t dims, bits, master; int16_t books[8]; } classes[16]; /* a book of -1 stands for zeros */
    uint32_t points;
    uint16_t x[VORBIS_FLOOR_POINTS];
    uint8_t order[VORBIS_FLOOR_POINTS];                           /* the points by x */
    uint8_t low[VORBIS_FLOOR_POINTS], high[VORBIS_FLOOR_POINTS]; /* each one's neighbours among those before it */
} vorbisFloor_t;

typedef struct {
    uint32_t type, begin, end, part, classes, classbook;
    int16_t books[64][8]; /* by class and pass; -1 for none */
} vorbisResidue_t;

typedef struct {
    uint32_t submaps, steps;
    uint8_t magnitude[256], angle[256]; /* the channels of each coupling step */
    uint8_t mux[AUDIO_CHANNELS];
    uint8_t floor[16], residue[16];
} vorbisMapping_t;

/* The transform of one block size (s_mdct.c). */
typedef struct {
    uint32_t size;          /* the block's samples; it has half as many coefficients */
    float *twist;           /* size/4 cosines, then as many sines */
    float *turns;           /* the FFT's factors, stage by stage */
    float *slope;           /* the window's rising half, size/2 */
} mdct_t;

typedef struct {
    uint32_t channels, rate;
    uint32_t num_books, num_floors, num_residues, num_mappings, num_modes;
    uint64_t num_values;    /* codewords and floats in the books */
    vorbisBook_t *books;
    vorbisFloor_t *floors;
    vorbisResidue_t *residues;
    vorbisMapping_t *mappings;
    struct { uint8_t large, mapping; } modes[64];
    mdct_t mdct[2];
} vorbisSetup_t;

/* The first and the third header packet; NULL, or what is wrong with it. */
cstring_t Vorbis_ReadIdent(vorbisSetup_t *s, oggPacket_t const *packet);
cstring_t Vorbis_ReadSetup(vorbisSetup_t *s, oggPacket_t const *packet);
void Vorbis_FreeSetup(vorbisSetup_t *s);
/* The packed code of a word longer than the fast table's; 0 when there is none. */
uint32_t Vorbis_LongCode(vorbisBook_t const *book, uint32_t bits);

bool Mdct_Make(mdct_t *m, uint32_t size);
void Mdct_Free(mdct_t *m);
/* The DCT-IV of size/2 coefficients, in place; temp holds as many. The inverse MDCT's block is this with its quarters
 * mirrored: for h = size/2, block[i] = x[h/2 + i] up to h/2, -x[3h/2 - 1 - i] up to 3h/2 and -x[i - 3h/2] from there. */
void Mdct_Run(mdct_t const *m, float *x, float *temp);

#endif
