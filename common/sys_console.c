/*
 * sys_console.c - the dedicated server's console: one line from stdin without blocking, read once per Main_Frame
 * (common/main.c). Moved out of main.c as it is, so the main loop's file stays under the size limit.
 */
#include "common.h"
#include <stdio.h>
#ifdef _WIN32
#include <conio.h>
#else
#include <sys/select.h>
#include <unistd.h>
#endif

/* Read a line from stdin for dedicated server console input.
 * Returns NULL if no input is available (non-blocking check). */
#ifndef __EMSCRIPTEN__
string_t Sys_ConsoleInput(void) {
    static char line[256];
    static char *pos = line;
    int ch;

    if (!Cvar_Integer("dedicated", 0)) {
        return NULL;
    }
    /* Non-blocking check: is there data on stdin? */
#ifdef _WIN32
    if (!_kbhit()) {
        return NULL;
    }
#else
    fd_set fds;
    struct timeval tv;
    FD_ZERO(&fds);
    FD_SET(STDIN_FILENO, &fds);
    tv.tv_sec = 0;
    tv.tv_usec = 0;
    if (select(STDIN_FILENO + 1, &fds, NULL, NULL, &tv) <= 0) {
        return NULL;
    }
#endif
    while (1) {
        ch = fgetc(stdin);
        if (ch == EOF) {
            pos = line;
            return NULL;
        }
        if (ch == '\n') {
            *pos = '\0';
            pos = line;
            return line;
        }
        if (pos < line + sizeof(line) - 1) {
            *pos++ = (char)ch;
        }
    }
}
#endif /* !__EMSCRIPTEN__ */
