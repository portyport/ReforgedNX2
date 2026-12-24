/*
 * cl_mapxfer.c - files from the host, joiner side: the lobby map (docs/architecture/network.md, "LAN map transfer";
 * over EOS P2P docs/architecture/epic-online-services.md, "Maps") and a multiplayer save or the game's replay the host
 * offers (svc_save_offer, "Save transfer"). Pacing follows the host's address type.
 *
 * When the lobby names a map this client does not have, it asks the host for it with connectionless
 * "getmap" requests, collects the bursts in order and writes each piece as it arrives to the map's .part file
 * under the user's Maps folder (the host's relative path), keeping a running CRC-32. With every byte in and the
 * CRC equal to the host's, the file is renamed into place, where the filesystem finds it. Then, or right away
 * when the map was already here, it confirms with the reliable "mapready <crc> <path>" the host waits for.
 *
 * An offered save comes the same way, asked with "getsave", into its .part file in the multiplayer saves' folder (a
 * replay in the replays folder); once whole and matching it is renamed into place, and the reliable
 * "saveready <crc>" lets the host forget it.
 */

#include "client.h"
#include "../common/game_storage.h"

#include <SDL2/SDL_timer.h>
#include <zlib.h>

/* One file coming from the host in pieces. */
typedef struct {
    bool active;
    bool replay; /* only the fixed LastReplay destination can enable a local replay chooser */
    PATHSTR path;          /* the lobby map's relative path, or the save's disk path */
    FILE *part;            /* its .part file once the first piece came */
    uint32_t size, crc;    /* as the host states them */
    uint32_t sum;          /* CRC-32 of the bytes written so far */
    uint32_t received, requested_end, last_percent;
    uint32_t heard;        /* SDL ticks of the last request or new piece; a re-ask waits for silence since then */
} clXfer_t;

/* How one kind of file is asked for and stored. */
typedef struct {
    cstring_t verb;                                   /* the request: "getmap" or "getsave" */
    FILE *(*create)(cstring_t path);                  /* opens the .part file for path */
    bool (*close)(cstring_t path, FILE *part, bool keep);
} clXferKind_t;

/* What one piece did to a transfer. */
typedef enum {
    XFER_PIECE_SKIPPED,    /* malformed, of an older transfer or out of order: nothing changed */
    XFER_PIECE_TAKEN,      /* written; more to come */
    XFER_PIECE_REFUSED,    /* the host stated no size (it cannot send the file) or one no file has */
    XFER_PIECE_UNWRITABLE, /* the .part file could not be made or written */
    XFER_PIECE_DAMAGED,    /* the last piece came and the CRC differs: asked again from the start */
    XFER_PIECE_UNSTORED,   /* the last piece came and the file could not be put in place */
    XFER_PIECE_DONE,       /* the file is in place */
} xferPiece_t;

static clXferKind_t const cl_map_kind = { "getmap", FS_CreateUserMap, FS_CloseUserMap };
static clXferKind_t const cl_save_kind = { "getsave", FS_CreatePartFile, FS_ClosePartFile };
static clXfer_t cl_mapxfer, cl_savexfer;
static bool cl_received_replay;
static PATHSTR cl_mapxfer_confirmed; /* lobby map already confirmed in this netchan session (CL_MapTransferSession) */

static uint32_t CL_MapXferLong(uint8_t const *in) {
    return (uint32_t)in[0] | ((uint32_t)in[1] << 8) | ((uint32_t)in[2] << 16) | ((uint32_t)in[3] << 24);
}

static void CL_MapXferCommand(cstring_t format, ...) {
    char text[MAX_PATHLEN + 64];
    va_list args;
    va_start(args, format);
    vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    MSG_WriteByte(&cls.netchan.message, clc_stringcmd);
    MSG_WriteString(&cls.netchan.message, text);
    Netchan_MessageToReliable(&cls.netchan); /* a lost "mapready" kept the host from starting the game (#2997) */
}

static void CL_XferRequest(clXfer_t *x, clXferKind_t const *kind) {
    Netchan_OutOfBandPrint(NS_CLIENT, cls.netchan.remote_address, "%s %d %u", kind->verb, BZ_PROTOCOL_VERSION,
                           (unsigned)x->received);
    x->requested_end = x->received + NET_MapXferPace(cls.netchan.remote_address.type).window;
    x->heard = SDL_GetTicks();
}

