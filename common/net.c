/*
 * net.c — Unified network layer: loopback ring buffers + UDP sockets.
 *
 * The routing decision is made at runtime based on the destination address
 * type (netadr_t.type), matching the Quake 2 pattern:
 *
 *   NET_SendPacket()  — routes to loopback buffer (NA_LOOPBACK) or UDP
 *                       socket (NA_IP / NA_BROADCAST) based on to.type.
 *   NET_GetPacket()   — checks the loopback buffer first, then the UDP
 *                       socket.  Returns the sender address in *from.
 *
 * Loopback buffers (allocated on first send, grown only for queued bursts):
 *   Two byte queues provide a zero-latency in-process path for
 *   local (same-process) server+client communication.  bufs[NS_CLIENT]
 *   carries client→server traffic; bufs[NS_SERVER] carries server→client.
 *
 * UDP sockets:
 *   Matching Quake 2's ip_sockets[NS_CLIENT/NS_SERVER], the client side
 *   uses an ephemeral port and the server side binds game_port.  Callers
 *   open only the side they need; NET_Config(true) remains a convenience
 *   for tests and tools that explicitly want both sockets.  UDP datagrams
 *   are sent raw, exactly like Quake 2; only the in-process loopback queue
 *   needs internal length framing.
 */
#include <stdarg.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET net_socket_t;
typedef int net_socklen_t;
#define NET_INVALID_SOCKET INVALID_SOCKET
#undef DrawText
#undef PlaySound
#else
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
typedef int net_socket_t;
typedef socklen_t net_socklen_t;
#define NET_INVALID_SOCKET (-1)
#define SOCKET_ERROR (-1)
#endif
#include "common.h"
#include "online.h"
#include <ctype.h>
#include <zlib.h>

#define BZ_LOOPBACK_LIMIT (8 * 1024 * 1024) // bytes per direction; preserves the existing maximum queued burst
#define BZ_LOOPBACK_MIN MAX_MSGLEN // bytes; one maximum packet of initial storage, grown with its length prefix
/* UDP send and receive buffers hold the fragments of a few largest packets, sent back to back, until the next read.
 * Windows defaults to 64 KiB, less than one full 90 KB snapshot; Linux clamps the request to net.core.[rw]mem_max. */
#define BZ_UDP_SOCKET_BUFFER (4 * MAX_MSGLEN) // bytes; fragment bursts between reads (Windows' default is 64 KiB)

/* ---------------------------------------------------------------------------
 * Loopback ring buffers
 * -------------------------------------------------------------------------*/

struct loopback {
    ARRAY(uint8_t, data);
    uint32_t read, write;
    atomic_flag lock;
};

// bufs[NS_CLIENT] holds client→server packets; bufs[NS_SERVER] holds
// server→client packets.  Each sender writes into bufs[netsrc]; each
// receiver reads from bufs[!netsrc].
static struct loopback loopbufs[2] = {
    { .lock = ATOMIC_FLAG_INIT },
    { .lock = ATOMIC_FLAG_INIT },
};

static void NET_LockLoopback(struct loopback *buf) {
    while (atomic_flag_test_and_set_explicit(&buf->lock, memory_order_acquire)) { }
}

static void NET_UnlockLoopback(struct loopback *buf) {
    atomic_flag_clear_explicit(&buf->lock, memory_order_release);
}

static bool NET_SendLoopPacket(NETSOURCE netsrc, int length, void const *data) {
    struct loopback *buf = &loopbufs[netsrc];
    NET_LockLoopback(buf);
    if (length <= 0 || length > BZ_LOOPBACK_LIMIT - (int)sizeof(uint32_t)) {
        fprintf(stderr, "NET_SendLoopPacket: bad packet length %d\n", length);
        NET_UnlockLoopback(buf);
        return false;
    }
    uint32_t packet_size = length + sizeof(uint32_t), used = buf->write - buf->read;
    if (used + packet_size > BZ_LOOPBACK_LIMIT) {
        fprintf(stderr, "NET_SendLoopPacket: loopback overflow, dropping queued packets\n");
        buf->read = buf->write;
        used = 0;
    }
    if (used + packet_size > ARRAY_COUNT(buf->data)) {
        uint32_t cap = MAX(BZ_LOOPBACK_MIN, ARRAY_COUNT(buf->data));
        while (cap < used + packet_size) cap *= 2;
        uint8_t *data = malloc(cap);
        if (!data) {
            fprintf(stderr, "NET_SendLoopPacket: could not grow queue to %u bytes\n", cap);
            NET_UnlockLoopback(buf);
            return false;
        }
        /* Keep wrapped pending packets in order; the old fixed queues touched 16 MiB at startup. */
        FOR_LOOP(i, used) data[i] = buf->data[(buf->read + i) % ARRAY_COUNT(buf->data)];
        free(buf->data); buf->data = data; ARRAY_COUNT(buf->data) = cap;
        buf->read = 0; buf->write = used;
    }
    uint32_t len = (uint32_t)length;
    FOR_LOOP(i, 4) {
        buf->data[(buf->write++) % ARRAY_COUNT(buf->data)] = ((char *)&len)[i];
    }
    FOR_LOOP(i, length) {
        buf->data[(buf->write++) % ARRAY_COUNT(buf->data)] = ((char const *)data)[i];
    }
    NET_UnlockLoopback(buf);
    return true;
}

