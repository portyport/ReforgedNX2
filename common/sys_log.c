/*
 * sys_log.c - stderr, the game's log, has a buffer on Windows (docs/diagnostic-tools.md, "Stutter in a running game").
 *
 * The build's printf is MinGW's own (__USE_MINGW_ANSI_STDIO, on for C99 and later). It hands the stream its text one
 * character at a time, and the CRT starts stderr unbuffered, so every character was a WriteFile of its own: 0.11 ms
 * for a 55-character line into a file, and about 9 ms in the eight-computer game where it was sampled, paid by
 * whichever thread logged: a warning the server thread wrote every tick showed as a stutter. With a buffer a line is
 * a copy (0.001 ms).
 *
 * Nothing written is lost. A timer thread flushes the buffer every SYS_LOG_FLUSH_MS, so the file keeps up with the
 * game, the launcher, the editor, a map that is loading and the tests, which share no loop. Every way the process ends
 * on its own (exit, _exit, abort, ExitProcess) unloads msvcrt.dll, which writes the buffer as it goes; a crash ends
 * it without that, so the crash filter writes it first. Only a kill from outside loses the last tenth of a second.
 * stdio locks the stream for each fprintf call, so the lines of the threads that log stay whole. Elsewhere stderr
 * stays unbuffered: glibc's and Apple's printf write one call to an unbuffered stream at once.
 */
#include "common.h"
#ifdef _WIN32
#include <winsock2.h> /* winsock2.h before windows.h, as everywhere in this unity build */

#define SYS_LOG_BUFFER 4096  // bytes; stderr's buffer, about 70 lines: a burst of warnings is one write
#define SYS_LOG_FLUSH_MS 100 // ms; how far the file may trail the game: a line is in it within a tenth of a second,
                             // and a tick with nothing logged costs the timer thread one look at an empty buffer

static LPTOP_LEVEL_EXCEPTION_FILTER sys_log_next; /* the filter before ours: MinGW's, which turns faults into signals */

static void CALLBACK Sys_LogTick(PVOID param, BOOLEAN fired) { (void)param, (void)fired, fflush(stderr); }

/* A fault no handler took, on any thread: write the buffer, then let the filter before ours and Windows go on. */
static LONG WINAPI Sys_LogCrash(EXCEPTION_POINTERS *info) {
    fflush(stderr);
    return sys_log_next ? sys_log_next(info) : EXCEPTION_CONTINUE_SEARCH;
}
#endif

/* First thing in main, before anything is written to stderr; once, as the crash filter chains to the one before it. */
void Sys_LogBuffer(void) {
#ifdef _WIN32
    HANDLE timer;
    if (!CreateTimerQueueTimer(&timer, NULL, Sys_LogTick, NULL, SYS_LOG_FLUSH_MS, SYS_LOG_FLUSH_MS, WT_EXECUTEDEFAULT)) {
        fprintf(stderr, "Sys_LogBuffer: no flush timer (error %lu); stderr stays unbuffered\n", GetLastError());
        return;
    }
    if (setvbuf(stderr, NULL, _IOFBF, SYS_LOG_BUFFER)) {
        DeleteTimerQueueTimer(NULL, timer, NULL);
        fprintf(stderr, "Sys_LogBuffer: setvbuf refused a buffer; stderr stays unbuffered\n");
        return;
    }
    sys_log_next = SetUnhandledExceptionFilter(Sys_LogCrash);
#endif
}

#ifndef __SWITCH__ /* port/switch2/src/nx_thread.c asks the system */
#include <time.h>
double Sys_ThreadMs(void) {
#if defined(CLOCK_THREAD_CPUTIME_ID) && !defined(_WIN32)
    struct timespec now;
    if (!clock_gettime(CLOCK_THREAD_CPUTIME_ID, &now)) return (double)now.tv_sec * 1000.0 + (double)now.tv_nsec / 1e6;
#endif
    return -1.0;
}
void Sys_WatchBegin(void) {}
void Sys_WatchEnd(bool tell) { (void)tell; }
#endif