/* Drop a transfer and the .part file it wrote. */
static void CL_XferStop(clXfer_t *x, clXferKind_t const *kind) {
    if (x->part) kind->close(x->path, x->part, false);
    memset(x, 0, sizeof(*x));
}

/* Re-ask after a lost piece or a quiet host: once no new piece came for the transport's retry time. It counted from
 * the request alone, which over a slow EOS relay would ask for a window again while the last one was still coming. */
static void CL_XferFrame(clXfer_t *x, clXferKind_t const *kind) {
    if (x->active && SDL_GetTicks() - x->heard >= NET_MapXferPace(cls.netchan.remote_address.type).retry)
        CL_XferRequest(x, kind);
}

/* Takes one piece of the tagged packet msg for transfer x: only the next piece in order is written, and after the
 * last the file is checked against the host's CRC and put in place. */
static xferPiece_t CL_XferPiece(clXfer_t *x, clXferKind_t const *kind, sizeBuf_t const *msg) {
    uint8_t const *in = msg->data + 4 + BZ_MAPXFER_TAG_SIZE;
    uint32_t const size = CL_MapXferLong(in), crc = CL_MapXferLong(in + 4), offset = CL_MapXferLong(in + 8);
    uint32_t const length = (uint32_t)in[12] | ((uint32_t)in[13] << 8);
    FILE *part;

    if (!size || size > BZ_MAPXFER_MAX_SIZE) return x->size = size, XFER_PIECE_REFUSED;
    if (length > BZ_MAPXFER_CHUNK || msg->cursize < 4 + BZ_MAPXFER_HEADER + length) return XFER_PIECE_SKIPPED;
    if (!x->part) {
        if (!(x->part = kind->create(x->path))) return XFER_PIECE_UNWRITABLE;
        x->size = size, x->crc = crc, x->sum = (uint32_t)crc32(0, NULL, 0);
    }
    /* a piece of another size belongs to an older transfer; only the next piece in order is taken */
    if (size != x->size || offset != x->received || offset + length > size) return XFER_PIECE_SKIPPED;
    if (fwrite(in + 14, 1, length, x->part) != length) return XFER_PIECE_UNWRITABLE;
    x->sum = (uint32_t)crc32(x->sum, in + 14, length);
    x->received += length;
    x->heard = SDL_GetTicks();
    if (x->received < size) {
        if (x->received >= x->requested_end) CL_XferRequest(x, kind);
        return XFER_PIECE_TAKEN;
    }
    part = x->part, x->part = NULL;
    if (x->sum != x->crc) {
        kind->close(x->path, part, false);
        x->received = 0;
        CL_XferRequest(x, kind);
        return XFER_PIECE_DAMAGED;
    }
    return kind->close(x->path, part, true) ? XFER_PIECE_DONE : XFER_PIECE_UNSTORED;
}

/* The map's transfer */

static void CL_MapXferRequest(void) { CL_XferRequest(&cl_mapxfer, &cl_map_kind); }

/* Drop the map's transfer and forget the confirmed map; a save coming in goes on. */
static void CL_MapXferReset(void) {
    CL_XferStop(&cl_mapxfer, &cl_map_kind);
    cl_mapxfer_confirmed[0] = '\0';
}

bool CL_ReceivedReplay(void) { return cl_received_replay; }

/* A new connection or none: neither file is coming any more. */
void CL_MapTransferReset(void) {
    cl_received_replay = false;
    CL_MapXferReset();
    CL_XferStop(&cl_savexfer, &cl_save_kind);
}

/* A new netchan session (CL_ClearState) dropped what the old one still had to send, a "mapready" included, so the next
 * lobby setup confirms the map again. The confirmation used to count for the whole connection: an Internet guest whose
 * slow relay made it repeat its connect got a second client_connect after the lobby setup, lost its "mapready", and
 * the host waited for its map for good. A file coming in goes on: its requests are out of band. */
void CL_MapTransferSession(void) { cl_mapxfer_confirmed[0] = '\0'; }

static void CL_MapXferConfirm(cstring_t path, uint32_t crc) {
    /* a path is a PATHSTR; GCC sizes the receiver's (a struct member) by the struct and warned of truncation */
    if (snprintf(cl_mapxfer_confirmed, sizeof(cl_mapxfer_confirmed), "%s", path) >= (int)sizeof(cl_mapxfer_confirmed))
        fprintf(stderr, "CL_MapTransfer: the map path %s is too long to remember\n", path);
    CL_MapXferCommand("mapready %08x \"%s\"", (unsigned)crc, path);
}

