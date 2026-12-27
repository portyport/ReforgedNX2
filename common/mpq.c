/*
 * mpq.c — Pure C MPQ archive reader (War3.mpq compatible)
 *
 * Implements reading of Warcraft III MPQ archives without external dependencies.
 * Supports:
 *  - MPQ v1/v2 format
 *  - File lookup by name
 *  - ZLIB, PKWARE DCL, adaptive Huffman, and Blizzard ADPCM decompression
 *  - Uncompressed files
 *
 * Based on StormLib specifications and MPQ format documentation.
 */


#include "sys_lock.h" /* first: on Windows its windows.h defines what mpq.h falls back to */
#include "mpq.h"
#include "sha.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <zlib.h>
#undef far /* Drop zlib's 16-bit zconf.h empty macro so unity modules can use 'far'. */
#include "vendor/blast/blast.h"
#ifdef __EMSCRIPTEN__
#include "port/web/src/web_archive.h"
#endif

#ifndef true
#define true 1
#endif
#ifndef false
#define false 0
#endif

#define MPQ_HASH_TABLE_OFFSET 0
#define MPQ_HASH_NAME_A 1
#define MPQ_HASH_NAME_B 2
#define MPQ_HASH_FILE_KEY 3
#define MPQ_KEY_HASH_TABLE 0xC3AF3770
#define MPQ_KEY_BLOCK_TABLE 0xEC83B3A3
#define MPQ_HASH_ENTRY_DELETED 0xFFFFFFFE
#define MPQ_HASH_ENTRY_FREE 0xFFFFFFFF
#define MPQ_BLOCK_INDEX_MASK 0x0FFFFFFF
#define MPQ_SECTOR_SIZE_SHIFT_MAX 15 // Storm max; 1<<(15+9) = 16 MiB sectors (protected WC3 maps)
#define MPQ_SECTOR_TABLE_EXTRA 0x400 // bytes; StormLib's limit on data between a sector table and its first sector
#define MPQ_FILE_COMPRESS 0x00000200
#define MPQ_FILE_IMPLODE 0x00000100
#define MPQ_FILE_ENCRYPTED 0x00010000
#define MPQ_FILE_KEY_V2 0x00020000
#define MPQ_FILE_SINGLE_UNIT 0x01000000
#define MPQ_COMPRESSION_ZLIB 0x02
#define MPQ_FILE_EXISTS 0x80000000u
#define MPQ_STRONG_SIGNATURE_SIZE 260 // bytes; 'NGIS' plus a 256-byte RSA block, the last bytes of a signed archive
#define MPQ_STRONG_SIGNATURE_ID MAKEFOURCC('N', 'G', 'I', 'S') // strong signature tag, as it reads little-endian
#define MPQ_RSA_WORDS 64 // 32-bit words; a 2048-bit RSA number, the size of Blizzard's strong-signature keys
#define MPQ_DIGEST_CHUNK 0x10000 // bytes; how much of a map the strong-signature digest reads at a time (StormLib's)
#define MPQ_MAP_HEADER_ID MAKEFOURCC('H', 'M', '3', 'W') // 'HM3W': the 512-byte Warcraft III map header before the MPQ

#define MPQ_COMP_HUFF         0x01 // mask bit; adaptive Huffman compression
#define MPQ_COMP_PKWARE       0x08 // mask bit; PKWARE DCL compression
#define MPQ_COMP_ADPCM_MONO   0x40 // mask bit; one-channel Blizzard ADPCM
#define MPQ_COMP_ADPCM_STEREO 0x80 // mask bit; two-channel Blizzard ADPCM
#define MPQ_HUFF_SYMBOLS      258 // symbols; 256 bytes plus end and escape markers
#define MPQ_HUFF_NODES        515 // nodes; full adaptive tree capacity
#define MPQ_HUFF_PEEK_BITS    8 // bits; one table step decodes most WAVE-profile symbols (a 256-entry table per tree)
#define MPQ_ADPCM_INIT_STEP   44 // table index; Blizzard ADPCM initial quantizer step

typedef struct mpqHuffNode_s {
    struct mpqHuffNode_s *next, *prev, *parent, *low;
    uint32_t value, weight;
} mpqHuffNode_t;

/* Where MPQ_HUFF_PEEK_BITS bits lead from the root: a leaf in `bits` bits, or the node reached after all of them. An
 * entry holds while its gen matches the tree's; the tree changes only when a new symbol is inserted. */
typedef struct {
    mpqHuffNode_t *node;
    uint32_t gen, bits;
} mpqHuffPeek_t;

typedef struct {
    mpqHuffNode_t head, nodes[MPQ_HUFF_NODES];
    mpqHuffNode_t *symbols[MPQ_HUFF_SYMBOLS];
    uint32_t used, gen;
    mpqHuffPeek_t peek[1 << MPQ_HUFF_PEEK_BITS];
} mpqHuffTree_t;

typedef struct {
    uint8_t const *cur, *end;
    uint32_t bits, count;
} mpqBitReader_t;

typedef struct {
    uint8_t const *src;
    uint32_t src_size;
    uint8_t *dst;
    uint32_t dst_size;
    uint32_t out_size;
} mpqDecompress_t;

/* WC3 voice sectors use profile 7: a stereo-oriented distribution also used
 * for Blizzard's ordinary 5-bit ADPCM stream before channel reconstruction. */
static uint8_t const mpq_huff_profile7[256] = {
    0xc3,0xd9,0xef,0x3d,0xf9,0x7c,0xe9,0x1e,0xfd,0xab,0xf1,0x2c,0xfc,0x5b,0xfe,0x17,
    [64]=0xbd,0xd9,0xec,0x3d,0xf5,0x7d,0xe8,0x1d,0xfb,0xae,0xf0,0x2c,0xfb,0x5c,0xff,0x18,
    [128]=0x70,0x6c
};

static int const mpq_adpcm_next[32] = {
    -1,0,-1,4,-1,2,-1,6,-1,1,-1,5,-1,3,-1,7,
    -1,1,-1,5,-1,3,-1,7,-1,2,-1,4,-1,6,-1,8
};

static int const mpq_adpcm_step[89] = {
    7,8,9,10,11,12,13,14,16,17,19,21,23,25,28,31,34,37,41,45,50,55,60,66,73,80,88,97,107,118,
    130,143,157,173,190,209,230,253,279,307,337,371,408,449,494,544,598,658,724,796,876,963,1060,
    1166,1282,1411,1552,1707,1878,2066,2272,2499,2749,3024,3327,3660,4026,4428,4871,5358,5894,
    6484,7132,7845,8630,9493,10442,11487,12635,13899,15289,16818,18500,20350,22385,24623,27086,
    29794,32767
};

static void Mpq_HuffLink(mpqHuffNode_t *at, mpqHuffNode_t *node) {
    node->next = at->next; node->prev = at; at->next->prev = node; at->next = node;
}

static void Mpq_HuffRemove(mpqHuffNode_t *node) {
    if (!node->next) return;
    node->prev->next = node->next; node->next->prev = node->prev; node->next = node->prev = NULL;
}

static mpqHuffNode_t *Mpq_HuffNew(mpqHuffTree_t *tree, uint32_t value, uint32_t weight, mpqHuffNode_t *at) {
    if (tree->used >= MPQ_HUFF_NODES) return NULL;
    mpqHuffNode_t *node = &tree->nodes[tree->used++];
    memset(node, 0, sizeof(*node)); node->value = value; node->weight = weight; Mpq_HuffLink(at, node);
    return node;
}

static mpqHuffNode_t *Mpq_HuffHigher(mpqHuffTree_t *tree, mpqHuffNode_t *node, uint32_t weight) {
    for (; node != &tree->head; node = node->prev) if (node->weight >= weight) return node;
    return &tree->head;
}

static uint32_t Mpq_HuffFix(mpqHuffTree_t *tree, mpqHuffNode_t *node, uint32_t max_weight) {
    if (node->weight >= max_weight) return node->weight;
    mpqHuffNode_t *higher = Mpq_HuffHigher(tree, tree->head.prev, node->weight);
    Mpq_HuffRemove(node); Mpq_HuffLink(higher, node);
    return max_weight;
}

/* Build the exact initial FGK tree selected by the stream's profile byte. */
static bool Mpq_HuffBuild(mpqHuffTree_t *tree, uint32_t profile) {
    if (profile != 7) return false;
    memset(tree, 0, sizeof(*tree)); tree->head.next = tree->head.prev = &tree->head;
    uint32_t max_weight = 0;
    FOR_LOOP(i, 256) {
        if (!mpq_huff_profile7[i]) continue;
        mpqHuffNode_t *node = Mpq_HuffNew(tree, i, mpq_huff_profile7[i], &tree->head);
        if (!node) return false;
        tree->symbols[i] = node; max_weight = Mpq_HuffFix(tree, node, max_weight);
    }
    tree->symbols[256] = Mpq_HuffNew(tree, 256, 1, tree->head.prev);
    tree->symbols[257] = Mpq_HuffNew(tree, 257, 1, tree->head.prev);
    for (mpqHuffNode_t *low = tree->head.prev; low != &tree->head;) {
        mpqHuffNode_t *high = low->prev;
        if (high == &tree->head) break;
        mpqHuffNode_t *parent = Mpq_HuffNew(tree, 0, high->weight + low->weight, &tree->head);
        if (!parent) return false;
        low->parent = high->parent = parent; parent->low = low;
        max_weight = Mpq_HuffFix(tree, parent, max_weight); low = high->prev;
    }
    return true;
}

static void Mpq_HuffRebalance(mpqHuffTree_t *tree, mpqHuffNode_t *node) {
    for (; node; node = node->parent) {
        node->weight++;
        mpqHuffNode_t *higher = Mpq_HuffHigher(tree, node->prev, node->weight);
        mpqHuffNode_t *swap = higher->next;
        if (swap == node) continue;
        Mpq_HuffRemove(swap); Mpq_HuffLink(node, swap);
        Mpq_HuffRemove(node); Mpq_HuffLink(higher, node);
        mpqHuffNode_t *low = swap->parent->low, *parent = node->parent;
        if (parent->low == node) parent->low = swap;
        if (low == swap) swap->parent->low = node;
        node->parent = swap->parent; swap->parent = parent;
    }
}

static bool Mpq_HuffInsert(mpqHuffTree_t *tree, uint32_t value) {
    mpqHuffNode_t *escape = tree->head.prev;
    mpqHuffNode_t *high = Mpq_HuffNew(tree, escape->value, escape->weight, tree->head.prev);
    mpqHuffNode_t *low = Mpq_HuffNew(tree, value, 0, tree->head.prev);
    if (!high || !low) return false;
    high->parent = low->parent = escape; escape->low = low;
    tree->symbols[value] = low; Mpq_HuffRebalance(tree, low);
    return true;
}

static bool Mpq_ReadBits(mpqBitReader_t *r, uint32_t count, uint32_t *value) {
    while (r->count < count) {
        if (r->cur >= r->end) return false;
        r->bits |= (uint32_t)*r->cur++ << r->count; r->count += 8;
    }
    *value = r->bits & ((1u << count) - 1); r->bits >>= count; r->count -= count;
    return true;
}

/* The next count bits without consuming them; false near the stream's end, where the decoder walks bit by bit. */
static bool Mpq_PeekBits(mpqBitReader_t *r, uint32_t count, uint32_t *value) {
    while (r->count < count && r->cur < r->end) r->bits |= (uint32_t)*r->cur++ << r->count, r->count += 8;
    *value = r->bits & ((1u << count) - 1);
    return r->count >= count;
}

/* The node MPQ_HUFF_PEEK_BITS bits of code lead to, walked from the root once per tree change. Decoding walked every
 * bit of every symbol, which made Huffman 3/4 of reading WC3's 22 MB ambient loops (0.6 s each at map load). */
static mpqHuffNode_t *Mpq_HuffPeek(mpqHuffTree_t *tree, uint32_t code) {
    mpqHuffPeek_t *peek = &tree->peek[code];
    if (peek->gen != tree->gen) {
        mpqHuffNode_t *node = tree->head.next;
        uint32_t n = 0;
        for (; node->low && n < MPQ_HUFF_PEEK_BITS; n++) node = code >> n & 1 ? node->low->prev : node->low;
        *peek = (mpqHuffPeek_t){ .node = node, .gen = tree->gen, .bits = n };
    }
    return peek->node;
}

static bool Mpq_HuffDecode(uint8_t const *src, uint32_t src_size, uint8_t *dst, uint32_t cap, uint32_t *out_size) {
    mpqBitReader_t bits = { src, src + src_size, 0, 0 };
    mpqHuffTree_t tree;
    uint32_t profile, used = 0;
    if (!Mpq_ReadBits(&bits, 8, &profile) || !Mpq_HuffBuild(&tree, profile)) return false;
    tree.gen = 1;
    while (used < cap) {
        mpqHuffNode_t *node = tree.head.next;
        uint32_t code;
        if (Mpq_PeekBits(&bits, MPQ_HUFF_PEEK_BITS, &code)) {
            node = Mpq_HuffPeek(&tree, code);
            bits.bits >>= tree.peek[code].bits; bits.count -= tree.peek[code].bits;
        }
        while (node->low) {
            uint32_t bit;
            if (!Mpq_ReadBits(&bits, 1, &bit)) return false;
            node = bit ? node->low->prev : node->low;
        }
        uint32_t value = node->value;
        if (value == 256) { *out_size = used; return true; }
        if (value == 257) {
            if (!Mpq_ReadBits(&bits, 8, &value) || !Mpq_HuffInsert(&tree, value)) return false;
            node = tree.symbols[value]; Mpq_HuffRebalance(&tree, node); tree.gen++;
        }
        dst[used++] = (uint8_t)value;
    }
    *out_size = used;
    return true;
}

static void Mpq_WriteShort(uint8_t **dst, int value) {
    (*dst)[0] = (uint8_t)value; (*dst)[1] = (uint8_t)(value >> 8); *dst += 2;
}

