#include "games/warcraft-3/common/w3_codec.h"
#include <stdlib.h>

/* The chain of records being walked, so a condition or count can read the root struct or the parent record. */
typedef struct mcFrame_s {
    uint8_t *rec, *root;
    struct mcFrame_s const *up;
} mcFrame_t;

static uint8_t const mc_width[] = { [MC_U8] = 1, [MC_U16] = 2, [MC_U32] = 4, [MC_F32] = 4 };

static bool MC_WalkFrame(mcIO_t *io, mcField_t const *rows, mcFrame_t const *frame);

/* Fail the walk and leave the void production that found the problem. */
#define MC_FAIL_RETURN(io, ...) do { MC_Fail(io, __VA_ARGS__); return; } while (0)

void MC_Fail(mcIO_t *io, cstring_t fmt, ...) {
    va_list ap;
    if (!io->ok) return;
    io->ok = false;
    va_start(ap, fmt);
    vsnprintf(io->err, sizeof(io->err), fmt, ap);
    va_end(ap);
}

uint32_t MC_Remaining(mcIO_t const *io) { return io->write || io->pos >= io->size ? 0 : io->size - io->pos; }

/* Grow the output geometrically so a large terrain or object file costs O(n) copies. */
static bool MC_Reserve(mcIO_t *io, uint32_t size) {
    if ((uint64_t)io->pos + size > UINT32_MAX) return MC_Fail(io, "output past 4 GiB"), false;
    if (io->pos + size <= io->cap) return true;
    uint32_t cap = MAX(io->cap * 2, MAX(io->pos + size, 4096u));
    uint8_t *dst = realloc(io->dst, cap);
    if (!dst) return MC_Fail(io, "out of memory for %u bytes", cap), false;
    io->dst = dst, io->cap = cap;
    return true;
}

void MC_Bytes(mcIO_t *io, void *data, uint32_t size) {
    if (!io->ok || !size) return;
    if (io->write) {
        if (MC_Reserve(io, size)) memcpy(io->dst + io->pos, data, size), io->pos += size;
    } else if (size > MC_Remaining(io)) {
        MC_Fail(io, "%u bytes needed at offset %u, %u left", size, io->pos, MC_Remaining(io));
    } else {
        memcpy(data, io->src + io->pos, size);
        io->pos += size;
    }
}

void MC_String(mcIO_t *io, char **text) {
    if (!io->ok) return;
    if (io->write) {
        cstring_t s = *text ? *text : "";
        MC_Bytes(io, (void *)s, (uint32_t)strlen(s) + 1);
        return;
    }
    uint8_t const *start = io->src + io->pos, *nul = memchr(start, 0, MC_Remaining(io));
    if (!nul) MC_FAIL_RETURN(io, "string at offset %u has no end", io->pos);
    uint32_t const len = (uint32_t)(nul - start);
    if (!(*text = malloc(len + 1))) MC_FAIL_RETURN(io, "out of memory for a %u-byte string", len);
    memcpy(*text, start, len + 1);
    io->pos += len + 1;
}

static uint8_t *MC_Scope(mcFrame_t const *frame, uint8_t scope) {
    return scope == MC_ROOT ? frame->root : scope == MC_PARENT && frame->up ? frame->up->rec : frame->rec;
}

static uint32_t MC_Field32(uint8_t const *rec, uint16_t ofs) {
    uint32_t value;
    memcpy(&value, rec + ofs, sizeof(value));
    return value;
}

static bool MC_When(mcCond_t const *c, mcFrame_t const *frame) {
    uint8_t const *rec = MC_Scope(frame, c->scope);
    uint32_t const v = c->op == MC_SET || c->op == MC_ALWAYS ? 0 : MC_Field32(rec, c->ofs);
    switch (c->op) {
    case MC_GE: return v >= c->value;
    case MC_LT: return v < c->value;
    case MC_EQ: return v == c->value;
    case MC_NE: return v != c->value;
    case MC_IGE: return (int32_t)v >= (int32_t)c->value;
    case MC_ILT: return (int32_t)v < (int32_t)c->value;
    case MC_BIT: return (v & c->value) != 0;
    case MC_SET: return *(bool const *)(rec + c->ofs);
    default: return true;
    }
}

/* The fewest bytes a record of this grammar occupies on disk; bounds a count read from the file before allocating. */
static uint32_t MC_MinSize(mcField_t const *rows) {
    uint32_t size = 0;
    for (mcField_t const *f = rows; f->type != MC_END; f++) {
        if (f->when.op != MC_ALWAYS) continue;
        if (f->type <= MC_F32) size += mc_width[f->type] * MAX(f->count, 1);
        else if (f->type == MC_STR) size += 1;
        else if ((f->type == MC_RAW || f->type == MC_LIST) && f->ntype == MC_N_U32) size += 4;
    }
    return size;
}

