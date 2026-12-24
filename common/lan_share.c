/*
 * lan_share.c - copy the game files from another launcher on the local network (docs/launcher-lan-share.md).
 *
 * The protocol, text lines ending in '\n' (LS_PROTOCOL 1):
 *   search, UDP to LS_PORT:  "owwshare? 1"
 *   answer, UDP back:        "owwshare 1 <bytes shared> <shown id>\n<computer name>\n<install description>"
 *   TCP, receiver first:     "hello 1 <receiver id>\n<computer name>"
 *   host:                    "declined", or "allowed" and, once its files are hashed, "manifest <count>", then one
 *                            "<size> <sha256 hex> <path>" per file and "end"
 *   receiver, per file:      "get <index> <offset>"; host: "data <length>" and that many bytes, the file from offset
 * The receiver names files only by their manifest index, so it can never ask for a path; it writes only paths
 * LS_SafePath accepts. Both sides drop anything from outside the loopback, private and link-local ranges.
 */

#include "common/common.h"
#include "common/lan_share.h"
#include "common/update.h"
#include "common/wc3data.h"

#include <SDL2/SDL.h>
#include <dirent.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
typedef SOCKET lsSocket_t;
#define LS_NO_SOCKET INVALID_SOCKET
#define ls_close closesocket
#define ls_seek(f, offset) _fseeki64((f), (__int64)(offset), SEEK_SET)
#else
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/statvfs.h>
#include <unistd.h>
typedef int lsSocket_t;
#define LS_NO_SOCKET (-1)
#define ls_close close
#define ls_seek(f, offset) fseeko((f), (off_t)(offset), SEEK_SET)
#endif

#ifdef MSG_NOSIGNAL
#define LS_SEND_FLAGS MSG_NOSIGNAL // send(2) flag; a closed connection fails the send, without SIGPIPE (ls_prepare)
#else
#define LS_SEND_FLAGS 0 // send(2) flags; none: Windows has no SIGPIPE, macOS takes a socket option (ls_prepare)
#endif
#define LS_BLOCK      65536  // bytes; one read or write of a file and one socket send
#define LS_HELLO_MS   10000  // ms a host waits for a receiver's hello after it connected
#define LS_IDLE_MS    30000  // ms a host waits for a receiver's next request before it closes the connection
#define LS_MANIFEST_MS 600000 // ms a receiver waits for the manifest: the host's player answers, then it hashes
#define LS_DATA_MS    30000  // ms a receiver waits for more of a file before it gives up
#define LS_CONNECT_MS 5000   // ms a receiver waits for the host to take its connection
#define LS_POLL_MS    200    // ms a worker sleeps in select before it looks at its stop again
#define LS_MAX_REL    (LS_MAX_LINE - 88) // bytes of a path in a manifest line, beside its size (20), hash (64) and ends

/* One file of a manifest: its path inside the install, its size and SHA-256 (the host fills it once allowed). */
typedef struct {
    PATHSTR rel;
    uint64_t size;
    uint8_t sha[32];
} lsFile_t;

/* A socket with its read buffer: lines and raw bytes come through the same buffer. */
typedef struct {
    lsSocket_t sock;
    char buf[LS_BLOCK];
    uint32_t len, pos;
} lsConn_t;

/* ------------------------------------------------------------------------------------------------ pure helpers */

bool LS_LocalAddress(uint32_t addr_be) {
    uint32_t const a = ntohl(addr_be);
    return (a >> 24) == 127 || (a >> 24) == 10 || (a >> 20) == 0xac1 || (a >> 16) == 0xc0a8 || (a >> 16) == 0xa9fe;
}

/* Normalized by the updater's rule (no '..', drive or absolute part) and one the install check shares. */
bool LS_SafePath(cstring_t rel, string_t out, size_t size) {
    char first[MAX_PATHLEN];
    uint32_t parts;
    return UPD_NormalizeEntry(rel, out, size, first, sizeof(first), &parts) && WC3Data_IsShareable(out);
}

/* A name or description as one printable line: a newline or control character would split the answer. */
static void ls_clean(string_t out, size_t size, cstring_t in) {
    size_t n = 0;
    for (; in && *in && n + 1 < size; in++) out[n++] = (unsigned char)*in < ' ' ? ' ' : *in;
    out[size ? n : 0] = '\0';
}

/* The id a host's answers carry: made from its own, which "Always allow this computer" trusts and which only the hosts
 * it asks for a copy get to know. Everyone on the network hears the answers. */
static void ls_shown_id(cstring_t id, char out[LS_ID_SIZE]) {
    updSha256_t s;
    uint8_t sha[32];
    UPD_Sha256Init(&s);
    UPD_Sha256Update(&s, id, strlen(id));
    UPD_Sha256Final(&s, sha);
    FOR_LOOP(i, (LS_ID_SIZE - 1) / 2) snprintf(out + i * 2, 3, "%02x", sha[i]);
}

uint32_t LS_FormatAnswer(lanShareSelf_t const *self, cstring_t desc, uint64_t size, string_t out, size_t size_out) {
    char name[LS_NAME_SIZE], line[LS_DESC_SIZE], id[LS_ID_SIZE];
    ls_clean(name, sizeof(name), self->name), ls_clean(line, sizeof(line), desc), ls_shown_id(self->id, id);
    int const n = snprintf(out, size_out, "owwshare %d %llu %s\n%s\n%s", LS_PROTOCOL, (unsigned long long)size,
                           id, name, line);
    return n > 0 && (size_t)n < size_out ? (uint32_t)n : 0;
}

