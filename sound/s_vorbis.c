/*
 * s_vorbis.c - Vorbis audio packets, written from the Vorbis I specification (sections 1.3, 4.3, 7.2 and 8.6): a
 * packet's floor curves and residue vectors make each channel's spectrum, the transform (s_mdct.c) makes a block of
 * it, and neighbouring blocks overlap. A packet that ends early is silent from there on, as the format defines; one
 * that is no audio packet at all is passed over.
 */
#include "s_vorbis_local.h"
#include <math.h>
#include <stdlib.h>

struct vorbisDecoder_s {
    audioInfo_t *info;
    vorbisSetup_t setup;
    oggReader_t ogg;
    uint8_t const *start;     /* the first page of audio */
    float *memory;            /* what the four below lie in, each with room for every channel at the large block size */
    float *spectra, *mixed;   /* half a block: its spectrum and then its folded samples; and a type 2 residue's vector */
    float *previous, *output; /* a quarter of a block, the one before; and half a one, the finished samples */
    uint8_t *parts;           /* the residue's classes, by vector and partition */
    uint32_t previous_size;   /* the block before, 0 for none */
    /* Positions count decoded samples from the stream's first; a page's granule position is `base` past them. */
    int64_t base;
    uint64_t pos, lead, limit; /* lead: samples to drop at the start; limit: the last one's end, 0 when unknown */
    bool aligned, ended;       /* aligned: pos is known; not so between a skip and the next granule position */
    float decibels[256];
    uint32_t crc[256];
};

/* ------------------------------------------------------------------------------------------------------- floor */

/* The next codeword's entry, or -1 at the packet's end. */
static inline int32_t Vorbis_Entry(vorbisBits_t *b, vorbisBook_t const *k) {
    if (b->n < 32) Vorbis_Fill(b);
    uint32_t code = k->fast[b->acc & ((1u << k->bits) - 1)];
    if (!code) code = Vorbis_LongCode(k, (uint32_t)b->acc);
    uint32_t const length = code & 63;
    if (!code || length > b->n) return b->eof = true, b->p = b->end, b->acc = 0, b->n = 0, -1;
    b->acc >>= length, b->n -= length;
    return (int32_t)(code >> 6);
}

/* A channel's floor points as the packet codes them (7.2.3); false when the channel is silent in this block. */
static bool Vorbis_FloorPoints(vorbisBits_t *b, vorbisSetup_t const *s, vorbisFloor_t const *f, int32_t *y) {
    static uint16_t const ranges[4] = { 256, 128, 86, 64 };
    uint32_t const width = Vorbis_Log(ranges[f->multiplier - 1] - 1);
    uint32_t at = 2;

    if (!Vorbis_Bits(b, 1)) return false;
    y[0] = (int32_t)Vorbis_Bits(b, width), y[1] = (int32_t)Vorbis_Bits(b, width);
    FOR_LOOP(i, f->partitions) {
        uint32_t const c = f->part_class[i], bits = f->classes[c].bits;
        int32_t picks = bits ? Vorbis_Entry(b, s->books + f->classes[c].master) : 0;
        if (picks < 0) return false;
        FOR_LOOP(j, f->classes[c].dims) {
            int32_t const book = f->classes[c].books[picks & ((1 << bits) - 1)];
            picks >>= bits;
            y[at] = book < 0 ? 0 : Vorbis_Entry(b, s->books + book);
            if (y[at++] < 0) return false;
        }
    }
    return !b->eof;
}

/* The points' heights from what the packet coded: each is told by its distance from the line between its neighbours
 * (7.2.4, step 1). used[] marks the points the curve goes through. */
