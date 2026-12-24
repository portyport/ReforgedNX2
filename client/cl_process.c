/*
 * cl_process.c - this program started again as a process of its own, not waited for: the launcher's Play and Editor
 * open the game and the editor in windows of their own, as a game launcher starts its games, and the editor's
 * test-play starts the game on the saved map (docs/first-run-setup.md, docs/editor.md). CreateProcessW on Windows,
 * with CL_EditorCommandLine's quoting; posix_spawn elsewhere. Engine code: it names no game rule.
 */
#ifdef __APPLE__
#include <TargetConditionals.h>
#endif
#if defined(__ANDROID__) || defined(__SWITCH__) || defined(__EMSCRIPTEN__) || (defined(__APPLE__) && TARGET_OS_IPHONE)
#define CL_NO_PROCESSES /* phones, tablets and the browser start no second process; they show no launcher */
#elif defined(_WIN32)
#include <winsock2.h> /* CreateProcessW; winsock2.h before windows.h, as everywhere in this unity build */
#else
#ifdef __APPLE__
#include <limits.h>
#include <mach-o/dyld.h> /* _NSGetExecutablePath: SDL_GetBasePath is Contents/Resources/ inside a .app bundle */
#endif
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
extern char **environ;
#endif

#include "client.h"
#include "client/cl_editor.h"
#include "client/cl_process.h"

#define CL_MAX_CHILDREN 8 // concurrent game/editor processes tracked for running status and early-exit reporting

typedef struct {
    bool active;
    bool editor;
#if defined(_WIN32)
    HANDLE handle;
#elif !defined(CL_NO_PROCESSES)
    pid_t pid;
#endif
} clChild_t;

static struct {
    clChild_t list[CL_MAX_CHILDREN];
    bool fail_pending;
    bool fail_editor;
    int fail_code;
    /* The read end of the last logged start's stdout and stderr (CL_StartSelfLogged), none when closed. */
#if defined(_WIN32)
    HANDLE log;
#else
    int log; /* file descriptor + 1, so the zeroed state holds none */
#endif
} proc_state;

#ifndef CL_NO_PROCESSES
/* Record a non-zero child exit so the launcher can replace "Starting..." with an error notice. */
static void CL_ProcessRecordExit(bool editor, int code) {
    if (!code) return;
    fprintf(stderr, "child process (%s) exited with code %d\n", editor ? "editor" : "game", code);
    proc_state.fail_pending = true, proc_state.fail_editor = editor, proc_state.fail_code = code;
}

/* Reserve a tracking slot for a freshly spawned child; returns NULL when all CL_MAX_CHILDREN slots are busy. */
static clChild_t *CL_ProcessSlot(void) {
    CL_ReapProcesses();
    for (int i = 0; i < CL_MAX_CHILDREN; i++)
        if (!proc_state.list[i].active) return &proc_state.list[i];
    return NULL;
}
#endif

/* This program: the executable's path, including Contents/MacOS/ inside a macOS .app bundle. */
static bool CL_ProcessExecutable(string_t out, size_t size) {
#if defined(__APPLE__) && !defined(CL_NO_PROCESSES)
    char raw[PATH_MAX], resolved[PATH_MAX];
    uint32_t raw_size = (uint32_t)sizeof(raw);
    if (_NSGetExecutablePath(raw, &raw_size) != 0) return false;
    cstring_t path = realpath(raw, resolved);
    return snprintf(out, size, "%s", path ? path : raw) < (int)size;
#else
    char *base = SDL_GetBasePath();
    cstring_t name = COM_Argv(0), slash = name ? strrchr(name, '/') : NULL, back = name ? strrchr(name, '\\') : NULL;
    if (back > slash) slash = back;
    bool const ok = base && name && *name && snprintf(out, size, "%s%s", base, slash ? slash + 1 : name) < (int)size;
    SDL_free(base);
    return ok;
#endif
}

/* The logged start's pipe closed on this side: the child's further writes fail (EPIPE where SIGPIPE is ignored,
 * ERROR_NO_DATA on Windows) instead of filling a pipe nobody reads. */
