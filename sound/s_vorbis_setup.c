/*
 * s_vorbis_setup.c - the header packets of a Vorbis stream, written from the Vorbis I specification (sections 3, 4.2,
 * 6 and 7): the block sizes, the codebooks with their prefix codes and vectors, floors, residues, mappings and modes.
 * Every index one table holds into another is checked here, so the audio packets can use them unchecked.
 */
#include "s_vorbis_local.h"
#include <math.h>
#include <stdlib.h>

#define VORBIS_BOOK_SYNC 0x564342 // "BCV", the start of each codebook

typedef struct { uint32_t code, packed; } vorbisWord_t; /* a long codeword and what it stands for, to sort them */

cstring_t Vorbis_ReadIdent(vorbisSetup_t *s, oggPacket_t const *packet) {
    vorbisBits_t b = { .p = packet->data + 7, .end = packet->data + packet->size };
    if (packet->size < 30 || memcmp(packet->data, "\x01vorbis", 7)) return "no Vorbis header";
    uint32_t const version = Vorbis_Bits(&b, 32);
    s->channels = Vorbis_Bits(&b, 8), s->rate = Vorbis_Bits(&b, 32);
    Vorbis_Bits(&b, 32), Vorbis_Bits(&b, 32), Vorbis_Bits(&b, 32); /* its bit rates */
    uint32_t const small = Vorbis_Bits(&b, 4), large = Vorbis_Bits(&b, 4);
    if (version || !s->rate || !Vorbis_Bits(&b, 1)) return "damaged Vorbis header";
    if (!s->channels || s->channels > AUDIO_CHANNELS) return "Vorbis with that many channels is not supported";
    if (small < 6 || large > 13 || small > large) return "damaged Vorbis header";
    return Mdct_Make(&s->mdct[0], 1u << small) && Mdct_Make(&s->mdct[1], 1u << large) ? NULL : "out of memory";
}

/* ------------------------------------------------------------------------------------------------- codebooks */

/* The length of each entry's codeword, 0 for an entry without one. */
static bool Vorbis_ReadLengths(vorbisBits_t *b, uint8_t *lengths, uint32_t entries) {
    if (Vorbis_Bits(b, 1)) { /* ordered: how many have each length, from the shortest up */
        uint32_t length = Vorbis_Bits(b, 5) + 1;
        for (uint32_t i = 0; i < entries; length++) {
            uint32_t const count = Vorbis_Bits(b, Vorbis_Log(entries - i));
            if (count > entries - i || length > 32 || b->eof) return false;
            memset(lengths + i, (int)length, count);
            i += count;
        }
        return true;
    }
    bool const sparse = Vorbis_Bits(b, 1);
    for (uint32_t i = 0; i < entries && !b->eof; i++) lengths[i] = !sparse || Vorbis_Bits(b, 1) ? (uint8_t)(Vorbis_Bits(b, 5) + 1) : 0;
    return !b->eof;
}

static uint32_t Vorbis_Reverse(uint32_t v) {
    v = (v >> 1 & 0x55555555) | (v & 0x55555555) << 1;
    v = (v >> 2 & 0x33333333) | (v & 0x33333333) << 2;
    v = (v >> 4 & 0x0f0f0f0f) | (v & 0x0f0f0f0f) << 4;
    return __builtin_bswap32(v);
}

static int Vorbis_CompareWords(void const *a, void const *b) {
    uint32_t const x = ((vorbisWord_t const *)a)->code, y = ((vorbisWord_t const *)b)->code;
    return x < y ? -1 : x > y;
}

/* Give every entry the lowest codeword of its length that is still free (section 3.2.1). The free part of the code tree
 * is at most one node of each depth, kept left-justified in node[]; `open` has a bit for each depth with one. The
 * deepest usable node is also the lowest. The tree must come out full, but for a book of one entry, whose single bit
 * may be either. */
static bool Vorbis_AssignCodes(vorbisBook_t *k, uint8_t const *lengths, vorbisWord_t *words) {
    uint32_t node[33] = { 0 }, used = 0, last = 0, fast = 1u << k->bits;
    uint64_t open = 1;
    FOR_LOOP(i, k->entries) {
        uint32_t const length = lengths[i];
        if (!length) continue;
        uint64_t const usable = open & ((2ull << length) - 1);
        if (!usable) return false; /* more words than the tree holds */
        uint32_t depth = 63 - (uint32_t)__builtin_clzll(usable), code = node[depth];
        open &= ~(1ull << depth);
        while (++depth <= length) node[depth] = code | 1u << (32 - depth), open |= 1ull << depth;
        used++, last = i << 6 | length;
        if (length > k->bits) words[k->num_longer++] = (vorbisWord_t){ code, i << 6 | length };
        else for (uint32_t at = Vorbis_Reverse(code); at < fast; at += 1u << length) k->fast[at] = i << 6 | length;
    }
    if (used == 1 && (last & 63) == 1) FOR_LOOP(at, fast) k->fast[at] = last;
    return !open || used == 0 || (used == 1 && (last & 63) == 1);
}