static void Vorbis_FloorHeights(vorbisFloor_t const *f, int32_t *y, bool *used) {
    static uint16_t const ranges[4] = { 256, 128, 86, 64 };
    int32_t const range = ranges[f->multiplier - 1];

    used[0] = used[1] = true;
    y[0] = MIN(y[0], range - 1), y[1] = MIN(y[1], range - 1);
    for (uint32_t i = 2; i < f->points; i++) {
        uint32_t const l = f->low[i], h = f->high[i];
        int32_t const rise = y[h] - y[l], run = f->x[h] - f->x[l], off = abs(rise) * (f->x[i] - f->x[l]) / run;
        int32_t const line = rise < 0 ? y[l] - off : y[l] + off, above = range - line, room = 2 * MIN(above, line);
        int32_t const v = y[i];
        used[i] = v != 0;
        if (v) used[l] = used[h] = true;
        int32_t const height = v >= room ? (above > line ? v : range - 1 - v) : v & 1 ? line - (v + 1) / 2 : line + v / 2;
        y[i] = MAX(0, MIN(height, range - 1));
    }
}

/* Multiply the spectrum by the curve: straight lines through the used points in whole steps of the decibel table
 * (7.2.4, step 2, and 9.2.6). */
static void Vorbis_FloorCurve(vorbisDecoder_t const *d, vorbisFloor_t const *f, int32_t const *y, bool const *used, float *spectrum, int32_t half) {
    int32_t x = 0, height = y[0] * f->multiplier;
    for (uint32_t i = 1; i < f->points && x < half; i++) {
        uint32_t const at = f->order[i];
        if (!used[at]) continue;
        int32_t const to = f->x[at], next = y[at] * f->multiplier, rise = next - height, run = to - x;
        int32_t const base = rise / run, extra = abs(rise) - abs(base) * run, step = rise < 0 ? base - 1 : base + 1;
        int32_t const stop = MIN(to, half);
        for (int32_t err = 0, h = height; x < stop; x++) {
            spectrum[x] *= d->decibels[h];
            err += extra;
            if (err >= run) err -= run, h += step;
            else h += base;
        }
        x = to, height = next;
    }
    for (; x < half; x++) spectrum[x] *= d->decibels[height];
}

/* ----------------------------------------------------------------------------------------------------- residue */

/* One partition's vectors added to v (8.6.3 to 8.6.5); false at the packet's end. */
static bool Vorbis_Partition(vorbisBits_t *b, vorbisBook_t const *k, uint32_t type, float *v, uint32_t size) {
    uint32_t const dims = k->dims, step = size / dims;
    if (!type) {
        FOR_LOOP(i, step) {
            int32_t const entry = Vorbis_Entry(b, k);
            if (entry < 0) return false;
            float const *from = k->values + (uint32_t)entry * dims;
            FOR_LOOP(j, dims) v[i + j * step] += from[j];
        }
        return true;
    }
    for (uint32_t i = 0; i < size;) {
        int32_t const entry = Vorbis_Entry(b, k);
        if (entry < 0) return false;
        float const *from = k->values + (uint32_t)entry * dims;
        for (uint32_t j = 0; j < dims && i < size; j++) v[i++] += from[j];
    }
    return true;
}

/* The residue of `count` vectors of `length` numbers (8.6.2). vectors[] holds NULL for one the packet leaves out. */
static void Vorbis_Residue(vorbisDecoder_t *d, vorbisBits_t *b, vorbisResidue_t const *r, float **vectors, uint32_t count, uint32_t length) {
    vorbisBook_t const *classbook = d->setup.books + r->classbook;
    uint32_t const begin = MIN(r->begin, length), end_at = MIN(r->end, length), words = classbook->dims;
    uint32_t const parts = end_at > begin ? (end_at - begin) / r->part : 0;

    FOR_LOOP(pass, 8) for (uint32_t at = 0; at < parts; at += words) {
        if (!pass) FOR_LOOP(c, count) {
            if (!vectors[c]) continue;
            int32_t entry = Vorbis_Entry(b, classbook);
            if (entry < 0) return;
            for (uint32_t i = words; i--; entry /= (int32_t)r->classes)
                if (at + i < parts) d->parts[c * parts + at + i] = (uint8_t)(entry % (int32_t)r->classes);
        }
        for (uint32_t i = at; i < MIN(at + words, parts); i++) FOR_LOOP(c, count) {
            int32_t const book = vectors[c] ? r->books[d->parts[c * parts + i]][pass] : -1;
            if (book < 0) continue;
            if (!Vorbis_Partition(b, d->setup.books + book, r->type, vectors[c] + begin + i * r->part, r->part)) return;
        }
    }
}