/* Expand Blizzard's byte-coded differential samples into interleaved PCM16. */
static bool Mpq_AdpcmDecode(uint8_t const *src, uint32_t src_size, uint8_t *dst, uint32_t cap, uint32_t channels, uint32_t *out_size) {
    if (channels < 1 || channels > 2 || src_size < 2 + channels * 2 || cap < channels * 2) return false;
    uint8_t const *cur = src + 2, *end = src + src_size;
    uint8_t *out = dst, *out_end = dst + cap;
    int shift = src[1], channel = (int)channels - 1;
    int predicted[2] = {0}, step_index[2] = { MPQ_ADPCM_INIT_STEP, MPQ_ADPCM_INIT_STEP };
    FOR_LOOP(i, channels) {
        predicted[i] = (short)(cur[0] | (cur[1] << 8)); cur += 2; Mpq_WriteShort(&out, predicted[i]);
    }
    while (cur < end) {
        int code = *cur++;
        channel = (channel + 1) % (int)channels;
        if (code == 0x80) {
            if (step_index[channel]) step_index[channel]--;
        } else if (code == 0x81) {
            step_index[channel] += 8;
            if (step_index[channel] > 88) step_index[channel] = 88;
            channel = (channel + 1) % (int)channels;
            continue;
        } else {
            int step = mpq_adpcm_step[step_index[channel]], diff = step >> shift;
            FOR_LOOP(bit, 6) if (code & (1 << bit)) diff += step >> bit;
            predicted[channel] += (code & 0x40) ? -diff : diff;
            if (predicted[channel] < -32768) predicted[channel] = -32768;
            if (predicted[channel] > 32767) predicted[channel] = 32767;
            step_index[channel] += mpq_adpcm_next[code & 0x1f];
            if (step_index[channel] < 0) step_index[channel] = 0;
            if (step_index[channel] > 88) step_index[channel] = 88;
        }
        if (out_end - out < 2) break;
        Mpq_WriteShort(&out, predicted[channel]);
    }
    *out_size = (uint32_t)(out - dst);
    return *out_size != 0;
}

static unsigned Mpq_BlastInput(void *how, unsigned char **buf) { return 0; }

static int Mpq_BlastOutput(void *how, unsigned char *buf, unsigned len) {
    mpqDecompress_t *p = how;
    if (len > p->dst_size - p->out_size) return 1;
    memcpy(p->dst + p->out_size, buf, len); p->out_size += len;
    return 0;
}

/* Decode the MPQ method byte in Blizzard's prescribed method order. */
static bool Mpq_DecompressSector(mpqDecompress_t *p) {
    if (!p || !p->src || !p->dst || !p->src_size || !p->dst_size) return false;
    if (p->src_size == p->dst_size) { memcpy(p->dst, p->src, p->src_size); p->out_size = p->src_size; return true; }
    uint8_t mask = p->src[0];
    if (mask == MPQ_COMP_PKWARE) {
        unsigned left = p->src_size - 1;
        unsigned char *in = (unsigned char *)p->src + 1;
        p->out_size = 0;
        return blast(Mpq_BlastInput, NULL, Mpq_BlastOutput, p, &left, &in) == 0;
    }
    if (mask == MPQ_COMPRESSION_ZLIB) {
        uLongf size = p->dst_size;
        if (uncompress(p->dst, &size, p->src + 1, p->src_size - 1) != Z_OK) return false;
        p->out_size = (uint32_t)size; return true;
    }
    if (mask == MPQ_COMP_ADPCM_MONO || mask == MPQ_COMP_ADPCM_STEREO)
        return Mpq_AdpcmDecode(p->src + 1, p->src_size - 1, p->dst, p->dst_size, mask == MPQ_COMP_ADPCM_STEREO ? 2 : 1, &p->out_size);
    if (mask == (MPQ_COMP_HUFF | MPQ_COMP_ADPCM_MONO) || mask == (MPQ_COMP_HUFF | MPQ_COMP_ADPCM_STEREO)) {
        uint8_t *tmp = malloc(p->dst_size);
        uint32_t tmp_size = 0, channels = mask & MPQ_COMP_ADPCM_STEREO ? 2 : 1;
        if (!tmp) return false;
        bool huff_ok = Mpq_HuffDecode(p->src + 1, p->src_size - 1, tmp, p->dst_size, &tmp_size);
        bool ok = huff_ok && Mpq_AdpcmDecode(tmp, tmp_size, p->dst, p->dst_size, channels, &p->out_size);
        free(tmp); return ok;
    }
    fprintf(stderr, "MPQ: unsupported sector compression mask 0x%02x\n", mask);
    return false;
}

#ifdef MPQ_TEST_API
bool Mpq_TestDecompressSector(uint8_t const *src, uint32_t src_size, uint8_t *dst, uint32_t dst_size, uint32_t *out_size) {
    mpqDecompress_t p = { src, src_size, dst, dst_size, 0 };
    bool ok = Mpq_DecompressSector(&p);
    if (out_size) *out_size = p.out_size;
    return ok;
}
#endif

/* The MPQ header as Warcraft III's Storm reads it. Storm never reads dwArchiveSize, reads every archive as format 0
 * whatever wFormatVersion and dwHeaderSize say, and reads only the low byte of wSectorSizeShift; map protectors fill
 * those with junk (SFileOpenArchiveSource). */
typedef struct {
    uint32_t dwID;                 // "MPQ\x1a"
    uint32_t dwHeaderSize;         // Size of MPQ header; 32 for format 0, junk in protected maps
    uint32_t dwArchiveSize;        // Size of entire archive; never read, as Storm never reads it
    uint16_t wFormatVersion;      // 0 for v1, 1 for v2, etc.; Warcraft III reads every archive as 0
    uint16_t wSectorSizeShift;    // Sector size is 512 << its low byte (usually 3 = 4096); the high byte is junk
    uint32_t dwHashTablePos;       // Offset to hash table from archive start
    uint32_t dwBlockTablePos;      // Offset to block table from archive start
    uint32_t dwHashTableSize;      // Number of hash table entries
    uint32_t dwBlockTableSize;     // Number of block table entries
} mpqHeaderV1_t;

typedef struct {
    uint32_t dwNameHash1;          // First name hash
    uint32_t dwNameHash2;          // Second name hash
    uint16_t wLocale;             // Locale
    uint8_t bPlatform;             // Platform
    uint8_t bFlags;                // Flags
    uint32_t dwBlockIndex;         // Block table index (or 0xFFFFFFFF for free/deleted)
} mpqHashEntry_t;

typedef struct {
    uint32_t dwBlockOffset;        // Offset from MPQ header
    uint32_t dwBlockSize;          // Compressed size
    uint32_t dwFileSize;           // Uncompressed size
    uint32_t dwFlags;              // File flags
} mpqBlockEntry_t;

struct mpq_cache_entry;

/* One open archive. `lock` serialises everything that moves the shared read position or touches the shared sector
 * buffer and lookup cache: the local server thread and the client thread read the same archives
 * (docs/architecture/threads.md). File handles (mpqFile_t) belong to one thread at a time and need no lock. */
typedef struct {
    sysMutex_t lock;
    FILE *fp;
#ifdef __EMSCRIPTEN__
    webArchive_t window;
#endif
    uint8_t const *memory;
    uint32_t memory_size;
    uint32_t memory_pos;
    char filename[256];
    uint32_t base_offset;
    struct mpq_cache_entry **lookup_cache;
    uint32_t lookup_cache_size;
    mpqHeaderV1_t header;
    mpqHashEntry_t *hashtable;
    uint32_t hash_held; /* hash slots the file holds; slots of dwHashTableSize past its end hold no file */
    mpqBlockEntry_t *blocktable;
    uint32_t sector_size;
    uint8_t *sector_buffer;
    bool write_mode;
    uint32_t write_hash_table_size;
    struct mpq_write_entry *write_entries;
    uint32_t write_count;
    uint32_t write_capacity;
    struct cascStorage_s *casc; /* a Reforged folder instead of an MPQ (common/casc_reader.inc); no table above is set */
} mpqArchive_t;

/* Blizzard's Warcraft III map key, which signs every map Blizzard shipped: the modulus of szWarcraft3MapPublicKey in
 * StormLib's src/SFileVerify.cpp (MIT, Ladislav Zezula; the public keys were made by Jean-Francois Roy for MPQKit), as
 * 32-bit words, least significant first. Its exponent is 65537. */
static uint32_t const mpq_war3_map_key[MPQ_RSA_WORDS] = {
    0x07fef8e9, 0xc2a6c5e8, 0xa75d177a, 0x568e6441, 0x114a040b, 0x029fdaa7, 0xfc068b40, 0x53739e23,
    0x0d834f90, 0x018e86bb, 0x0865ff4f, 0xe1e88924, 0x47ae9b85, 0xbca197c4, 0xac444799, 0xed574b99,
    0xd86470a2, 0xf706e969, 0x91bf8b06, 0x3bc81288, 0x2ba66b29, 0xd22d5551, 0x25d60ace, 0x148449cd,
    0x3da0d280, 0x95e10a89, 0x898ded55, 0x4e7d7eee, 0x11d73016, 0xe129e39b, 0xdeeb3970, 0x4069ccc5,
    0x86a5fb1b, 0x6aba9bca, 0xa30aa8f5, 0xfa3a56db, 0x1fac34d6, 0xc9397c44, 0xc0ee255b, 0x6feee625,
    0x07827152, 0x1efbe9f7, 0x6859098a, 0x93a7405b, 0xc8d8a072, 0x6083864e, 0x5f6e4c63, 0xdf03c7dd,
    0xd9b77788, 0x5708faf1, 0x1b1ed49b, 0xc15b5a85, 0xa19af8b2, 0xe70dadfa, 0x0bbd2436, 0xecd25b82,
    0xe524d727, 0x407e62e9, 0x83fa818e, 0x239573b2, 0x468179cb, 0xe38b3381, 0x4510dd4b, 0xd41c2495,
};
/* The key SFileVerifyStrongSignature checks against: Blizzard's, or a test's own (Mpq_TestSetStrongKey). */
static uint32_t const *mpq_strong_key = mpq_war3_map_key;

typedef struct {
    mpqArchive_t *archive;
    handle_t owner_archive;
    uint8_t *owner_memory;
    uint32_t block_index;
    uint32_t file_size;
    uint32_t current_pos;
    uint32_t compressed_size;
    uint32_t flags;
    uint32_t file_key;
    uint32_t sector_count;
    uint32_t *sector_offsets;
    /* Last decompressed sector (or whole SINGLE_UNIT file). Small reads used to inflate
     * the sector again every call; protected maps with 2 MB sectors took minutes. */
    uint8_t *cache_data;
    uint32_t cache_size;
    uint32_t cache_sector_plus1; /* 0 = empty */
    struct cascFile_s *casc;     /* a file of a CASC storage: only file_size and current_pos above are used */
    _Atomic uint32_t *nested_users; /* counted down on close: the kept archive this file reads from (cascNested_t) */
} mpqFile_t;

typedef struct {
    mpqArchive_t *archive;
    uint32_t current_index;
    uint32_t file_count;
    char **files;
    char mask[MAX_PATH];
} mpqFind_t;

typedef struct mpq_cache_entry {
    char *name;
    uint32_t block_index;
    struct mpq_cache_entry *next;
} mpqCacheEntry_t;

typedef struct mpq_write_entry {
    char *name;
    uint32_t offset;
    uint32_t block_size;
    uint32_t file_size;
    uint32_t flags;
} mpqWriteEntry_t;

#define STORM_BUFFER_SIZE 0x500

static uint32_t storm_buffer[STORM_BUFFER_SIZE];

#include "casc_reader.inc"
/* Published with release order after the table is filled, read with acquire: a thread that sees it set also sees
 * the whole table (the server and client threads may both hash a name first). */
static atomic_bool storm_buffer_ready;
static sysMutex_t storm_buffer_lock = SYS_MUTEX_INIT;

static void InitStormBuffer(void)
{
    uint32_t seed = 0x00100001;
    uint32_t index1, index2, i;

    Sys_MutexLock(&storm_buffer_lock);
    if (atomic_load_explicit(&storm_buffer_ready, memory_order_acquire)) {
        Sys_MutexUnlock(&storm_buffer_lock);
        return;
    }

    for (index1 = 0; index1 < 0x100; index1++) {
        for (index2 = index1, i = 0; i < 5; i++, index2 += 0x100) {
            uint32_t temp1, temp2;

            seed = (seed * 125 + 3) % 0x2AAAAB;
            temp1 = (seed & 0xFFFF) << 0x10;

            seed = (seed * 125 + 3) % 0x2AAAAB;
            temp2 = (seed & 0xFFFF);

            storm_buffer[index2] = (temp1 | temp2);
        }
    }

    atomic_store_explicit(&storm_buffer_ready, true, memory_order_release);
    Sys_MutexUnlock(&storm_buffer_lock);
}

static uint8_t AsciiToUpper(uint8_t ch)
{
    if (ch >= 'a' && ch <= 'z') {
        return ch - 0x20;
    }
    if (ch == '/') {
        return '\\';
    }
    return ch;
}

static uint32_t HashString(char const *str, uint32_t hash_type)
{
    uint32_t seed1 = 0x7FED7FED;
    uint32_t seed2 = 0xEEEEEEEE;
    uint8_t ch;

    if (!atomic_load_explicit(&storm_buffer_ready, memory_order_acquire)) {
        InitStormBuffer();
    }

    while (*str) {
        ch = AsciiToUpper((uint8_t)*str++);
        seed1 = storm_buffer[(hash_type * 0x100) + ch] ^ (seed1 + seed2);
        seed2 = ch + seed1 + seed2 + (seed2 << 5) + 3;
    }

    return seed1;
}

#define MPQ_HASH_KEY2_MIX 0x400

static void NormalizeMpqPath(char *s)
{
    while (*s) {
        if (*s == '/') {
            *s = '\\';
        }
        s++;
    }
}

static void TrimEdgeSlashes(char *s)
{
    size_t len = strlen(s);

    while (len > 0 && (s[len - 1] == '\\' || s[len - 1] == '/')) {
        s[--len] = '\0';
    }
    while (*s == '\\' || *s == '/') {
        memmove(s, s + 1, strlen(s));
    }
}