/* Called for every lobby setup: confirm the lobby map, or start fetching it from the host. */
void CL_MapTransferLobby(cstring_t map_path) {
    fsStream_t local;
    uint32_t crc;

    if (!map_path || !*map_path || cls.netchan.remote_address.type == NA_LOOPBACK) return;
    if (!strcasecmp(cl_mapxfer_confirmed, map_path)) return;
    if (cl_mapxfer.active && !strcasecmp(cl_mapxfer.path, map_path)) return;
    CL_XferStop(&cl_mapxfer, &cl_map_kind);
    if (FS_OpenStream(map_path, &local)) {
        bool const read = FS_CrcStream(&local, &crc);
        FS_CloseStream(&local);
        if (read) {
            CL_MapXferConfirm(map_path, crc);
            return;
        }
        fprintf(stderr, "CL_MapTransfer: cannot read %s; downloading it from the host\n", map_path);
    }
    if (!FS_UserMapPathValid(map_path)) {
        fprintf(stderr, "CL_MapTransfer: refusing to download a map with an unsafe path: %s\n", map_path);
        return;
    }
    fprintf(stderr, "CL_MapTransfer: downloading %s from the host\n", map_path);
    CON_printf("Downloading the map from the host...");
    cl_mapxfer.active = true;
    snprintf(cl_mapxfer.path, sizeof(cl_mapxfer.path), "%s", map_path);
    CL_MapXferRequest();
}

void CL_MapTransferFrame(void) {
    if (cls.state < ca_connected) return;
    CL_XferFrame(&cl_mapxfer, &cl_map_kind);
    CL_XferFrame(&cl_savexfer, &cl_save_kind);
}

/* A save piece ("savedata"): the offered save comes in; nothing shows, as 1.29.2's guest showed nothing. */
static void CL_SaveTransferPiece(sizeBuf_t const *msg) {
    clXfer_t *x = &cl_savexfer;
    switch (CL_XferPiece(x, &cl_save_kind, msg)) {
    case XFER_PIECE_REFUSED:
        fprintf(stderr, "CL_SaveTransfer: the host cannot send %s (%u bytes)\n", x->path, (unsigned)x->size);
        CL_XferStop(x, &cl_save_kind);
        break;
    case XFER_PIECE_UNWRITABLE:
    case XFER_PIECE_UNSTORED:
        fprintf(stderr, "CL_SaveTransfer: cannot write %s\n", x->path);
        CL_XferStop(x, &cl_save_kind);
        break;
    case XFER_PIECE_DAMAGED:
        fprintf(stderr, "CL_SaveTransfer: %s arrived damaged (crc %08x, host %08x); asking again\n", x->path,
                (unsigned)x->sum, (unsigned)x->crc);
        break;
    case XFER_PIECE_DONE:
        fprintf(stderr, "CL_SaveTransfer: received %s (%u bytes, crc %08x)\n", x->path, (unsigned)x->size,
                (unsigned)x->sum);
        CL_MapXferCommand("saveready %08x", (unsigned)x->sum);
        if (x->replay) cl_received_replay = true;
        memset(x, 0, sizeof(*x));
        break;
    default:
        break;
    }
}

/* svc_save_offer [byte gameStorageKind_t] [string name]: the host offers this machine a multiplayer save (the
 * host's, or this player's own) or the replay it recorded; fetch is false where the message is only read (a replay
 * being watched). */