/* The residues of the channels of one submap. Type 2 codes them as one vector that takes them in turns. */
static void Vorbis_Submap(vorbisDecoder_t *d, vorbisBits_t *b, vorbisResidue_t const *r, float **spectra, bool const *wanted, uint32_t count, uint32_t half) {
    float *vectors[AUDIO_CHANNELS];
    bool any = false;
    FOR_LOOP(i, count) vectors[i] = wanted[i] ? spectra[i] : NULL, any |= wanted[i];
    if (!any) return;
    if (r->type < 2 || count == 1) { Vorbis_Residue(d, b, r, vectors, count, half); return; }
    memset(d->mixed, 0, (size_t)count * half * sizeof(float));
    Vorbis_Residue(d, b, r, &d->mixed, 1, count * half);
    FOR_LOOP(c, count) {
        float const *from = d->mixed + c;
        float *to = spectra[c];
        FOR_LOOP(i, half) to[i] = from[i * count];
    }
}

/* Undo the square polar coupling of two channels (4.3.5). */
static void Vorbis_Decouple(float *restrict magnitude, float *restrict angle, uint32_t half) {
    FOR_LOOP(i, half) {
        float const m = magnitude[i], a = angle[i], flat = m > 0 ? a : -a;
        magnitude[i] = a > 0 ? m : m + flat, angle[i] = a > 0 ? m - flat : m;
    }
}

/* ------------------------------------------------------------------------------------------------------ blocks */

/* A packet's block size and mode; 0 for a packet that is no audio. */
static uint32_t Vorbis_PacketSize(vorbisSetup_t const *s, vorbisBits_t *b, uint32_t *mode) {
    if (Vorbis_Bits(b, 1)) return 0;
    *mode = Vorbis_Bits(b, Vorbis_Log(s->num_modes - 1));
    return b->eof || *mode >= s->num_modes ? 0 : s->mdct[s->modes[*mode].large].size;
}

/* Decode a packet to each channel's folded block in d->spectra (s_mdct.c); answers its size, 0 for none. */
static uint32_t Vorbis_Decode(vorbisDecoder_t *d, oggPacket_t const *packet) {
    vorbisSetup_t const *s = &d->setup;
    vorbisBits_t b = { .p = packet->data, .end = packet->data + packet->size };
    int32_t y[AUDIO_CHANNELS][VORBIS_FLOOR_POINTS];
    bool heard[AUDIO_CHANNELS], wanted[AUDIO_CHANNELS], used[VORBIS_FLOOR_POINTS];
    float *spectra[AUDIO_CHANNELS];
    uint32_t mode, size = Vorbis_PacketSize(s, &b, &mode), half = size / 2;

    if (!size) return 0;
    vorbisMapping_t const *m = s->mappings + s->modes[mode].mapping;
    if (s->modes[mode].large) Vorbis_Bits(&b, 2); /* its neighbours' sizes, which the overlap knows by itself */
    FOR_LOOP(c, s->channels) {
        spectra[c] = d->spectra + c * half;
        wanted[c] = heard[c] = Vorbis_FloorPoints(&b, s, s->floors + m->floor[m->mux[c]], y[c]);
    }
    memset(d->spectra, 0, (size_t)s->channels * half * sizeof(float));
    FOR_LOOP(i, m->steps) if (wanted[m->magnitude[i]] || wanted[m->angle[i]]) wanted[m->magnitude[i]] = wanted[m->angle[i]] = true;
    FOR_LOOP(i, m->submaps) {
        float *mine[AUDIO_CHANNELS];
        bool take[AUDIO_CHANNELS];
        uint32_t count = 0;
        FOR_LOOP(c, s->channels) if (m->mux[c] == i) mine[count] = spectra[c], take[count++] = wanted[c];
        Vorbis_Submap(d, &b, s->residues + m->residue[i], mine, take, count, half);
    }
    for (uint32_t i = m->steps; i--;) Vorbis_Decouple(spectra[m->magnitude[i]], spectra[m->angle[i]], half);
    FOR_LOOP(c, s->channels) {
        vorbisFloor_t const *f = s->floors + m->floor[m->mux[c]];
        if (!heard[c]) { memset(spectra[c], 0, half * sizeof(float)); continue; }
        Vorbis_FloorHeights(f, y[c], used);
        Vorbis_FloorCurve(d, f, y[c], used, spectra[c], (int32_t)half);
        Mdct_Run(&s->mdct[s->modes[mode].large], spectra[c], d->mixed);
    }
    return size;
}

