/*
 * cl_launcher_minimized.c - "Start the game directly" (cl_launcher 0): a plain start runs the game at once, and the
 * launcher stays minimized beside it (docs/first-run-setup.md#start-the-game-directly). What the game's own command
 * line is, and what the launcher does once that game ended and the player never opened it. Engine code: it names no
 * game rule.
 */
#include "client.h"
#include "client/cl_launcher.h"

/* The player asked for the game, not for a launcher to close after it, so it goes with the game. It comes up for a
 * failed update, a download that closing would stop, and once for each release: told is the one it came up for last,
 * so a player who closed it then is left alone until the next. A look under way is waited for: a game of a minute
 * must not outrun it. */
launcherAfterGame_t CL_LauncherAfterGame(updateStatus_t const *status, cstring_t told) {
    switch (status->state) {
    case UPDATE_FAILED: case UPDATE_DOWNLOADING: return LA_OPEN;
    case UPDATE_AVAILABLE: case UPDATE_READY: return strcmp(status->version, told) ? LA_OPEN : LA_CLOSE;
    default: return status->looking ? LA_WAIT : LA_CLOSE;
    }
}

/* The start's own words (argc, argv) after the launcher's for the game: +set, -config and the like reached the game while
 * this process became it. False when they do not fit. */
bool CL_LauncherGameArgs(launcherCommand_t *cmd, int argc, cstring_t *argv) {
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-tft") || !strcmp(argv[i], "-roc")) continue; /* the edition: the launcher's words name it */
        if (cmd->count == CL_MAX_ARGS) return false;
        cmd->args[cmd->count++] = argv[i];
    }
    return true;
}
