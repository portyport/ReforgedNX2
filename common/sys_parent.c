/*
 * sys_parent.c - com_exit_with_parent: a run nobody watches ends when the process that started it is gone
 * (docs/architecture/runtime.md#runs-that-end-with-their-parent). A hidden capture or the test program started by a
 * script that crashed, a killed `timeout` or a closed agent session would otherwise run on with no one to stop it.
 *
 * The parent is remembered first thing in main and asked about once a second from the main thread's loops (the game's
 * Main_Frame, the editor's frame, between two tests), which then shut down the normal way. POSIX: getppid() changes
 * when the parent dies (the process is handed to init or a subreaper); polling it has neither trap of
 * prctl(PR_SET_PDEATHSIG), which misses a parent that died before the call and fires when the parent's *thread* ends.
 * Windows has no getppid: the parent's id comes from a toolhelp snapshot, and a handle to it is tested with a
 * zero-timeout wait. A parent that died before main started is not noticed on either: no process says who it was.
 */
#include "common.h"
#if defined(_WIN32)
#include <winsock2.h> /* winsock2.h before windows.h, as everywhere in this unity build */
#include <tlhelp32.h>
#ifndef PROCESS_QUERY_LIMITED_INFORMATION
/* windows.h declares it only for _WIN32_WINNT >= Vista (see common/sys_lock.h); every Windows the game runs on has
 * it, and this is its documented value. */
#define PROCESS_QUERY_LIMITED_INFORMATION 0x1000 // access right; GetProcessTimes on the parent, granted to any user
#endif
#elif !defined(__EMSCRIPTEN__)
#include <errno.h>
#include <signal.h>
#include <unistd.h>
#endif

#define COM_PARENT_CHECK_MS 1000 // ms; how often the loops ask whether the parent is there: a leftover run ends within
                                 // about a second, and the check (one system call) stays out of every frame

/* The process that started this one, as main found it (Sys_ParentRemember). Owned by the main thread. */
#if defined(_WIN32)
static HANDLE sys_parent;     /* SYNCHRONIZE handle; NULL when the parent could not be opened */
static DWORD sys_parent_id;
static bool sys_parent_gone;  /* it had ended (or its id belonged to a newer process) when main looked */
#elif !defined(__EMSCRIPTEN__)
static pid_t sys_parent;
#endif

#if defined(_WIN32)
/* A process id is reused once its process has ended: a process with the parent's id created after this one is not
 * the parent. */
static bool Sys_CreatedAfterSelf(HANDLE process) {
    FILETIME other, self, unused[3];
    return GetProcessTimes(process, &other, &unused[0], &unused[1], &unused[2]) &&
        GetProcessTimes(GetCurrentProcess(), &self, &unused[0], &unused[1], &unused[2]) &&
        CompareFileTime(&other, &self) > 0;
}
#endif

void Sys_ParentRemember(void) {
#if defined(_WIN32)
    HANDLE const snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    PROCESSENTRY32 entry = { .dwSize = sizeof(entry) };
    if (snap == INVALID_HANDLE_VALUE) return;
    for (BOOL more = Process32First(snap, &entry); more; more = Process32Next(snap, &entry))
        if (entry.th32ProcessID == GetCurrentProcessId()) {
            sys_parent_id = entry.th32ParentProcessID;
            break;
        }
    CloseHandle(snap);
    if (!sys_parent_id) return;
    sys_parent = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, sys_parent_id);
    if (!sys_parent) sys_parent_gone = GetLastError() == ERROR_INVALID_PARAMETER; /* no process has that id now */
    else if (Sys_CreatedAfterSelf(sys_parent)) CloseHandle(sys_parent), sys_parent = NULL, sys_parent_gone = true;
#elif !defined(__EMSCRIPTEN__)
    sys_parent = getppid();
#endif
}

/* Whether the parent can be watched at all: the browser has none, and Windows may refuse to open it. */
static bool Sys_ParentKnown(void) {
#if defined(_WIN32)
    return sys_parent || sys_parent_gone;
#elif defined(__EMSCRIPTEN__)
    return false;
#else
    return true;
#endif
}

static bool Sys_ParentGone(void) {
#if defined(_WIN32)
    return sys_parent_gone || (sys_parent && WaitForSingleObject(sys_parent, 0) == WAIT_OBJECT_0);
#elif !defined(__EMSCRIPTEN__)
    return getppid() != sys_parent;
#else
    return false;
#endif
}

/* Whether a process with this id is running: the editor's AI bridge (client/cl_editor_bridge.c) leaves a folder to
 * the editor its session.json names while that one runs. A process another user owns counts (EPERM, access denied);
 * the browser has no other processes. */
bool Sys_ProcessAlive(int pid) {
#if defined(_WIN32)
    HANDLE const h = pid > 0 ? OpenProcess(SYNCHRONIZE, FALSE, (DWORD)pid) : NULL;
    if (!h) return pid > 0 && GetLastError() == ERROR_ACCESS_DENIED;
    bool const alive = WaitForSingleObject(h, 0) == WAIT_TIMEOUT;
    return CloseHandle(h), alive;
#elif !defined(__EMSCRIPTEN__)
    return pid > 0 && (!kill((pid_t)pid, 0) || errno == EPERM);
#else
    return (void)pid, false;
#endif
}

/* After Com_Init, so a `+set com_exit_with_parent` or `+set vid_hidden` of the command line is in: on by default for
 * a hidden run and for the test program, off for a run someone plays, whose launcher may close before the game. */
void Com_ParentWatchInit(void) {
#ifdef BZ_TESTS
    bool const unwatched = true;
#else
    bool const unwatched = Cvar_Integer("vid_hidden", 0) != 0;
#endif
    Cvar_GetD("com_exit_with_parent", unwatched ? "1" : "0", 0,
              "quit when the process that started this one ends; default 1 for hidden runs (vid_hidden 1) and tests");
    if (Cvar_Integer("com_exit_with_parent", 0) && !Sys_ParentKnown())
        fprintf(stderr, "com_exit_with_parent: the parent process cannot be watched; this run does not end with it\n");
}

/* Asked by the main thread's loops with the time in ms; true once, with its log line, when the run should end. */
bool Com_ParentGone(uint32_t now) {
    static uint32_t last;
    if (now - last < COM_PARENT_CHECK_MS || !Cvar_Integer("com_exit_with_parent", 0)) return false;
    last = now;
    if (!Sys_ParentGone()) return false;
    fprintf(stderr, "com_exit_with_parent: the process that started this one has ended; quitting\n");
    return true;
}