static uint32_t CacheKeyHash(char const *str)
{
    uint32_t hash = 2166136261u;

    while (*str) {
        uint8_t ch = (uint8_t)*str++;
        if (ch == '/') {
            ch = '\\';
        } else if (ch >= 'A' && ch <= 'Z') {
            ch = (uint8_t)(ch + 0x20);
        }
        hash ^= ch;
        hash *= 16777619u;
    }

    return hash;
}

static void CanonicalizeMpqKey(char const *src, char *dst, size_t dst_size)
{
    size_t i = 0;

    if (!src || !dst || dst_size == 0) {
        return;
    }

    while (*src && i + 1 < dst_size) {
        char ch = *src++;
        if (ch == '/') {
            ch = '\\';
        } else if (ch >= 'A' && ch <= 'Z') {
            ch = (char)(ch + 0x20);
        }
        dst[i++] = ch;
    }
    dst[i] = '\0';
    TrimEdgeSlashes(dst);
}

static bool LookupCachedBlock(mpqArchive_t *mpq, char const *fileName, uint32_t *block_index)
{
    char key[1024];
    uint32_t hash;
    mpqCacheEntry_t *entry;

    if (!mpq->lookup_cache || mpq->lookup_cache_size == 0) {
        return false;
    }

    CanonicalizeMpqKey(fileName, key, sizeof(key));
    hash = CacheKeyHash(key);
    entry = mpq->lookup_cache[hash & (mpq->lookup_cache_size - 1)];
    while (entry) {
        if (!strcmp(entry->name, key)) {
            *block_index = entry->block_index;
            return true;
        }
        entry = entry->next;
    }

    return false;
}

static void CacheBlockLookup(mpqArchive_t *mpq, char const *fileName, uint32_t block_index)
{
    char key[1024];
    uint32_t hash;
    mpqCacheEntry_t *entry;

    if (!mpq->lookup_cache || mpq->lookup_cache_size == 0) {
        return;
    }

    CanonicalizeMpqKey(fileName, key, sizeof(key));
    hash = CacheKeyHash(key);
    entry = (mpqCacheEntry_t *)malloc(sizeof(mpqCacheEntry_t));
    if (!entry) {
        return;
    }
    entry->name = (char *)malloc(strlen(key) + 1);
    if (!entry->name) {
        free(entry);
        return;
    }
    memcpy(entry->name, key, strlen(key) + 1);
    entry->block_index = block_index;
    entry->next = mpq->lookup_cache[hash & (mpq->lookup_cache_size - 1)];
    mpq->lookup_cache[hash & (mpq->lookup_cache_size - 1)] = entry;
}

static bool PathCharEquals(char a, char b)
{
    if (a >= 'A' && a <= 'Z') {
        a = (char)(a + 0x20);
    }
    if (b >= 'A' && b <= 'Z') {
        b = (char)(b + 0x20);
    }
    return a == b;
}

static bool HasArchiveExtensionAt(cstring_t path, size_t dot)
{
    static cstring_t const exts[] = { ".mpq", ".w3m", ".w3x", ".w3n", NULL };

    for (uint32_t i = 0; exts[i]; i++) {
        bool match = true;
        for (uint32_t j = 0; exts[i][j]; j++) {
            if (!path[dot + j] || !PathCharEquals(path[dot + j], exts[i][j])) {
                match = false;
                break;
            }
        }
        if (match) {
            char next = path[dot + strlen(exts[i])];
            return next == '/' || next == '\\';
        }
    }
    return false;
}

/* Finds a file's block the way Warcraft III's Storm does: probe from the name's table-offset hash up to a free slot
 * and take the last entry with both name hashes and neutral locale and platform (StormLib's GetHashEntryLocale models
 * Storm's choice; retail archives hold only neutral entries). Protected maps add decoys with the same name hashes, a
 * platform or a junk locale, and garbage blocks: Castle Fight v1.14b has three per file. This used to start at the
 * NAME_A hash, then scan the whole table and take the first match, a decoy. */
static bool FindBlockIndex(mpqArchive_t *mpq, char const *fileName, uint32_t *block_index)
{
    uint32_t mask = mpq->header.dwHashTableSize - 1, start = HashString(fileName, MPQ_HASH_TABLE_OFFSET) & mask;
    uint32_t hash1 = HashString(fileName, MPQ_HASH_NAME_A), hash2 = HashString(fileName, MPQ_HASH_NAME_B);
    mpqHashEntry_t const *best = NULL;

    for (uint32_t index = 0; index < mpq->header.dwHashTableSize; index++) {
        uint32_t slot = (start + index) & mask;
        mpqHashEntry_t const *entry = slot < mpq->hash_held ? mpq->hashtable + slot : NULL;

        /* A slot past the end of the file holds no file and does not end the probe, like a deleted entry: Storm
         * zero-fills it, and it never decrypts to a match (SFileOpenArchiveSource). */
        if (!entry || entry->dwBlockIndex == MPQ_HASH_ENTRY_DELETED)
            continue;
        if (entry->dwBlockIndex == MPQ_HASH_ENTRY_FREE)
            break;
        /* An entry whose block lies past the block table names no file and is passed over (StormLib's
         * GetFirstHashEntry), so a neutral decoy behind the real entry cannot win. */
        if (entry->dwNameHash1 == hash1 && entry->dwNameHash2 == hash2 && !entry->wLocale && !entry->bPlatform &&
            (entry->dwBlockIndex & MPQ_BLOCK_INDEX_MASK) < mpq->header.dwBlockTableSize)
            best = entry;
    }
    if (getenv("BZ_MPQ_TRACE"))
        fprintf(stderr, "MPQ lookup: %s start=%u block=%d\n", fileName, start, best ? (int)(best->dwBlockIndex & MPQ_BLOCK_INDEX_MASK) : -1);
    if (!best)
        return false;
    *block_index = best->dwBlockIndex & MPQ_BLOCK_INDEX_MASK;
    CacheBlockLookup(mpq, fileName, *block_index);
    return true;
}

static char const *BaseNamePtr(char const *path)
{
    char const *slash1;
    char const *slash2;

    if (!path) {
        return path;
    }

    slash1 = strrchr(path, '\\');
    slash2 = strrchr(path, '/');
    if (slash2 && (!slash1 || slash2 > slash1)) {
        return slash2 + 1;
    }
    if (slash1) {
        return slash1 + 1;
    }
    return path;
}

static bool DecryptBlock(uint8_t *data, uint32_t size, uint32_t seed1)
{
    uint32_t *pdw = (uint32_t *)data;
    uint32_t nblocks = size >> 2; // uint32_t-aligned only; leftover 1-3 bytes stay ciphertext/plaintext as stored
    uint32_t seed2 = 0xEEEEEEEE;
    uint32_t index;

    if (!atomic_load_explicit(&storm_buffer_ready, memory_order_acquire)) {
        InitStormBuffer();
    }

    for (index = 0; index < nblocks; index++) {
        uint32_t value;
        uint32_t seed2_base;

        seed2_base = seed2 + storm_buffer[MPQ_HASH_KEY2_MIX + (seed1 & 0xFF)];
        value = pdw[index] ^ (seed1 + seed2_base);
        pdw[index] = value;
        seed1 = ((~seed1 << 0x15) + 0x11111111) | (seed1 >> 0x0B);
        seed2 = value + seed2_base + (seed2_base << 5) + 3;
    }

    return true;
}

static bool EncryptBlock(uint8_t *data, uint32_t size, uint32_t seed1)
{
    uint32_t *pdw = (uint32_t *)data;
    uint32_t nblocks = size >> 2; // uint32_t-aligned only; leftover 1-3 bytes stay plaintext
    uint32_t seed2 = 0xEEEEEEEE;
    uint32_t index;

    if (!atomic_load_explicit(&storm_buffer_ready, memory_order_acquire)) {
        InitStormBuffer();
    }

    for (index = 0; index < nblocks; index++) {
        uint32_t value = pdw[index];
        uint32_t seed2_base = seed2 + storm_buffer[MPQ_HASH_KEY2_MIX + (seed1 & 0xFF)];

        pdw[index] = value ^ (seed1 + seed2_base);
        seed1 = ((~seed1 << 0x15) + 0x11111111) | (seed1 >> 0x0B);
        seed2 = value + seed2_base + (seed2_base << 5) + 3;
    }

    return true;
}

#ifdef MPQ_TEST_API
uint32_t Mpq_TestHashString(char const *str, uint32_t hash_type) { return HashString(str, hash_type); }
bool Mpq_TestEncryptBlock(uint8_t *data, uint32_t size, uint32_t seed) { return EncryptBlock(data, size, seed); }
bool Mpq_TestDecryptBlock(uint8_t *data, uint32_t size, uint32_t seed) { return DecryptBlock(data, size, seed); }
#endif

static uint32_t NextPowerOfTwo(uint32_t value)
{
    uint32_t result = 1;

    while (result < value) {
        result <<= 1;
    }

    return result;
}

static void FreeWriterEntries(mpqArchive_t *mpq)
{
    uint32_t i;

    if (!mpq || !mpq->write_entries) {
        return;
    }

    for (i = 0; i < mpq->write_count; i++) {
        free(mpq->write_entries[i].name);
    }

    free(mpq->write_entries);
    mpq->write_entries = NULL;
    mpq->write_count = 0;
    mpq->write_capacity = 0;
}

static bool WriterHasEntry(mpqArchive_t *mpq, char const *fileName)
{
    uint32_t i;
    char key[1024];

    if (!mpq || !fileName) {
        return false;
    }

    CanonicalizeMpqKey(fileName, key, sizeof(key));
    for (i = 0; i < mpq->write_count; i++) {
        char existing[1024];
        CanonicalizeMpqKey(mpq->write_entries[i].name, existing, sizeof(existing));
        if (!strcmp(existing, key)) {
            return true;
        }
    }

    return false;
}

static bool WriterCompressData(uint8_t const *data, uint32_t size, uint8_t **out_data, uint32_t *out_size, uint32_t *out_flags)
{
    uint8_t *compressed, sector[8192];
    uint32_t *offsets, sectors, i, used;
    size_t capacity;

    if (!out_data || !out_size || !out_flags) {
        return false;
    }
    *out_data = NULL;
    *out_size = size;
    *out_flags = MPQ_FILE_EXISTS;
    if (!data || size == 0) {
        return true;
    }

    /* The writer's header uses shift 3 (4096 bytes). Classic Storm requires
     * sector offsets; modern SINGLE_UNIT archives do not work in WC3 1.27b. */
    sectors = size / 4096 + (size % 4096 != 0);
    capacity = (size_t)size + ((size_t)sectors + 1) * sizeof(uint32_t);
    if (capacity > UINT32_MAX) {
        return true; /* Store raw when sector overhead cannot fit the format. */
    }
    compressed = malloc(capacity);
    if (!compressed) {
        return false;
    }
    offsets = (uint32_t *)compressed;
    used = (sectors + 1) * sizeof(uint32_t);
    for (i = 0; i < sectors; i++) {
        uint32_t length = size - i * 4096;
        uLongf packed = sizeof(sector) - 1;
        if (length > 4096) {
            length = 4096;
        }
        offsets[i] = used;
        sector[0] = MPQ_COMPRESSION_ZLIB;
        if (compress2(sector + 1, &packed, data + i * 4096, length, Z_DEFAULT_COMPRESSION) != Z_OK) {
            free(compressed);
            return false;
        }
        if (packed + 1 < length) {
            memcpy(compressed + used, sector, packed + 1);
            used += packed + 1;
        } else {
            memcpy(compressed + used, data + i * 4096, length);
            used += length;
        }
    }
    offsets[sectors] = used;
    if (used >= size) {
        free(compressed);
        return true;
    }
    *out_data = compressed;
    *out_size = used;
    *out_flags = MPQ_FILE_EXISTS | MPQ_FILE_COMPRESS;
    return true;
}

static bool WriterAddData(mpqArchive_t *mpq, char const *archivedName, uint8_t const *data, uint32_t size)
{
    mpqWriteEntry_t *entry;
    uint8_t *compressed = NULL;
    uint8_t const *to_write = data;
    uint32_t write_size = size;
    uint32_t flags = MPQ_FILE_EXISTS;
    long pos;
    char path[1024];

    if (!mpq || !mpq->write_mode || !archivedName || !*archivedName) {
        return false;
    }

    strncpy(path, archivedName, sizeof(path) - 1);
    path[sizeof(path) - 1] = '\0';
    NormalizeMpqPath(path);
    TrimEdgeSlashes(path);
    if (*path == '\0' || WriterHasEntry(mpq, path)) {
        return false;
    }

    if (!WriterCompressData(data, size, &compressed, &write_size, &flags)) {
        return false;
    }
    if (compressed) {
        to_write = compressed;
    }

    if (fseek(mpq->fp, 0, SEEK_END) != 0) {
        free(compressed);
        return false;
    }
    pos = ftell(mpq->fp);
    if (pos < 0 || (unsigned long)pos > 0xFFFFFFFFu) {
        free(compressed);
        return false;
    }
    if (write_size > 0 && (!to_write || fwrite(to_write, 1, write_size, mpq->fp) != write_size)) {
        free(compressed);
        return false;
    }
    free(compressed);

    if (mpq->write_count == mpq->write_capacity) {
        uint32_t next = mpq->write_capacity ? mpq->write_capacity * 2 : 16;
        mpqWriteEntry_t *tmp = (mpqWriteEntry_t *)realloc(mpq->write_entries, next * sizeof(*tmp));
        if (!tmp) {
            return false;
        }
        mpq->write_entries = tmp;
        mpq->write_capacity = next;
    }

    entry = &mpq->write_entries[mpq->write_count++];
    memset(entry, 0, sizeof(*entry));
    entry->name = (char *)malloc(strlen(path) + 1);
    if (!entry->name) {
        mpq->write_count--;
        return false;
    }
    memcpy(entry->name, path, strlen(path) + 1);
    entry->offset = (uint32_t)pos - mpq->base_offset;
    entry->block_size = write_size;
    entry->file_size = size;
    entry->flags = flags;
    return true;
}

