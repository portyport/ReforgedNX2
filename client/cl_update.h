/*
 * cl_update.h — the game's own updates (client/cl_update.c, docs/updates.md): the start's look and the launcher's
 * view of it (client/cl_launcher.c), and the two steps common/main.c takes: a staged release put in place before
 * anything is loaded, and the start again after the player's Restart.
 */
#ifndef cl_update_h
#define cl_update_h

#include "common/update.h"

/* Where the updater stands. */
typedef enum {
    UPDATE_NONE,        /* nothing to offer: not looked yet, looking, or this is the newest */
    UPDATE_AVAILABLE,   /* a newer release is out */
    UPDATE_DOWNLOADING, /* it is being downloaded and checked; percent says how far */
    UPDATE_READY,       /* it is staged and goes in place at the next start */
    UPDATE_FAILED,      /* the download, its check or the last start's install failed; error says why */
} updateState_t;

/* The updater as the launcher's update row shows it (CL_UpdateStatus), copied under the updater's lock. */
typedef struct {
    updateState_t state;
    uint32_t percent;  /* of the download, 0..100 */
    bool can_install;  /* this copy may replace its own files; why_not says why not */
    bool can_retry;    /* a failed update can be tried again: the release is known and the copy can install */
    bool can_look;     /* update_check would look now: a release build, or one reading OWW_UPDATE_FEED */
    bool looking;      /* a look for the newest release is under way */
    bool answered;     /* a look read update.json: current is the newest when nothing newer is offered */
    bool lan_differs;  /* the newer release's network protocol differs: LAN games need the same release */
    char version[32];  /* the newer release's X.Y.Z */
    char current[32];  /* this build's BZ_VERSION */
    char error[160];
    char why_not[96];
    char skipped[96];  /* why the start's look did not run (a dev build, cl_update_check 0, ...), else empty */
} updateStatus_t;

void CL_UpdateInit(void);
void CL_UpdateInitDeferred(void);
void CL_UpdateStartPending(void);
void CL_UpdateCancel(void);
void CL_UpdateShutdown(void);
void CL_UpdateStatus(updateStatus_t *out);
bool CL_UpdateNews(updNews_t *out, uint32_t *id);
bool CL_UpdateReadBundledNews(cstring_t base, updNews_t *out);
void CL_UpdateRestart(bool launcher); /* launcher: the new start shows it, whatever cl_launcher says (-launcher) */
void CL_UpdateStartup(string_t *argv);
void CL_UpdateRelaunchIfAsked(void);
#ifdef BZ_TESTS
/* The commands suite's copy (games/warcraft-3/commands.mk): a dev build never finds a newer release, so the launcher's
 * tests put the updater where a release build's look leaves it, installable into root, or back (UPDATE_NONE). */
void CL_UpdateTestState(updateState_t state, cstring_t version, cstring_t root);
bool CL_UpdateTestRestart(void); /* the launcher's Restart asked for a start again; UPDATE_NONE clears it */
#endif

#endif
