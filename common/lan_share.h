/*
 * lan_share.h - one launcher copies the game files from another on the local network (docs/launcher-lan-share.md).
 *
 * A launcher with sharing on (the host) answers a UDP search on LS_PORT and serves its install over TCP on the same
 * port, one receiver at a time, after its player allowed it. A launcher without files (the receiver) searches from
 * the install chooser and copies into a folder of its own, resuming where a cut copy stopped and checking each file's
 * SHA-256 against the host's manifest. Both sides run their socket and disk work on a worker thread; the launcher's
 * frame only polls. The launcher's own protocol, apart from the game's: BZ_PROTOCOL_VERSION does not change.
 * Engine code: the files a host offers come from the install check (WC3Data_IsShareable).
 */
#ifndef lan_share_h
#define lan_share_h

#include "common/shared.h"

#define LS_PORT       27912 // UDP search and TCP transfer port; the launcher's own (owner decision 2026-12-22)
#define LS_PROTOCOL   1     // version of the share protocol; a search answer or hello of another version is ignored
#define LS_SEARCH_MS  2000  // ms between a receiver's searches while its chooser is open
#define LS_PEER_MS    6000  // ms a host stays listed after its last answer: three searches missed
#define LS_ASK_MS     60000 // ms a host waits for its player's Allow before it declines the request
#define LS_MAX_FILES  4096  // files in one manifest; a measured 1.29.2 install shares 202
#define LS_MAX_LINE   600   // bytes of one protocol line: a manifest line is size, hash and a MAX_PATHLEN path
#define LS_NAME_SIZE  64    // bytes of a computer's name as shown, NUL included
#define LS_DESC_SIZE  128   // bytes of an install's description, NUL included
#define LS_ID_SIZE    17    // bytes of a launcher's id: 16 hex digits, NUL included

/* A host a receiver's search found. addr is IPv4 in network byte order. */
typedef struct {
    uint32_t addr;
    uint16_t port;
    uint64_t size;           /* bytes of the files it shares */
    uint32_t seen;           /* ms (LS_Search's clock) of its last answer */
    char id[LS_ID_SIZE];     /* the id its answers show, not its own (ls_shown_id) */
    char name[LS_NAME_SIZE];
    char desc[LS_DESC_SIZE];
} lanSharePeer_t;

/* What a host's player is asked: a receiver that is not always allowed wants the files. */
typedef struct {
    uint32_t addr;
    char id[LS_ID_SIZE];
    char name[LS_NAME_SIZE];
} lanShareRequest_t;

/* A host's copy in progress, for its page's status line. */
typedef struct {
    bool active;             /* from the player's Allow; sent stays 0 while the host hashes its files */
    uint64_t sent, total;    /* bytes */
    char to[LS_NAME_SIZE];
} lanShareHostStatus_t;

typedef enum {
    LSC_IDLE,
    LSC_CONNECTING,
    LSC_WAITING,     /* the host's player has not answered yet */
    LSC_CHECKING,    /* allowed; the host hashes its files, some seconds the first time */
    LSC_COPYING,
    LSC_DONE,        /* every file is in and its hash matched */
    LSC_DECLINED,
    LSC_FAILED,      /* error says why */
    LSC_CANCELLED,
} lanShareCopyState_t;

/* A receiver's copy, for the chooser's progress. */
typedef struct {
    lanShareCopyState_t state;
    uint64_t done, total;    /* bytes, the files already there included */
    char file[MAX_PATHLEN];  /* the file it is on */
    char error[256];
} lanShareCopyStatus_t;

/* This launcher as hosts and receivers know it: its id (cl_share_id) and computer name. */
typedef struct {
    char id[LS_ID_SIZE];
    char name[LS_NAME_SIZE];
} lanShareSelf_t;

/* The host: share `install` (described as `desc`) on `port`, answering searches and requests until LS_HostStop.
 * `allowed` holds the ids of receivers its player always allows, separated by spaces. False when a socket would not
 * open (the port in use); the launcher then says sharing is off. */
bool LS_HostStart(lanShareSelf_t const *self, cstring_t install, cstring_t desc, cstring_t allowed, uint16_t port);
void LS_HostStop(void);
bool LS_HostRunning(void);
void LS_HostFrame(void);                        /* each frame: answers searches */
bool LS_HostPending(lanShareRequest_t *out);    /* a request its player has to answer */
/* Its player's answer to `request`, the one they saw: false, and nothing answered, when another waits by now. always:
 * the requester's id joins `allowed` while the host runs. */
bool LS_HostAnswer(lanShareRequest_t const *request, bool allow, bool always);
void LS_HostStatus(lanShareHostStatus_t *out);
void LS_ComputerName(string_t out, size_t size); /* this computer's network name, as the other launchers show it */

/* The receiver: search every LS_SEARCH_MS while called (now in ms), keeping the hosts that answered within
 * LS_PEER_MS. LS_SearchStop closes the socket once the chooser closes. */
void LS_Search(lanShareSelf_t const *self, uint16_t port, uint32_t now);
void LS_SearchStop(void);
uint32_t LS_Peers(lanSharePeer_t *out, uint32_t max);

/* Copy `peer`'s files into `dest`, on a worker thread. False when a copy runs already or the thread would not start. */
bool LS_CopyStart(lanShareSelf_t const *self, lanSharePeer_t const *peer, cstring_t dest);
void LS_CopyStatus(lanShareCopyStatus_t *out);
void LS_CopyCancel(void);
void LS_CopyForget(void);                       /* after DONE, DECLINED, FAILED or CANCELLED: back to IDLE */
void LS_Shutdown(void);                         /* host, search and copy end; a running copy is waited for */

/* Pure helpers, tested on their own. */
bool LS_LocalAddress(uint32_t addr_be);         /* loopback, private or link-local IPv4 */
bool LS_SafePath(cstring_t rel, string_t out, size_t size); /* a manifest path a receiver writes; see lan_share.c */
bool LS_ParseAnswer(cstring_t text, lanSharePeer_t *out);
uint32_t LS_FormatAnswer(lanShareSelf_t const *self, cstring_t desc, uint64_t size, string_t out, size_t size_out);

#endif
