/*
 * cl_http.h — HTTPS for the updater, map browser and optional statistics: libcurl on
 * Linux, WinHTTP on Windows, every redirect checked against the request's allowed hosts. Called on their threads,
 * never on the main thread; both may run at once.
 */
#ifndef cl_http_h
#define cl_http_h

#include <SDL2/SDL_atomic.h>
#include <stdio.h>

#include "common/update.h"

/* GET responses go to file when set, else into buf. A JSON POST discards the response and refuses redirects. */
typedef struct {
    FILE *file;
    char *buf;
    size_t len, cap;
    uint64_t total;          /* the body's announced size, 0 until known */
    uint32_t connect_s;      /* seconds to reach the host */
    uint32_t total_s;        /* seconds for the whole request; 0 for none (a download) */
    uint32_t stall_s;        /* seconds without a byte before giving up */
    SDL_atomic_t *cancel;    /* set: give up (the game is ending) */
    void (*progress)(uint64_t got, uint64_t total, void *user);
    void *user;
    bool (*allowed)(cstring_t url); /* the hosts this request and its redirects may reach; NULL: UPD_UrlAllowed */
    cstring_t json;
    cstring_t agent;         /* User-Agent; NULL: HTTP_USER_AGENT */
} httpRequest_t;

/* What a request says it is: the project and where to find it, so a site's operator can reach us. Only the usage
 * statistics name another (client/cl_statistics.c). */
#define HTTP_USER_AGENT "OpenWorkWork/" BZ_VERSION " (+https://github.com/" UPD_REPO ")"

/* Next bounded poll slice (ms) for an async wait subject to an optional total hop budget (rem_ms) and per-operation
 * timeout (op_ms), capped at poll_ms so cancellation is observed promptly. Sets *timed_out when either budget expires. */
static inline uint32_t HTTP_WaitBudgetMs(uint32_t elapsed_ms, uint32_t rem_ms, uint32_t op_elapsed_ms,
                                         uint32_t op_ms, uint32_t poll_ms, bool *timed_out) {
    uint32_t left = poll_ms;
    *timed_out = false;
    if (rem_ms) {
        if (elapsed_ms >= rem_ms) return *timed_out = true, 0u;
        if (rem_ms - elapsed_ms < left) left = rem_ms - elapsed_ms;
    }
    if (op_ms) {
        if (op_elapsed_ms >= op_ms) return *timed_out = true, 0u;
        if (op_ms - op_elapsed_ms < left) left = op_ms - op_elapsed_ms;
    }
    return left;
}

bool HTTP_Available(void);
bool HTTP_Get(cstring_t url, httpRequest_t *req, string_t err, size_t errsz);
bool HTTP_PostJSON(cstring_t url, httpRequest_t *req, char err[256]);

#endif