static bool FinalizeCreatedArchive(mpqArchive_t *mpq)
{
    mpqHeaderV1_t header;
    mpqHashEntry_t *hash_table = NULL;
    mpqBlockEntry_t *block_table = NULL;
    uint32_t total_entries;
    uint32_t hash_size;
    uint32_t block_size = 0;
    uint32_t offset;
    long table_pos;
    uint32_t i;
    bool ok = false;

    if (!mpq || !mpq->write_mode || !mpq->fp) {
        return false;
    }

    for (i = 0; i < mpq->write_count; i++) {
        block_size += (uint32_t)strlen(mpq->write_entries[i].name) + 1;
    }
    block_size += (uint32_t)strlen("(listfile)") + 1;

    {
        uint8_t *listfile_data = (uint8_t *)malloc(block_size ? block_size : 1);
        if (!listfile_data) {
            goto done;
        }

        offset = 0;
        for (i = 0; i < mpq->write_count; i++) {
            size_t len = strlen(mpq->write_entries[i].name);
            memcpy(listfile_data + offset, mpq->write_entries[i].name, len);
            offset += (uint32_t)len;
            listfile_data[offset++] = '\n';
        }
        memcpy(listfile_data + offset, "(listfile)", strlen("(listfile)"));
        offset += (uint32_t)strlen("(listfile)");
        listfile_data[offset++] = '\n';

        if (!WriterAddData(mpq, "(listfile)", listfile_data, offset)) {
            free(listfile_data);
            goto done;
        }
        free(listfile_data);
    }

    total_entries = mpq->write_count;
    hash_size = NextPowerOfTwo(MAX(mpq->write_hash_table_size, total_entries * 2));
    if (hash_size < 16) {
        hash_size = 16;
    }

    if (fseek(mpq->fp, 0, SEEK_END) != 0) {
        goto done;
    }
    table_pos = ftell(mpq->fp);
    if (table_pos < 0 || (unsigned long)table_pos > 0xFFFFFFFFu) {
        goto done;
    }

    hash_table = (mpqHashEntry_t *)malloc(hash_size * sizeof(*hash_table));
    block_table = (mpqBlockEntry_t *)malloc(total_entries * sizeof(*block_table));
    if (!hash_table || !block_table) {
        goto done;
    }

    for (i = 0; i < hash_size; i++) {
        hash_table[i].dwNameHash1 = 0xFFFFFFFF;
        hash_table[i].dwNameHash2 = 0xFFFFFFFF;
        hash_table[i].wLocale = 0xFFFF;
        hash_table[i].bPlatform = 0xFF;
        hash_table[i].bFlags = 0xFF;
        hash_table[i].dwBlockIndex = MPQ_HASH_ENTRY_FREE;
    }

    memset(block_table, 0, total_entries * sizeof(*block_table));

    memset(&header, 0, sizeof(header));
    header.dwID = 0x1A51504D;
    header.dwHeaderSize = sizeof(header);
    header.wFormatVersion = 0;
    header.wSectorSizeShift = 3;
    header.dwHashTableSize = hash_size;
    header.dwBlockTableSize = total_entries;

    offset = (uint32_t)table_pos - mpq->base_offset;
    for (i = 0; i < total_entries; i++) {
        mpqWriteEntry_t *entry = &mpq->write_entries[i];
        uint32_t slot = HashString(entry->name, MPQ_HASH_TABLE_OFFSET) & (hash_size - 1);

        block_table[i].dwBlockOffset = entry->offset;
        block_table[i].dwBlockSize = entry->block_size;
        block_table[i].dwFileSize = entry->file_size;
        block_table[i].dwFlags = entry->flags;

        while (hash_table[slot].dwBlockIndex != MPQ_HASH_ENTRY_FREE) {
            slot = (slot + 1) & (hash_size - 1);
        }

        hash_table[slot].dwNameHash1 = HashString(entry->name, MPQ_HASH_NAME_A);
        hash_table[slot].dwNameHash2 = HashString(entry->name, MPQ_HASH_NAME_B);
        hash_table[slot].wLocale = 0;
        hash_table[slot].bPlatform = 0;
        hash_table[slot].bFlags = 0;
        hash_table[slot].dwBlockIndex = i;
    }

    header.dwHashTablePos = offset;
    offset += hash_size * sizeof(*hash_table);
    header.dwBlockTablePos = offset;
    offset += total_entries * sizeof(*block_table);
    header.dwArchiveSize = offset;

    EncryptBlock((uint8_t *)hash_table, hash_size * sizeof(*hash_table), MPQ_KEY_HASH_TABLE);
    EncryptBlock((uint8_t *)block_table, total_entries * sizeof(*block_table), MPQ_KEY_BLOCK_TABLE);

    if (fwrite(hash_table, sizeof(*hash_table), hash_size, mpq->fp) != hash_size) {
        goto done;
    }
    if (fwrite(block_table, sizeof(*block_table), total_entries, mpq->fp) != total_entries) {
        goto done;
    }
    if (fseek(mpq->fp, (long)mpq->base_offset, SEEK_SET) != 0) {
        goto done;
    }
    if (fwrite(&header, sizeof(header), 1, mpq->fp) != 1) {
        goto done;
    }
    if (fflush(mpq->fp) != 0) {
        goto done;
    }

    ok = true;

done:
    free(hash_table);
    free(block_table);
    return ok;
}

/* Whether a sector offset table reads as one, so the reader can tell a plain table from an encrypted one. Storm never
 * reads the block's compressed size, and protected maps fill it with junk (Castle Fight v1.14b: 5 bytes for every
 * file), so this checks the table the way StormLib's AllocateSectorOffsets does: the offsets ascend, no sector is
 * larger than a sector, and at most MPQ_SECTOR_TABLE_EXTRA bytes follow the table. It used to bound the offsets by
 * the compressed size and refused those maps. */
static bool SectorTableLooksValid(uint32_t const *offsets, uint32_t sector_count, uint32_t sector_size)
{
    if (!offsets || !sector_count || !offsets[0] || offsets[0] > (sector_count + 1) * 4 + MPQ_SECTOR_TABLE_EXTRA)
        return false;
    for (uint32_t i = 0; i < sector_count; i++)
        if (offsets[i + 1] < offsets[i] || offsets[i + 1] - offsets[i] > sector_size)
            return false;
    return true;
}


static bool TryInflateSector(uint8_t const *compressed, uint32_t compressed_size, uint32_t uncompressed_size, uint8_t *out, uint32_t *out_size)
{
    z_stream zs;
    int zlib_ret;
    uint8_t const *payload = compressed;
    uint32_t payload_size = compressed_size;

    if (!compressed || !out || !out_size || compressed_size == 0) {
        return false;
    }

    if (compressed_size > 1 && compressed[0] == MPQ_COMPRESSION_ZLIB) {
        payload = compressed + 1;
        payload_size = compressed_size - 1;
    }

    memset(&zs, 0, sizeof(zs));
    zs.avail_in = payload_size;
    zs.next_in = (Bytef *)payload;
    zs.avail_out = uncompressed_size;
    zs.next_out = out;

    zlib_ret = inflateInit(&zs);
    if (zlib_ret != Z_OK) {
        memset(&zs, 0, sizeof(zs));
        zs.avail_in = compressed_size;
        zs.next_in = (Bytef *)compressed;
        zs.avail_out = uncompressed_size;
        zs.next_out = out;
        zlib_ret = inflateInit2(&zs, -MAX_WBITS);
        if (zlib_ret != Z_OK) {
            return false;
        }
    }

    zlib_ret = inflate(&zs, Z_FINISH);
    inflateEnd(&zs);
    if (zlib_ret != Z_STREAM_END) {
        return false;
    }

    *out_size = zs.total_out;
    return true;
}

static bool MpqSeek(mpqArchive_t *mpq, uint32_t offset)
{
    uint32_t pos;

    if (!mpq) {
        return false;
    }
    pos = mpq->base_offset + offset;
    if (mpq->memory) {
        if (pos > mpq->memory_size) {
            return false;
        }
        mpq->memory_pos = pos;
        return true;
    }
#ifdef __EMSCRIPTEN__
    /* Seek only on a cache miss. An actual fseek discards the buffered sectors. */
    mpq->window.pos = pos;
    return mpq->fp != NULL;
#else
    return mpq->fp && fseek(mpq->fp, pos, SEEK_SET) == 0;
#endif
}

static size_t MpqRead(mpqArchive_t *mpq, void *buffer, size_t size)
{
    size_t available;

    if (!mpq || !buffer || size == 0) {
        return 0;
    }
    if (mpq->memory) {
        if (mpq->memory_pos >= mpq->memory_size) {
            return 0;
        }
        available = mpq->memory_size - mpq->memory_pos;
        if (size > available) {
            size = available;
        }
        memcpy(buffer, mpq->memory + mpq->memory_pos, size);
        mpq->memory_pos += (uint32_t)size;
        return size;
    }
#ifdef __EMSCRIPTEN__
    return mpq->fp ? Web_ReadArchive(&mpq->window, mpq->fp, buffer, size) : 0;
#else
    return mpq->fp ? fread(buffer, 1, size, mpq->fp) : 0;
#endif
}

static void MpqFreeReadArchive(mpqArchive_t *mpq)
{
    if (!mpq) {
        return;
    }
    SAFE_DELETE(mpq->casc, Casc_Close);
    if (mpq->lookup_cache) {
        uint32_t i;
        for (i = 0; i < mpq->lookup_cache_size; i++) {
            mpqCacheEntry_t *entry = mpq->lookup_cache[i];
            while (entry) {
                mpqCacheEntry_t *next = entry->next;
                free(entry->name);
                free(entry);
                entry = next;
            }
        }
        free(mpq->lookup_cache);
    }
    SAFE_DELETE(mpq->hashtable, free);
    SAFE_DELETE(mpq->blocktable, free);
    SAFE_DELETE(mpq->sector_buffer, free);
    SAFE_DELETE(mpq->fp, fclose);
    free(mpq);
}

/* The size of the archive's source, the memory block or the file: Storm reads the tables only as far as it goes. */
static uint32_t MpqSourceSize(mpqArchive_t *mpq)
{
    long end;

    if (mpq->memory)
        return mpq->memory_size;
    end = fseek(mpq->fp, 0, SEEK_END) ? -1 : ftell(mpq->fp);
    return end > 0 ? (uint32_t)end : 0;
}

/* Bytes from an offset relative to the MPQ header to the end of the source. The sum is 32-bit, as in Storm: BOBA
 * protected maps place the block table before the header with a "negative" offset. */
static uint32_t MpqBytesFrom(mpqArchive_t const *mpq, uint32_t end, uint32_t offset)
{
    uint32_t pos = mpq->base_offset + offset;

    return pos < end ? end - pos : 0;
}

/* Reads `size` bytes of the hash or block table at `offset` and decrypts them. */
static bool MpqReadTable(mpqArchive_t *mpq, uint32_t offset, void *table, uint32_t size, uint32_t key)
{
    return MpqSeek(mpq, offset) && MpqRead(mpq, table, size) == size && DecryptBlock((uint8_t *)table, size, key);
}

static bool SFileOpenArchiveSource(mpqArchive_t *mpq, handle_t *archive)
{
    mpqHeaderV1_t *hdr = &mpq->header;
    unsigned char probe[1024];
    size_t read;
    long archive_offset = -1;
    uint32_t end, blocks;
    char note[256]; /* what was read past in a protected header: four short clauses */
    int len = 0;
    size_t i;

    if (!mpq || !archive) {
        return false;
    }

    mpq->lookup_cache_size = 4096;
    mpq->lookup_cache = (mpqCacheEntry_t **)calloc(mpq->lookup_cache_size, sizeof(mpqCacheEntry_t *));
    if (!mpq->lookup_cache) {
        goto fail;
    }

    read = MpqRead(mpq, probe, sizeof(probe));
    for (i = 0; i + 4 <= read; i++) {
        if (probe[i] == 'M' && probe[i + 1] == 'P' && probe[i + 2] == 'Q' && probe[i + 3] == 0x1A) {
            archive_offset = (long)i;
            break;
        }
    }
    if (archive_offset < 0) {
        goto fail;
    }
    mpq->base_offset = (uint32_t)archive_offset;

    if (!MpqSeek(mpq, 0)) {
        goto fail;
    }

    // Read MPQ header
    if (MpqRead(mpq, &mpq->header, sizeof(mpqHeaderV1_t)) != sizeof(mpqHeaderV1_t)) {
        goto fail;
    }

    // Verify MPQ signature
    if (mpq->header.dwID != 0x1A51504D) {  // "MPQ\x1a"
        goto fail;
    }

    /* Warcraft III's Storm reads every archive as format 0 and checks dwHeaderSize only against a 32-byte minimum, and
     * it reads only the low byte of the sector shift (StormLib, ConvertMpqHeaderToFormat4, models both). It also reads
     * as much of each table as the file holds and zero-fills the rest (StormLib, LoadMpqTable). Protected maps fill
     * those fields with junk: Castle Fight v1.14b has header size 0x504f7856, shift 0xff0c and 60,000 blocks in an
     * 843 KB map, Spazzler maps 0x100000 hash slots. This reader refused such maps, which Warcraft III plays; it now
     * reads them as Storm does and says in one line what it read past. A zero-filled block holds no file, so the block
     * table is cut to the blocks the file holds, as StormLib cuts it. A zero-filled hash slot matches no name and does
     * not end a probe, so the hash table keeps its size, which lookups mask by, and its slots past hash_held count as
     * deleted (FindBlockIndex). */
    if (hdr->wFormatVersion || hdr->dwHeaderSize != sizeof(*hdr))
        len += snprintf(note + len, sizeof(note) - len, " header size 0x%x and format %u ignored;", hdr->dwHeaderSize, hdr->wFormatVersion);
    if (hdr->wSectorSizeShift & 0xFF00)
        len += snprintf(note + len, sizeof(note) - len, " sector shift 0x%04x read as %u;", hdr->wSectorSizeShift, hdr->wSectorSizeShift & 0xFF);
    hdr->wSectorSizeShift &= 0xFF;
    end = MpqSourceSize(mpq);
    mpq->hash_held = MIN(MpqBytesFrom(mpq, end, hdr->dwHashTablePos) / sizeof(mpqHashEntry_t), hdr->dwHashTableSize);
    blocks = MpqBytesFrom(mpq, end, hdr->dwBlockTablePos) / sizeof(mpqBlockEntry_t);
    if (mpq->hash_held < hdr->dwHashTableSize)
        len += snprintf(note + len, sizeof(note) - len, " hash table of %u slots holds %u in the file;", hdr->dwHashTableSize, mpq->hash_held);
    if (blocks < hdr->dwBlockTableSize)
        len += snprintf(note + len, sizeof(note) - len, " block table of %u entries cut to the %u in the file;", hdr->dwBlockTableSize, blocks);
    if (len)
        fprintf(stderr, "MPQ: %s: read as Warcraft III reads it:%.*s\n", mpq->filename, len - 1, note);
    /* Sector size is 512 << wSectorSizeShift. Storm accepts up to shift 15 (16 MiB).
     * Protected maps such as DotA v6.83d use that max; never clamp it down to 4096. */
    if (hdr->wSectorSizeShift > MPQ_SECTOR_SIZE_SHIFT_MAX) {
        fprintf(stderr, "MPQ: unsupported wSectorSizeShift %u (max %u)\n", hdr->wSectorSizeShift, MPQ_SECTOR_SIZE_SHIFT_MAX);
        goto fail;
    }
    /* A table that starts past the end of the file is not one Storm can read: the header is fake (StormLib's
     * ERROR_FAKE_MPQ_HEADER). */
    if ((hdr->dwHashTableSize && !mpq->hash_held) || (hdr->dwBlockTableSize && !blocks)) {
        fprintf(stderr, "MPQ: %s: hash table at 0x%x or block table at 0x%x starts past the end of the file\n", mpq->filename, hdr->dwHashTablePos, hdr->dwBlockTablePos);
        goto fail;
    }
    hdr->dwBlockTableSize = MIN(blocks, hdr->dwBlockTableSize);
    mpq->sector_size = 1u << (hdr->wSectorSizeShift + 9);

    // Allocate sector buffer (one scratch sector; 16 MiB once at open is acceptable)
    mpq->sector_buffer = (uint8_t *)malloc(mpq->sector_size);
    if (!mpq->sector_buffer) {
        fprintf(stderr, "MPQ: failed to allocate %u-byte sector buffer\n", mpq->sector_size);
        goto fail;
    }
    mpq->hashtable = (mpqHashEntry_t *)malloc(mpq->hash_held * sizeof(mpqHashEntry_t));
    mpq->blocktable = (mpqBlockEntry_t *)malloc(hdr->dwBlockTableSize * sizeof(mpqBlockEntry_t));
    if (!mpq->hashtable || !mpq->blocktable ||
        !MpqReadTable(mpq, hdr->dwHashTablePos, mpq->hashtable, mpq->hash_held * sizeof(mpqHashEntry_t), MPQ_KEY_HASH_TABLE) ||
        !MpqReadTable(mpq, hdr->dwBlockTablePos, mpq->blocktable, hdr->dwBlockTableSize * sizeof(mpqBlockEntry_t), MPQ_KEY_BLOCK_TABLE))
        goto fail;

    *archive = (handle_t)mpq;
    return true;

fail:
    MpqFreeReadArchive(mpq);
    return false;
}