/* Discard everything queued for netsrc to read, e.g. a dead session's datagrams. */
void NET_ClearLoopPackets(NETSOURCE netsrc) {
    struct loopback *buf = &loopbufs[!netsrc];
    NET_LockLoopback(buf);
    buf->read = buf->write;
    NET_UnlockLoopback(buf);
}

int NET_GetLoopPacket(NETSOURCE netsrc, netadr_t *from, sizeBuf_t *msg) {
    struct loopback *buf = &loopbufs[!netsrc];
    NET_LockLoopback(buf);
    if (buf->read == buf->write)
    {
        NET_UnlockLoopback(buf);
        return 0;
    }

    uint32_t size = 0;
    FOR_LOOP(i, 4) {
        ((char *)&size)[i] = buf->data[(buf->read++) % ARRAY_COUNT(buf->data)];
    }
    /* A packet larger than the reader's buffer is dropped, as NET_GetUDPPacket drops one, and the next one is read.
     * It used to be copied whole past msg->maxsize (only a debug assert against MAX_MSGLEN guarded it), which smashed
     * a small stack buffer (issue #439). */
    if (size > msg->maxsize) {
        fprintf(stderr, "NET_GetLoopPacket: dropped %u-byte packet, reader holds %u\n", size, msg->maxsize);
        buf->read += size;
        NET_UnlockLoopback(buf);
        return NET_GetLoopPacket(netsrc, from, msg);
    }
    FOR_LOOP(i, size) {
        ((char *)msg->data)[i] = buf->data[(buf->read++) % ARRAY_COUNT(buf->data)];
    }
    msg->cursize = size;
    msg->readcount = 0;

    memset(from, 0, sizeof(*from));
    from->type = NA_LOOPBACK;
    NET_UnlockLoopback(buf);
    return (int)size;
}

/* ---------------------------------------------------------------------------
 * UDP socket
 * -------------------------------------------------------------------------*/

static net_socket_t udp_sockets[2] = { NET_INVALID_SOCKET, NET_INVALID_SOCKET };

#ifdef _WIN32
static bool winsock_initialized;
#endif

static int NET_SocketError(void) {
#ifdef _WIN32
    return WSAGetLastError();
#else
    return errno;
#endif
}

static bool NET_ErrorWouldBlock(int error) {
#ifdef _WIN32
    return error == WSAEWOULDBLOCK;
#else
    return error == EAGAIN || error == EWOULDBLOCK;
#endif
}

static void NET_CloseSocket(net_socket_t socket_handle) {
#ifdef _WIN32
    closesocket(socket_handle);
#else
    close(socket_handle);
#endif
}

static cstring_t NET_SourceName(NETSOURCE netsrc) {
    return netsrc == NS_CLIENT ? "client" : "server";
}

static net_socket_t NET_UDPSocket(unsigned short port) {
    net_socket_t newsocket;
    int flag = 1;
    struct sockaddr_in addr;

    newsocket = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (newsocket == NET_INVALID_SOCKET) {
        fprintf(stderr, "NET_UDPSocket: socket creation failed: %d\n", NET_SocketError());
        return NET_INVALID_SOCKET;
    }

    setsockopt(newsocket, SOL_SOCKET, SO_BROADCAST, (char const *)&flag, sizeof(flag));
    int const buffer = BZ_UDP_SOCKET_BUFFER;
    if (setsockopt(newsocket, SOL_SOCKET, SO_RCVBUF, (char const *)&buffer, sizeof(buffer)) == SOCKET_ERROR ||
        setsockopt(newsocket, SOL_SOCKET, SO_SNDBUF, (char const *)&buffer, sizeof(buffer)) == SOCKET_ERROR)
        fprintf(stderr, "NET_UDPSocket: could not set %d-byte socket buffers: %d\n", buffer, NET_SocketError());

    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons(port);

    if (bind(newsocket, (struct sockaddr *)&addr, sizeof(addr)) == SOCKET_ERROR) {
        fprintf(stderr, "NET_UDPSocket: bind failed on port %u: %d\n", port, NET_SocketError());
        NET_CloseSocket(newsocket);
        return NET_INVALID_SOCKET;
    }

#ifdef _WIN32
    u_long nonblocking = 1;
    if (ioctlsocket(newsocket, FIONBIO, &nonblocking) == SOCKET_ERROR) {
        fprintf(stderr, "NET_UDPSocket: nonblocking mode failed: %d\n", NET_SocketError());
        NET_CloseSocket(newsocket);
        return NET_INVALID_SOCKET;
    }
#else
    flag = fcntl(newsocket, F_GETFL, 0);
    if (flag >= 0) {
        fcntl(newsocket, F_SETFL, flag | O_NONBLOCK);
    }
#endif

    if (port) {
        fprintf(stderr, "NET_UDPSocket: bound UDP 0.0.0.0:%u\n", (unsigned)port);
    } else {
        fprintf(stderr, "NET_UDPSocket: bound ephemeral client UDP port\n");
    }
    return newsocket;
}

static unsigned short NET_GamePort(void) {
    int port = Cvar_Integer("game_port", PORT_SERVER);

    if (port <= 0 || port > 65535) {
        fprintf(stderr,
                "Invalid game_port %d, using default %u\n",
                port,
                (unsigned)PORT_SERVER);
        port = PORT_SERVER;
    }
    return (unsigned short)port;
}

