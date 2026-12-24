/*
 * replay.c — writing, loading and seeking replay files (replay.h, docs/architecture/replays.md).
 *
 * The header is serialized field by field with the little-endian MSG_* writers, so the file does not depend on a
 * compiler's struct layout. The records after it are one raw-deflate stream; the recorder sync-flushes it at every
 * keyframe, so a game that crashed leaves a file that loads up to its last keyframe.
 */
#include <stdlib.h>
#include <zlib.h>

#include "replay.h"
#include "net.h"

#define REPLAY_INFLATE_STEP (4 * 1024 * 1024) // bytes; how much the loaded record buffer grows at a time
#define REPLAY_TICK_SIZE 8 // bytes; a TICK payload: [u32 game time][u32 server frame]

_Static_assert(BZ_REPLAY_MAX_PLAYERS == MAX_PLAYERS && BZ_REPLAY_MAX_PERSPECTIVES <= MAX_PLAYERS, "one row per player");
_Static_assert(BZ_REPLAY_HEADER_SIZE >= 16 + MAX_PATHLEN + sizeof(UINAME) + 64 +
               BZ_REPLAY_MAX_PLAYERS * (20 + sizeof(UINAME)) + BZ_REPLAY_MAX_PERSPECTIVES * (8 + sizeof(UINAME)),
               "the largest header must fit BZ_REPLAY_HEADER_SIZE");

/* A string the header wrote with MSG_WriteString; stops at the end of the buffer, unlike MSG_ReadStringN. */
static void Replay_ReadName(sizeBuf_t *msg, string_t out, uint32_t size) {
    uint32_t len = 0;
    for (int c; (c = MSG_ReadByte(msg)) > 0;)
        if (len + 1 < size) out[len++] = (char)c;
    out[len] = '\0';
}

static void Replay_EncodeHeader(uint8_t *buf, replayHeader_t const *hdr) {
    sizeBuf_t msg;
    SZ_Init(&msg, buf, BZ_REPLAY_HEADER_SIZE);
    memset(buf, 0, BZ_REPLAY_HEADER_SIZE);
    MSG_WriteLong(&msg, BZ_REPLAY_MAGIC);
    MSG_WriteLong(&msg, (int)hdr->version); MSG_WriteLong(&msg, (int)hdr->protocol); MSG_WriteLong(&msg, (int)hdr->flags);
    MSG_WriteLong(&msg, (int)hdr->start); MSG_WriteLong(&msg, (int)hdr->duration); MSG_WriteLong(&msg, (int)hdr->ticks);
    MSG_WriteLong(&msg, (int)(uint32_t)hdr->date); MSG_WriteLong(&msg, (int)(uint32_t)((uint64_t)hdr->date >> 32));
    MSG_WriteString(&msg, hdr->map);
    MSG_WriteString(&msg, hdr->map_name);
    MSG_WriteLong(&msg, (int)MIN(hdr->num_players, BZ_REPLAY_MAX_PLAYERS));
    FOR_LOOP(i, MIN(hdr->num_players, BZ_REPLAY_MAX_PLAYERS)) {
        replayPlayer_t const *pl = &hdr->players[i];
        MSG_WriteLong(&msg, (int)pl->type); MSG_WriteLong(&msg, (int)pl->race); MSG_WriteLong(&msg, (int)pl->team);
        MSG_WriteLong(&msg, (int)pl->color); MSG_WriteLong(&msg, (int)pl->map_player);
        MSG_WriteString(&msg, pl->name);
    }
    MSG_WriteLong(&msg, (int)MIN(hdr->num_perspectives, BZ_REPLAY_MAX_PERSPECTIVES));
    FOR_LOOP(i, MIN(hdr->num_perspectives, BZ_REPLAY_MAX_PERSPECTIVES)) {
        MSG_WriteLong(&msg, (int)hdr->perspectives[i].player); MSG_WriteLong(&msg, (int)hdr->perspectives[i].flags);
        MSG_WriteString(&msg, hdr->perspectives[i].name);
    }
}