/* The rest of `text` up to the next newline into out; returns what follows it, NULL when there is no newline. */
static cstring_t ls_line(cstring_t text, string_t out, size_t size) {
    size_t const n = strcspn(text, "\n");
    if (n < size) memcpy(out, text, n), out[n] = '\0';
    else memcpy(out, text, size - 1), out[size - 1] = '\0';
    return text[n] ? text + n + 1 : NULL;
}

bool LS_ParseAnswer(cstring_t text, lanSharePeer_t *out) {
    char head[LS_MAX_LINE];
    unsigned long long size;
    int protocol, used = 0;
    cstring_t rest = ls_line(text, head, sizeof(head));
    *out = (lanSharePeer_t){ 0 };
    if (!rest || sscanf(head, "owwshare %d %llu %16[0-9a-f]%n", &protocol, &size, out->id, &used) != 3 ||
        head[used] || protocol != LS_PROTOCOL || strlen(out->id) != LS_ID_SIZE - 1) return false;
    out->size = size;
    rest = ls_line(rest, out->name, sizeof(out->name));
    if (!rest || !out->name[0]) return false;
    ls_line(rest, out->desc, sizeof(out->desc));
    return true;
}

/* ------------------------------------------------------------------------------------------------ sockets */

static void ls_startup(void) {
#ifdef _WIN32
    static bool started;
    WSADATA wsa;
    if (!started) started = WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
#endif
}

/* Every socket here is non-blocking: a send to a computer that went to sleep would otherwise hold its worker thread, and
 * the window that stops it. One accept() returned is so on macOS and Windows already, on Linux not. And a send to a
 * computer that hung up fails instead of ending the program: SDL blocks SIGPIPE in the threads it starts, but macOS
 * sends the signal to the whole process, where another thread takes it. */
static void ls_prepare(lsSocket_t s) {
#ifdef _WIN32
    u_long on = 1;
    ioctlsocket(s, FIONBIO, &on);
#else
    fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK);
#endif
#ifdef SO_NOSIGPIPE /* macOS; elsewhere MSG_NOSIGNAL in ls_send_all says the same */
    int const quiet = 1;
    setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &quiet, sizeof(quiet));
#endif
}

/* A socket of `type` bound to `port` on every address (0: any port), non-blocking; LS_NO_SOCKET on failure. */
static lsSocket_t ls_open(int type, uint16_t port) {
    struct sockaddr_in addr = { .sin_family = AF_INET, .sin_port = htons(port), .sin_addr.s_addr = htonl(INADDR_ANY) };
    int on = 1;
    ls_startup();
    lsSocket_t s = socket(AF_INET, type, type == SOCK_DGRAM ? IPPROTO_UDP : IPPROTO_TCP);
    if (s == LS_NO_SOCKET) return LS_NO_SOCKET;
    if (type == SOCK_DGRAM) setsockopt(s, SOL_SOCKET, SO_BROADCAST, (char const *)&on, sizeof(on));
#ifndef _WIN32
    else setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (char const *)&on, sizeof(on)); /* a restarted host takes the port */
#endif
    if (bind(s, (struct sockaddr *)&addr, sizeof(addr)) || (type == SOCK_STREAM && listen(s, 2))) {
        fprintf(stderr, "LAN share: cannot open %s port %u\n", type == SOCK_DGRAM ? "UDP" : "TCP", (unsigned)port);
        ls_close(s);
        return LS_NO_SOCKET;
    }
    ls_prepare(s);
    return s;
}

/* Whether `s` can be read (write false) or written within `ms`. A refused connection shows as writable on Linux and
 * macOS and as an exception on Windows; the caller reads SO_ERROR. */
static bool ls_wait(lsSocket_t s, bool write, uint32_t ms) {
    fd_set set, failed;
    struct timeval tv = { .tv_sec = (long)(ms / 1000), .tv_usec = (long)(ms % 1000) * 1000 };
    FD_ZERO(&set);
    FD_ZERO(&failed);
    FD_SET(s, &set);
    FD_SET(s, &failed);
    return select((int)s + 1, write ? NULL : &set, write ? &set : NULL, write ? &failed : NULL, &tv) > 0;
}

/* Whether `s` can be written within `ms`, LS_POLL_MS at a time: a stop does not wait for a far side that reads nothing
 * (switching sharing off froze the launcher for LS_DATA_MS). */
static bool ls_wait_write(lsSocket_t s, uint32_t ms, atomic_bool const *stop) {
    for (uint32_t waited = 0; waited < ms && !atomic_load(stop); waited += LS_POLL_MS)
        if (ls_wait(s, true, LS_POLL_MS)) return true;
    return false;
}

/* Whether the far side closed `s`, without taking what it sent. */
static bool ls_closed(lsSocket_t s) {
    char byte;
    return ls_wait(s, false, 0) && recv(s, &byte, 1, MSG_PEEK) <= 0;
}

static bool ls_send_all(lsSocket_t s, void const *data, size_t size, atomic_bool const *stop) {
    char const *p = data;
    while (size) {
        if (atomic_load(stop) || !ls_wait_write(s, LS_DATA_MS, stop)) return false;
        int const n = (int)send(s, p, (int)MIN(size, (size_t)LS_BLOCK), LS_SEND_FLAGS);
        if (n <= 0) return false;
        p += n, size -= (size_t)n;
    }
    return true;
}