static void NET_OpenIP(NETSOURCE netsrc) {
    if (netsrc == NS_SERVER && udp_sockets[NS_SERVER] == NET_INVALID_SOCKET) {
        unsigned short port = NET_GamePort();
        fprintf(stderr, "NET_OpenIP: opening server socket on UDP port %u\n", (unsigned)port);
        udp_sockets[NS_SERVER] = NET_UDPSocket(port);
    }
    if (netsrc == NS_CLIENT && udp_sockets[NS_CLIENT] == NET_INVALID_SOCKET) {
        fprintf(stderr, "NET_OpenIP: opening client socket on ephemeral UDP port\n");
        udp_sockets[NS_CLIENT] = NET_UDPSocket(0);
    }
}

static bool NET_SendUDPPacket(NETSOURCE netsrc, int length, void const *data, netadr_t to) {
    net_socket_t sock = udp_sockets[netsrc];

    if (sock == NET_INVALID_SOCKET) {
        fprintf(stderr, "NET_SendUDPPacket: %s socket is closed, dropping packet to %s\n", NET_SourceName(netsrc), NET_AdrToString(&to));
        return false;
    }
    if (length <= 0 || length > MAX_MSGLEN) {
        fprintf(stderr, "NET_SendUDPPacket: bad packet length %d\n", length);
        return false;
    }

    struct sockaddr_in addr = { .sin_family = AF_INET, .sin_port = to.port };
    if (to.type == NA_BROADCAST) {
        uint32_t targets[NET_MAX_INTERFACES + 1]; /* each network's own broadcast and 255.255.255.255 */
        uint32_t const n = NET_BroadcastTargets(targets, NET_MAX_INTERFACES + 1);
        bool sent = false;
        int last_err = 0;
        FOR_LOOP(i, n) {
            addr.sin_addr.s_addr = targets[i];
            if (sendto(sock, (char const *)data, length, 0, (struct sockaddr *)&addr, sizeof(addr)) != SOCKET_ERROR) sent = true;
            else last_err = NET_SocketError();
        }
        if (!sent) fprintf(stderr, "NET_SendUDPPacket: broadcast sendto failed: %d\n", last_err);
        return sent;
    }
    memcpy(&addr.sin_addr, to.ip, 4);
    if (sendto(sock, (char const *)data, length, 0, (struct sockaddr *)&addr, sizeof(addr)) == SOCKET_ERROR) {
        fprintf(stderr, "NET_SendUDPPacket: sendto %s failed: %d\n", NET_AdrToString(&to), NET_SocketError());
        return false;
    }
    return true;
}

static int NET_GetUDPPacket(NETSOURCE netsrc, netadr_t *from, sizeBuf_t *msg) {
    net_socket_t sock = udp_sockets[netsrc];

    if (sock == NET_INVALID_SOCKET)
        return 0;

    struct sockaddr_in srcaddr;
    net_socklen_t addrlen = sizeof(srcaddr);

    int bytes = recvfrom(sock, (char *)msg->data, msg->maxsize, 0,
                         (struct sockaddr *)&srcaddr, &addrlen);
    if (bytes == SOCKET_ERROR) {
        int const error = NET_SocketError();
        if (!NET_ErrorWouldBlock(error))
            fprintf(stderr, "NET_GetUDPPacket: recvfrom failed: %d\n", error);
        return 0;
    }
    if (bytes == msg->maxsize) {
        fprintf(stderr, "NET_GetUDPPacket: oversize packet from UDP socket\n");
        return 0;
    }

    msg->cursize = (uint32_t)bytes;
    msg->readcount = 0;

    memset(from, 0, sizeof(*from));
    from->type = NA_IP;
    memcpy(from->ip, &srcaddr.sin_addr, 4);
    from->port = srcaddr.sin_port;  // keep in network byte order
    return bytes;
}

/* ---------------------------------------------------------------------------
 * Public API
 * -------------------------------------------------------------------------*/

/* Initialization and shutdown release queue storage without changing the supported burst limit. */
static void net_clear_loopback(void) {
    FOR_LOOP(i, 2) {
        free(loopbufs[i].data);
    }
    memset(loopbufs, 0, sizeof(loopbufs));
    FOR_LOOP(i, 2) atomic_flag_clear(&loopbufs[i].lock);
}

void NET_Init(void) {
#ifdef _WIN32
    WSADATA winsock_data;
    if (!winsock_initialized) {
        int const result = WSAStartup(MAKEWORD(2, 2), &winsock_data);
        if (result != 0) {
            fprintf(stderr, "NET_Init: WSAStartup failed: %d\n", result);
            return;
        }
        winsock_initialized = true;
    }
#endif
    net_clear_loopback();
}

void NET_Config(bool multiplayer) {
    if (!multiplayer) {
        FOR_LOOP(i, 2) {
            NET_ConfigSource((NETSOURCE)i, false);
        }
        return;
    }
    NET_ConfigSource(NS_SERVER, true);
    NET_ConfigSource(NS_CLIENT, true);
}

void NET_ConfigSource(NETSOURCE netsrc, bool open) {
    if (netsrc > NS_SERVER) {
        return;
    }
    if (!open) {
        if (udp_sockets[netsrc] != NET_INVALID_SOCKET) {
            fprintf(stderr, "NET_Config: closing %s UDP socket\n", NET_SourceName(netsrc));
            NET_CloseSocket(udp_sockets[netsrc]);
            udp_sockets[netsrc] = NET_INVALID_SOCKET;
        }
        return;
    }
    NET_OpenIP(netsrc);
}

