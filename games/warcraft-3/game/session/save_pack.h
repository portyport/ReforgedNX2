/* save_pack.h - a structure of the game in a save, without its zeros.
 *
 * An object's record is some kilobytes, most of them zero, and a map has thousands: Forgotten Hollow's took 200 MB. The
 * tables of the players and of the level are the same on a larger scale. A
 * packed record is a list of runs over its words of 8 bytes, each { uint32 zero words, uint32 other words, those words },
 * until the whole size is covered; bytes after the last whole word follow as they are. */
#ifndef WC3_SAVE_PACK_H
#define WC3_SAVE_PACK_H

#include "g_local.h"

#define SAVE_PACK_WORD sizeof(uint64_t)
#define SAVE_PACK_GAP 2 // zero words that end a run: fewer take no more room than the head of the next run

static bool SavePackZero(uint8_t const *bytes, size_t word) {
    uint64_t value;
    memcpy(&value, bytes + word * SAVE_PACK_WORD, sizeof(value));
    return !value;
}

static bool SavePacked(FILE *f, void const *data, size_t size) {
    uint8_t const *bytes = data;
    size_t const words = size / SAVE_PACK_WORD, rest = size % SAVE_PACK_WORD;
    for (size_t at = 0, end; at < words; at = end) {
        size_t start = at;
        while (start < words && SavePackZero(bytes, start)) start++;
        end = start;
        for (size_t i = start; i < words && i - end < SAVE_PACK_GAP; i++) if (!SavePackZero(bytes, i)) end = i + 1;
        uint32_t const run[2] = { (uint32_t)(start - at), (uint32_t)(end - start) };
        if (fwrite(run, sizeof(run), 1, f) != 1 ||
            fwrite(bytes + start * SAVE_PACK_WORD, SAVE_PACK_WORD, run[1], f) != run[1]) return false;
    }
    return fwrite(bytes + words * SAVE_PACK_WORD, 1, rest, f) == rest;
}

static bool LoadPacked(FILE *f, void *data, size_t size) {
    uint8_t *bytes = data;
    size_t const words = size / SAVE_PACK_WORD, rest = size % SAVE_PACK_WORD;
    for (size_t at = 0; at < words;) {
        uint32_t run[2];
        if (fread(run, sizeof(run), 1, f) != 1 || (!run[0] && !run[1]) || run[0] > words - at || run[1] > words - at - run[0]) return false;
        memset(bytes + at * SAVE_PACK_WORD, 0, run[0] * SAVE_PACK_WORD);
        at += run[0];
        if (fread(bytes + at * SAVE_PACK_WORD, SAVE_PACK_WORD, run[1], f) != run[1]) return false;
        at += run[1];
    }
    return fread(bytes + words * SAVE_PACK_WORD, 1, rest, f) == rest;
}

/* A field of a table: a small one is not worth the head of a run. */
#define SAVE_PACK_FROM 64 // bytes
static bool SaveField(FILE *f, void const *data, size_t size) {
    return size >= SAVE_PACK_FROM ? SavePacked(f, data, size) : fwrite(data, 1, size, f) == size;
}
static bool LoadField(FILE *f, void *data, size_t size) {
    return size >= SAVE_PACK_FROM ? LoadPacked(f, data, size) : fread(data, 1, size, f) == size;
}
#endif