/* Fill conn's buffer with more bytes within `ms`; false on a timeout, an error, the far side closing or `stop`. */
static bool ls_fill(lsConn_t *conn, uint32_t ms, atomic_bool const *stop) {
    if (conn->pos == conn->len) conn->pos = conn->len = 0;
    if (conn->pos) memmove(conn->buf, conn->buf + conn->pos, conn->len - conn->pos), conn->len -= conn->pos, conn->pos = 0;
    if (conn->len == sizeof(conn->buf)) return false;
    for (uint32_t waited = 0; waited < ms; waited += LS_POLL_MS) {
        if (stop && atomic_load(stop)) return false;
        if (!ls_wait(conn->sock, false, MIN((uint32_t)LS_POLL_MS, ms - waited))) continue;
        int const n = (int)recv(conn->sock, conn->buf + conn->len, (int)(sizeof(conn->buf) - conn->len), 0);
        if (n <= 0) return false;
        conn->len += (uint32_t)n;
        return true;
    }
    return false;
}

/* The next line without its '\n', within `ms` of silence. */
static bool ls_read_line(lsConn_t *conn, string_t out, size_t size, uint32_t ms, atomic_bool const *stop) {
    for (;;) {
        char const *start = conn->buf + conn->pos, *nl = memchr(start, '\n', conn->len - conn->pos);
        if (nl) {
            size_t const n = (size_t)(nl - start);
            if (n >= size) return false;
            memcpy(out, start, n), out[n] = '\0';
            conn->pos += (uint32_t)n + 1;
            return true;
        }
        if (conn->len - conn->pos >= LS_MAX_LINE || !ls_fill(conn, ms, stop)) return false;
    }
}

static bool ls_send_line(lsSocket_t s, atomic_bool const *stop, char const *format, ...) {
    char line[LS_MAX_LINE];
    va_list args;
    va_start(args, format);
    int const n = vsnprintf(line, sizeof(line) - 1, format, args);
    va_end(args);
    if (n <= 0 || n >= (int)sizeof(line) - 1) return false;
    line[n] = '\n';
    return ls_send_all(s, line, (size_t)n + 1, stop);
}

static void ls_hex(uint8_t const sha[32], char out[65]) {
    FOR_LOOP(i, 32) snprintf(out + i * 2, 3, "%02x", sha[i]);
}

/* ------------------------------------------------------------------------------------------------ the host */

static struct {
    lsSocket_t udp, tcp;
    SDL_Thread *thread;
    SDL_mutex *lock;
    atomic_bool stop, active;
    _Atomic uint64_t sent;
    lanShareSelf_t self;
    PATHSTR install;
    char desc[LS_DESC_SIZE], allowed[1024], to[LS_NAME_SIZE];
    lsFile_t *files;
    uint32_t count;
    uint64_t size;
    bool hashed;
    bool pending;           /* request waits for LS_HostAnswer; guarded by lock */
    int answer;             /* -1 none yet, 0 declined, 1 allowed; guarded by lock */
    lanShareRequest_t request;
} ls_host = { .udp = LS_NO_SOCKET, .tcp = LS_NO_SOCKET };

static bool ls_join(string_t out, cstring_t a, cstring_t b) {
    int const n = snprintf(out, MAX_PATHLEN, "%s%s%s", a, *a && *b ? "/" : "", b);
    return n > 0 && n < MAX_PATHLEN;
}

/* Every file the install shares, `rel` the folder walked (empty for the install itself). */
static void ls_list(cstring_t rel) {
    PATHSTR dir, sub, full;
    struct stat st;
    DIR *d = ls_join(dir, ls_host.install, rel) ? opendir(dir) : NULL;
    for (struct dirent *e; d && (e = readdir(d));) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..") || !ls_join(sub, rel, e->d_name) ||
            !ls_join(full, ls_host.install, sub) || stat(full, &st)) continue;
        if (S_ISDIR(st.st_mode)) {
            PATHSTR probe;
            if (*rel || (ls_join(probe, sub, "x") && WC3Data_IsShareable(probe))) ls_list(sub);
            continue;
        }
        if (!S_ISREG(st.st_mode) || !WC3Data_IsShareable(sub)) continue;
        /* A receiver refuses the whole manifest for one path it does not take, so such a file stays behind alone. */
        if (!LS_SafePath(sub, full, sizeof(full)) || strcmp(sub, full) || strlen(sub) > LS_MAX_REL) {
            fprintf(stderr, "LAN share: the name of %s cannot be sent; it stays behind\n", sub);
            continue;
        }
        if (ls_host.count >= LS_MAX_FILES) {
            fprintf(stderr, "LAN share: more than %d files to share; %s and the rest stay behind\n", LS_MAX_FILES, sub);
            break;
        }
        if (!(ls_host.count & 63)) ls_host.files = realloc(ls_host.files, (ls_host.count + 64) * sizeof(lsFile_t));
        ls_host.files[ls_host.count++] = (lsFile_t){ .size = (uint64_t)st.st_size };
        strlcpy(ls_host.files[ls_host.count - 1].rel, sub, sizeof(PATHSTR));
        ls_host.size += (uint64_t)st.st_size;
    }
    if (d) closedir(d);
}