bool NET_IsConfigured(NETSOURCE netsrc) {
    return netsrc <= NS_SERVER && udp_sockets[netsrc] != NET_INVALID_SOCKET;
}

void NET_Shutdown(void) {
    Online_Shutdown();
    NET_Config(false);
    net_clear_loopback();
#ifdef _WIN32
    if (winsock_initialized) {
        WSACleanup();
        winsock_initialized = false;
    }
#endif
}

bool NET_StringToAdr(cstring_t s, unsigned short default_port, netadr_t *adr) {
    if (!s || !adr) return false;
    if (!strncmp(s, "eos:", 4)) {
        if (strlen(s + 4) != 32) return false;
        memset(adr, 0, sizeof(*adr));
        for (uint32_t i = 0; i < 32; i++) {
            unsigned char c = (unsigned char)s[4 + i];
            if (!isxdigit(c)) return false;
            adr->peer[i] = (char)tolower(c);
        }
        adr->type = NA_EOS;
        return true;
    }
    char host[256];
    unsigned short port = default_port;

    strncpy(host, s, sizeof(host) - 1);
    host[sizeof(host) - 1] = '\0';

    char *colon = strchr(host, ':');
    if (colon) {
        *colon = '\0';
        port = (unsigned short)atoi(colon + 1);
    }

    memset(adr, 0, sizeof(*adr));
    if (!strcmp(s, "localhost")) {
        adr->type = NA_LOOPBACK;
        return true;
    }
    adr->type = NA_IP;
    adr->port = htons(port);

    if (inet_pton(AF_INET, host, adr->ip) > 0)
        return true;

    // Fall back to hostname resolution
    struct hostent *he = gethostbyname(host);
    if (!he || he->h_addrtype != AF_INET) {
        fprintf(stderr, "NET_StringToAdr: failed to resolve \"%s\"\n", host);
        return false;
    }
    memcpy(adr->ip, he->h_addr_list[0], 4);
    return true;
}

cstring_t NET_AdrToString(netadr_t const *adr) {
    /* Per thread: the server thread and the client thread both format addresses (docs/architecture/threads.md). */
    static _Thread_local char buffers[4][64];
    static _Thread_local uint32_t index;
    char host[INET_ADDRSTRLEN] = "0.0.0.0";
    char *out = buffers[index++ & 3];

    if (!adr) {
        snprintf(out, sizeof(buffers[0]), "0.0.0.0:0");
        return out;
    }
    if (adr->type == NA_LOOPBACK) {
        snprintf(out, sizeof(buffers[0]), "loopback");
        return out;
    }
    if (adr->type == NA_EOS) {
        snprintf(out, sizeof(buffers[0]), "eos:%s", adr->peer);
        return out;
    }
    inet_ntop(AF_INET, adr->ip, host, sizeof(host));
    snprintf(out, sizeof(buffers[0]), "%s:%u", host, ntohs(adr->port));
    return out;
}

bool NET_CompareAdr(netadr_t const *a, netadr_t const *b) {
    if (!a || !b || a->type != b->type) return false;
    switch (a->type) {
    case NA_LOOPBACK: return true;
    case NA_IP: case NA_BROADCAST: return !memcmp(a->ip, b->ip, sizeof(a->ip)) && a->port == b->port;
    case NA_EOS: return !strcmp(a->peer, b->peer);
    default: return false;
    }
}

// Route a packet to the loopback buffer or the UDP socket depending on
// the destination address type — the core of the Quake 2 network model.
static void (*net_packet_hook)(NETSOURCE netsrc, int length, void const *data, netadr_t to);

void NET_SetPacketHook(void (*hook)(NETSOURCE netsrc, int length, void const *data, netadr_t to)) {
    net_packet_hook = hook;
}

bool NET_SendPacket(NETSOURCE netsrc, int length, void const *data, netadr_t to) {
    if (net_packet_hook) {
        net_packet_hook(netsrc, length, data, to);
        return true;
    }
    switch (to.type) {
    case NA_LOOPBACK:
        return NET_SendLoopPacket(netsrc, length, data);
    case NA_EOS:
        /* EOS logs its own failures; its channels are not sequenced, so no delta base depends on the answer. */
        Online_Send(netsrc, length, data, &to);
        return true;
    case NA_IP:
    case NA_BROADCAST:
        return NET_SendUDPPacket(netsrc, length, data, to);
    default:
        fprintf(stderr, "NET_SendPacket: no transport for address type %d\n", (int)to.type);
        return false;
    }
}

// Check the loopback buffer first (zero latency for local clients), then
// check EOS packets, then fall through to the UDP socket for remote clients.
int NET_GetPacket(NETSOURCE netsrc, netadr_t *from, sizeBuf_t *msg) {
    int r = NET_GetLoopPacket(netsrc, from, msg);
    if (r)
        return r;
    r = Online_Receive(netsrc, from, msg);
    if (r) return r;
    return NET_GetUDPPacket(netsrc, from, msg);
}

bool Netchan_IsSequenced(struct netchan const *netchan) {
    return netchan->remote_address.type == NA_IP;
}

sizeBuf_t *Netchan_Reliable(struct netchan *netchan) {
    if (!netchan->reliable.data) SZ_Init(&netchan->reliable, netchan->reliable_buf, sizeof(netchan->reliable_buf));
    return &netchan->reliable;
}