bool SFileIsStorageFolder(cstring_t folder) { return folder && Casc_IsStorage(folder); }

bool SFileIsStorage(handle_t archive) { return archive && ((mpqArchive_t *)archive)->casc; }
void SFileSetGraphics(graphicsMode_t mode, bool teen) {
    casc_graphics.mode = (uint32_t)mode < GRAPHICS_MODES ? mode : GRAPHICS_CLASSIC;
    casc_graphics.teen = teen;
}
void SFileSetClassicArt(uint32_t art) { casc_graphics.classic = art; }
void SFileSetQuenching(cstring_t folder, quenchingLook_t look, bool light) {
    snprintf(casc_graphics.mod_path, sizeof(casc_graphics.mod_path), "%s", folder);
    casc_graphics.mod = (uint32_t)look < QUENCHING_LOOKS ? look : QUENCHING_OFF;
    casc_graphics.mod_light = light;
}
quenchingLook_t SFileQuenching(handle_t archive) {
    return SFileIsStorage(archive) ? ((mpqArchive_t *)archive)->casc->mod : QUENCHING_OFF;
}
cstring_t SFileQuenchingVersion(handle_t archive) {
    return SFileIsStorage(archive) ? ((mpqArchive_t *)archive)->casc->mod_version : "";
}
bool SFileQuenchingIn(handle_t archive, graphicsMode_t mode) {
    return SFileIsStorage(archive) && ((mpqArchive_t *)archive)->casc->mod_graphics >> mode & 1;
}
void SFileSetLanguages(cstring_t text, cstring_t speech) {
    snprintf(casc_graphics.text, sizeof(casc_graphics.text), "%s", text);
    snprintf(casc_graphics.speech, sizeof(casc_graphics.speech), "%s", speech);
}
cstring_t SFileInstalledLanguages(handle_t archive, bool speech) {
    mpqArchive_t const *mpq = archive;
    if (!SFileIsStorage(archive)) return "";
    return speech ? mpq->casc->speeches : mpq->casc->texts;
}
void SFileUseGraphics(handle_t archive) {
    if (!SFileIsStorage(archive)) return;
    mpqArchive_t *mpq = archive;
    Sys_MutexLock(&mpq->lock);
    Casc_DefaultLayers(mpq->casc);
    Sys_MutexUnlock(&mpq->lock);
}
graphicsMode_t SFileGraphics(handle_t archive) {
    return SFileIsStorage(archive) ? ((mpqArchive_t *)archive)->casc->graphics : GRAPHICS_CLASSIC;
}

bool SFileOpenArchive(cstring_t filename, uint32_t priority, uint32_t flags, handle_t *archive)
{
    mpqArchive_t *mpq;
    FILE *fp;

    (void)priority;
    (void)flags;

    if (!filename || !archive) {
        return false;
    }

    if (Casc_IsStorage(filename)) {
        if (!(mpq = calloc(1, sizeof(*mpq)))) return false;
        mpq->lock = (sysMutex_t)SYS_MUTEX_INIT;
        snprintf(mpq->filename, sizeof(mpq->filename), "%s", filename);
        if ((mpq->casc = Casc_Open(filename, &mpq->lock))) return *archive = mpq, true;
        free(mpq);
        return false;
    }

    fp = fopen(filename, "rb");
    if (!fp) {
        return false;
    }

    mpq = (mpqArchive_t *)calloc(1, sizeof(mpqArchive_t));
    if (!mpq) {
        fclose(fp);
        return false;
    }

    mpq->lock = (sysMutex_t)SYS_MUTEX_INIT;
    mpq->fp = fp;
    strncpy(mpq->filename, filename, sizeof(mpq->filename) - 1);
    return SFileOpenArchiveSource(mpq, archive);
}

bool SFileOpenArchiveFromMemory(void const *data, uint32_t size, uint32_t flags, handle_t *archive)
{
    mpqArchive_t *mpq;

    (void)flags;

    if (!data || size == 0 || !archive) {
        return false;
    }

    mpq = (mpqArchive_t *)calloc(1, sizeof(mpqArchive_t));
    if (!mpq) {
        return false;
    }

    mpq->lock = (sysMutex_t)SYS_MUTEX_INIT;
    mpq->memory = (uint8_t const *)data;
    mpq->memory_size = size;
    strncpy(mpq->filename, "<memory>", sizeof(mpq->filename) - 1);
    return SFileOpenArchiveSource(mpq, archive);
}

bool SFileCreateArchive(cstring_t filename, uint32_t flags, uint32_t maxFiles, handle_t *archive)
{
    (void)flags;
    return SFileCreateArchiveWithPrefix(filename, NULL, 0, maxFiles, archive);
}

/* A Warcraft III map starts with a 512-byte HM3W header (its name, flags and player count for the map list) before
 * the MPQ header; Storm finds the archive after it. The writer keeps every MPQ offset relative to that header, as
 * Storm reads them, by recording the prefix as the archive's base offset. */
bool SFileCreateArchiveWithPrefix(cstring_t filename, void const *prefix, uint32_t prefixSize, uint32_t maxFiles,
                                  handle_t *archive)
{
    mpqArchive_t *mpq;
    mpqHeaderV1_t header;
    FILE *fp;

    if (!filename || !archive || (prefixSize && !prefix)) {
        return false;
    }

    fp = fopen(filename, "wb+");
    if (!fp) {
        return false;
    }

    mpq = (mpqArchive_t *)calloc(1, sizeof(*mpq));
    if (!mpq) {
        fclose(fp);
        return false;
    }
    mpq->lock = (sysMutex_t)SYS_MUTEX_INIT;

    memset(&header, 0, sizeof(header));
    if ((prefixSize && fwrite(prefix, 1, prefixSize, fp) != prefixSize) || fwrite(&header, sizeof(header), 1, fp) != 1) {
        free(mpq);
        fclose(fp);
        return false;
    }

    mpq->fp = fp;
    mpq->base_offset = prefixSize;
    mpq->write_mode = true;
    mpq->write_hash_table_size = NextPowerOfTwo(MAX(maxFiles * 2, 16));
    strncpy(mpq->filename, filename, sizeof(mpq->filename) - 1);
    *archive = (handle_t)mpq;
    return true;
}

bool SFileAddFile(handle_t archive, cstring_t sourceFile, cstring_t archivedName)
{
    mpqArchive_t *mpq = (mpqArchive_t *)archive;
    FILE *fp;
    uint8_t *buffer;
    long size_long;
    size_t size;
    char const *name = archivedName ? archivedName : BaseNamePtr(sourceFile);
    bool ok;

    if (!mpq || !mpq->write_mode || !sourceFile || !name) {
        return false;
    }

    fp = fopen(sourceFile, "rb");
    if (!fp) {
        return false;
    }

    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return false;
    }
    size_long = ftell(fp);
    if (size_long < 0 || fseek(fp, 0, SEEK_SET) != 0) {
        fclose(fp);
        return false;
    }

    size = (size_t)size_long;
    buffer = size ? (uint8_t *)malloc(size) : NULL;
    if (size > 0 && !buffer) {
        fclose(fp);
        return false;
    }
    if (size > 0 && fread(buffer, 1, size, fp) != size) {
        free(buffer);
        fclose(fp);
        return false;
    }
    fclose(fp);

    ok = WriterAddData(mpq, name, buffer, (uint32_t)size);
    free(buffer);
    return ok;
}

bool SFileAddFileFromBuffer(handle_t archive, cstring_t archivedName, void const *data, uint32_t size)
{
    mpqArchive_t *mpq = (mpqArchive_t *)archive;

    if (!mpq || !mpq->write_mode || !archivedName || (size > 0 && !data)) {
        return false;
    }

    return WriterAddData(mpq, archivedName, (uint8_t const *)data, size);
}

/* How many files the block table holds, named or not: a map without a (listfile) may hold files no known name
 * reaches, and a tool that repacks it must say how many it could not carry over. */
uint32_t SFileCountFiles(handle_t archive)
{
    mpqArchive_t const *mpq = (mpqArchive_t const *)archive;
    uint32_t count = 0;

    if (mpq && mpq->casc) return ARRAY_COUNT(mpq->casc->entries);
    if (!mpq || mpq->write_mode || !mpq->blocktable) {
        return 0;
    }
    for (uint32_t i = 0; i < mpq->header.dwBlockTableSize; i++) {
        count += (mpq->blocktable[i].dwFlags & MPQ_FILE_EXISTS) != 0;
    }
    return count;
}

/* Reads `size` bytes at `pos` from the start of the source, before the archive's own offset: the strong signature
 * covers the Warcraft III map header too. */
static bool MpqReadAt(mpqArchive_t *mpq, uint32_t pos, void *buf, uint32_t size)
{
    if (mpq->memory)
        return pos <= mpq->memory_size && size <= mpq->memory_size - pos && memcpy(buf, mpq->memory + pos, size);
    return !fseek(mpq->fp, pos, SEEK_SET) && fread(buf, 1, size, mpq->fp) == size;
}

static uint32_t MpqLe32(uint8_t const *p) { return (uint32_t)(p[0] | p[1] << 8 | p[2] << 16) | (uint32_t)p[3] << 24; }

/* The digest a map's strong signature signs (StormLib's CalculateMpqHashSha1 with the file-name tail): SHA-1 over the
 * source from the 'HM3W' map header (from the archive when there is none) up to the footer at `end`, then the plain
 * file name in upper case, unterminated. Called with the archive locked. */
static bool MpqStrongDigest(mpqArchive_t *mpq, uint32_t end, cstring_t name, uint8_t out[SHA1_SIZE])
{
    uint8_t *chunk = malloc(MPQ_DIGEST_CHUNK), upper[MAX_PATH];
    uint32_t pos = MpqReadAt(mpq, 0, upper, 4) && MpqLe32(upper) == MPQ_MAP_HEADER_ID ? 0 : mpq->base_offset, n = 0;
    shaState_t s;
    bool ok = chunk && pos <= end;

    Sha1_Init(&s);
    for (uint32_t take; ok && pos < end; pos += take) {
        take = MIN(end - pos, MPQ_DIGEST_CHUNK);
        if ((ok = MpqReadAt(mpq, pos, chunk, take)))
            Sha_Update(&s, Sha1_Block, chunk, take);
    }
    free(chunk);
    for (cstring_t p = name; *p; p++) /* the plain name: what follows the last separator */
        if (*p == '/' || *p == '\\')
            n = 0;
        else if (n < sizeof(upper))
            upper[n++] = (uint8_t)(*p >= 'a' && *p <= 'z' ? *p - 'a' + 'A' : *p);
    Sha_Update(&s, Sha1_Block, upper, n);
    Sha_Final(&s, Sha1_Block, out, SHA1_SIZE / 4);
    return ok;
}

/* t -= n when t, with its carry word t[MPQ_RSA_WORDS], is n or more: a Montgomery product or a doubling is below 2n. */
static void MpqReduce(uint32_t *t, uint32_t const *n)
{
    int i = MPQ_RSA_WORDS - 1;
    uint64_t borrow = 0;

    if (!t[MPQ_RSA_WORDS]) {
        while (i >= 0 && t[i] == n[i])
            i--;
        if (i >= 0 && t[i] < n[i])
            return;
    }
    FOR_LOOP(j, MPQ_RSA_WORDS) {
        uint64_t const d = (uint64_t)t[j] - n[j] - borrow;
        t[j] = (uint32_t)d, borrow = d >> 63;
    }
    t[MPQ_RSA_WORDS] = 0;
}

