/* The loading screen every client sees before the game: its authored layout, kept compressed, and the configstrings
 * that layout draws. Sent whole when the map starts and page by page when a client asks for it (SV_New_f). */
#include "server.h"
#include <zlib.h>

/* The media pools a loading layout draws from; index 0 of each is "none". */
static const struct { uint32_t base, count; } loading_pools[] = {
    { CS_MODELS, MAX_MODELS },
    { CS_IMAGES, MAX_IMAGES },
    { CS_FONTS, MAX_FONTSTYLES },
};

/* Retain the authored layout for late joiners without a configstring-slot budget or lossy text rewrite. */
bool SV_BuildLoadingScreen(void) {
    if (sv.multicast.overflowed || sv.multicast.cursize < 8 ||
        sv.multicast.data[0] != svc_layout || sv.multicast.data[1] != LAYER_LOADING) {
        fprintf(stderr, "SV_BuildLoadingScreen: missing loading layout\n");
        return false;
    }
    SAFE_DELETE(sv.loading.data, MemFree);
    uLongf size = compressBound(sv.multicast.cursize - 1);
    SZ_Init(&sv.loading, MemAlloc(size), size);
    int err = compress2(sv.loading.data, &size, sv.multicast.data + 1, sv.multicast.cursize - 1, Z_BEST_COMPRESSION);
    if (err != Z_OK || size > MAX_MSGLEN) {
        fprintf(stderr, "SV_BuildLoadingScreen: layout exceeds message limit or compression failed (%d)\n", err);
        SAFE_DELETE(sv.loading.data, MemFree);
        sv.loading.cursize = 0;
        return false;
    }
    sv.loading.cursize = size;
    /* Retain only resource boundaries; later clients use the same authoritative configstring table. */
    FOR_LOOP(i, sizeof(loading_pools) / sizeof(*loading_pools)) {
        sv.loading_end[i] = 1;
        while (sv.loading_end[i] < loading_pools[i].count && *sv.configstrings[loading_pools[i].base + sv.loading_end[i]])
            sv.loading_end[i]++;
    }
    SZ_Clear(&sv.multicast);
    return true;
}

/* The configstring at position n of the loading strings: what the loading layout draws, so it goes first. 0 past them. */
static uint32_t SV_LoadingString(uint32_t n) {
    static uint32_t const fixed[] = { CS_WORLD, CS_ASSET_SCOPE, CS_MAXCLIENTS };
    if (n < sizeof(fixed) / sizeof(*fixed)) return fixed[n];
    n -= sizeof(fixed) / sizeof(*fixed);
    FOR_LOOP(i, sizeof(loading_pools) / sizeof(*loading_pools)) {
        uint32_t const count = sv.loading_end[i] ? sv.loading_end[i] - 1 : 0; /* the pools start at index 1 */
        if (n < count) return loading_pools[i].base + 1 + n;
        n -= count;
    }
    return 0;
}

static uint32_t SV_LoadingStrings(void) {
    uint32_t count = 0;
    while (SV_LoadingString(count)) count++;
    return count;
}

/* The loading screen's positions: one per loading string, then one per byte of the compressed layout. */
uint32_t SV_LoadingEnd(void) { return SV_LoadingStrings() + sv.loading.cursize; }

/* One page of the loading screen from position `at`, within a datagram and with room for the request that may follow
 * it. Returns where the next page starts: `at` itself while earlier reliable data fills the datagram. */
uint32_t SV_WriteLoadingPage(client_t *cl, uint32_t at) {
    /* The loopback reader requires packets strictly smaller than MAX_MSGLEN. */
    uint32_t const strings = SV_LoadingStrings(), limit = MIN(SV_SignonLimit(&cl->netchan), MAX_MSGLEN - 1);
    sizeBuf_t *msg = &cl->netchan.message;
    for (; at < strings; at++) {
        uint32_t const index = SV_LoadingString(at);
        if (msg->cursize + SV_ConfigStringWireSize(index) + 32 > limit) return at;
        SV_WriteConfigString(msg, index);
    }
    uint32_t const pos = at - strings, left = sv.loading.cursize - pos;
    if (!left || msg->cursize + BZ_LOADING_HEADER_SIZE + 32 >= limit) return at;
    uint32_t const size = MIN(left, limit - msg->cursize - BZ_LOADING_HEADER_SIZE - 32);
    MSG_WriteByte(msg, svc_loading_screen);
    MSG_WriteLong(msg, sv.loading.cursize);
    MSG_WriteLong(msg, pos);
    MSG_WriteLong(msg, size);
    MSG_Write(msg, sv.loading.data + pos, size);
    return at + size;
}

/* The whole loading screen at once, sent once: what a player sees while the host loads the map, before the client's
 * "new" is answered with it again (SV_New_f). */
void SV_SendLoadingScreen(client_t *cl) {
    if (!sv.loading.cursize) {
        Com_Error(ERR_DROP, "Missing initial loading presentation");
    }
    if (cl->netchan.message.cursize) Netchan_Transmit(NS_SERVER, &cl->netchan);
    for (uint32_t at = 0, next, end = SV_LoadingEnd(); at < end; at = next) {
        next = SV_WriteLoadingPage(cl, at);
        Netchan_Transmit(NS_SERVER, &cl->netchan);
        if (next == at && Netchan_IsSequenced(&cl->netchan)) return; /* unacknowledged data fills every datagram */
    }
}