/* Move the message built so far to the end of the reliable stream: for what the peer waits for and nobody asks for
 * twice (#2997: a join and a game's start were sent once, and one lost packet left the guest on the loading screen).
 * A transport that loses nothing keeps it in the message. False, with the message left to go out once, when the
 * stream has no room for it. */
bool Netchan_MessageToReliable(struct netchan *netchan) {
    sizeBuf_t *msg = &netchan->message, *reliable = Netchan_Reliable(netchan);
    if (!Netchan_IsSequenced(netchan) || !msg->cursize) return true;
    if (msg->overflowed || msg->cursize > reliable->maxsize - reliable->cursize) {
        fprintf(stderr, "Netchan_MessageToReliable: no room for %u bytes to %s behind %u; they go out once\n",
                (unsigned)msg->cursize, NET_AdrToString(&netchan->remote_address), (unsigned)reliable->cursize);
        return false;
    }
    SZ_Write(reliable, msg->data, msg->cursize);
    SZ_Clear(msg);
    return true;
}

/* Start a new session on this channel; buffers and the remote address stay as they are. */
void Netchan_Reset(struct netchan *netchan) {
    netchan->inflight_length = 0;
    netchan->outgoing_sequence = netchan->incoming_sequence = netchan->incoming_acknowledged = 0;
    netchan->restart_sequence = netchan->restart_incoming = 0, netchan->peer_behind = false;
    netchan->last_reliable_sequence = netchan->unreliable_sequence = netchan->dropped = 0;
    netchan->reliable_sequence = netchan->incoming_reliable_sequence = netchan->incoming_reliable_acknowledged = 0;
    netchan->ack_owed = false;
    netchan->fragments.sequence = 0; // the new session's sequences start again at 1
    if (netchan->reliable.data) SZ_Clear(&netchan->reliable);
}

/* As Netchan_Reset, by the side that restarts a channel its peer still uses: `sequence` is the last packet the old
 * session sent, and the new one counts on from there, so Netchan_Process knows an acknowledgement of the old session.
 * The peer restarts with an incoming sequence of 0 and takes any higher number. `incoming` is the last packet heard
 * from it: a restarted peer counts from 1 again, so a higher number comes from one that never heard of the restart. */
void Netchan_Restart(struct netchan *netchan, uint32_t sequence, uint32_t incoming) {
    Netchan_Reset(netchan);
    netchan->outgoing_sequence = netchan->restart_sequence = sequence;
    netchan->restart_incoming = incoming;
}

/* Stateless raw-deflate compression shared by sequenced UDP (NA_IP) and EOS P2P (NA_EOS) payloads.
 * Returns compressed bytes when strictly smaller than length and within capacity, or 0 to send raw. */
uint32_t Net_DeflatePayload(uint8_t const *src, uint32_t length, uint8_t *dst, uint32_t capacity) {
    if (!src || !dst || length < NETCHAN_COMPRESS_MIN || !capacity) return 0;
    uint32_t const limit = MIN(capacity, length - 1);
    z_stream zs = { 0 };
    if (deflateInit2(&zs, Z_BEST_SPEED, Z_DEFLATED, -15, 7, Z_DEFAULT_STRATEGY) != Z_OK) return 0;
    zs.next_in = (Bytef *)src; zs.avail_in = length;
    zs.next_out = dst; zs.avail_out = limit;
    int const ret = deflate(&zs, Z_FINISH);
    uint32_t const out_len = limit - zs.avail_out;
    deflateEnd(&zs);
    return ret == Z_STREAM_END && out_len ? out_len : 0;
}

/* Stateless raw-inflate shared by NA_IP and NA_EOS; returns inflated bytes (>= 0) or -1 on malformed/oversized data. */
int Net_InflatePayload(uint8_t const *src, uint32_t comp_len, uint8_t *dst, uint32_t capacity) {
    if (!src || !dst || !comp_len || !capacity) return -1;
    z_stream zs = { 0 };
    if (inflateInit2(&zs, -15) != Z_OK) return -1;
    zs.next_in = (Bytef *)src; zs.avail_in = comp_len;
    zs.next_out = dst; zs.avail_out = capacity;
    int const ret = inflate(&zs, Z_FINISH);
    uint32_t const out_len = capacity - zs.avail_out, left = zs.avail_in;
    inflateEnd(&zs);
    return ret == Z_STREAM_END && !left ? (int)out_len : -1;
}

static uint32_t Netchan_CompressPayload(uint8_t *payload, uint32_t length) {
    if (length < NETCHAN_COMPRESS_MIN) return 0;
    uint8_t *tmp = malloc(length);
    if (!tmp) return 0;
    uint32_t const out_len = Net_DeflatePayload(payload, length, tmp, length - 1);
    if (out_len) memcpy(payload, tmp, out_len);
    free(tmp);
    return out_len;
}

/* Inflate a raw-deflate payload in place behind the netchan header; rejects corrupt, truncated or oversized streams. */
static bool Netchan_DecompressPayload(sizeBuf_t *msg) {
    uint32_t const comp_len = msg->cursize - NETCHAN_HEADER_SIZE, cap = msg->maxsize - NETCHAN_HEADER_SIZE;
    if (!comp_len || comp_len > cap) return false;
    uint8_t *tmp = malloc(cap);
    if (!tmp) return false;
    int const out_len = Net_InflatePayload(msg->data + NETCHAN_HEADER_SIZE, comp_len, tmp, cap);
    if (out_len < 0) {
        free(tmp);
        fprintf(stderr, "Netchan_Process: malformed compressed packet\n");
        return false;
    }
    memcpy(msg->data + NETCHAN_HEADER_SIZE, tmp, (size_t)out_len);
    free(tmp);
    msg->cursize = NETCHAN_HEADER_SIZE + (uint32_t)out_len;
    msg->readcount = NETCHAN_HEADER_SIZE;
    return true;
}