/* Parse a header; false (with the reason on stderr) when it is not a replay or not this format version. */
static bool Replay_DecodeHeader(uint8_t *buf, uint32_t size, replayHeader_t *hdr, cstring_t path) {
    sizeBuf_t msg = { .data = buf, .maxsize = size, .cursize = size };
    memset(hdr, 0, sizeof(*hdr));
    if (size < BZ_REPLAY_HEADER_SIZE || MSG_ReadLong(&msg) != BZ_REPLAY_MAGIC) {
        fprintf(stderr, "Replay: %s is not a replay\n", path);
        return false;
    }
    hdr->version = (uint32_t)MSG_ReadLong(&msg);
    if (hdr->version != BZ_REPLAY_VERSION) {
        fprintf(stderr, "Replay: %s is format %u, this build reads %u\n", path, hdr->version, BZ_REPLAY_VERSION);
        return false;
    }
    hdr->protocol = (uint32_t)MSG_ReadLong(&msg); hdr->flags = (uint32_t)MSG_ReadLong(&msg);
    hdr->start = (uint32_t)MSG_ReadLong(&msg); hdr->duration = (uint32_t)MSG_ReadLong(&msg);
    hdr->ticks = (uint32_t)MSG_ReadLong(&msg);
    uint32_t const lo = (uint32_t)MSG_ReadLong(&msg), hi = (uint32_t)MSG_ReadLong(&msg);
    hdr->date = (int64_t)(((uint64_t)hi << 32) | lo);
    Replay_ReadName(&msg, hdr->map, sizeof(hdr->map));
    Replay_ReadName(&msg, hdr->map_name, sizeof(hdr->map_name));
    uint32_t count = (uint32_t)MSG_ReadLong(&msg); /* read once: MIN evaluates its arguments twice */
    hdr->num_players = MIN(count, BZ_REPLAY_MAX_PLAYERS);
    FOR_LOOP(i, hdr->num_players) {
        replayPlayer_t *pl = &hdr->players[i];
        pl->type = (uint32_t)MSG_ReadLong(&msg); pl->race = (uint32_t)MSG_ReadLong(&msg);
        pl->team = (uint32_t)MSG_ReadLong(&msg); pl->color = (uint32_t)MSG_ReadLong(&msg);
        pl->map_player = (uint32_t)MSG_ReadLong(&msg);
        Replay_ReadName(&msg, pl->name, sizeof(pl->name));
    }
    count = (uint32_t)MSG_ReadLong(&msg);
    hdr->num_perspectives = MIN(count, BZ_REPLAY_MAX_PERSPECTIVES);
    FOR_LOOP(i, hdr->num_perspectives) {
        replayPerspective_t *pp = &hdr->perspectives[i];
        pp->player = (uint32_t)MSG_ReadLong(&msg), pp->flags = (uint32_t)MSG_ReadLong(&msg);
        Replay_ReadName(&msg, pp->name, sizeof(pp->name));
    }
    return true;
}

/* Feed bytes to the deflate stream and write what it produces; flush is a zlib flush mode. */
static void Replay_Deflate(replayWriter_t *w, void const *data, uint32_t size, int flush) {
    z_stream *zs = w->zs;
    if (!w->file || w->failed) return;
    zs->next_in = (Bytef *)data, zs->avail_in = size;
    do {
        zs->next_out = w->out, zs->avail_out = BZ_REPLAY_OUTPUT_SIZE;
        if (deflate(zs, flush) == Z_STREAM_ERROR) {
            fprintf(stderr, "Replay: deflate failed\n");
            w->failed = true;
            return;
        }
        uint32_t const have = BZ_REPLAY_OUTPUT_SIZE - zs->avail_out;
        if (have) Replay_Output(w, have);
    } while (!w->failed && zs->avail_out == 0);
}

static void Replay_FreeWriter(replayWriter_t *w) {
    if (w->zs) deflateEnd(w->zs);
    free(w->zs), free(w->out);
    if (w->file) fclose(w->file);
    memset(w, 0, sizeof(*w));
}

/* Open path for writing and put the header in front of the record stream. */
bool Replay_Create(replayWriter_t *w, cstring_t path, replayHeader_t const *hdr) {
    uint8_t head[BZ_REPLAY_HEADER_SIZE];
    *w = (replayWriter_t){ .file = fopen(path, "wb"), .zs = calloc(1, sizeof(z_stream)),
                           .out = malloc(BZ_REPLAY_OUTPUT_SIZE) };
    if (!w->file || !w->zs || !w->out ||
        deflateInit2(w->zs, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY) != Z_OK) {
        fprintf(stderr, "Replay: cannot write %s\n", path);
        Replay_FreeWriter(w); /* deflateEnd refuses a stream deflateInit2 never set up, so this frees it safely */
        return false;
    }
    Replay_EncodeHeader(head, hdr);
    if (fwrite(head, 1, sizeof(head), w->file) != sizeof(head)) {
        fprintf(stderr, "Replay: cannot write %s\n", path);
        Replay_FreeWriter(w);
        return false;
    }
    return true;
}

