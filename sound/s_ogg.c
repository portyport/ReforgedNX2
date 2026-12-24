/*
 * s_ogg.c - Ogg pages and the packets in them, written from RFC 3533. A page whose checksum is wrong is passed over, as
 * is everything between pages; a packet that loses a part of itself that way is dropped whole.
 */
#include "s_vorbis_local.h"
#include <stdlib.h>

#define OGG_HEAD 27 // bytes of a page header before its segment table
#define OGG_NONE UINT32_MAX // no packet ends on the page

static uint32_t Ogg_U32(uint8_t const *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

/* The CRC-32 of polynomial 0x04c11db7 from the top bit on, with no inversion. */
void Ogg_MakeCrc(uint32_t table[256]) {
    FOR_LOOP(i, 256) {
        uint32_t v = i << 24;
        FOR_LOOP(j, 8) v = v << 1 ^ (v & 0x80000000u ? 0x04c11db7u : 0);
        table[i] = v;
    }
}

static uint32_t Ogg_Crc(uint32_t const *table, uint32_t crc, uint8_t const *p, uint32_t size) {
    FOR_LOOP(i, size) crc = crc << 8 ^ table[crc >> 24 ^ p[i]];
    return crc;
}

/* The checksum is taken with its own field as zeros. */
static bool Ogg_GoodCrc(uint32_t const *table, uint8_t const *page, uint32_t size) {
#ifdef AUDIO_FUZZ /* the fuzzer (tools/nx/snd_check.c) damages packets past this check */
    return (void)table, (void)page, (void)size, true;
#else
    static uint8_t const zeros[4];
    uint32_t const crc = Ogg_Crc(table, Ogg_Crc(table, 0, page, 22), zeros, 4);
    return Ogg_Crc(table, crc, page + 26, size - 26) == Ogg_U32(page + 22);
#endif
}

/* The bytes of the whole page at p, or 0. */
static uint32_t Ogg_PageSize(uint8_t const *p, uint8_t const *end) {
    size_t const left = end - p;
    if (left < OGG_HEAD || memcmp(p, "OggS", 5) || left < (size_t)OGG_HEAD + p[26]) return 0; /* and version 0 */
    uint32_t size = OGG_HEAD + p[26];
    FOR_LOOP(i, p[26]) size += p[OGG_HEAD + i];
    return size <= left ? size : 0;
}

uint32_t Ogg_PageAt(oggReader_t const *r, uint8_t const *p, bool *ours, int64_t *granule) {
    uint32_t const size = Ogg_PageSize(p, r->end);
    if (!size) return 0;
    *ours = Ogg_U32(p + 14) == r->serial;
    *granule = (int64_t)(Ogg_U32(p + 6) | (uint64_t)Ogg_U32(p + 10) << 32);
    return size;
}

bool Ogg_ReadPage(oggReader_t *r) {
    for (uint8_t const *p = r->next; p < r->end && (p = memchr(p, 'O', r->end - p)); p++) {
        uint32_t const size = Ogg_PageSize(p, r->end);
        if (!size || !Ogg_GoodCrc(r->crc, p, size)) continue;
        if (p != r->next) r->torn = true;
        bool ours;
        uint32_t const sequence = Ogg_U32(p + 18), serial = Ogg_U32(p + 14);
        Ogg_PageAt(r, p, &ours, &r->granule);
        r->continues = p[5] & 1, r->begins = p[5] & 2, r->ends = p[5] & 4;
        if (ours && sequence != r->sequence + 1) r->joined = 0; /* a page is missing, and the packet's middle with it */
        if (ours) r->sequence = sequence;
        r->serial = serial;
        r->segments = p[26], r->segment = 0, r->lacing = p + OGG_HEAD, r->body = r->lacing + r->segments;
        r->last = OGG_NONE;
        FOR_LOOP(i, r->segments) if (r->lacing[i] < 255) r->last = i;
        r->next = p + size;
        return true;
    }
    if (r->next != r->end) r->torn = true;
    r->next = r->end, r->segments = r->segment = 0;
    return false;
}

void Ogg_Restart(oggReader_t *r, uint8_t const *at) { r->next = at, r->segments = r->segment = r->joined = 0, r->spent = false; }

static bool Ogg_Join(oggReader_t *r, uint8_t const *data, uint32_t size) {
    if (r->joined + size > r->capacity) {
        uint32_t const capacity = MAX(r->joined + size, r->capacity * 2);
        uint8_t *grown = realloc(r->join, capacity);
        if (!grown) return false;
        r->join = grown, r->capacity = capacity;
    }
    memcpy(r->join + r->joined, data, size);
    r->joined += size;
    return true;
}

bool Ogg_ReadPacket(oggReader_t *r, oggPacket_t *out) {
    uint32_t const serial = r->serial;
    if (r->spent) r->joined = 0, r->spent = false;
    for (;;) {
        bool skip = false;
        while (r->segment >= r->segments) {
            do {
                r->serial = serial; /* the page before may have been another stream's */
                if (!Ogg_ReadPage(r)) return r->serial = serial, false;
            } while (r->serial != serial);
            /* A packet's rest without its start is passed over; a start without its rest is dropped. */
            skip = r->continues && !r->joined;
            if (!r->continues) r->joined = 0;
        }
        uint8_t const *data = r->body;
        uint32_t size = 0, length = 255;
        while (length == 255 && r->segment < r->segments) size += length = r->lacing[r->segment++];
        r->body += size;
        if (skip) continue;
        if (length == 255 || r->joined) {
            if (!Ogg_Join(r, data, size)) return false;
            if (length == 255) continue;
            data = r->join, size = r->joined, r->spent = true;
        }
        bool const ends = r->segment - 1 == r->last;
        *out = (oggPacket_t){ .data = data, .size = size, .granule = ends ? r->granule : -1, .last = ends && r->ends };
        return true;
    }
}