/* Assemble the next datagram for this channel into out. Returns its size, or 0 when there is nothing to send.
 * The unreliable message is never dropped to make room for the reliable stream: when both do not fit, the reliable
 * part waits and the next call (Netchan_Transmit makes it straight away) sends it on its own. unreliable_sequence
 * names the packet that carried the message, so the server records a snapshot only once it is really on the wire. */
uint32_t Netchan_BuildPacket(struct netchan *netchan, uint8_t *out, uint32_t out_size) {
    sizeBuf_t send;
    sizeBuf_t *reliable = Netchan_Reliable(netchan);
    bool const sequenced = Netchan_IsSequenced(netchan);
    uint32_t const room = out_size - (sequenced ? NETCHAN_HEADER_SIZE : 0);
    uint32_t reliable_length = 0;

    /* An overflowed message holds a truncated payload (Q2 drops it the same way); so does one too large for a packet. */
    if (netchan->message.overflowed || netchan->message.cursize > room) {
        fprintf(stderr, "Netchan_BuildPacket: dropped %u-byte %s message to %s\n", (unsigned)netchan->message.cursize,
                netchan->message.overflowed ? "overflowed" : "oversized", NET_AdrToString(&netchan->remote_address));
        SZ_Clear(&netchan->message);
    }
    SZ_Init(&send, out, out_size);
    if (!sequenced) {
        /* The peer receives every packet exactly once and in order, so the reliable stream rides in front; when both
         * do not fit, it goes first on its own. This used to send neither and let the message grow until overflow. */
        bool const both = reliable->cursize + netchan->message.cursize <= out_size;
        if (netchan->tap && reliable->cursize) netchan->tap(netchan, reliable->data, reliable->cursize, true);
        SZ_Write(&send, reliable->data, reliable->cursize);
        reliable->cursize = 0;
        if (both && netchan->tap && netchan->message.cursize)
            netchan->tap(netchan, netchan->message_buf, netchan->message.cursize, false);
        if (both) SZ_Write(&send, netchan->message_buf, netchan->message.cursize), netchan->message.cursize = 0;
        return send.cursize;
    }

    /* The peer dropped the in-flight reliable message if a later packet was acknowledged without it. */
    if (netchan->inflight_length && netchan->incoming_acknowledged > netchan->last_reliable_sequence &&
        netchan->incoming_reliable_acknowledged != netchan->reliable_sequence) reliable_length = netchan->inflight_length;
    if (!netchan->inflight_length) reliable_length = reliable->cursize;
    if (reliable_length + netchan->message.cursize > room) reliable_length = 0; // waits for the next packet
    if (reliable_length && !netchan->inflight_length) {
        if (netchan->tap) netchan->tap(netchan, reliable->data, reliable->cursize, true);
        memcpy(netchan->inflight_buf, reliable->data, reliable->cursize);
        netchan->inflight_length = reliable->cursize;
        reliable->cursize = 0;
        netchan->reliable_sequence ^= 1;
    }
    if (!reliable_length && !netchan->message.cursize && !netchan->ack_owed) return 0;

    uint32_t seq_word = (++netchan->outgoing_sequence & NETCHAN_SEQUENCE_MASK) | (reliable_length ? NETCHAN_RELIABLE_BIT : 0);
    MSG_WriteLong(&send, (int)seq_word);
    MSG_WriteLong(&send, (int)((netchan->incoming_sequence & NETCHAN_SEQUENCE_MASK) |
                               ((uint32_t)netchan->incoming_reliable_sequence << 31)));
    if (reliable_length) {
        SZ_Write(&send, netchan->inflight_buf, netchan->inflight_length);
        netchan->last_reliable_sequence = netchan->outgoing_sequence;
    }
    if (netchan->message.cursize) {
        if (netchan->tap) netchan->tap(netchan, netchan->message_buf, netchan->message.cursize, false);
        SZ_Write(&send, netchan->message_buf, netchan->message.cursize);
        netchan->unreliable_sequence = netchan->outgoing_sequence;
    }
    netchan->message.cursize = 0;
    netchan->ack_owed = false;
    if (send.cursize > NETCHAN_HEADER_SIZE) {
        uint32_t const comp = Netchan_CompressPayload(out + NETCHAN_HEADER_SIZE, send.cursize - NETCHAN_HEADER_SIZE);
        if (comp) {
            sizeBuf_t hdr;
            SZ_Init(&hdr, out, NETCHAN_HEADER_SIZE);
            MSG_WriteLong(&hdr, (int)(seq_word | NETCHAN_COMPRESSED_BIT));
            send.cursize = NETCHAN_HEADER_SIZE + comp;
        }
    }
    return send.cursize;
}