/* From the middle of the block before to the middle of this one: the end of the one, the two faded into each other
 * over half of the smaller, then this one alone. Both are folded as s_mdct.c says. */
static void Vorbis_Overlap(vorbisSetup_t const *s, float const *restrict before, uint32_t size_before, float const *restrict now, uint32_t size, float *restrict out) {
    uint32_t const small = MIN(size_before, size), q = small / 4, alone = size_before / 4 - q, rest = size / 4 - q;
    float const *slope = s->mdct[small == s->mdct[1].size].slope, *last = now + size / 2 - 1;
    FOR_LOOP(i, alone) out[i] = -before[size_before / 4 - 1 - i];
    out += alone;
    FOR_LOOP(i, q) {
        float const p = before[i], n = last[-(int32_t)i], high = slope[q + i], low = slope[q - 1 - i];
        out[q - 1 - i] = n * low - p * high, out[q + i] = -(p * low + n * high);
    }
    FOR_LOOP(i, rest) out[2 * q + i] = -last[-(int32_t)(q + i)];
}

int Vorbis_Block(vorbisDecoder_t *d, float const *planes[AUDIO_CHANNELS]) {
    vorbisSetup_t const *s = &d->setup;
    uint32_t const stride = s->mdct[1].size / 2;
    oggPacket_t packet;

    while (!d->ended) {
        if (!Ogg_ReadPacket(&d->ogg, &packet)) break; /* 18 of 3.0.1's voices end so, on a whole page without the flag */
        uint32_t const size = Vorbis_Decode(d, &packet), before = d->previous_size;
        uint32_t frames = size && before ? (before + size) / 4 : 0, skip = 0;
        if (size) FOR_LOOP(c, s->channels) {
            float *previous = d->previous + c * stride / 2, *now = d->spectra + c * size / 2;
            if (frames && d->aligned) Vorbis_Overlap(s, previous, before, now, size, d->output + c * stride);
            memcpy(previous, now, size / 4 * sizeof(float));
        }
        if (size) d->previous_size = size;
        d->ended = packet.last;
        if (!d->aligned) {
            if (packet.granule >= 0) d->pos = (uint64_t)(packet.granule - d->base), d->aligned = true;
            continue;
        }
        if (d->pos < d->lead) skip = (uint32_t)MIN(d->lead - d->pos, frames);
        d->pos += frames;
        if (d->limit && d->pos >= d->limit) frames -= (uint32_t)MIN(d->pos - d->limit, frames), d->ended = true;
        if (frames <= skip) continue;
        FOR_LOOP(c, s->channels) planes[c] = d->output + c * stride + skip;
        return (int)(frames - skip);
    }
    d->ended = true;
    if (!d->ogg.torn) return 0;
    d->ogg.torn = false, d->info->why = "damaged Ogg pages";
    return -1;
}

/* Where the stream's positions start: a first page that ends sooner than its packets do says how much of them to drop,
 * and one that ends later was cut out of a longer stream (appendix A.2). */
static void Vorbis_FindBase(vorbisDecoder_t *d) {
    oggPacket_t packet;
    int64_t samples = 0;
    uint32_t before = 0, mode;
    while (Ogg_ReadPacket(&d->ogg, &packet)) {
        vorbisBits_t b = { .p = packet.data, .end = packet.data + packet.size };
        uint32_t const size = Vorbis_PacketSize(&d->setup, &b, &mode);
        if (size) samples += before ? (before + size) / 4 : 0, before = size;
        if (packet.granule < 0) continue;
        if (!packet.last) d->base = packet.granule - samples;
        break;
    }
    d->lead = d->base < 0 ? (uint64_t)-d->base : 0;
    Ogg_Restart(&d->ogg, d->start);
}