uint32_t Vorbis_LongCode(vorbisBook_t const *k, uint32_t bits) {
    uint32_t const code = Vorbis_Reverse(bits);
    uint32_t low = 0, high = k->num_longer; /* the last word not above the bits is the one they start with */
    while (low < high) {
        uint32_t const middle = (low + high) / 2;
        if (k->codes[middle] <= code) low = middle + 1;
        else high = middle;
    }
    return low ? k->longer[low - 1] : 0;
}

static bool Vorbis_MakeCodes(vorbisBook_t *k, uint8_t const *lengths) {
    uint32_t longest = 1, count = 0;
    FOR_LOOP(i, k->entries) longest = MAX(longest, lengths[i]);
    k->bits = MIN(longest, VORBIS_FAST_BITS);
    FOR_LOOP(i, k->entries) count += lengths[i] > k->bits;
    vorbisWord_t *words = malloc(MAX(count, 1) * sizeof(*words));
    k->fast = calloc((size_t)1 << k->bits, sizeof(*k->fast));
    k->codes = malloc(MAX(count, 1) * sizeof(*k->codes)), k->longer = malloc(MAX(count, 1) * sizeof(*k->longer));
    bool const good = words && k->fast && k->codes && k->longer && Vorbis_AssignCodes(k, lengths, words);
    if (good) {
        qsort(words, count, sizeof(*words), Vorbis_CompareWords);
        FOR_LOOP(i, count) k->codes[i] = words[i].code, k->longer[i] = words[i].packed;
    }
    free(words);
    return good;
}

/* Section 9.2.2: a float of a 21-bit mantissa, a 10-bit exponent and a sign. */
static float Vorbis_Float(uint32_t v) {
    float const mantissa = (float)(v & 0x1fffff);
    return ldexpf(v >> 31 ? -mantissa : mantissa, (int)(v >> 21 & 0x3ff) - 788);
}

/* Section 9.2.3: the largest number whose dims-th power is not above entries. */
static uint32_t Vorbis_Root(uint32_t entries, uint32_t dims) {
    for (uint32_t root = 1;; root++) {
        uint64_t power = 1;
        for (uint32_t i = 0; i < dims && power <= entries; i++) power *= root + 1;
        if (power > entries) return root;
    }
}

/* The vectors of a book: type 1 spells an entry in base `count` to pick each number, type 2 lists them all. */
static cstring_t Vorbis_ReadValues(vorbisBits_t *b, vorbisSetup_t *s, vorbisBook_t *k, uint32_t lookup) {
    float const least = Vorbis_Float(Vorbis_Bits(b, 32)), step = Vorbis_Float(Vorbis_Bits(b, 32));
    uint32_t const width = Vorbis_Bits(b, 4) + 1, sums = Vorbis_Bits(b, 1);
    uint64_t const total = (uint64_t)k->entries * k->dims;

    if ((s->num_values += total) > VORBIS_MAX_VALUES) return "the Vorbis codebooks are too large";
    uint32_t const count = lookup == 1 ? Vorbis_Root(k->entries, k->dims) : (uint32_t)total;
    uint32_t *listed = malloc(count * sizeof(*listed));
    k->values = malloc(total * sizeof(*k->values));
    if (!listed || !k->values) return free(listed), "out of memory";
    FOR_LOOP(i, count) listed[i] = Vorbis_Bits(b, width);
    FOR_LOOP(i, k->entries) {
        float last = 0;
        uint32_t rest = i;
        FOR_LOOP(j, k->dims) {
            uint32_t const at = lookup == 1 ? rest % count : i * k->dims + j;
            float const v = (float)listed[at] * step + least + last;
            k->values[i * k->dims + j] = v;
            if (sums) last = v;
            rest /= count;
        }
    }
    free(listed);
    return b->eof ? "the Vorbis setup is cut short" : NULL;
}