void CL_ParseSaveOffer(sizeBuf_t *msg, bool fetch) {
    uint32_t const kind = (uint32_t)MSG_ReadByte(msg);
    PATHSTR name;

    MSG_ReadStringN(msg, name, sizeof(name));
    if (!fetch || cls.netchan.remote_address.type == NA_LOOPBACK) return;
    /* A host can supply this recording, never the name of a guest's personal replay to replace. */
    if ((kind != GAME_STORAGE_MULTIPLAYER_SAVE && kind != GAME_STORAGE_REPLAY) ||
        (kind == GAME_STORAGE_REPLAY && strcmp(name, "LastReplay")) || !name[0] || !strcmp(name, ".") || !strcmp(name, "..") ||
        strpbrk(name, "/\\:")) {
        fprintf(stderr, "CL_SaveTransfer: refusing the offered file %s (kind %u)\n", name, (unsigned)kind);
        return;
    }
    if (cl_savexfer.active) fprintf(stderr, "CL_SaveTransfer: %s replaces %s before it arrived\n", name, cl_savexfer.path);
    CL_XferStop(&cl_savexfer, &cl_save_kind);
    /* the host's replay replaces this machine's LastReplay, as 1.29.2's guest wrote its own (#948) */
    if (kind == GAME_STORAGE_REPLAY) {
        cl_received_replay = false;
        cl_savexfer.replay = true;
        FS_ReplayPath(name, true, cl_savexfer.path, sizeof(cl_savexfer.path));
    }
    else FS_MultiplayerSavePath(name, cl_savexfer.path, sizeof(cl_savexfer.path));
    if (!cl_savexfer.path[0]) {
        fprintf(stderr, "CL_SaveTransfer: no folder to keep %s in\n", name);
        return;
    }
    fprintf(stderr, "CL_SaveTransfer: receiving %s from the host\n", cl_savexfer.path);
    cl_savexfer.active = true;
    CL_XferRequest(&cl_savexfer, &cl_save_kind);
}

/* Handles a "mapdata" or "savedata" packet; returns false for every other connectionless packet. */
bool CL_MapTransferPacket(netadr_t const *from, sizeBuf_t *msg) {
    clXfer_t *x = &cl_mapxfer;
    xferPiece_t got;
    uint32_t percent;

    if (msg->cursize < 4 + BZ_MAPXFER_HEADER) return false;
    if (!memcmp(msg->data + 4, BZ_SAVEXFER_TAG, BZ_MAPXFER_TAG_SIZE)) {
        if (cl_savexfer.active && NET_CompareAdr(from, &cls.netchan.remote_address)) CL_SaveTransferPiece(msg);
        return true;
    }
    if (memcmp(msg->data + 4, BZ_MAPXFER_TAG, BZ_MAPXFER_TAG_SIZE)) return false;
    if (!x->active || !NET_CompareAdr(from, &cls.netchan.remote_address)) return true;
    got = CL_XferPiece(x, &cl_map_kind, msg);
    /* the lobby hears the progress in steps, the last one before "mapready" */
    percent = (uint32_t)((uint64_t)x->received * 100 / MAX(x->size, 1u));
    if ((got == XFER_PIECE_TAKEN || got == XFER_PIECE_DONE) && percent / 10 != x->last_percent / 10) {
        x->last_percent = percent;
        fprintf(stderr, "CL_MapTransfer: %u%%\n", (unsigned)percent);
        CL_MapXferCommand("mapprogress %u", (unsigned)percent);
    }
    switch (got) {
    case XFER_PIECE_REFUSED:
        if (x->size) fprintf(stderr, "CL_MapTransfer: the host states %u bytes for %s, more than any map (%u); refused\n",
                             (unsigned)x->size, x->path, (unsigned)BZ_MAPXFER_MAX_SIZE);
        else fprintf(stderr, "CL_MapTransfer: the host cannot send %s\n", x->path);
        CON_printf("The host cannot send this map.");
        CL_MapXferReset();
        return true;
    case XFER_PIECE_UNWRITABLE:
        fprintf(stderr, "CL_MapTransfer: cannot write %s at %u\n", x->path, (unsigned)x->received);
        CON_printf("The downloaded map could not be saved.");
        CL_MapXferReset();
        return true;
    case XFER_PIECE_DAMAGED:
        fprintf(stderr, "CL_MapTransfer: %s arrived damaged (crc %08x, host %08x); asking again\n", x->path,
                (unsigned)x->sum, (unsigned)x->crc);
        return true;
    case XFER_PIECE_UNSTORED:
        fprintf(stderr, "CL_MapTransfer: cannot store %s\n", x->path);
        CON_printf("The downloaded map could not be saved.");
        CL_MapXferReset();
        return true;
    case XFER_PIECE_DONE:
        fprintf(stderr, "CL_MapTransfer: received %s (%u bytes, crc %08x)\n", x->path, (unsigned)x->size,
                (unsigned)x->sum);
        CON_printf("Map download complete.");
        CL_MapXferConfirm(x->path, x->sum);
        x->active = false;
        CL_RejoinMapReady(); /* a rejoin waits for the map before it asks for the game */
        return true;
    default:
        return true;
    }
}
