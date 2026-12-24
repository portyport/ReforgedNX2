#ifndef wc3data_h
#define wc3data_h

#include "shared.h"

/* Finding and checking the player's own Warcraft III files for the first-run setup (docs/first-run-setup.md). */

#define WC3DATA_MAX_FOUND 16

typedef struct {
    PATHSTR path;
    bool roc;          /* War3.mpq: Reign of Chaos plays */
    bool tft;          /* War3x.mpq too: The Frozen Throne plays */
    bool localized;    /* War3Local.mpq (and War3xLocal.mpq with TFT) present */
    bool reforged;     /* a Reforged (CASC) install without classic MPQs: plays when its storage is there */
    bool old_patch;    /* War3Patch.mpq: patch 1.27 or older (1.28+ folded it into the main archives) */
    bool too_old;      /* the version is older than 1.29: not playable, roc and tft are cleared (issue #460) */
    char version[32];  /* .build.info's ("1.29.2.9232-legacy-tft"), else Warcraft III.exe's ("1.29.2.9231"), else
                        * "1.27 or older" with War3Patch.mpq; empty when none of them says */
    char problem[200]; /* why it cannot play, or what is missing even though it can; empty when all is well */
    char where[40];    /* where it was found, for the setup list: "Battle.net", "Wine prefix", "SD card or USB" ... */
} wc3Data_t;

/* Inspect one folder. Returns true when it holds War3.mpq (so the game can start from it). `out` is filled either
 * way, so a Reforged folder or one without MPQs can be explained to the player. */
bool WC3Data_Probe(cstring_t dir, wc3Data_t *out);

/* Look in the usual install places for this OS (Battle.net, Wine/Lutris/Bottles/Heroic/Proton prefixes, removable
 * media, next to the executable). Fills `out` with playable folders first, then Reforged-only ones; returns the
 * count. Never scans whole disks. */
uint32_t WC3Data_Find(wc3Data_t *out, uint32_t max);

/* Outcome of checking a single MPQ archive header and length against disk size (common/wc3data.c). */
typedef enum { WC3_MPQ_OK, WC3_MPQ_MISSING, WC3_MPQ_NOT_MPQ, WC3_MPQ_TRUNCATED } wc3MpqState_t;

/* Check one archive in `dir` (matched case-insensitively) for an MPQ header and full on-disk length. */
wc3MpqState_t WC3Data_CheckMpq(cstring_t dir, cstring_t name, uint32_t *have_mb, uint32_t *want_mb);

/* The real path of one file in a Warcraft III folder, matched without regard to letter case ("War3.mpq" finds
 * "war3.mpq"). False when it is not there. */
bool WC3Data_ArchivePath(cstring_t dir, cstring_t name, string_t out, size_t out_size);

/* One line for the player about what a probed folder can run, e.g. "Reign of Chaos + The Frozen Throne (1.29.2)". */
void WC3Data_Describe(wc3Data_t const *data, string_t out, size_t out_size);

/* Whether a launcher shares one file of a Warcraft III folder with another on the local network
 * (docs/launcher-lan-share.md): `rel` is '/' separated inside the folder. The archives the check above reads,
 * .build.info for the version, and what is under Maps and Movies; executables, Battle.net's files and the rest stay. */
bool WC3Data_IsShareable(cstring_t rel);

#endif