/* The page to decode from for the sample at granule position `until`: the last one that ends before it. Its own
 * position with it. */
static uint8_t const *Vorbis_FindPage(vorbisDecoder_t const *d, int64_t until, int64_t *at) {
    uint8_t const *found = NULL;
    uint32_t size;
    for (uint8_t const *p = d->start; p < d->ogg.end; p += size) {
        bool ours;
        int64_t granule;
        if (!(size = Ogg_PageAt(&d->ogg, p, &ours, &granule))) break;
        if (!ours || granule < 0) continue;
        if (granule > until) break;
        found = p, *at = granule;
    }
    return found;
}

uint64_t Vorbis_Skip(vorbisDecoder_t *d, uint64_t frame) {
    int64_t at = 0;
    uint8_t const *page = Vorbis_FindPage(d, d->base + (int64_t)(frame + d->lead), &at);
    d->aligned = !page || at - d->base < (int64_t)d->lead;
    d->pos = d->aligned ? 0 : (uint64_t)(at - d->base);
    d->ended = d->ogg.torn = false, d->previous_size = 0;
    Ogg_Restart(&d->ogg, d->aligned ? d->start : page);
    return d->aligned ? 0 : d->pos - d->lead;
}

static cstring_t Vorbis_ReadHeaders(vorbisDecoder_t *d) {
    vorbisSetup_t *s = &d->setup;
    oggPacket_t packet;
    cstring_t why;

    do if (!Ogg_ReadPage(&d->ogg) || !d->ogg.begins) return "the Ogg file holds no Vorbis";
    while (d->ogg.next - d->ogg.body < 7 || memcmp(d->ogg.body, "\x01vorbis", 7));
    if (!Ogg_ReadPacket(&d->ogg, &packet)) return "the Ogg file is cut short";
    if ((why = Vorbis_ReadIdent(s, &packet))) return why;
    FOR_LOOP(i, 2) if (!Ogg_ReadPacket(&d->ogg, &packet)) return "the Ogg file is cut short"; /* comments, then this */
    if ((why = Vorbis_ReadSetup(s, &packet))) return why;
    d->start = d->ogg.next; /* the audio starts on a page of its own */

    uint32_t const half = s->mdct[1].size / 2, channels = s->channels;
    d->memory = calloc((size_t)half * channels * 7, sizeof(float) / 2);
    d->parts = malloc((size_t)half * channels);
    if (!d->memory || !d->parts) return "out of memory";
    d->spectra = d->memory, d->mixed = d->spectra + half * channels, d->output = d->mixed + half * channels;
    d->previous = d->output + half * channels;
    FOR_LOOP(i, 256) d->decibels[i] = (float)pow(10, 7 * (i + 1) / 256.0 - 7); /* 10.1's table, 0 dB down to -139.5 */
    return NULL;
}

vorbisDecoder_t *Vorbis_Open(uint8_t const *data, uint32_t size, audioInfo_t *info) {
    vorbisDecoder_t *d = calloc(1, sizeof(*d));
    int64_t last = 0;
    *info = (audioInfo_t){ .why = "out of memory" };
    if (!d) return NULL;
    d->info = info, d->aligned = true;
    Ogg_MakeCrc(d->crc);
    d->ogg = (oggReader_t){ .next = data, .end = data + size, .crc = d->crc };
    if ((info->why = Vorbis_ReadHeaders(d))) return Vorbis_Close(d), NULL;
    Vorbis_FindBase(d);
    uint8_t const *page = Vorbis_FindPage(d, INT64_MAX, &last);
    if (page && last > MAX(d->base, 0)) {
        info->frames = (uint64_t)(last - d->base) - d->lead;
        if (page[5] & 4) d->limit = (uint64_t)(last - d->base); /* the stream's last page, so none are missing */
    }
    info->rate = d->setup.rate, info->channels = d->setup.channels;
    return d;
}

void Vorbis_Close(vorbisDecoder_t *d) {
    if (!d) return;
    Vorbis_FreeSetup(&d->setup);
    free(d->ogg.join), free(d->memory), free(d->parts), free(d);
}