static bool ls_hash_all(void) {
    PATHSTR full;
    FOR_LOOP(i, ls_host.count) {
        uint64_t size = 0;
        bool const ok = ls_join(full, ls_host.install, ls_host.files[i].rel) &&
                        UPD_Sha256FileUntil(full, ls_host.files[i].sha, &size, &ls_host.stop) &&
                        size == ls_host.files[i].size;
        if (atomic_load(&ls_host.stop)) return false;
        if (!ok) {
            fprintf(stderr, "LAN share: %s changed or cannot be read; sharing stops\n", ls_host.files[i].rel);
            return false;
        }
    }
    return ls_host.hashed = true;
}

/* Whether `id` is one the host's player always allows; LS_HostAnswer adds to the list while the worker reads it. */
static bool ls_allowed(cstring_t id) {
    size_t const n = strlen(id);
    bool found = false;
    SDL_LockMutex(ls_host.lock);
    for (cstring_t p = ls_host.allowed; !found && (p = strstr(p, id)); p += n)
        found = (p == ls_host.allowed || p[-1] == ' ') && (!p[n] || p[n] == ' ');
    SDL_UnlockMutex(ls_host.lock);
    return found;
}

/* The host's player's answer to `request`, or false after LS_ASK_MS, a stop or the receiver hanging up: its player
 * cancelled, so the question goes too. */
static bool ls_ask(lsSocket_t s, lanShareRequest_t const *request) {
    int answer = -1;
    if (ls_allowed(request->id)) return true;
    SDL_LockMutex(ls_host.lock);
    ls_host.request = *request, ls_host.answer = -1, ls_host.pending = true;
    SDL_UnlockMutex(ls_host.lock);
    for (uint32_t waited = 0; answer < 0 && waited < LS_ASK_MS && !atomic_load(&ls_host.stop) && !ls_closed(s); waited += 50) {
        SDL_Delay(50);
        SDL_LockMutex(ls_host.lock);
        answer = ls_host.answer;
        SDL_UnlockMutex(ls_host.lock);
    }
    SDL_LockMutex(ls_host.lock);
    ls_host.pending = false;
    SDL_UnlockMutex(ls_host.lock);
    return answer == 1;
}

/* Send one file from `offset` to its end. */
static bool ls_serve_file(lsSocket_t s, lsFile_t const *file, uint64_t offset) {
    PATHSTR full;
    char block[LS_BLOCK];
    FILE *f = ls_join(full, ls_host.install, file->rel) ? fopen(full, "rb") : NULL;
    bool ok = f && offset <= file->size && !ls_seek(f, offset) &&
              ls_send_line(s, &ls_host.stop, "data %llu", (unsigned long long)(file->size - offset));
    for (uint64_t left = file->size - MIN(offset, file->size); ok && left;) {
        size_t const n = fread(block, 1, (size_t)MIN(left, (uint64_t)sizeof(block)), f);
        ok = n && ls_send_all(s, block, n, &ls_host.stop);
        left -= n, atomic_fetch_add(&ls_host.sent, n);
    }
    if (f) fclose(f);
    return ok;
}

/* One receiver, from its hello to its last request. */
static void ls_serve(lsSocket_t s, uint32_t addr) {
    static lsConn_t conn;
    char line[LS_MAX_LINE], hex[65];
    lanShareRequest_t request = { .addr = addr };
    int protocol, used = 0;
    unsigned index;
    unsigned long long offset;
    conn = (lsConn_t){ .sock = s };
    if (!ls_read_line(&conn, line, sizeof(line), LS_HELLO_MS, &ls_host.stop) ||
        sscanf(line, "hello %d %16[0-9a-f]%n", &protocol, request.id, &used) != 2 || line[used] ||
        protocol != LS_PROTOCOL || !ls_read_line(&conn, line, sizeof(line), LS_HELLO_MS, &ls_host.stop)) return;
    ls_clean(request.name, sizeof(request.name), line);
    if (!ls_ask(s, &request)) {
        ls_send_line(s, &ls_host.stop, "declined");
        return;
    }
    SDL_LockMutex(ls_host.lock);
    strlcpy(ls_host.to, request.name, sizeof(ls_host.to));
    SDL_UnlockMutex(ls_host.lock);
    atomic_store(&ls_host.sent, 0), atomic_store(&ls_host.active, true);
    /* "allowed" goes out before the hashes: a whole install takes seconds, and the receiver would still ask its player
     * to answer the request. */
    bool ok = ls_send_line(s, &ls_host.stop, "allowed") && (ls_host.hashed || ls_hash_all()) &&
              ls_send_line(s, &ls_host.stop, "manifest %u", ls_host.count);
    FOR_LOOP(i, ok ? ls_host.count : 0) {
        ls_hex(ls_host.files[i].sha, hex);
        ok = ls_send_line(s, &ls_host.stop, "%llu %s %s", (unsigned long long)ls_host.files[i].size, hex,
                          ls_host.files[i].rel);
        if (!ok) break;
    }
    ok = ok && ls_send_line(s, &ls_host.stop, "end");
    while (ok && ls_read_line(&conn, line, sizeof(line), LS_IDLE_MS, &ls_host.stop) &&
           sscanf(line, "get %u %llu", &index, &offset) == 2 && index < ls_host.count)
        ok = ls_serve_file(s, &ls_host.files[index], offset);
    atomic_store(&ls_host.active, false);
}