static cstring_t Vorbis_ReadBook(vorbisBits_t *b, vorbisSetup_t *s, vorbisBook_t *k) {
    if (Vorbis_Bits(b, 24) != VORBIS_BOOK_SYNC) return "damaged Vorbis codebook";
    k->dims = Vorbis_Bits(b, 16), k->entries = Vorbis_Bits(b, 24);
    if (!k->dims || !k->entries) return "damaged Vorbis codebook";
    if ((s->num_values += k->entries) > VORBIS_MAX_VALUES) return "the Vorbis codebooks are too large";
    uint8_t *lengths = malloc(k->entries);
    bool const good = lengths && Vorbis_ReadLengths(b, lengths, k->entries) && Vorbis_MakeCodes(k, lengths);
    free(lengths);
    if (!good) return "damaged Vorbis codebook";
    uint32_t const lookup = Vorbis_Bits(b, 4);
    if (lookup > 2) return "damaged Vorbis codebook";
    return lookup ? Vorbis_ReadValues(b, s, k, lookup) : NULL;
}

/* ------------------------------------------------------------------------------------------- floors and the rest */

/* Section 7.2.2: which points each partition adds, then where they are; and for each point the nearest of those
 * before it on either side. */
static cstring_t Vorbis_ReadFloor(vorbisBits_t *b, vorbisSetup_t const *s, vorbisFloor_t *f) {
    uint32_t classes = 0;
    uint32_t const type = Vorbis_Bits(b, 16);
    if (!type) return "Vorbis floor type 0 is not supported"; /* no encoder since 2001 writes it, nor any file of 3.0.1 */
    if (type != 1) return "damaged Vorbis floor";
    f->partitions = (uint8_t)Vorbis_Bits(b, 5);
    FOR_LOOP(i, f->partitions) f->part_class[i] = (uint8_t)Vorbis_Bits(b, 4), classes = MAX(classes, f->part_class[i] + 1u);
    FOR_LOOP(i, classes) {
        f->classes[i].dims = (uint8_t)(Vorbis_Bits(b, 3) + 1), f->classes[i].bits = (uint8_t)Vorbis_Bits(b, 2);
        if (f->classes[i].bits) f->classes[i].master = (uint8_t)Vorbis_Bits(b, 8);
        if (f->classes[i].bits && f->classes[i].master >= s->num_books) return "damaged Vorbis floor";
        FOR_LOOP(j, 1u << f->classes[i].bits)
            if ((f->classes[i].books[j] = (int16_t)(Vorbis_Bits(b, 8) - 1)) >= (int)s->num_books) return "damaged Vorbis floor";
    }
    f->multiplier = (uint8_t)(Vorbis_Bits(b, 2) + 1);
    uint32_t const width = Vorbis_Bits(b, 4);
    f->x[0] = 0, f->x[1] = (uint16_t)(1u << width), f->points = 2;
    FOR_LOOP(i, f->partitions) FOR_LOOP(j, f->classes[f->part_class[i]].dims) {
        if (f->points == VORBIS_FLOOR_POINTS) return "damaged Vorbis floor";
        f->x[f->points++] = (uint16_t)Vorbis_Bits(b, width);
    }
    FOR_LOOP(i, f->points) {
        uint32_t at = i, low = 0, high = 1;
        FOR_LOOP(j, i) {
            if (f->x[j] == f->x[i]) return "damaged Vorbis floor";
            if (f->x[j] < f->x[i] && f->x[j] > f->x[low]) low = j;
            if (f->x[j] > f->x[i] && f->x[j] < f->x[high]) high = j;
        }
        f->low[i] = (uint8_t)low, f->high[i] = (uint8_t)high;
        for (; at && f->x[f->order[at - 1]] > f->x[i]; at--) f->order[at] = f->order[at - 1];
        f->order[at] = (uint8_t)i;
    }
    return NULL;
}

/* Section 8.6.1. */
static cstring_t Vorbis_ReadResidue(vorbisBits_t *b, vorbisSetup_t const *s, vorbisResidue_t *r) {
    uint8_t passes[64];
    r->type = Vorbis_Bits(b, 16), r->begin = Vorbis_Bits(b, 24), r->end = Vorbis_Bits(b, 24);
    r->part = Vorbis_Bits(b, 24) + 1, r->classes = Vorbis_Bits(b, 6) + 1, r->classbook = Vorbis_Bits(b, 8);
    if (r->type > 2 || r->classbook >= s->num_books) return "damaged Vorbis residue";
    FOR_LOOP(i, r->classes) {
        uint32_t const low = Vorbis_Bits(b, 3);
        passes[i] = (uint8_t)(low | (Vorbis_Bits(b, 1) ? Vorbis_Bits(b, 5) << 3 : 0));
    }
    FOR_LOOP(i, r->classes) FOR_LOOP(j, 8) {
        int32_t const book = passes[i] >> j & 1 ? (int32_t)Vorbis_Bits(b, 8) : -1;
        if (book >= (int32_t)s->num_books || (book >= 0 && !s->books[book].values)) return "damaged Vorbis residue";
        r->books[i][j] = (int16_t)book;
    }
    return NULL;
}