void Replay_Write(replayWriter_t *w, replayRecord_t type, uint32_t perspective, uint32_t view, void const *data,
                  uint32_t size) {
    uint8_t head[BZ_REPLAY_RECORD_HEAD] = { (uint8_t)type, (uint8_t)perspective, (uint8_t)view, 0 };
    memcpy(head + 4, &size, sizeof(size));
    Replay_Deflate(w, head, sizeof(head), Z_NO_FLUSH);
    Replay_Deflate(w, data, size, Z_NO_FLUSH);
    w->written += sizeof(head) + size;
}

/* The flush follows the last compressed byte of the keyframe, even when the file is still catching up. */
void Replay_Flush(replayWriter_t *w) {
    Replay_Deflate(w, NULL, 0, Z_SYNC_FLUSH);
    if (w->file && !w->failed) Replay_Output(w, 0);
}

/* End the stream and rewrite the header with what is known only now; false when the file is not usable. */
bool Replay_Close(replayWriter_t *w, replayHeader_t const *hdr) {
    uint8_t head[BZ_REPLAY_HEADER_SIZE];
    bool ok;
    if (!w->file) return false;
    Replay_Deflate(w, NULL, 0, Z_FINISH);
    Replay_DrainOutput(w);
    Replay_EncodeHeader(head, hdr);
    ok = !w->failed && !fseek(w->file, 0, SEEK_SET) && fwrite(head, 1, sizeof(head), w->file) == sizeof(head);
    ok = !fclose(w->file) && ok;
    w->file = NULL;
    Replay_FreeWriter(w);
    return ok;
}

/* A copy of a finished replay: Automatically Save Replays' (server/sv_replay.c) and Save Replay's (issue #843). A name
 * that differs only in case is the same file on Windows and macOS, and a copy onto itself would empty it, so that is
 * nothing to do. A copy cut short is removed. */
bool Replay_Copy(cstring_t from, cstring_t to) {
    char buf[16384];
    FILE *in, *out;
    size_t n;
    bool ok;
    if (!strcasecmp(from, to)) return true;
    if (!(in = fopen(from, "rb"))) return fprintf(stderr, "Replay_Copy: cannot read %s\n", from), false;
    if (!(out = fopen(to, "wb"))) return fclose(in), fprintf(stderr, "Replay_Copy: cannot write %s\n", to), false;
    while ((n = fread(buf, 1, sizeof(buf), in)) && fwrite(buf, 1, n, out) == n) {}
    ok = !ferror(in) && feof(in); /* a short write stops the loop before the end */
    fclose(in);
    ok = !fclose(out) && ok;
    if (!ok) remove(to), fprintf(stderr, "Replay_Copy: cannot write %s\n", to);
    return ok;
}

bool Replay_ReadHeader(cstring_t path, replayHeader_t *hdr) {
    uint8_t head[BZ_REPLAY_HEADER_SIZE];
    FILE *file = fopen(path, "rb");
    if (!file) return false;
    size_t const got = fread(head, 1, sizeof(head), file);
    fclose(file);
    return Replay_DecodeHeader(head, (uint32_t)got, hdr, path);
}

/* Inflate the record stream; a stream cut short by a crash keeps what inflated. */
static bool Replay_Inflate(replay_t *rp, uint8_t const *in, uint32_t size) {
    z_stream zs = { .next_in = (Bytef *)in, .avail_in = size };
    uint32_t cap = 0;
    int ret = Z_OK;
    if (inflateInit2(&zs, -MAX_WBITS) != Z_OK) return false;
    while (ret == Z_OK) {
        if (rp->size == cap) {
            /* The last step before 4 GiB made the 32-bit size 0. realloc() to 0 frees the records, which were read all
             * the same: a broken or made-up file of a few MB crashed the game. */
            if (cap > UINT32_MAX - REPLAY_INFLATE_STEP) break;
            uint8_t *grown = realloc(rp->data, cap + REPLAY_INFLATE_STEP);
            if (!grown) break;
            rp->data = grown, cap += REPLAY_INFLATE_STEP;
        }
        zs.next_out = rp->data + rp->size, zs.avail_out = cap - rp->size;
        ret = inflate(&zs, Z_NO_FLUSH);
        rp->size = cap - zs.avail_out;
        if (ret == Z_BUF_ERROR && zs.avail_out) break; /* input ended without Z_STREAM_END: a crashed recording */
        if (ret == Z_BUF_ERROR) ret = Z_OK;
    }
    inflateEnd(&zs);
    if (ret != Z_STREAM_END && ret != Z_BUF_ERROR) {
        fprintf(stderr, "Replay: the record stream is damaged after %u bytes\n", rp->size);
        return rp->size > 0;
    }
    return true;
}