static int SDLCALL ls_host_main(void *data) {
    (void)data;
    while (!atomic_load(&ls_host.stop)) {
        struct sockaddr_in from;
        socklen_t len = sizeof(from);
        if (!ls_wait(ls_host.tcp, false, LS_POLL_MS)) continue;
        lsSocket_t const s = accept(ls_host.tcp, (struct sockaddr *)&from, &len);
        if (s == LS_NO_SOCKET) continue;
        ls_prepare(s);
        if (LS_LocalAddress(from.sin_addr.s_addr)) ls_serve(s, from.sin_addr.s_addr);
        ls_close(s);
    }
    return 0;
}

bool LS_HostStart(lanShareSelf_t const *self, cstring_t install, cstring_t desc, cstring_t allowed, uint16_t port) {
    LS_HostStop();
    ls_host.self = *self;
    strlcpy(ls_host.install, install, sizeof(ls_host.install));
    strlcpy(ls_host.desc, desc, sizeof(ls_host.desc));
    strlcpy(ls_host.allowed, allowed ? allowed : "", sizeof(ls_host.allowed));
    ls_host.count = 0, ls_host.size = 0, ls_host.hashed = false;
    ls_list("");
    if (!ls_host.count) return fprintf(stderr, "LAN share: %s has no files to share\n", install), false;
    if ((ls_host.udp = ls_open(SOCK_DGRAM, port)) == LS_NO_SOCKET || (ls_host.tcp = ls_open(SOCK_STREAM, port)) == LS_NO_SOCKET)
        return LS_HostStop(), false;
    if (!ls_host.lock) ls_host.lock = SDL_CreateMutex();
    atomic_store(&ls_host.stop, false);
    if (!ls_host.lock || !(ls_host.thread = SDL_CreateThread(ls_host_main, "lan-share-host", NULL)))
        return fprintf(stderr, "LAN share: no thread: %s\n", SDL_GetError()), LS_HostStop(), false;
    fprintf(stderr, "LAN share: sharing %u files (%llu bytes) of %s on port %u\n", ls_host.count,
            (unsigned long long)ls_host.size, install, (unsigned)port);
    return true;
}

void LS_HostStop(void) {
    atomic_store(&ls_host.stop, true);
    if (ls_host.thread) SDL_WaitThread(ls_host.thread, NULL), ls_host.thread = NULL;
    if (ls_host.udp != LS_NO_SOCKET) ls_close(ls_host.udp), ls_host.udp = LS_NO_SOCKET;
    if (ls_host.tcp != LS_NO_SOCKET) ls_close(ls_host.tcp), ls_host.tcp = LS_NO_SOCKET;
    free(ls_host.files), ls_host.files = NULL, ls_host.count = 0;
    atomic_store(&ls_host.active, false);
    ls_host.pending = false;
}

bool LS_HostRunning(void) { return ls_host.thread != NULL; }

void LS_HostFrame(void) {
    char packet[LS_MAX_LINE], answer[LS_MAX_LINE];
    struct sockaddr_in from;
    socklen_t len = sizeof(from);
    int n, protocol, used = 0;
    if (ls_host.udp == LS_NO_SOCKET) return;
    uint32_t const size = LS_FormatAnswer(&ls_host.self, ls_host.desc, ls_host.size, answer, sizeof(answer));
    while ((n = (int)recvfrom(ls_host.udp, packet, sizeof(packet) - 1, 0, (struct sockaddr *)&from, &len)) > 0) {
        packet[n] = '\0', used = 0;
        if (size && LS_LocalAddress(from.sin_addr.s_addr) && sscanf(packet, "owwshare? %d%n", &protocol, &used) == 1 &&
            protocol == LS_PROTOCOL)
            sendto(ls_host.udp, answer, (int)size, 0, (struct sockaddr *)&from, len);
        len = sizeof(from);
    }
}

bool LS_HostPending(lanShareRequest_t *out) {
    bool pending;
    if (!ls_host.lock) return false;
    SDL_LockMutex(ls_host.lock);
    pending = ls_host.pending && ls_host.answer < 0;
    if (pending) *out = ls_host.request;
    SDL_UnlockMutex(ls_host.lock);
    return pending;
}

bool LS_HostAnswer(lanShareRequest_t const *request, bool allow, bool always) {
    size_t const used = strlen(ls_host.allowed);
    if (!ls_host.lock) return false;
    SDL_LockMutex(ls_host.lock);
    bool const same = ls_host.pending && ls_host.request.addr == request->addr && !strcmp(ls_host.request.id, request->id);
    if (same) ls_host.answer = allow;
    if (same && allow && always && used + LS_ID_SIZE + 1 < sizeof(ls_host.allowed))
        snprintf(ls_host.allowed + used, sizeof(ls_host.allowed) - used, "%s%s", used ? " " : "", ls_host.request.id);
    SDL_UnlockMutex(ls_host.lock);
    return same;
}

void LS_ComputerName(string_t out, size_t size) {
    char name[256] = "";
    ls_startup();
    if (gethostname(name, sizeof(name) - 1)) name[0] = '\0';
    name[strcspn(name, ".")] = '\0'; /* "desktop.fritz.box" shows as "desktop" */
    ls_clean(out, size, name[0] ? name : "Computer");
}

void LS_HostStatus(lanShareHostStatus_t *out) {
    *out = (lanShareHostStatus_t){ .active = atomic_load(&ls_host.active), .sent = atomic_load(&ls_host.sent),
                                   .total = ls_host.size };
    if (!ls_host.lock) return;
    SDL_LockMutex(ls_host.lock);
    strlcpy(out->to, ls_host.to, sizeof(out->to));
    SDL_UnlockMutex(ls_host.lock);
}

/* ------------------------------------------------------------------------------------------------ the search */