/* Section 4.2.4: how channels are coupled, and which floor and residue each submap uses. */
static cstring_t Vorbis_ReadMapping(vorbisBits_t *b, vorbisSetup_t const *s, vorbisMapping_t *m) {
    uint32_t const width = Vorbis_Log(s->channels - 1);
    if (Vorbis_Bits(b, 16)) return "damaged Vorbis mapping";
    m->submaps = Vorbis_Bits(b, 1) ? Vorbis_Bits(b, 4) + 1 : 1;
    m->steps = Vorbis_Bits(b, 1) ? Vorbis_Bits(b, 8) + 1 : 0;
    FOR_LOOP(i, m->steps) {
        m->magnitude[i] = (uint8_t)Vorbis_Bits(b, width), m->angle[i] = (uint8_t)Vorbis_Bits(b, width);
        if (m->magnitude[i] == m->angle[i] || m->magnitude[i] >= s->channels || m->angle[i] >= s->channels)
            return "damaged Vorbis mapping";
    }
    if (Vorbis_Bits(b, 2)) return "damaged Vorbis mapping";
    if (m->submaps > 1) FOR_LOOP(i, s->channels)
        if ((m->mux[i] = (uint8_t)Vorbis_Bits(b, 4)) >= m->submaps) return "damaged Vorbis mapping";
    FOR_LOOP(i, m->submaps) {
        Vorbis_Bits(b, 8); /* a time transform, which the format never defined */
        m->floor[i] = (uint8_t)Vorbis_Bits(b, 8), m->residue[i] = (uint8_t)Vorbis_Bits(b, 8);
        if (m->floor[i] >= s->num_floors || m->residue[i] >= s->num_residues) return "damaged Vorbis mapping";
    }
    return NULL;
}

/* Reads a count, then that many of one kind of table, each cleared before. */
#define VORBIS_READ_LIST(LIST, COUNT, WIDTH, READ) \
    COUNT = Vorbis_Bits(&b, WIDTH) + 1; \
    if (!(LIST = calloc(COUNT, sizeof(*(LIST))))) { COUNT = 0; return "out of memory"; } \
    FOR_LOOP(i, COUNT) if ((why = READ)) return why;

cstring_t Vorbis_ReadSetup(vorbisSetup_t *s, oggPacket_t const *packet) {
    vorbisBits_t b = { .p = packet->data + 7, .end = packet->data + packet->size };
    cstring_t why;
    if (packet->size < 8 || memcmp(packet->data, "\x05vorbis", 7)) return "no Vorbis setup";
    VORBIS_READ_LIST(s->books, s->num_books, 8, Vorbis_ReadBook(&b, s, s->books + i))
    FOR_LOOP(i, Vorbis_Bits(&b, 6) + 1) if (Vorbis_Bits(&b, 16)) return "damaged Vorbis setup"; /* time transforms */
    VORBIS_READ_LIST(s->floors, s->num_floors, 6, Vorbis_ReadFloor(&b, s, s->floors + i))
    VORBIS_READ_LIST(s->residues, s->num_residues, 6, Vorbis_ReadResidue(&b, s, s->residues + i))
    VORBIS_READ_LIST(s->mappings, s->num_mappings, 6, Vorbis_ReadMapping(&b, s, s->mappings + i))
    s->num_modes = Vorbis_Bits(&b, 6) + 1;
    FOR_LOOP(i, s->num_modes) {
        s->modes[i].large = (uint8_t)Vorbis_Bits(&b, 1);
        if (Vorbis_Bits(&b, 32)) return "damaged Vorbis setup"; /* the window's and the transform's type */
        s->modes[i].mapping = (uint8_t)Vorbis_Bits(&b, 8);
        if (s->modes[i].mapping >= s->num_mappings) return "damaged Vorbis setup";
    }
    return Vorbis_Bits(&b, 1) && !b.eof ? NULL : "the Vorbis setup is cut short";
}

void Vorbis_FreeSetup(vorbisSetup_t *s) {
    FOR_LOOP(i, s->books ? s->num_books : 0) {
        vorbisBook_t *k = s->books + i;
        free(k->fast), free(k->codes), free(k->longer), free(k->values);
    }
    free(s->books), free(s->floors), free(s->residues), free(s->mappings);
    FOR_LOOP(i, 2) Mdct_Free(&s->mdct[i]);
}
