#ifndef wc3prepare_h
#define wc3prepare_h

#include "shared.h"
#include <stdio.h>

/* Headless setup step for RecompLauncher's `prepare` contract (docs/recomplauncher.md): verifies the player's
 * Warcraft III archives without opening a window, prepares <home>/Maps and <home>/saves, and records <home>/prepared.txt
 * so an update skips re-verification when the copy is unchanged. Prints UTF-8 `progress <0-1> <text>` lines and, on a
 * bad copy, `wrong-input game <reason>` to `out` (stdout in production). Returns 0 on success, 1 on failure. */
int WC3Prepare_Run(cstring_t data_dir, cstring_t home_dir, FILE *out);

/* Parse `-prepare` and `-data <folder>` (or `-data=<folder>`) from argv. Returns true when `-prepare` is present and
 * sets `*data_out` to the folder argument (or NULL when omitted). */
bool WC3Prepare_ParseArgs(int argc, cstring_t const *argv, cstring_t *data_out);

#endif
