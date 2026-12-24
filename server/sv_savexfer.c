/*
 * sv_savexfer.c - a stored file sent to the machines of some clients (docs/architecture/network.md, "Save
 * transfer"): a multiplayer save the game copies to its players' machines with SendStorage, as 1.29.2 wrote the
 * host's save on every machine and a guest's on that guest's alone, and the game's replay, which 1.29.2's guests
 * recorded for themselves. The file is read once, when offered, and its
 * bytes are shared by every offer of it, so the game may delete the host's copy at once. Each client fetches its
 * offer with connectionless "getsave" requests, answered as "getmap" is (sv_lan.c), and says "saveready <crc>" once
 * it holds the file, which lets the host forget it.
 */

#include "server.h"

#include <zlib.h>

#define REPLAY_EXIT_WAIT_MS 2000 // ms an exit waits for guests still fetching the replay, every screen black; about 4 MB
                                 // on a good LAN, and a guest that gets no further keeps the recording it made itself

/* One file's bytes and the number of offers that still hold them. */
typedef struct {
    uint32_t refs, size, crc;
    gameStorageKind_t kind;
    PATHSTR name;
    uint8_t bytes[];
} svStoredFile_t;

/* The file each client is offered, by client index, with the address it was offered to: a getsave is connectionless,
 * and a client index taken by someone else since must not get it. */
static struct {
    netadr_t to;
    svStoredFile_t *file;
} sv_offers[MAX_CLIENTS];

static void SV_ClearOffer(uint32_t i) {
    svStoredFile_t *file = sv_offers[i].file;
    if (file && !--file->refs) MemFree(file);
    memset(&sv_offers[i], 0, sizeof(sv_offers[i]));
}

void SV_StorageTransferReset(void) { FOR_LOOP(i, MAX_CLIENTS) SV_ClearOffer(i); }

/* Whether an exit asked for at `since` (svs.realtime) still waits for a guest's replay. The first Continue used to tear
 * down the server mid-transfer, then it waited for as long as pieces kept coming: the replay of a long game over a slow
 * link held the host and every guest on a black screen for minutes (#3240). Now it answers getsave a moment longer. */
bool SV_ReplayTransferPending(uint32_t since) {
    FOR_LOOP(i, MAX_CLIENTS) {
        if (!sv_offers[i].file || sv_offers[i].file->kind != GAME_STORAGE_REPLAY) continue;
        if (svs.realtime - since < REPLAY_EXIT_WAIT_MS) return true;
        fprintf(stderr, "SV_StorageTransfer: the game ends before %s has the replay\n", svs.clients[i].name);
        SV_ClearOffer(i);
    }
    return false;
}

void SV_StorageTransferDrop(client_t const *client) {
    if (client >= svs.clients && client < svs.clients + MAX_CLIENTS) SV_ClearOffer((uint32_t)(client - svs.clients));
}

/* The multiplayer save or replay named, whole; NULL (logged) when it cannot be read or no transfer could carry it. */
static svStoredFile_t *SV_ReadStoredFile(gameStorageKind_t kind, cstring_t name) {
    PATHSTR path;
    svStoredFile_t *file = NULL;
    long size = 0;
    FILE *disk;

    if (kind == GAME_STORAGE_REPLAY) FS_ReplayPath(name, false, path, sizeof(path));
    else FS_MultiplayerSavePath(name, path, sizeof(path));
    if (!path[0] || !(disk = fopen(path, "rb"))) {
        fprintf(stderr, "SV_SendStorage: cannot open %s\n", path[0] ? path : name);
        return NULL;
    }
    if (!fseek(disk, 0, SEEK_END) && (size = ftell(disk)) > 0 && (unsigned long)size <= BZ_MAPXFER_MAX_SIZE &&
        !fseek(disk, 0, SEEK_SET) && (file = MemAlloc((long)sizeof(*file) + size)) &&
        fread(file->bytes, 1, (size_t)size, disk) == (size_t)size) {
        file->refs = 0, file->size = (uint32_t)size, file->kind = kind;
        file->crc = (uint32_t)crc32(crc32(0, NULL, 0), file->bytes, (uInt)size);
        snprintf(file->name, sizeof(file->name), "%s", name);
    } else {
        fprintf(stderr, "SV_SendStorage: cannot read %s (%ld bytes)\n", path, size);
        if (file) MemFree(file);
        file = NULL;
    }
    fclose(disk);
    return file;
}