/* Read or write one array: its count from the source the row names, then the elements. */
static void MC_Array(mcIO_t *io, mcField_t const *f, mcFrame_t const *frame) {
    void **items = (void **)(frame->rec + f->ofs);
    uint32_t *count = (uint32_t *)(frame->rec + f->nofs), n = io->write ? *count : 0;
    uint8_t const *ref = MC_Scope(frame, f->ref.scope);
    uint32_t const min = f->type == MC_RAW ? f->size : MAX(MC_MinSize(f->sub), 1u);

    switch (f->ntype) {
    case MC_N_U32: MC_Bytes(io, &n, sizeof(n)); break;
    case MC_N_ONE: if (!io->write) n = 1; break;
    case MC_N_REST: if (!io->write) n = MC_Remaining(io) / f->size; break;
    case MC_N_AREA: {
        uint64_t const area = (uint64_t)MC_Field32(ref, f->ref.ofs) * MC_Field32(ref, f->ref.ofs2);
        if (area > UINT32_MAX) MC_FAIL_RETURN(io, "%s: %llu cells", f->name, (unsigned long long)area);
        if (!io->write) n = (uint32_t)area;
        else if (n != area) MC_FAIL_RETURN(io, "%s holds %u cells, its size says %u", f->name, n, (uint32_t)area);
        break;
    }
    case MC_N_FIELD: {
        uint32_t const want = MC_Field32(ref, f->ref.ofs);
        if (!io->write) n = want;
        else if (n != want) MC_FAIL_RETURN(io, "%s holds %u elements, its count field says %u", f->name, n, want);
        break;
    }
    }
    if (!io->ok) return;
    if (io->write && f->ntype == MC_N_ONE && n != 1) MC_FAIL_RETURN(io, "%s must hold one element, not %u", f->name, n);
    if (!io->write) {
        if (n > MC_Remaining(io) / min)
            MC_FAIL_RETURN(io, "%s: %u elements of %u+ bytes, %u bytes left", f->name, n, min, MC_Remaining(io));
        *count = n;
        if (n && !(*items = calloc(n, f->size))) MC_FAIL_RETURN(io, "%s: out of memory for %u elements", f->name, n);
    }
    if (f->type == MC_RAW) {
        MC_Bytes(io, *items, n * f->size);
        return;
    }
    FOR_LOOP(i, n) {
        mcFrame_t const sub = { (uint8_t *)*items + (size_t)i * f->size, frame->root, frame };
        if (!MC_WalkFrame(io, f->sub, &sub)) return;
    }
}

static bool MC_WalkFrame(mcIO_t *io, mcField_t const *rows, mcFrame_t const *frame) {
    for (mcField_t const *f = rows; f->type != MC_END && io->ok; f++) {
        uint8_t *p = frame->rec + f->ofs;
        if (!MC_When(&f->when, frame)) {
            uint32_t const held = MC_Field32(MC_Scope(frame, f->when.scope), f->when.ofs);
            if (f->type == MC_CHECK) MC_Fail(io, "%s does not hold (%u at offset %u)", f->name, held, io->pos);
            continue;
        }
        switch (f->type) {
        case MC_U8: case MC_U16: case MC_U32: case MC_F32: MC_Bytes(io, p, mc_width[f->type] * MAX(f->count, 1)); break;
        case MC_STR: MC_String(io, (char **)p); break;
        case MC_HAS: if (!io->write) *(bool *)p = MC_Remaining(io) >= f->count; break;
        case MC_RAW: case MC_LIST: MC_Array(io, f, frame); break;
        case MC_CALL: if (!f->call(io, frame->rec) && io->ok) MC_Fail(io, "%s failed", f->name); break;
        default: break;
        }
    }
    return io->ok;
}

bool MC_Walk(mcIO_t *io, mcField_t const *rows, void *rec) {
    mcFrame_t const frame = { rec, rec, NULL };
    return MC_WalkFrame(io, rows, &frame);
}

/* Free what a read allocated. Two rows may name the same field under opposite conditions, so each pointer is cleared
 * once freed and the second row finds nothing left. */
void MC_Release(mcField_t const *rows, void *rec) {
    for (mcField_t const *f = rows; f->type != MC_END; f++) {
        void **p = (void **)((uint8_t *)rec + f->ofs);
        if (f->type == MC_CALL && f->release) f->release(rec);
        if (f->type != MC_STR && f->type != MC_RAW && f->type != MC_LIST) continue;
        if (f->type == MC_LIST && *p) {
            uint32_t const n = *(uint32_t *)((uint8_t *)rec + f->nofs);
            FOR_LOOP(i, n) MC_Release(f->sub, (uint8_t *)*p + (size_t)i * f->size);
        }
        SAFE_DELETE(*p, free);
        if (f->type != MC_STR) *(uint32_t *)((uint8_t *)rec + f->nofs) = 0;
    }
}