#define LS_MAX_PEERS 16 // hosts one search lists; a home network has a handful

static struct {
    lsSocket_t udp;
    uint32_t last, now, count;
    lanSharePeer_t peers[LS_MAX_PEERS];
} ls_search = { .udp = LS_NO_SOCKET };

static void ls_search_keep(lanSharePeer_t const *peer) {
    uint32_t slot = ls_search.count;
    FOR_LOOP(i, ls_search.count)
        if (!strcmp(ls_search.peers[i].id, peer->id)) slot = i;
    if (slot == LS_MAX_PEERS) return;
    ls_search.peers[slot] = *peer;
    if (slot == ls_search.count) ls_search.count++;
}

/* Search the networks' broadcast addresses, and this computer for a second Open Work Work on another account. */
void LS_Search(lanShareSelf_t const *self, uint16_t port, uint32_t now) {
    char packet[LS_MAX_LINE];
    struct sockaddr_in from, to = { .sin_family = AF_INET, .sin_port = htons(port) };
    socklen_t len = sizeof(from);
    uint32_t targets[NET_MAX_INTERFACES + 1];
    char own[LS_ID_SIZE];
    int n;
    ls_shown_id(self->id, own);
    /* The system's folder picker stops the launcher's frames, and the hosts found before it had no search to answer:
     * the time it was open does not count against them. */
    if (now - ls_search.now > LS_SEARCH_MS)
        FOR_LOOP(i, ls_search.count) ls_search.peers[i].seen += now - ls_search.now;
    ls_search.now = now;
    if (ls_search.udp == LS_NO_SOCKET && (ls_search.udp = ls_open(SOCK_DGRAM, 0)) == LS_NO_SOCKET) return;
    if (!ls_search.last || now - ls_search.last >= LS_SEARCH_MS) {
        uint32_t const count = NET_BroadcastTargets(targets, NET_MAX_INTERFACES);
        int const size = snprintf(packet, sizeof(packet), "owwshare? %d\n", LS_PROTOCOL);
        targets[count] = htonl(INADDR_LOOPBACK);
        FOR_LOOP(i, count + 1) {
            to.sin_addr.s_addr = targets[i];
            sendto(ls_search.udp, packet, size, 0, (struct sockaddr *)&to, sizeof(to));
        }
        ls_search.last = now ? now : 1;
    }
    while ((n = (int)recvfrom(ls_search.udp, packet, sizeof(packet) - 1, 0, (struct sockaddr *)&from, &len)) > 0) {
        lanSharePeer_t peer;
        packet[n] = '\0';
        if (LS_LocalAddress(from.sin_addr.s_addr) && LS_ParseAnswer(packet, &peer) && strcmp(peer.id, own)) {
            peer.addr = from.sin_addr.s_addr, peer.port = port, peer.seen = now;
            ls_search_keep(&peer);
        }
        len = sizeof(from);
    }
}

void LS_SearchStop(void) {
    if (ls_search.udp != LS_NO_SOCKET) ls_close(ls_search.udp);
    ls_search.udp = LS_NO_SOCKET, ls_search.last = ls_search.count = 0;
}

uint32_t LS_Peers(lanSharePeer_t *out, uint32_t max) {
    uint32_t n = 0;
    FOR_LOOP(i, ls_search.count)
        if (ls_search.now - ls_search.peers[i].seen < LS_PEER_MS && n < max) out[n++] = ls_search.peers[i];
    return n;
}

/* ------------------------------------------------------------------------------------------------ the copy */

static struct {
    SDL_Thread *thread;
    SDL_mutex *lock;
    atomic_bool stop;
    _Atomic uint64_t done;
    lanShareCopyStatus_t status; /* guarded by lock, done apart */
    lanShareSelf_t self;
    lanSharePeer_t peer;
    PATHSTR dest;
    lsFile_t *files;
    uint32_t count;
} ls_copy;

static void ls_copy_set(lanShareCopyState_t state, cstring_t file, cstring_t error) {
    SDL_LockMutex(ls_copy.lock);
    ls_copy.status.state = state;
    if (file) strlcpy(ls_copy.status.file, file, sizeof(ls_copy.status.file));
    if (error) strlcpy(ls_copy.status.error, error, sizeof(ls_copy.status.error));
    SDL_UnlockMutex(ls_copy.lock);
}

/* The copy stops and says why, unless the player cancelled it. Formats in its own buffer: va's is not the thread's. */
static bool ls_copy_fail(char const *format, ...) {
    char error[sizeof(ls_copy.status.error)];
    va_list args;
    va_start(args, format);
    vsnprintf(error, sizeof(error), format, args);
    va_end(args);
    if (!atomic_load(&ls_copy.stop)) ls_copy_set(LSC_FAILED, NULL, error);
    return false;
}

/* Bytes free on the disk of `dir`; UINT64_MAX when the system does not say. */
static uint64_t ls_free_bytes(cstring_t dir) {
#ifdef _WIN32
    ULARGE_INTEGER avail;
    return GetDiskFreeSpaceExA(dir, &avail, NULL, NULL) ? avail.QuadPart : UINT64_MAX;
#else
    struct statvfs st;
    return statvfs(dir, &st) ? UINT64_MAX : (uint64_t)st.f_bavail * st.f_frsize;
#endif
}

static uint64_t ls_file_size(cstring_t path) {
    struct stat st;
    return stat(path, &st) || !S_ISREG(st.st_mode) ? UINT64_MAX : (uint64_t)st.st_size;
}