/* The game's SendStorage: offer the multiplayer save or the replay to each client of the mask that plays on another
 * machine. A new offer replaces one the client has not fetched yet. */
uint32_t SV_SendStorage(gameStorageKind_t kind, cstring_t name, uint32_t clients) {
    svStoredFile_t *file = NULL;
    uint32_t sent = 0;

    if ((kind != GAME_STORAGE_MULTIPLAYER_SAVE && kind != GAME_STORAGE_REPLAY) || !name || !*name || !strcmp(name, ".") || !strcmp(name, "..") ||
        strpbrk(name, "/\\")) {
        fprintf(stderr, "SV_SendStorage: refused to send %s\n", name ? name : "(null)");
        return 0;
    }
    FOR_LOOP(i, MIN(svs.num_clients, (uint32_t)MAX_CLIENTS)) {
        client_t *client = &svs.clients[i];
        if (!(clients & (1u << i)) || client->state < cs_connected ||
            client->netchan.remote_address.type == NA_LOOPBACK) continue;
        /* Fix (#2210): a multiplayer save is the world as it is now, and a delayed observer got it at once. A replay
         * comes at the game's end, when the delay hides nothing more. */
        if (kind == GAME_STORAGE_MULTIPLAYER_SAVE && SV_Delayed(client)) {
            fprintf(stderr, "SV_SendStorage: %s watches with a delay and is not offered %s\n", client->name, name);
            continue;
        }
        if (!file && !(file = SV_ReadStoredFile(kind, name))) return 0;
        /* TODO: one offer per client; a second save before the first arrived was not seen (each player saves once). */
        if (sv_offers[i].file)
            fprintf(stderr, "SV_SendStorage: %s replaces %s for %s before it arrived\n", name, sv_offers[i].file->name,
                    client->name);
        SV_ClearOffer(i);
        sv_offers[i].to = client->netchan.remote_address, sv_offers[i].file = file, file->refs++;
        /* Fix (#2997): it went out once, and a guest that lost it never asked for its save. */
        sizeBuf_t *msg = Netchan_Reliable(&client->netchan);
        MSG_WriteByte(msg, svc_save_offer);
        MSG_WriteByte(msg, kind);
        MSG_WriteString(msg, name);
        fprintf(stderr, "SV_SendStorage: offering %s (%u bytes) to %s\n", name, (unsigned)file->size, client->name);
        sent++;
    }
    return sent;
}

/* Answers one "getsave" with a window of the file offered to that address; an empty piece when none is. */
void SV_StorageTransferRequest(netadr_t const *from, uint32_t offset) {
    if (!from || !SV_ClientForAddress(from)) return;
    FOR_LOOP(i, MAX_CLIENTS) {
        svStoredFile_t const *file = sv_offers[i].file;
        if (!file || !NET_CompareAdr(from, &sv_offers[i].to)) continue;
        uint32_t const want = offset < file->size ? MIN(NET_MapXferPace(from->type).window, file->size - offset) : 0;
        SV_XferSend(from, &(xferWindow_t){ BZ_SAVEXFER_TAG, file->size, file->crc, offset, want, file->bytes + MIN(offset, file->size) });
        return;
    }
    fprintf(stderr, "SV_StorageTransfer: %s asks for a save it is not offered\n", NET_AdrToString(from));
    SV_XferSend(from, &(xferWindow_t){ .tag = BZ_SAVEXFER_TAG });
}

/* "saveready <crc>": the client holds the file it was offered, its CRC-32 as it stored it. */
void SV_SaveReady_f(client_t *client, int argc, cstring_t *argv) {
    uint32_t const i = client ? (uint32_t)(client - svs.clients) : MAX_CLIENTS;
    svStoredFile_t const *file = i < MAX_CLIENTS ? sv_offers[i].file : NULL;

    if (!file || argc < 2) return;
    if ((uint32_t)strtoul(argv[1], NULL, 16) != file->crc) {
        fprintf(stderr, "SV_StorageTransfer: %s stored %s with crc %s, not %08x\n", client->name, file->name, argv[1],
                (unsigned)file->crc);
        return;
    }
    gameStorageKind_t kind = file->kind;
    fprintf(stderr, "SV_StorageTransfer: %s has the save %s\n", client->name, file->name);
    SV_ClearOffer(i);
    if (client->edict) ge->ClientStorageReady(client->edict, kind);
}