/* Index every whole record and take the time of each from the TICK before it. */
static void Replay_Index(replay_t *rp) {
    uint32_t time = 0, count = 0, cap = 0, ticks = 0, first = 0;
    for (uint32_t pos = 0; pos + BZ_REPLAY_RECORD_HEAD <= rp->size;) {
        uint8_t const *head = rp->data + pos;
        uint32_t size;
        memcpy(&size, head + 4, sizeof(size));
        if (size > rp->size - pos - BZ_REPLAY_RECORD_HEAD || !head[0] || head[0] >= REPLAY_NUM_RECORDS) break;
        if (head[0] == REPLAY_REC_TICK && size >= REPLAY_TICK_SIZE) {
            memcpy(&time, head + BZ_REPLAY_RECORD_HEAD, sizeof(time));
            if (!ticks++) first = time;
        }
        if (count == cap) {
            replayEntry_t *grown = realloc(rp->entries, sizeof(*grown) * (cap = cap ? cap * 2 : 1024));
            if (!grown) break;
            rp->entries = grown;
        }
        rp->entries[count++] = (replayEntry_t){ .offset = pos + BZ_REPLAY_RECORD_HEAD, .size = size, .time = time,
                                                .type = head[0], .perspective = head[1], .view = head[2] };
        pos += BZ_REPLAY_RECORD_HEAD + size;
    }
    ARRAY_COUNT(rp->entries) = count;
    /* A recording that never closed has the header written at its start: take its length from the records. */
    if (!(rp->header.flags & REPLAY_FLAG_COMPLETE))
        rp->header.start = first, rp->header.duration = time - first, rp->header.ticks = ticks;
}

/* Load a whole replay for playback; false (with the reason on stderr) when it cannot be played by this build. */
bool Replay_Load(replay_t *rp, cstring_t path) {
    FILE *file = fopen(path, "rb");
    uint8_t *raw = NULL;
    long length = 0;
    bool ok = false;
    memset(rp, 0, sizeof(*rp));
    if (!file) {
        fprintf(stderr, "Replay: cannot open %s\n", path);
        return false;
    }
    if (!fseek(file, 0, SEEK_END) && (length = ftell(file)) >= BZ_REPLAY_HEADER_SIZE && !fseek(file, 0, SEEK_SET) &&
        (raw = malloc((size_t)length)) && fread(raw, 1, (size_t)length, file) == (size_t)length &&
        Replay_DecodeHeader(raw, (uint32_t)length, &rp->header, path)) {
        if (rp->header.protocol != BZ_PROTOCOL_VERSION)
            fprintf(stderr, "Replay: %s was recorded with protocol %u, this build speaks %u\n", path,
                    rp->header.protocol, BZ_PROTOCOL_VERSION);
        else if (Replay_Inflate(rp, raw + BZ_REPLAY_HEADER_SIZE, (uint32_t)length - BZ_REPLAY_HEADER_SIZE))
            Replay_Index(rp), ok = true;
    }
    fclose(file);
    free(raw);
    if (!ok) Replay_Free(rp);
    return ok;
}

void Replay_Free(replay_t *rp) {
    free(rp->data);
    free(rp->entries);
    memset(rp, 0, sizeof(*rp));
}

/* Game time a perspective first begins at (its player joined late, or rejoined), UINT32_MAX if it never does. */
uint32_t Replay_BeginTime(replay_t const *rp, uint32_t perspective) {
    FOR_EACH_ARRAY(replayEntry_t, e, rp->entries)
        if (e->type == REPLAY_REC_BEGIN && e->perspective == perspective) return e->time;
    return UINT32_MAX;
}