/* r = a * b / 2^2048 mod n, Montgomery's product word by word (CIOS); a, b < n, ni = -1/n mod 2^32. r may be a or b. */
static void MpqMontMul(uint32_t *r, uint32_t const *a, uint32_t const *b, uint32_t const *n, uint32_t ni)
{
    uint32_t t[MPQ_RSA_WORDS + 2] = { 0 };

    FOR_LOOP(i, MPQ_RSA_WORDS) {
        uint64_t c = 0;
        uint32_t m;
        FOR_LOOP(j, MPQ_RSA_WORDS) c += t[j] + (uint64_t)a[j] * b[i], t[j] = (uint32_t)c, c >>= 32;
        c += t[MPQ_RSA_WORDS], t[MPQ_RSA_WORDS] = (uint32_t)c, t[MPQ_RSA_WORDS + 1] = (uint32_t)(c >> 32);
        m = t[0] * ni, c = (t[0] + (uint64_t)m * n[0]) >> 32;
        for (uint32_t j = 1; j < MPQ_RSA_WORDS; j++) c += t[j] + (uint64_t)m * n[j], t[j - 1] = (uint32_t)c, c >>= 32;
        c += t[MPQ_RSA_WORDS], t[MPQ_RSA_WORDS - 1] = (uint32_t)c;
        t[MPQ_RSA_WORDS] = t[MPQ_RSA_WORDS + 1] + (uint32_t)(c >> 32);
    }
    MpqReduce(t, n);
    memcpy(r, t, MPQ_RSA_WORDS * sizeof(*r));
}

/* out = base^power mod n for an odd 2048-bit n and base < n, numbers as MPQ_RSA_WORDS words least significant first.
 * Verifying raises to 65537; the tests also sign with a test key's private exponent. */
static void MpqModExp(uint32_t *out, uint32_t const *base, uint32_t const *power, uint32_t const *n)
{
    uint32_t r2[MPQ_RSA_WORDS + 1] = { 1 }, x[MPQ_RSA_WORDS], one[MPQ_RSA_WORDS] = { 1 }, ni = n[0];
    int bit = MPQ_RSA_WORDS * 32 - 1;

    FOR_LOOP(i, 2 * MPQ_RSA_WORDS * 32) { /* 2^4096 mod n, by doubling: brings a number into Montgomery form */
        for (int j = MPQ_RSA_WORDS; j > 0; j--)
            r2[j] = r2[j] << 1 | r2[j - 1] >> 31;
        r2[0] <<= 1;
        MpqReduce(r2, n);
    }
    /* Newton's step doubles the correct low bits of 1/n: 3 (any odd n is its own inverse mod 8), 6, 12, 24, 48 */
    FOR_LOOP(i, 4)
        ni *= 2 - n[0] * ni;
    ni = 0u - ni;
    MpqMontMul(x, base, r2, n, ni);
    while (bit > 0 && !(power[bit / 32] >> (bit % 32) & 1))
        bit--;
    memcpy(out, x, sizeof(x));
    while (bit-- > 0) {
        MpqMontMul(out, out, out, n, ni);
        if (power[bit / 32] >> (bit % 32) & 1)
            MpqMontMul(out, out, x, n, ni);
    }
    MpqMontMul(out, out, one, n, ni);
}

/* What a strong signature decrypts to for `digest`, as a number: StormLib's padded digest 0x0B, 0xBB x 235 and the
 * byte-reversed SHA-1, big-endian, so the SHA-1 itself sits in the low bytes in order. */
static void MpqStrongBlock(uint32_t out[MPQ_RSA_WORDS], uint8_t const digest[SHA1_SIZE])
{
    uint8_t b[MPQ_RSA_WORDS * 4];

    memset(b, 0xbb, sizeof(b));
    memcpy(b, digest, SHA1_SIZE);
    b[sizeof(b) - 1] = 0x0b;
    FOR_LOOP(i, MPQ_RSA_WORDS) out[i] = MpqLe32(b + 4 * i);
}

/* Blizzard signs its maps with a strong signature: the 4 bytes 'NGIS' and a 2048-bit RSA block, stored byte-reversed
 * (little-endian), appended after the archive. Retail shows the Blizzard seal only for a map whose block decrypts
 * with its Warcraft III map key to the digest of the map and its file name, so a renamed or changed map loses it.
 * The footer is the last 260 bytes of the file: in Blizzard's maps that is where the header's archive end puts it
 * (StormLib's place); protected maps carry junk there. Nothing after it may be appended unsigned. */
bool SFileVerifyStrongSignature(handle_t archive, cstring_t name)
{
    if (archive && ((mpqArchive_t *)archive)->casc) return false;
    static uint32_t const e[MPQ_RSA_WORDS] = { 65537 };
    mpqArchive_t *mpq = (mpqArchive_t *)archive;
    uint8_t footer[MPQ_STRONG_SIGNATURE_SIZE], digest[SHA1_SIZE];
    uint32_t sig[MPQ_RSA_WORDS + 1] = { 0 }, want[MPQ_RSA_WORDS], size, foot;
    bool ok;

    if (!mpq || mpq->write_mode || !name)
        return false;
    Sys_MutexLock(&mpq->lock);
    size = MpqSourceSize(mpq), foot = size - MPQ_STRONG_SIGNATURE_SIZE;
    ok = size >= mpq->base_offset + MPQ_STRONG_SIGNATURE_SIZE && MpqReadAt(mpq, foot, footer, sizeof(footer)) &&
         MpqLe32(footer) == (uint32_t)MPQ_STRONG_SIGNATURE_ID && MpqStrongDigest(mpq, foot, name, digest);
    Sys_MutexUnlock(&mpq->lock);
    if (!ok)
        return false;
    FOR_LOOP(i, MPQ_RSA_WORDS) sig[i] = MpqLe32(footer + 4 + 4 * i);
    memcpy(want, sig, sizeof(want)), MpqReduce(sig, mpq_strong_key);
    if (memcmp(want, sig, sizeof(want))) /* a block of n or more is no RSA signature */
        return false;
    MpqModExp(sig, sig, e, mpq_strong_key);
    MpqStrongBlock(want, digest);
    return !memcmp(sig, want, sizeof(want));
}

#ifdef MPQ_TEST_API
static uint32_t const *mpq_test_d; /* the test key's private exponent, for Mpq_TestSignStrong */

void Mpq_TestSetStrongKey(uint32_t const *n, uint32_t const *d)
{
    mpq_strong_key = n ? n : mpq_war3_map_key, mpq_test_d = d;
}

void Mpq_TestSha1(void const *data, size_t size, uint8_t out[20])
{
    shaState_t s;
    Sha1_Init(&s), Sha_Update(&s, Sha1_Block, data, size), Sha_Final(&s, Sha1_Block, out, SHA1_SIZE / 4);
}

/* Signs map[0, size - 260) and `name` with the test key into the map's last 260 bytes. */
bool Mpq_TestSignStrong(uint8_t *map, uint32_t size, cstring_t name)
{
    uint8_t digest[SHA1_SIZE];
    uint32_t block[MPQ_RSA_WORDS];
    handle_t archive;
    bool ok;

    if (!mpq_test_d || size < MPQ_STRONG_SIGNATURE_SIZE || !SFileOpenArchiveFromMemory(map, size, 0, &archive))
        return false;
    ok = MpqStrongDigest(archive, size - MPQ_STRONG_SIGNATURE_SIZE, name, digest);
    SFileCloseArchive(archive);
    MpqStrongBlock(block, digest);
    MpqModExp(block, block, mpq_test_d, mpq_strong_key);
    map += size - MPQ_STRONG_SIGNATURE_SIZE;
    FOR_LOOP(i, MPQ_STRONG_SIGNATURE_SIZE) /* 'NGIS', then the block little-endian */
        map[i] = (uint8_t)((i < 4 ? (uint32_t)MPQ_STRONG_SIGNATURE_ID : block[i / 4 - 1]) >> 8 * (i % 4));
    return ok;
}
#endif

bool SFileCloseArchive(handle_t archive)
{
    mpqArchive_t *mpq = (mpqArchive_t *)archive;

    if (!mpq) {
        return false;
    }

    if (mpq->write_mode) {
        bool ok = FinalizeCreatedArchive(mpq);
        FreeWriterEntries(mpq);
        SAFE_DELETE(mpq->fp, fclose);
        free(mpq);
        return ok;
    }

    MpqFreeReadArchive(mpq);

    return true;
}

static bool SFileOpenFileDirect(handle_t archive, cstring_t fileName, uint32_t searchScope, handle_t *file)
{
    mpqArchive_t *mpq = (mpqArchive_t *)archive;
    mpqFile_t *mpqfile;
    char canonical_name[1024];
    uint32_t block_index;

    if (!mpq || !fileName || !file || searchScope != SFILE_OPEN_FROM_MPQ) {
        return false;
    }
    if (mpq->casc) {
        cascFile_t *stored = Casc_OpenFile(mpq->casc, &mpq->lock, fileName);
        if (!stored) return false;
        if (!(mpqfile = calloc(1, sizeof(*mpqfile)))) return Casc_CloseFile(stored), false;
        mpqfile->archive = mpq, mpqfile->casc = stored, mpqfile->file_size = stored->entry.size;
        return *file = mpqfile, true;
    }

    /* MPQ names are case-insensitive and use backslashes; normalize every lookup before hashing. */
    CanonicalizeMpqKey(fileName, canonical_name, sizeof(canonical_name));
    if (!canonical_name[0]) {
        return false;
    }

    if (!LookupCachedBlock(mpq, canonical_name, &block_index) && !FindBlockIndex(mpq, canonical_name, &block_index))
        return false;

    if (block_index >= mpq->header.dwBlockTableSize) {
        return false;
    }

    mpqfile = (mpqFile_t *)malloc(sizeof(mpqFile_t));
    if (!mpqfile) {
        return false;
    }

    memset(mpqfile, 0, sizeof(mpqFile_t));
    mpqfile->archive = mpq;
    mpqfile->block_index = block_index;
    mpqfile->file_size = mpq->blocktable[block_index].dwFileSize;
    mpqfile->compressed_size = mpq->blocktable[block_index].dwBlockSize;
    mpqfile->flags = mpq->blocktable[block_index].dwFlags;
    mpqfile->current_pos = 0;
    mpqfile->file_key = 0;
    mpqfile->sector_count = 0;
    mpqfile->sector_offsets = NULL;

    if (mpqfile->flags & MPQ_FILE_ENCRYPTED) {
        mpqfile->file_key = HashString(BaseNamePtr(canonical_name), MPQ_HASH_FILE_KEY);
        if (mpqfile->flags & MPQ_FILE_KEY_V2) {
            mpqfile->file_key = (mpqfile->file_key + mpq->blocktable[block_index].dwBlockOffset) ^ mpqfile->file_size;
        }
    }

    if ((mpqfile->flags & MPQ_FILE_COMPRESS) && !(mpqfile->flags & MPQ_FILE_SINGLE_UNIT)) {
        uint32_t sector_count;
        uint32_t offset_count;
        mpqBlockEntry_t *block;
        bool offsets_valid = false;

        block = &mpq->blocktable[block_index];
        sector_count = (mpqfile->file_size + mpq->sector_size - 1) / mpq->sector_size;
        offset_count = sector_count + 1;
        mpqfile->sector_offsets = (uint32_t *)malloc(offset_count * sizeof(uint32_t));
        if (!mpqfile->sector_offsets) {
            free(mpqfile);
            return false;
        }

        MpqSeek(mpq, block->dwBlockOffset);
        if (MpqRead(mpq, mpqfile->sector_offsets, offset_count * sizeof(uint32_t)) != offset_count * sizeof(uint32_t)) {
            free(mpqfile->sector_offsets);
            free(mpqfile);
            return false;
        }

        offsets_valid = SectorTableLooksValid(mpqfile->sector_offsets, sector_count, mpq->sector_size);
        if (!offsets_valid && (mpqfile->flags & MPQ_FILE_ENCRYPTED)) {
            DecryptBlock((uint8_t *)mpqfile->sector_offsets, offset_count * sizeof(uint32_t), mpqfile->file_key - 1);
            offsets_valid = SectorTableLooksValid(mpqfile->sector_offsets, sector_count, mpq->sector_size);
        }
        if (!offsets_valid) {
            free(mpqfile->sector_offsets);
            free(mpqfile);
            return false;
        }

        mpqfile->sector_count = sector_count;
    }

    *file = (handle_t)mpqfile;
    return true;
}

/* The map archive `outer` of a CASC storage, kept open between lookups: the renderer asks a map for every model and
 * texture first, and a Reforged map is up to 40 MB. NULL when it is no archive or all kept ones are in use. */
static cascNested_t *Casc_NestedArchive(mpqArchive_t *mpq, cstring_t outer)
{
    cascStorage_t *casc = mpq->casc;
    cascNested_t *slot = NULL;
    handle_t file;
    uint32_t size, got = 0;

    casc->clock++;
    FOR_LOOP(i, CASC_NESTED) {
        cascNested_t *it = casc->nested + i;
        if (it->archive && !strcasecmp(it->name, outer)) return it->used_at = casc->clock, it;
        if (!it->users && (!slot || it->used_at < slot->used_at)) slot = it;
    }
    /* "A.mpq\X" asks for a tileset's own X. The tileset is a layer of the storage, no archive in it, and that was found
     * out again for every texture and model. */
    if (strlen(outer) >= sizeof(slot->name) || !strcasecmp(casc->absent, outer)) return NULL;
    if (!Casc_Find(casc, outer)) return snprintf(casc->absent, sizeof(casc->absent), "%s", outer), NULL;
    if (!slot || !SFileOpenFileDirect(mpq, outer, SFILE_OPEN_FROM_MPQ, &file)) return NULL;
    SAFE_DELETE(slot->archive, SFileCloseArchive);
    SAFE_DELETE(slot->memory, free);
    size = SFileGetFileSize(file, NULL);
    if ((slot->memory = malloc(size ? size : 1)) &&
        (!SFileReadFile(file, slot->memory, size, &got, NULL) || got != size ||
         !SFileOpenArchiveFromMemory(slot->memory, size, 0, &slot->archive)))
        SAFE_DELETE(slot->memory, free);
    SFileCloseFile(file);
    if (!slot->memory) return slot->archive = NULL;
    snprintf(slot->name, sizeof(slot->name), "%s", outer);
    slot->used_at = casc->clock;
    return slot;
}