/* Put one packet from Netchan_BuildPacket on the wire; returns the bytes sent, 0 when a datagram could not be sent.
 * A sequenced packet larger than NETCHAN_DATAGRAM_SIZE goes as fragments, back to back: each repeats the header with
 * NETCHAN_FRAGMENT_BIT set, then u32 offset and u32 size of the whole payload, then up to NETCHAN_FRAGMENT_SIZE
 * payload bytes. It used to go as one datagram, which IP split above the MTU (one lost piece lost it all) and sendto
 * refused above 64 KiB (9 KiB on macOS), so the full snapshot of a big LAN game never arrived. */
static uint32_t Netchan_SendDatagrams(NETSOURCE netsrc, struct netchan *chan, sizeBuf_t *packet) {
    if (!Netchan_IsSequenced(chan) || packet->cursize <= NETCHAN_DATAGRAM_SIZE)
        return NET_SendPacket(netsrc, (int)packet->cursize, packet->data, chan->remote_address) ? packet->cursize : 0;
    uint8_t datagram[NETCHAN_DATAGRAM_SIZE];
    uint32_t const total = packet->cursize - NETCHAN_HEADER_SIZE;
    uint32_t bytes = 0;
    packet->readcount = 0;
    uint32_t const sequence = (uint32_t)MSG_ReadLong(packet) | NETCHAN_FRAGMENT_BIT;
    uint32_t const ack = (uint32_t)MSG_ReadLong(packet);
    for (uint32_t offset = 0; offset < total; offset += NETCHAN_FRAGMENT_SIZE) {
        sizeBuf_t out;
        SZ_Init(&out, datagram, sizeof(datagram));
        MSG_WriteLong(&out, (int)sequence); MSG_WriteLong(&out, (int)ack);
        MSG_WriteLong(&out, (int)offset); MSG_WriteLong(&out, (int)total);
        SZ_Write(&out, packet->data + NETCHAN_HEADER_SIZE + offset, MIN(NETCHAN_FRAGMENT_SIZE, total - offset));
        if (!NET_SendPacket(netsrc, (int)out.cursize, datagram, chan->remote_address)) return 0;
        bytes += out.cursize;
    }
    return bytes;
}

/* Send everything queued on the channel; returns the bytes put on the wire (headers included). */
uint32_t Netchan_Transmit(NETSOURCE netsrc, struct netchan *netchan) {
    /* One buffer per side: the client sends on its thread while the local server sends on its own. Static rather
     * than on the stack, which is too small for 256 KiB on WebAssembly threads. */
    static uint8_t buffers[2][MAX_MSGLEN];
    uint8_t *data = buffers[netsrc == NS_SERVER];
    sizeBuf_t packet = { .data = data, .maxsize = MAX_MSGLEN };
    uint32_t sent, total = 0;
    while ((packet.cursize = Netchan_BuildPacket(netchan, data, MAX_MSGLEN))) {
        if ((sent = Netchan_SendDatagrams(netsrc, netchan, &packet))) {
            total += sent;
            continue;
        }
        /* The peer never sees this packet, so its snapshot must not count as sent (it did, which kept a frame the send
         * failed for in the delta history). A reliable message in it is resent once a later packet is acknowledged. */
        cstring_t const to = NET_AdrToString(&netchan->remote_address);
        fprintf(stderr, "Netchan_Transmit: packet %u to %s not sent\n", (unsigned)netchan->outgoing_sequence, to);
        if (netchan->unreliable_sequence == netchan->outgoing_sequence) netchan->unreliable_sequence = 0;
    }
    return total;
}

/* Collect one fragment (NETCHAN_FRAGMENT_BIT) of packet `sequence`. Fragments may come in any order and twice; a
 * fragment of a newer packet drops the one being collected, a fragment of an older one is ignored. Returns true when
 * the last missing fragment is in: msg then holds the header and the whole payload, read from just past the header,
 * as if the packet had come in one datagram. Every fragment but the last is full, so its offset names its index. */
static bool Netchan_Reassemble(struct netchan *chan, sizeBuf_t *msg, uint32_t sequence) {
    typeof(chan->fragments) *frag = &chan->fragments;
    if (msg->cursize <= NETCHAN_FRAGMENT_HEADER_SIZE || sequence < frag->sequence) return false;
    uint32_t const offset = (uint32_t)MSG_ReadLong(msg), total = (uint32_t)MSG_ReadLong(msg);
    uint32_t const length = msg->cursize - NETCHAN_FRAGMENT_HEADER_SIZE, index = offset / NETCHAN_FRAGMENT_SIZE;
    if (sequence > frag->sequence) {
        frag->sequence = sequence, frag->total = total, frag->received = 0;
        memset(frag->have, 0, sizeof(frag->have));
    }
    if (total != frag->total || total > sizeof(frag->buf) || total > msg->maxsize - NETCHAN_HEADER_SIZE ||
        offset % NETCHAN_FRAGMENT_SIZE || offset >= total || length != MIN(NETCHAN_FRAGMENT_SIZE, total - offset)) {
        fprintf(stderr, "Netchan_Process: malformed fragment of packet %u\n", (unsigned)sequence);
        return false;
    }
    if (frag->have[index / 32] & (1u << index % 32)) return false; // duplicate
    frag->have[index / 32] |= 1u << index % 32;
    memcpy(frag->buf + offset, msg->data + NETCHAN_FRAGMENT_HEADER_SIZE, length);
    if ((frag->received += length) < total) return false;
    memcpy(msg->data + NETCHAN_HEADER_SIZE, frag->buf, total);
    msg->cursize = NETCHAN_HEADER_SIZE + total;
    msg->readcount = NETCHAN_HEADER_SIZE;
    return true;
}