/* What a perspective's player owned at `cursor` (Replay_Advance); false when the file does not say, as a guest's. */
bool Replay_Resources(replay_t const *rp, uint32_t cursor, uint32_t perspective, replayResources_t *out) {
    uint32_t const now = cursor && cursor <= ARRAY_COUNT(rp->entries) ? rp->entries[cursor - 1].time : 0;
    while (cursor && cursor <= ARRAY_COUNT(rp->entries)) {
        replayEntry_t const *e = &rp->entries[--cursor];
        if (now - e->time > 2 * BZ_REPLAY_KEYFRAME_MSEC) break; /* every keyframe has one: the player has left */
        if (e->type != REPLAY_REC_RESOURCES || e->perspective != perspective || e->size != sizeof(*out)) continue;
        memcpy(out, rp->data + e->offset, sizeof(*out));
        return true;
    }
    return false;
}

static bool Replay_Shows(replayEntry_t const *e, uint32_t perspective, uint32_t view) {
    if (e->perspective != perspective) return false;
    if (e->type == REPLAY_REC_BEGIN || e->type == REPLAY_REC_EVENTS) return true;
    return (e->type == REPLAY_REC_FRAME || e->type == REPLAY_REC_KEYFRAME) && e->view == view;
}

/* A record a perspective's STATE run goes on past: one of its STATE records or another perspective's record. */
static bool Replay_InStateRun(replayEntry_t const *e, uint32_t perspective) {
    return e->perspective != perspective || e->type == REPLAY_REC_STATE;
}

/* Visit what a cleared client applies to show a perspective's view at game time `time`: the signon, the latest STATE
 * before the view's latest keyframe (or, in a file without one, the perspective's latest begin), every event of it
 * after that up to the keyframe (snapshots skipped: the keyframe replaces them), the keyframe, then events and
 * snapshots up to `time`. So a seek applies at most one keyframe interval of events, however late (#639). A STATE is a
 * run of records other perspectives' records may interleave. Returns the cursor for Replay_Advance, or 0 when the
 * perspective had not begun by then. */
uint32_t Replay_Seek(replay_t const *rp, uint32_t perspective, uint32_t view, uint32_t time, replayVisit_t visit,
                     void *ctx) {
    uint32_t begin = UINT32_MAX, key = UINT32_MAX, state = UINT32_MAX, last = REPLAY_REC_NONE, end = 0, at;
    for (; end < ARRAY_COUNT(rp->entries) && rp->entries[end].time <= time; end++) {
        replayEntry_t const *e = &rp->entries[end];
        if (e->perspective != perspective || e->type == REPLAY_REC_SIGNON || e->type == REPLAY_REC_TICK) continue;
        if (e->type == REPLAY_REC_BEGIN) begin = end, key = state = UINT32_MAX;
        else if (e->type == REPLAY_REC_KEYFRAME && e->view == view && begin != UINT32_MAX) key = end;
        else if (e->type == REPLAY_REC_STATE && last != REPLAY_REC_STATE && begin != UINT32_MAX) state = end;
        last = e->type;
    }
    if (begin == UINT32_MAX) return 0;
    FOR_LOOP(i, begin) if (rp->entries[i].type == REPLAY_REC_SIGNON) visit(&rp->entries[i], rp->data + rp->entries[i].offset, ctx);
    at = begin;
    if (key != UINT32_MAX && state < key) /* the STATE run replaces the begin and every event before it */
        for (at = state; at < end && Replay_InStateRun(&rp->entries[at], perspective); at++) {
            replayEntry_t const *e = &rp->entries[at];
            if (e->perspective == perspective) visit(e, rp->data + e->offset, ctx);
        }
    for (; at < end; at++) {
        replayEntry_t const *e = &rp->entries[at];
        bool const skipped = key != UINT32_MAX && at < key && e->type != REPLAY_REC_BEGIN &&
                             e->type != REPLAY_REC_EVENTS;
        if (Replay_Shows(e, perspective, view) && !skipped) visit(e, rp->data + e->offset, ctx);
    }
    return end;
}

/* Visit, from cursor on, what the perspective's view shows up to game time `until`; returns the new cursor. */
uint32_t Replay_Advance(replay_t const *rp, uint32_t cursor, uint32_t perspective, uint32_t view, uint32_t until,
                        replayVisit_t visit, void *ctx) {
    for (; cursor < ARRAY_COUNT(rp->entries) && rp->entries[cursor].time <= until; cursor++) {
        replayEntry_t const *e = &rp->entries[cursor];
        if (Replay_Shows(e, perspective, view)) visit(e, rp->data + e->offset, ctx);
    }
    return cursor;
}