static bool SFileOpenNestedFile(handle_t archive, cstring_t fileName, uint32_t searchScope, handle_t *file)
{
    char outerName[1024];
    cstring_t innerName;

    if (!fileName) {
        return false;
    }

    for (size_t i = 0; fileName[i]; i++) {
        handle_t outerFile;
        uint32_t outerSize;
        uint32_t bytesRead = 0;
        uint8_t *outerData;
        handle_t nestedArchive;

        if (fileName[i] != '.' || !HasArchiveExtensionAt(fileName, i)) {
            continue;
        }
        if (i + 4 >= sizeof(outerName)) {
            continue;
        }

        memcpy(outerName, fileName, i + 4);
        outerName[i + 4] = '\0';
        innerName = fileName + i + 5;
        while (*innerName == '/' || *innerName == '\\') {
            innerName++;
        }
        if (!*innerName) {
            continue;
        }

        if (((mpqArchive_t *)archive)->casc) {
            cascNested_t *nested = Casc_NestedArchive(archive, outerName);
            if (!nested || !SFileOpenFileDirect(nested->archive, innerName, searchScope, file)) continue;
            ((mpqFile_t *)*file)->nested_users = &nested->users;
            nested->users++;
            return true;
        }
        if (!SFileOpenFileDirect(archive, outerName, searchScope, &outerFile)) {
            continue;
        }

        outerSize = SFileGetFileSize(outerFile, NULL);
        outerData = (uint8_t *)malloc(outerSize);
        if (!outerData) {
            SFileCloseFile(outerFile);
            return false;
        }
        if (!SFileReadFile(outerFile, outerData, outerSize, &bytesRead, NULL) || bytesRead != outerSize) {
            free(outerData);
            SFileCloseFile(outerFile);
            continue;
        }
        SFileCloseFile(outerFile);

        if (!SFileOpenArchiveFromMemory(outerData, outerSize, 0, &nestedArchive)) {
            free(outerData);
            continue;
        }
        if (SFileOpenFileDirect(nestedArchive, innerName, searchScope, file)) {
            mpqFile_t *mpqfile = (mpqFile_t *)*file;
            mpqfile->owner_archive = nestedArchive;
            mpqfile->owner_memory = outerData;
            return true;
        }

        SFileCloseArchive(nestedArchive);
        free(outerData);
    }

    return false;
}

bool SFileOpenFileEx(handle_t archive, cstring_t fileName, uint32_t searchScope, handle_t *file)
{
    mpqArchive_t *mpq = (mpqArchive_t *)archive;
    bool found;

    if (!mpq) {
        return false;
    }
    Sys_MutexLock(&mpq->lock);
    found = SFileOpenFileDirect(archive, fileName, searchScope, file) ||
            SFileOpenNestedFile(archive, fileName, searchScope, file);
    Sys_MutexUnlock(&mpq->lock);
    return found;
}

bool SFileOpenFileFromArchiveMemory(uint8_t *data, uint32_t size, cstring_t fileName, uint32_t searchScope, handle_t *file)
{
    handle_t nestedArchive;

    if (!data || size == 0 || !fileName || !*fileName || !file ||
        searchScope != SFILE_OPEN_FROM_MPQ) {
        return false;
    }
    if (!SFileOpenArchiveFromMemory(data, size, 0, &nestedArchive)) {
        return false;
    }
    if (SFileOpenFileDirect(nestedArchive, fileName, searchScope, file)) {
        mpqFile_t *mpqfile = (mpqFile_t *)*file;

        mpqfile->owner_archive = nestedArchive;
        mpqfile->owner_memory = data;
        return true;
    }
    SFileCloseArchive(nestedArchive);
    return false;
}

bool SFileCloseFile(handle_t file)
{
    if (file) {
        mpqFile_t *mpqfile = (mpqFile_t *)file;
        handle_t owner_archive = mpqfile->owner_archive;
        uint8_t *owner_memory = mpqfile->owner_memory;

        if (mpqfile->sector_offsets) {
            free(mpqfile->sector_offsets);
        }
        free(mpqfile->cache_data);
        Casc_CloseFile(mpqfile->casc);
        if (mpqfile->nested_users) atomic_fetch_sub(mpqfile->nested_users, 1);
        free(file);
        if (owner_archive) {
            SFileCloseArchive(owner_archive);
        }
        if (owner_memory) {
            free(owner_memory);
        }
    }
    return true;
}

/* One SFileReadFile call, already clamped to the file: where it reads from and into. */
typedef struct {
    mpqFile_t *file;
    mpqArchive_t *mpq;
    mpqBlockEntry_t const *block;
    uint8_t *dest;
    uint32_t offset; /* position in the file */
    uint32_t size;   /* bytes wanted */
} mpqRead_t;

/* Stored (uncompressed) files: encrypted ones decrypt whole sectors before slicing an unaligned read. */
static bool Mpq_ReadStored(mpqRead_t const *r, uint32_t *bytesRead)
{
    mpqFile_t *mpqfile = r->file;
    mpqArchive_t *mpq = r->mpq;
    mpqBlockEntry_t const *block = r->block;
    uint32_t read_so_far = 0;

    if (mpqfile->flags & MPQ_FILE_ENCRYPTED) {
        /* Raw files still use independently keyed sectors. Always decrypt
         * a complete sector before slicing an unaligned caller read. */
        uint32_t unit_size = (block->dwFlags & MPQ_FILE_SINGLE_UNIT)
            ? mpqfile->file_size : mpq->sector_size;
        uint8_t *scratch = (block->dwFlags & MPQ_FILE_SINGLE_UNIT)
            ? malloc(unit_size) : mpq->sector_buffer;
        if (!scratch) { if (bytesRead) *bytesRead = 0; return false; }
        while (read_so_far < r->size) {
            uint32_t pos = r->offset + read_so_far;
            uint32_t sector = pos / unit_size;
            uint32_t start = sector * unit_size;
            uint32_t length = MIN(unit_size, mpqfile->file_size - start);
            uint32_t offset = pos - start;
            uint32_t count = MIN(r->size - read_so_far, length - offset);
            MpqSeek(mpq, block->dwBlockOffset + start);
            if (MpqRead(mpq, scratch, length) != length) break;
            DecryptBlock(scratch, length, mpqfile->file_key + sector);
            memcpy(r->dest + read_so_far, scratch + offset, count);
            read_so_far += count;
        }
        if (block->dwFlags & MPQ_FILE_SINGLE_UNIT) free(scratch);
        mpqfile->current_pos += read_so_far;
        if (bytesRead) *bytesRead = read_so_far;
        return read_so_far == r->size;
    }
    // Uncompressed file
    MpqSeek(mpq, block->dwBlockOffset + r->offset);
    uint32_t actually_read = (uint32_t)MpqRead(mpq, r->dest, r->size);
    mpqfile->current_pos += actually_read;
    if (bytesRead) *bytesRead = actually_read;
    return actually_read > 0;
}

/* A compressed file stored as one unit: inflated whole once, then served from the file's cache. */
static bool Mpq_ReadSingleUnit(mpqRead_t const *r, uint32_t *bytesRead)
{
    mpqFile_t *mpqfile = r->file;
    mpqArchive_t *mpq = r->mpq;
    mpqBlockEntry_t const *block = r->block;
    uint32_t const file_offset = r->offset;
    uint32_t toRead = r->size;
    uint8_t *compressed;
    uint8_t *whole_file;
    uint32_t bytes_in_file = 0;
    bool ok;

    if (mpqfile->cache_sector_plus1 == 1 && mpqfile->cache_data) {
        if (file_offset >= mpqfile->cache_size) {
            if (bytesRead) *bytesRead = 0;
            return false;
        }
        if (toRead > mpqfile->cache_size - file_offset) {
            toRead = mpqfile->cache_size - file_offset;
        }
        memcpy(r->dest, mpqfile->cache_data + file_offset, toRead);
        mpqfile->current_pos += toRead;
        if (bytesRead) *bytesRead = toRead;
        return true;
    }

    compressed = (uint8_t *)malloc(block->dwBlockSize ? block->dwBlockSize : 1);
    whole_file = (uint8_t *)malloc(mpqfile->file_size ? mpqfile->file_size : 1);
    if (!compressed || !whole_file) {
        free(compressed);
        free(whole_file);
        if (bytesRead) *bytesRead = 0;
        return false;
    }

    MpqSeek(mpq, block->dwBlockOffset);
    if (MpqRead(mpq, compressed, block->dwBlockSize) != block->dwBlockSize) {
        free(compressed);
        free(whole_file);
        if (bytesRead) *bytesRead = 0;
        return false;
    }

    ok = TryInflateSector(compressed, block->dwBlockSize, mpqfile->file_size, whole_file, &bytes_in_file);
    if (!ok && (mpqfile->flags & MPQ_FILE_ENCRYPTED)) {
        DecryptBlock(compressed, block->dwBlockSize, mpqfile->file_key);
        ok = TryInflateSector(compressed, block->dwBlockSize, mpqfile->file_size, whole_file, &bytes_in_file);
    }
    if (!ok && block->dwBlockSize >= mpqfile->file_size) {
        memcpy(whole_file, compressed, mpqfile->file_size);
        bytes_in_file = mpqfile->file_size;
        ok = true;
    }

    if (!ok || file_offset >= bytes_in_file) {
        free(compressed);
        free(whole_file);
        if (bytesRead) *bytesRead = 0;
        return false;
    }

    if (toRead > bytes_in_file - file_offset) {
        toRead = bytes_in_file - file_offset;
    }
    memcpy(r->dest, whole_file + file_offset, toRead);
    mpqfile->current_pos += toRead;
    if (bytesRead) *bytesRead = toRead;

    free(compressed);
    free(mpqfile->cache_data);
    mpqfile->cache_data = whole_file;
    mpqfile->cache_size = bytes_in_file;
    mpqfile->cache_sector_plus1 = 1;
    return true;
}

/* A compressed file in sectors: read through the sector offset table, one sector cached per file. */
/* One sector of a sector-compressed file as the file's bytes (dec->out_size of them). A sector at its full size is
 * stored, not compressed: the archive compresses a sector only when that makes it smaller. Trying to inflate it first
 * gave a stored sector that begins like a zlib stream (a map's inner archive falling on a sector's start) back as
 * that stream's few bytes, and the file short. */
static bool Mpq_UnpackSector(mpqDecompress_t *dec)
{
    if (dec->src_size != dec->dst_size && TryInflateSector(dec->src, dec->src_size, dec->dst_size, dec->dst, &dec->out_size))
        return true;
    if (dec->src_size != dec->dst_size && Mpq_DecompressSector(dec))
        return true;
    if (dec->src_size < dec->dst_size)
        return false;
    memcpy(dec->dst, dec->src, dec->dst_size);
    dec->out_size = dec->dst_size;
    return true;
}

/* The compressed bytes of sectors [first, last) of one read, fetched in one go: the only part of a sectored read that
 * holds the archive's lock. */
typedef struct {
    uint8_t *data;
    uint32_t first, last, start, size;
} mpqRawSectors_t;

/* Sectors from first (the read's first, or the one after it when the file's cached sector covers that) to the read's
 * last. False when out of memory or the archive is short; raw->data is then still the caller's to free. */
static bool Mpq_ReadRawSectors(mpqRead_t const *r, uint32_t first, mpqRawSectors_t *raw)
{
    mpqFile_t const *f = r->file;
    bool got;
    raw->first = first;
    raw->last = MIN(f->sector_count, (r->offset + r->size - 1) / r->mpq->sector_size + 1);
    raw->start = f->sector_offsets[MIN(raw->first, raw->last)];
    raw->size = raw->first < raw->last && f->sector_offsets[raw->last] > raw->start
        ? f->sector_offsets[raw->last] - raw->start : 0;
    if (!(raw->data = (uint8_t *)malloc(raw->size ? raw->size : 1))) return false;
    Sys_MutexLock(&r->mpq->lock);
    got = !raw->size || (MpqSeek(r->mpq, r->block->dwBlockOffset + raw->start) &&
                         MpqRead(r->mpq, raw->data, raw->size) == raw->size);
    Sys_MutexUnlock(&r->mpq->lock);
    return got;
}

/* A compressed file in sectors. Only reading the sectors' compressed bytes takes the archive's lock, in one read;
 * they are decrypted and unpacked after it into this call's own buffer, so threads reading different files of one
 * archive decompress side by side. Unpacking under the lock queued the sound loader's threads behind each 22 MB
 * ambient loop (a quarter of a second each) and the client's model reads behind the server's. */