/* Accept the next packet from the peer: false for a stale, duplicate or malformed one, and for a fragment until its
 * packet is complete. On true, msg is positioned just past the header. */
bool Netchan_Process(struct netchan *netchan, sizeBuf_t *msg) {
    uint32_t sequence, acknowledge;
    bool reliable_message, reliable_acknowledge, fragment, compressed;

    msg->readcount = 0;
    if (msg->cursize < NETCHAN_HEADER_SIZE) return false;
    sequence = (uint32_t)MSG_ReadLong(msg);
    acknowledge = (uint32_t)MSG_ReadLong(msg);
    reliable_message = sequence & NETCHAN_RELIABLE_BIT;
    fragment = sequence & NETCHAN_FRAGMENT_BIT;
    compressed = sequence & NETCHAN_COMPRESSED_BIT;
    reliable_acknowledge = acknowledge & NETCHAN_RELIABLE_BIT;
    sequence &= NETCHAN_SEQUENCE_MASK;
    acknowledge &= NETCHAN_SEQUENCE_MASK;
    if (sequence <= netchan->incoming_sequence) return false; // duplicate, or overtaken by a newer packet
    if (acknowledge > netchan->outgoing_sequence) return false; // acknowledges a packet we never sent
    /* Fix (#3020): sent before the peer heard of the restart. While a restarted channel counted from 0, such a packet
     * passed once enough new ones had gone out, and the peer's own first packets were then dropped as duplicates. */
    if (acknowledge && acknowledge <= netchan->restart_sequence) return false;
    /* Fix (#2997): the peer takes the restarted side's packets, whose numbers go on, but counts its own on from the old
     * session: the notice of the restart was lost. This packet was accepted, and the peer waited for good. */
    if (acknowledge && !netchan->incoming_sequence && netchan->restart_incoming && sequence > netchan->restart_incoming) {
        netchan->peer_behind = true;
        return false;
    }
    if (fragment && !Netchan_Reassemble(netchan, msg, sequence)) return false; // more fragments to come
    if (compressed && !Netchan_DecompressPayload(msg)) return false;
    netchan->dropped = sequence - (netchan->incoming_sequence + 1);
    if (netchan->inflight_length && reliable_acknowledge == netchan->reliable_sequence) netchan->inflight_length = 0;
    netchan->incoming_sequence = sequence;
    if (acknowledge > netchan->incoming_acknowledged) netchan->incoming_acknowledged = acknowledge;
    netchan->incoming_reliable_acknowledged = reliable_acknowledge;
    if (reliable_message) netchan->incoming_reliable_sequence ^= 1;
    netchan->ack_owed = msg->cursize > NETCHAN_HEADER_SIZE; // a bare acknowledge is never acknowledged back
    return true;
}

void SZ_Init(sizeBuf_t *buf, uint8_t *data, uint32_t length) {
    memset(buf, 0, sizeof(*buf));
    buf->data = data;
    buf->maxsize = length;
}

void SZ_Clear(sizeBuf_t *buf) {
    buf->cursize = 0;
    buf->overflowed = false;
}

handle_t SZ_GetSpace(sizeBuf_t *buf, uint32_t length) {
    if (buf->cursize + length > buf->maxsize) {
        fprintf(stderr,
                "SZ_GetSpace: overflow length=%u cursize=%u maxsize=%u\n",
                (unsigned)length,
                (unsigned)buf->cursize,
                (unsigned)buf->maxsize);
        buf->overflowed = true;
        SZ_Clear(buf);
        buf->overflowed = true;
    }
    handle_t data = buf->data + buf->cursize;
    buf->cursize += length;
    return data;
}

void SZ_Write(sizeBuf_t *buf, void const *data, uint32_t length) {
    memcpy(SZ_GetSpace(buf, length), data, length);
}

void Netchan_OutOfBand(NETSOURCE netsrc, netadr_t adr, uint32_t length, uint8_t *data) {
    sizeBuf_t send;
    uint8_t *send_buf;

    /* The 256 KiB packet buffer must not live on the WebAssembly pthread
     * stack. Refuse oversized payloads before allocating or writing. */
    if (length > MAX_MSGLEN - 4)
        return;
    send_buf = malloc((size_t)length + 4);
    if (!send_buf)
        return;

    SZ_Init(&send, send_buf, length + 4);
    MSG_WriteLong(&send, -1);       // -1 sequence marks an out-of-band packet
    SZ_Write(&send, data, length);

    NET_SendPacket(netsrc, (int)send.cursize, send.data, adr);
    free(send_buf);
}

/* Formats into the heap: both threads send out-of-band text (LAN queries, server info replies). */
void Netchan_OutOfBandPrint(NETSOURCE netsrc, netadr_t adr, cstring_t format, ...) {
    va_list argptr;
    char *string = malloc(MAX_MSGLEN - 4);
    if (!string) {
        fprintf(stderr, "Netchan_OutOfBandPrint: out of memory\n");
        return;
    }
    va_start(argptr, format);
    vsnprintf(string, MAX_MSGLEN - 4, format, argptr);
    va_end(argptr);
    string[MAX_MSGLEN - 5] = '\0';
    Netchan_OutOfBand(netsrc, adr, (uint32_t)strlen(string), (uint8_t *)string);
    free(string);
}