/* The manifest, after the host's player allowed the copy; each path checked before anything is written. */
static bool ls_read_manifest(lsConn_t *conn) {
    char line[LS_MAX_LINE], hex[65];
    unsigned count;
    unsigned long long size;
    if (!ls_read_line(conn, line, sizeof(line), LS_MANIFEST_MS, &ls_copy.stop)) return ls_copy_fail("The other computer did not answer.");
    if (!strcmp(line, "declined")) return ls_copy_set(LSC_DECLINED, NULL, NULL), false;
    if (!strcmp(line, "allowed")) {
        ls_copy_set(LSC_CHECKING, NULL, NULL);
        if (!ls_read_line(conn, line, sizeof(line), LS_MANIFEST_MS, &ls_copy.stop))
            return ls_copy_fail("The other computer stopped sharing.");
    }
    if (sscanf(line, "manifest %u", &count) != 1 || !count || count > LS_MAX_FILES)
        return ls_copy_fail("The other computer sent no list of files.");
    ls_copy.files = calloc(count, sizeof(lsFile_t)), ls_copy.count = count;
    FOR_LOOP(i, count) {
        lsFile_t *file = ls_copy.files + i;
        int used = 0;
        if (!ls_read_line(conn, line, sizeof(line), LS_DATA_MS, &ls_copy.stop) ||
            sscanf(line, "%llu %64[0-9a-f] %n", &size, hex, &used) != 2 || strlen(hex) != 64 ||
            !LS_SafePath(line + used, file->rel, sizeof(file->rel)))
            return ls_copy_fail("The other computer sent a file this launcher does not take.");
        file->size = size;
        FOR_LOOP(k, 32) sscanf(hex + k * 2, "%2hhx", &file->sha[k]);
    }
    return ls_read_line(conn, line, sizeof(line), LS_DATA_MS, &ls_copy.stop) && !strcmp(line, "end") ? true :
           ls_copy_fail("The other computer's list of files ended early.");
}

/* Whether the file at `path` is `file` whole: its size and SHA-256. False too when the copy stops meanwhile, which says
 * nothing about the file. */
static bool ls_same(cstring_t path, lsFile_t const *file) {
    uint8_t sha[32];
    uint64_t size = 0;
    return ls_file_size(path) == file->size && UPD_Sha256FileUntil(path, sha, &size, &ls_copy.stop) &&
           size == file->size && !memcmp(sha, file->sha, sizeof(sha));
}

/* Fetch one file into <path>.part from where a cut copy stopped, check it and give it its name. */
static bool ls_fetch(lsConn_t *conn, uint32_t index, cstring_t path) {
    lsFile_t const *file = ls_copy.files + index;
    char line[LS_MAX_LINE], part[MAX_PATHLEN + 8];
    unsigned long long length;
    uint64_t offset = 0;
    FOR_LOOP(attempt, 2) {
        snprintf(part, sizeof(part), "%s.part", path);
        offset = attempt ? 0 : ls_file_size(part);
        if (offset == UINT64_MAX || offset > file->size) offset = 0;
        FILE *f = fopen(part, offset ? "ab" : "wb");
        if (!f) return ls_copy_fail("Cannot write %s.", part);
        atomic_fetch_add(&ls_copy.done, offset);
        bool ok = ls_send_line(conn->sock, &ls_copy.stop, "get %u %llu", index, (unsigned long long)offset) &&
                  ls_read_line(conn, line, sizeof(line), LS_DATA_MS, &ls_copy.stop) &&
                  sscanf(line, "data %llu", &length) == 1 && length == file->size - offset;
        for (uint64_t left = ok ? length : 0; ok && left;) {
            if (conn->pos == conn->len && !ls_fill(conn, LS_DATA_MS, &ls_copy.stop)) ok = false;
            uint32_t const n = ok ? (uint32_t)MIN(left, (uint64_t)(conn->len - conn->pos)) : 0;
            if (ok && fwrite(conn->buf + conn->pos, 1, n, f) != n) {
                fclose(f);
                return ls_copy_fail("Cannot write %s: is the disk full?", part);
            }
            conn->pos += n, left -= n, atomic_fetch_add(&ls_copy.done, n);
        }
        if (fclose(f) || !ok) return ls_copy_fail("The copy of %s broke off.", file->rel);
        if (ls_same(part, file)) return rename(part, path) ? ls_copy_fail("Cannot name %s.", path) : true;
        if (atomic_load(&ls_copy.stop)) return false; /* the piece stays: Copy Again checks it and goes on */
        atomic_fetch_sub(&ls_copy.done, file->size);
        remove(part); /* a wrong byte: fetched once more from the start, then the copy stops */
    }
    return ls_copy_fail("%s arrived damaged twice.", file->rel);
}