static bool Mpq_ReadSectors(mpqRead_t const *r, uint32_t *bytesRead)
{
    mpqFile_t *mpqfile = r->file;
    mpqArchive_t *mpq = r->mpq;
    uint8_t *dest = r->dest;
    uint32_t const toRead = r->size;
    uint32_t read_so_far = 0;
    uint32_t to_read_in_block;
    uint32_t bytes_in_sector;
    uint32_t sector_start;
    uint32_t sector_offset;
    mpqRawSectors_t raw;
    uint8_t *sector;
    bool got;

    if (!mpqfile->sector_offsets || mpqfile->sector_count == 0) {
        if (bytesRead) *bytesRead = 0;
        return false;
    }

    sector_start = (r->offset / mpq->sector_size);
    sector_offset = (r->offset % mpq->sector_size);
    got = Mpq_ReadRawSectors(r, sector_start + (mpqfile->cache_sector_plus1 == sector_start + 1 &&
                                                mpqfile->cache_data), &raw);
    got = (sector = (uint8_t *)malloc(mpq->sector_size)) && got;

    while (got && read_so_far < toRead && sector_start < mpqfile->sector_count) {
        uint32_t sector_start_offset;
        uint32_t sector_end_offset;
        uint32_t sector_compressed_size;
        uint32_t sector_uncompressed_size;
        uint8_t *compressed;

        sector_start_offset = mpqfile->sector_offsets[sector_start];
        sector_end_offset = mpqfile->sector_offsets[sector_start + 1];

        if (sector_end_offset < sector_start_offset) {
            break;
        }

        if (mpqfile->cache_sector_plus1 == sector_start + 1 && mpqfile->cache_data) {
            bytes_in_sector = mpqfile->cache_size;
            if (sector_offset >= bytes_in_sector) {
                break;
            }
            to_read_in_block = bytes_in_sector - sector_offset;
            if (to_read_in_block > (toRead - read_so_far)) {
                to_read_in_block = (toRead - read_so_far);
            }
            memcpy(dest, &mpqfile->cache_data[sector_offset], to_read_in_block);
            dest += to_read_in_block;
            read_so_far += to_read_in_block;
            sector_offset = 0;
            sector_start++;
            continue;
        }

        sector_compressed_size = sector_end_offset - sector_start_offset;
        sector_uncompressed_size = mpq->sector_size;
        if (sector_start == mpqfile->sector_count - 1) {
            uint32_t tail = mpqfile->file_size % mpq->sector_size;
            if (tail != 0) {
                sector_uncompressed_size = tail;
            }
        }

        if (sector_start < raw.first || sector_start >= raw.last || sector_start_offset < raw.start ||
            sector_end_offset - raw.start > raw.size) {
            break;
        }
        compressed = raw.data + (sector_start_offset - raw.start);

        if (mpqfile->flags & MPQ_FILE_ENCRYPTED)
            DecryptBlock(compressed, sector_compressed_size, mpqfile->file_key + sector_start);
        mpqDecompress_t dec = { compressed, sector_compressed_size, sector, sector_uncompressed_size, 0 };
        if (!Mpq_UnpackSector(&dec)) {
            break;
        }
        bytes_in_sector = dec.out_size;

        if (!mpqfile->cache_data) {
            mpqfile->cache_data = (uint8_t *)malloc(mpq->sector_size);
        }
        if (mpqfile->cache_data && bytes_in_sector <= mpq->sector_size) {
            memcpy(mpqfile->cache_data, sector, bytes_in_sector);
            mpqfile->cache_size = bytes_in_sector;
            mpqfile->cache_sector_plus1 = sector_start + 1;
        }

        if (sector_offset >= bytes_in_sector) {
            break;
        }

        to_read_in_block = bytes_in_sector - sector_offset;
        if (to_read_in_block > (toRead - read_so_far)) {
            to_read_in_block = (toRead - read_so_far);
        }

        memcpy(dest, &sector[sector_offset], to_read_in_block);
        dest += to_read_in_block;
        read_so_far += to_read_in_block;
        sector_offset = 0;
        sector_start++;
    }
    free(raw.data), free(sector);

    mpqfile->current_pos += read_so_far;
    if (bytesRead) *bytesRead = read_so_far;

    return read_so_far > 0 || toRead == 0;
}

/* Reads seek the archive's shared stream, so they hold the archive's lock: the local server thread, the client thread
 * and the sound loader read the same archives (docs/architecture/threads.md). A sectored file takes it only for its
 * compressed bytes (Mpq_ReadSectors); stored and single-unit files are small and read whole under it. */
bool SFileReadFile(handle_t file, void *buffer, uint32_t toRead, uint32_t *bytesRead, void *overlapped)
{
    mpqFile_t *mpqfile = (mpqFile_t *)file;
    mpqRead_t read;
    bool ok;

    (void)overlapped;

    if (!mpqfile || !buffer || toRead == 0) {
        if (bytesRead) *bytesRead = 0;
        return false;
    }
    if (mpqfile->current_pos >= mpqfile->file_size) {
        if (bytesRead) *bytesRead = 0;
        return true;
    }
    // Limit read to file size
    if (mpqfile->current_pos + toRead > mpqfile->file_size) {
        toRead = mpqfile->file_size - mpqfile->current_pos;
    }
    if (mpqfile->casc) {
        if (!(ok = Casc_ReadFile(mpqfile->casc, mpqfile->current_pos, buffer, toRead))) toRead = 0;
        mpqfile->current_pos += toRead;
        if (bytesRead) *bytesRead = toRead;
        return ok;
    }
    read = (mpqRead_t){ .file = mpqfile, .mpq = mpqfile->archive,
                        .block = &mpqfile->archive->blocktable[mpqfile->block_index],
                        .dest = (uint8_t *)buffer, .offset = mpqfile->current_pos, .size = toRead };
    if ((read.block->dwFlags & MPQ_FILE_COMPRESS) && !(read.block->dwFlags & MPQ_FILE_SINGLE_UNIT))
        return Mpq_ReadSectors(&read, bytesRead);
    Sys_MutexLock(&read.mpq->lock);
    ok = !(read.block->dwFlags & MPQ_FILE_COMPRESS) ? Mpq_ReadStored(&read, bytesRead)
                                                    : Mpq_ReadSingleUnit(&read, bytesRead);
    Sys_MutexUnlock(&read.mpq->lock);
    return ok;
}


uint32_t SFileGetFileSize(handle_t file, uint32_t *highSize)
{
    mpqFile_t *mpqfile = (mpqFile_t *)file;

    if (!mpqfile) {
        return 0;
    }

    if (highSize) {
        *highSize = 0;
    }

    return mpqfile->file_size;
}

uint32_t SFileSetFilePointer(handle_t file, int32_t distance, int32_t *distanceHigh, uint32_t moveMethod)
{
    mpqFile_t *mpqfile = (mpqFile_t *)file;
    uint32_t new_pos;

    if (!mpqfile) {
        return SFILE_INVALID_POS;
    }

    (void)distanceHigh;

    switch (moveMethod) {
        case FILE_BEGIN:
            new_pos = distance;
            break;
        case FILE_CURRENT:
            new_pos = mpqfile->current_pos + distance;
            break;
        case FILE_END:
            new_pos = mpqfile->file_size + distance;
            break;
        default:
            return SFILE_INVALID_POS;
    }

    if (new_pos > mpqfile->file_size) {
        return SFILE_INVALID_POS;
    }

    mpqfile->current_pos = new_pos;
    return new_pos;
}

bool SFileExtractFile(handle_t archive, cstring_t toExtract, cstring_t extracted, uint32_t flags)
{
    handle_t file;
    FILE *out;
    uint32_t file_size;
    uint32_t bytes_read;
    uint8_t buffer[65536];
    bool success = false;

    (void)flags;

    if (!SFileOpenFileEx(archive, toExtract, SFILE_OPEN_FROM_MPQ, &file)) {
        return false;
    }

    file_size = SFileGetFileSize(file, NULL);
    out = fopen(extracted, "wb");
    if (!out) {
        SFileCloseFile(file);
        return false;
    }

    while (file_size > 0) {
        uint32_t to_read = (file_size > sizeof(buffer)) ? sizeof(buffer) : file_size;
        if (!SFileReadFile(file, buffer, to_read, &bytes_read, NULL) || bytes_read == 0) {
            break;
        }
        if (fwrite(buffer, 1, bytes_read, out) != bytes_read) {
            break;
        }
        file_size -= bytes_read;
    }

    if (file_size == 0) {
        success = true;
    }

    fclose(out);
    SFileCloseFile(file);
    return success;
}

static bool FilenameMatches(char const *filename, char const *mask);
static void FreeFindList(mpqFind_t *find);
static bool AppendFindListEntry(mpqFind_t *find, char const *name);

static handle_t Mpq_FindFirstFile(handle_t archive, cstring_t mask, sfileFindData_t *findData, cstring_t listFile)
{
    mpqArchive_t *mpq = (mpqArchive_t *)archive;
    mpqFind_t *find;
    handle_t list_file;
    uint32_t list_size;
    uint8_t *list_buffer;
    uint32_t bytes_read;
    char *cursor;

    (void)listFile;

    if (!mpq || !mask || !findData) {
        return NULL;
    }

    find = (mpqFind_t *)malloc(sizeof(mpqFind_t));
    if (!find) {
        return NULL;
    }

    memset(find, 0, sizeof(mpqFind_t));
    find->archive = mpq;
    find->current_index = 0;
    find->file_count = 0;
    find->files = NULL;
    strncpy(find->mask, mask, sizeof(find->mask) - 1);

    if (mpq->casc) {
        char folded[MAX_PATH] = "";
        for (uint32_t i = 0; mask[i] && i + 1 < sizeof(folded); i++) folded[i] = Casc_Fold(mask[i]), folded[i + 1] = '\0';
        FOR_LOOP(i, ARRAY_COUNT(mpq->casc->entries)) {
            cstring_t const name = Casc_ListedName(mpq->casc, mpq->casc->entries + i);
            if (name && *name && FilenameMatches(name, folded) && !AppendFindListEntry(find, name)) break;
        }
        if (SFileFindNextFile(find, findData)) return find;
        return SFileFindClose(find), NULL;
    }

    if (!SFileOpenFileEx(archive, "(listfile)", SFILE_OPEN_FROM_MPQ, &list_file)) {
        free(find);
        return NULL;
    }

    list_size = SFileGetFileSize(list_file, NULL);
    list_buffer = (uint8_t *)malloc(list_size + 1);
    if (!list_buffer) {
        SFileCloseFile(list_file);
        free(find);
        return NULL;
    }

    if (!SFileReadFile(list_file, list_buffer, list_size, &bytes_read, NULL) || bytes_read != list_size) {
        free(list_buffer);
        SFileCloseFile(list_file);
        FreeFindList(find);
        free(find);
        return NULL;
    }
    list_buffer[list_size] = '\0';
    SFileCloseFile(list_file);

    cursor = (char *)list_buffer;
    while (*cursor) {
        char *line_end = cursor;

        while (*line_end && *line_end != '\r' && *line_end != '\n') {
            line_end++;
        }

        if (line_end > cursor) {
            char saved = *line_end;

            *line_end = '\0';
            NormalizeMpqPath(cursor);
            TrimEdgeSlashes(cursor);
            if (FilenameMatches(cursor, mask)) {
                if (!AppendFindListEntry(find, cursor)) {
                    free(list_buffer);
                    FreeFindList(find);
                    free(find);
                    return NULL;
                }
            }
            *line_end = saved;
        }

        while (*line_end == '\r' || *line_end == '\n') {
            line_end++;
        }
        cursor = line_end;
    }

    free(list_buffer);

    if (!SFileFindNextFile((handle_t)find, findData)) {
        FreeFindList(find);
        free(find);
        return NULL;
    }

    return (handle_t)find;
}

static bool FilenameMatches(char const *filename, char const *mask)
{
    // Simple wildcard matching - "*" matches everything
    if (!mask || !mask[0] || strcmp(mask, "*") == 0) {
        return true;
    }

    // For now, simple prefix matching
    size_t mask_len = strlen(mask);
    if (mask[mask_len - 1] == '*') {
        return strncmp(filename, mask, mask_len - 1) == 0;
    }

    return strcmp(filename, mask) == 0;
}

static void FreeFindList(mpqFind_t *find)
{
    uint32_t i;

    if (!find) {
        return;
    }

    for (i = 0; i < find->file_count; i++) {
        free(find->files[i]);
    }
    free(find->files);
    find->files = NULL;
    find->file_count = 0;
}

static bool AppendFindListEntry(mpqFind_t *find, char const *name)
{
    char **next;
    char *copy;

    next = (char **)realloc(find->files, (find->file_count + 1) * sizeof(*next));
    if (!next) {
        return false;
    }

    copy = (char *)malloc(strlen(name) + 1);
    if (!copy) {
        return false;
    }

    memcpy(copy, name, strlen(name) + 1);
    find->files = next;
    find->files[find->file_count++] = copy;
    return true;
}

handle_t SFileFindFirstFile(handle_t archive, cstring_t mask, sfileFindData_t *findData, cstring_t listFile)
{
    mpqArchive_t *mpq = (mpqArchive_t *)archive;
    handle_t find;

    if (!mpq) {
        return NULL;
    }
    Sys_MutexLock(&mpq->lock);
    find = Mpq_FindFirstFile(archive, mask, findData, listFile);
    Sys_MutexUnlock(&mpq->lock);
    return find;
}

/* The listing was copied at FindFirst; the block lookup below still reads the archive's tables and lookup cache. */
bool SFileFindNextFile(handle_t find, sfileFindData_t *findData)
{
    mpqFind_t *mpqfind = (mpqFind_t *)find;
    char const *name;
    uint32_t block_index;
    bool found;

    if (!mpqfind || !findData) {
        return false;
    }

    if (mpqfind->current_index >= mpqfind->file_count) {
        return false;
    }

    name = mpqfind->files[mpqfind->current_index++];
    memset(findData, 0, sizeof(*findData));
    strncpy(findData->cFileName, name, sizeof(findData->cFileName) - 1);
    findData->cFileName[sizeof(findData->cFileName) - 1] = '\0';
    findData->szPlainName = findData->cFileName;
    if (mpqfind->archive->casc) {
        cascEntry_t const *entry = Casc_Find(mpqfind->archive->casc, name);
        if (entry) findData->dwFileSize = entry->size, findData->dwCompSize = entry->encoded;
        findData->dwFileFlags = MPQ_FILE_EXISTS;
        return true;
    }
    Sys_MutexLock(&mpqfind->archive->lock);
    found = LookupCachedBlock(mpqfind->archive, name, &block_index) || FindBlockIndex(mpqfind->archive, name, &block_index);
    if (found) {
        mpqBlockEntry_t *block = &mpqfind->archive->blocktable[block_index];

        findData->dwBlockIndex = block_index;
        findData->dwFileSize = block->dwFileSize;
        findData->dwCompSize = block->dwBlockSize;
        findData->dwFileFlags = block->dwFlags;
    }
    Sys_MutexUnlock(&mpqfind->archive->lock);
    return true;
}

bool SFileFindClose(handle_t find)
{
    if (find) {
        FreeFindList((mpqFind_t *)find);
        free(find);
    }
    return true;
}