static void CL_ProcessCloseLog(void) {
#if defined(_WIN32)
    if (proc_state.log) CloseHandle(proc_state.log);
    proc_state.log = NULL;
#elif !defined(CL_NO_PROCESSES)
    if (proc_state.log) close(proc_state.log - 1);
    proc_state.log = 0;
#endif
}

#if defined(_WIN32)
/* A pipe whose write end the child inherits as its stdout and stderr (si's standard handles); rd, the read end, stays
 * this side's. */
static bool CL_ProcessPipe(STARTUPINFOW *si, HANDLE *rd) {
    SECURITY_ATTRIBUTES sa = { .nLength = sizeof(sa), .bInheritHandle = TRUE };
    HANDLE wr = NULL;
    if (!CreatePipe(rd, &wr, &sa, 0) || !SetHandleInformation(*rd, HANDLE_FLAG_INHERIT, 0)) {
        fprintf(stderr, "cannot make a pipe for the child's output (error %lu)\n", GetLastError());
        if (*rd) CloseHandle(*rd);
        if (wr) CloseHandle(wr);
        return *rd = NULL, false;
    }
    si->dwFlags |= STARTF_USESTDHANDLES, si->hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si->hStdOutput = si->hStdError = wr;
    return true;
}
#elif !defined(CL_NO_PROCESSES)
/* A pipe whose write end becomes the child's stdout and stderr (acts); fds[0], the read end, stays this side's and
 * never blocks a frame. */
static bool CL_ProcessPipe(posix_spawn_file_actions_t *acts, int fds[2]) {
    if (pipe(fds)) return fprintf(stderr, "cannot make a pipe for the child's output: %s\n", strerror(errno)), false;
    fcntl(fds[0], F_SETFD, FD_CLOEXEC), fcntl(fds[0], F_SETFL, O_NONBLOCK), fcntl(fds[1], F_SETFD, FD_CLOEXEC);
    signal(SIGPIPE, SIG_IGN); /* inherited across exec: a write after this side closed fails instead of killing it */
    posix_spawn_file_actions_adddup2(acts, fds[1], STDOUT_FILENO);
    posix_spawn_file_actions_adddup2(acts, fds[1], STDERR_FILENO);
    return true;
}
#endif

/* This program again, its stdout and stderr into a pipe this side reads (logged), else the terminal's. */
static bool CL_ProcessStart(cstring_t const *args, uint32_t count, bool logged) {
    PATHSTR exe;
    cstring_t argv[CL_MAX_ARGS + 2] = { exe };
    bool const is_editor = count > 0 && args[0] && !strcmp(args[0], "-editor");
    if (count > CL_MAX_ARGS || !CL_ProcessExecutable(exe, sizeof(exe))) {
        fprintf(stderr, "cannot start this program again: %s\n", count > CL_MAX_ARGS ? "too many arguments" :
                "this program's own path is unknown");
        return false;
    }
    memcpy(argv + 1, args, count * sizeof(*args));
#if defined(CL_NO_PROCESSES)
    (void)is_editor;
    fprintf(stderr, "this platform starts no second process\n");
    return false;
#elif defined(_WIN32)
    static char line[MAX_PATHLEN * 8];
    static wchar_t wide[MAX_PATHLEN * 8];
    STARTUPINFOW si = { .cb = sizeof(si) };
    PROCESS_INFORMATION pi;
    HANDLE rd = NULL;
    if (logged && !CL_ProcessPipe(&si, &rd)) return false;
    bool const made = CL_EditorCommandLine(argv, count + 1, line, sizeof(line)) &&
                      MultiByteToWideChar(CP_UTF8, 0, line, -1, wide, sizeof(wide) / sizeof(*wide)) &&
                      CreateProcessW(NULL, wide, NULL, NULL, logged, 0, NULL, NULL, &si, &pi);
    DWORD const err = GetLastError();
    if (logged) CloseHandle(si.hStdOutput); /* the child holds its own copy */
    if (!made) {
        fprintf(stderr, "cannot start %s (error %lu)\n", exe, err);
        if (rd) CloseHandle(rd);
        return false;
    }
    if (logged) CL_ProcessCloseLog(), proc_state.log = rd;
    CloseHandle(pi.hThread);
    clChild_t *slot = CL_ProcessSlot();
    if (slot) *slot = (clChild_t){ .active = true, .editor = is_editor, .handle = pi.hProcess };
    else CloseHandle(pi.hProcess);
#else
    pid_t pid;
    posix_spawn_file_actions_t acts;
    int fds[2] = { -1, -1 };
    posix_spawn_file_actions_init(&acts);
    if (logged && !CL_ProcessPipe(&acts, fds)) return posix_spawn_file_actions_destroy(&acts), false;
    int const err = posix_spawn(&pid, exe, &acts, NULL, (char *const *)argv, environ);
    posix_spawn_file_actions_destroy(&acts);
    if (logged) close(fds[1]); /* the child holds its own copies */
    if (err) {
        fprintf(stderr, "cannot start %s: %s\n", exe, strerror(err));
        if (logged) close(fds[0]);
        return false;
    }
    if (logged) CL_ProcessCloseLog(), proc_state.log = fds[0] + 1;
    clChild_t *slot = CL_ProcessSlot();
    if (slot) *slot = (clChild_t){ .active = true, .editor = is_editor, .pid = pid };
#endif
    fprintf(stderr, "started %s %s\n", exe, count ? args[0] : "");
    return true;
}