static int SDLCALL ls_copy_main(void *data) {
    static lsConn_t conn;
    struct sockaddr_in to = { .sin_family = AF_INET, .sin_port = htons(ls_copy.peer.port),
                              .sin_addr.s_addr = ls_copy.peer.addr };
    PATHSTR path;
    uint64_t need = 0, total = 0;
    (void)data;
    ls_startup();
    conn = (lsConn_t){ .sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP) };
    if (conn.sock == LS_NO_SOCKET) return ls_copy_fail("No network socket."), 0;
    ls_prepare(conn.sock);
    connect(conn.sock, (struct sockaddr *)&to, sizeof(to));
    int error = 1;
    socklen_t error_size = sizeof(error);
    bool ok = ls_wait_write(conn.sock, LS_CONNECT_MS, &ls_copy.stop) &&
              !getsockopt(conn.sock, SOL_SOCKET, SO_ERROR, (char *)&error, &error_size) && !error &&
              ls_send_line(conn.sock, &ls_copy.stop, "hello %d %s\n%s", LS_PROTOCOL, ls_copy.self.id, ls_copy.self.name);
    if (ok) ls_copy_set(LSC_WAITING, NULL, NULL), ok = ls_read_manifest(&conn);
    else ls_copy_fail("%s did not take the connection.", ls_copy.peer.name);
    FOR_LOOP(i, ok ? ls_copy.count : 0) {
        uint64_t const have = ls_join(path, ls_copy.dest, ls_copy.files[i].rel) ? ls_file_size(path) : UINT64_MAX;
        total += ls_copy.files[i].size, need += have == ls_copy.files[i].size ? 0 : ls_copy.files[i].size;
    }
    SDL_LockMutex(ls_copy.lock);
    ls_copy.status.total = ok ? total : ls_copy.status.total;
    SDL_UnlockMutex(ls_copy.lock);
    if (ok && ls_join(path, ls_copy.dest, "x")) UPD_MakeDirs(path);
    if (ok && need > ls_free_bytes(ls_copy.dest))
        ok = ls_copy_fail("Not enough free space: %.1f GB needed, %.1f GB free.", need / 1e9,
                          ls_free_bytes(ls_copy.dest) / 1e9);
    if (ok) ls_copy_set(LSC_COPYING, NULL, NULL);
    FOR_LOOP(i, ok ? ls_copy.count : 0) {
        if (!ls_join(path, ls_copy.dest, ls_copy.files[i].rel)) { ok = ls_copy_fail("The folder's path is too long."); break; }
        ls_copy_set(LSC_COPYING, ls_copy.files[i].rel, NULL);
        UPD_MakeDirs(path);
        if (ls_same(path, ls_copy.files + i)) { atomic_fetch_add(&ls_copy.done, ls_copy.files[i].size); continue; }
        /* A copy names a file only once it is whole and checked, so another file of that name is the player's own
         * (another patch's War3.mpq): it is never written over. */
        if (ls_file_size(path) != UINT64_MAX) {
            ok = ls_copy_fail("%s already has another %s. Choose another folder.", ls_copy.dest, ls_copy.files[i].rel);
            break;
        }
        if (!(ok = ls_fetch(&conn, i, path))) break;
    }
    ls_close(conn.sock);
    if (atomic_load(&ls_copy.stop)) ls_copy_set(LSC_CANCELLED, NULL, NULL);
    else if (ok) ls_copy_set(LSC_DONE, NULL, NULL);
    return 0;
}

bool LS_CopyStart(lanShareSelf_t const *self, lanSharePeer_t const *peer, cstring_t dest) {
    if (ls_copy.thread) return false;
    if (!ls_copy.lock && !(ls_copy.lock = SDL_CreateMutex())) return false;
    free(ls_copy.files), ls_copy.files = NULL, ls_copy.count = 0;
    ls_copy.self = *self, ls_copy.peer = *peer;
    strlcpy(ls_copy.dest, dest, sizeof(ls_copy.dest));
    ls_copy.status = (lanShareCopyStatus_t){ .state = LSC_CONNECTING, .total = peer->size };
    atomic_store(&ls_copy.done, 0), atomic_store(&ls_copy.stop, false);
    if (!(ls_copy.thread = SDL_CreateThread(ls_copy_main, "lan-share-copy", NULL))) {
        ls_copy.status.state = LSC_IDLE;
        return fprintf(stderr, "LAN share: no thread: %s\n", SDL_GetError()), false;
    }
    return true;
}

void LS_CopyStatus(lanShareCopyStatus_t *out) {
    if (!ls_copy.lock) return (void)(*out = (lanShareCopyStatus_t){ .state = LSC_IDLE });
    SDL_LockMutex(ls_copy.lock);
    *out = ls_copy.status;
    SDL_UnlockMutex(ls_copy.lock);
    out->done = atomic_load(&ls_copy.done);
}

void LS_CopyCancel(void) { atomic_store(&ls_copy.stop, true); }

/* The launcher closing: sharing and the search end, and a running copy stops and is waited for (LS_POLL_MS or one
 * block of a file); its .part files stay for the next copy to go on from. */
void LS_Shutdown(void) {
    LS_HostStop();
    LS_SearchStop();
    LS_CopyCancel();
    if (ls_copy.thread) SDL_WaitThread(ls_copy.thread, NULL), ls_copy.thread = NULL;
    free(ls_copy.files), ls_copy.files = NULL, ls_copy.count = 0;
    if (ls_copy.lock) ls_copy.status = (lanShareCopyStatus_t){ .state = LSC_IDLE };
}

void LS_CopyForget(void) {
    lanShareCopyStatus_t status;
    LS_CopyStatus(&status);
    if (status.state < LSC_DONE) return;
    if (ls_copy.thread) SDL_WaitThread(ls_copy.thread, NULL), ls_copy.thread = NULL;
    free(ls_copy.files), ls_copy.files = NULL, ls_copy.count = 0;
    SDL_LockMutex(ls_copy.lock);
    ls_copy.status = (lanShareCopyStatus_t){ .state = LSC_IDLE };
    SDL_UnlockMutex(ls_copy.lock);
}