bool CL_StartSelf(cstring_t const *args, uint32_t count) { return CL_ProcessStart(args, count, false); }
bool CL_StartSelfLogged(cstring_t const *args, uint32_t count) { return CL_ProcessStart(args, count, true); }

int CL_ReadSelfLog(char *buf, uint32_t size) {
#if defined(CL_NO_PROCESSES)
    (void)buf, (void)size;
    return -1;
#elif defined(_WIN32)
    DWORD avail = 0, got = 0;
    if (!proc_state.log) return -1;
    /* a broken pipe is the child gone with every copy of the write end */
    if (!PeekNamedPipe(proc_state.log, NULL, 0, NULL, &avail, NULL)) return CL_ProcessCloseLog(), -1;
    if (!avail) return 0;
    if (!ReadFile(proc_state.log, buf, MIN(avail, size), &got, NULL)) return CL_ProcessCloseLog(), -1;
#else
    if (!proc_state.log) return -1;
    ssize_t const got = read(proc_state.log - 1, buf, size);
    if (got < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) return 0;
    if (got <= 0) return CL_ProcessCloseLog(), -1; /* end of file: the child and its copies of the write end are gone */
#endif
#if !defined(CL_NO_PROCESSES)
    fwrite(buf, 1, (size_t)got, stderr); /* the terminal still shows the child's lines, as before the pipe */
    return (int)got;
#endif
}

void CL_ReapProcesses(void) {
#if defined(_WIN32)
    for (int i = 0; i < CL_MAX_CHILDREN; i++) {
        clChild_t *c = &proc_state.list[i];
        DWORD code = 0;
        if (!c->active || WaitForSingleObject(c->handle, 0) != WAIT_OBJECT_0) continue;
        if (GetExitCodeProcess(c->handle, &code)) CL_ProcessRecordExit(c->editor, (int)code);
        CloseHandle(c->handle);
        c->active = false;
    }
#elif !defined(CL_NO_PROCESSES)
    int status = 0;
    pid_t pid;
    while ((pid = waitpid(-1, &status, WNOHANG)) > 0) {
        for (int i = 0; i < CL_MAX_CHILDREN; i++) {
            clChild_t *c = &proc_state.list[i];
            if (!c->active || c->pid != pid) continue;
            int const code = WIFEXITED(status) ? WEXITSTATUS(status) : WIFSIGNALED(status) ? 128 + WTERMSIG(status) : 1;
            CL_ProcessRecordExit(c->editor, code);
            c->active = false;
            break;
        }
    }
#endif
}

uint32_t CL_ProcessRunning(bool editor) {
    uint32_t count = 0;
    for (int i = 0; i < CL_MAX_CHILDREN; i++)
        if (proc_state.list[i].active && proc_state.list[i].editor == editor) count++;
    return count;
}

bool CL_ProcessTakeFailure(bool *editor, int *code) {
    if (!proc_state.fail_pending) return false;
    if (editor) *editor = proc_state.fail_editor;
    if (code) *code = proc_state.fail_code;
    proc_state.fail_pending = false;
    return true;
}
