/*
 * test.c — Registry and runner for the in-engine test runtime (see test.h).
 *
 * Lives in libshared so the linked list head and counters are a single
 * instance shared by the executable and every game/renderer/ui module that
 * links libshared.  Game-side TEST() constructors call Test_Register here; the
 * engine's `+test` command calls Test_Run here.
 */
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h> // GetModuleHandleExA: which module a TEST() node belongs to
#include <direct.h>
#include <process.h>
#include <sys/timeb.h> // _ftime64: MSVCRT/UCRT millisecond clock; MSVCRT has no C11 timespec_get
#define test_getpid() _getpid()
#define test_mkdir(path) _mkdir(path)
#define test_rmdir(path) _rmdir(path)
#else
#include <dirent.h>
#include <fcntl.h>
#include <signal.h>   // kill(pid, 0): is a lock-less folder's process alive
#include <sys/file.h> // flock: the folder's owner lock
#include <unistd.h>
#define test_getpid() getpid()
#define test_mkdir(path) mkdir(path, 0700)
#define test_rmdir(path) rmdir(path)
#endif

#include "test.h"

#define TEST_TEMP_PATH_SIZE 512 // bytes; holds a long $TMPDIR plus the per-process directory and file name
#define TEST_TEMP_RING 32       // paths; no test keeps more than a few alive at once
#define TEST_STALE_SECS (24 * 60 * 60) // seconds; a lock-less folder (a build before the owner lock) whose pid is gone
                                       // is a dead run's once it is this old: a run in another pid namespace (a
                                       // sandbox) has a pid this process cannot see, and no run lasts a day
#define TEST_TEMP_PREFIX "openwarcraft3-tests-"
#define TEST_OWNER ".owner" // the file in each folder whose lock its live process holds

static char test_temp_dir[TEST_TEMP_PATH_SIZE];
#ifdef _WIN32
static HANDLE test_owner = INVALID_HANDLE_VALUE;
#else
static int test_owner = -1;
#endif

/* Tests create nested directories (a scratch home with saves/ and Maps/), so removal recurses on every platform. On
 * Windows it used to remove only an empty folder: every run left its tree in %TEMP%, and a later run that Windows gave
 * the same pid took it over, stale maps and archives included (user_maps.* and
 * commands.fixture_maps_are_listed_from_mpq failed at random while several worktrees ran test-commands). */
void Test_RemoveTree(const char *root) {
#ifdef _WIN32
    char pattern[TEST_TEMP_PATH_SIZE * 2];
    WIN32_FIND_DATAA entry;
    HANDLE find = snprintf(pattern, sizeof(pattern), "%s/*", root) < (int)sizeof(pattern) ?
                  FindFirstFileA(pattern, &entry) : INVALID_HANDLE_VALUE;
    for (BOOL more = find != INVALID_HANDLE_VALUE; more; more = FindNextFileA(find, &entry)) {
        char path[TEST_TEMP_PATH_SIZE * 2];
        DWORD const attr = entry.dwFileAttributes;
        if (!strcmp(entry.cFileName, ".") || !strcmp(entry.cFileName, "..")) continue;
        if (snprintf(path, sizeof(path), "%s/%s", root, entry.cFileName) >= (int)sizeof(path)) continue;
        if ((attr & FILE_ATTRIBUTE_DIRECTORY) && !(attr & FILE_ATTRIBUTE_REPARSE_POINT)) Test_RemoveTree(path);
        else if (attr & FILE_ATTRIBUTE_DIRECTORY) RemoveDirectoryA(path); /* a junction: its target is not ours */
        else remove(path);
    }
    if (find != INVALID_HANDLE_VALUE) FindClose(find);
#else
    DIR *dir = opendir(root);
    struct dirent *entry;
    while (dir && (entry = readdir(dir))) {
        char path[TEST_TEMP_PATH_SIZE * 2];
        struct stat st;
        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) continue;
        snprintf(path, sizeof(path), "%s/%s", root, entry->d_name);
        if (lstat(path, &st) == 0 && S_ISDIR(st.st_mode)) Test_RemoveTree(path);
        else remove(path);
    }
    if (dir) closedir(dir);
#endif
    test_rmdir(root);
}

/* An empty folder at dir, whatever was there before; its parent must exist. */
int Test_FreshDir(const char *dir) {
    Test_RemoveTree(dir);
    if (test_mkdir(dir) == 0) return 0;
    fprintf(stderr, "Test_FreshDir: cannot create %s: %s\n", dir, strerror(errno));
    return -1;
}

/* The process holds its folder's owner lock until it ends, however it ends: the system drops a lock with its
 * process, SIGKILL and a crash included, and a lock means the same in every pid namespace, where a pid does not. */
static void Test_TakeOwner(const char *dir) {
    char path[TEST_TEMP_PATH_SIZE + sizeof(TEST_OWNER)];
    snprintf(path, sizeof(path), "%s/" TEST_OWNER, dir);
#ifdef _WIN32
    test_owner = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY, NULL);
    if (test_owner == INVALID_HANDLE_VALUE)
        fprintf(stderr, "Test_TempPath: cannot hold %s (error %lu); a later run may take it for a dead run's\n", path, GetLastError());
#else
    test_owner = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (test_owner < 0 || flock(test_owner, LOCK_EX | LOCK_NB))
        fprintf(stderr, "Test_TempPath: cannot lock %s: %s; a later run may take it for a dead run's\n", path, strerror(errno));
#endif
}

/* True while the run that made dir lives: its owner lock is held, or, with no owner file (a build before the lock, or
 * a run between its mkdir and its lock), its pid is alive or the folder is younger than TEST_STALE_SECS. */
static bool Test_OwnerLive(const char *dir, long pid) {
    char path[TEST_TEMP_PATH_SIZE * 2 + sizeof(TEST_OWNER)];
    struct stat st;
    bool live;
    if (snprintf(path, sizeof(path), "%s/" TEST_OWNER, dir) >= (int)sizeof(path)) return true; /* not ours to judge */
#ifdef _WIN32
    HANDLE file = CreateFileA(path, GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL), proc;
    if (file != INVALID_HANDLE_VALUE) return CloseHandle(file), false;
    if (GetLastError() == ERROR_SHARING_VIOLATION) return true;
    proc = OpenProcess(SYNCHRONIZE, FALSE, (DWORD)pid);
    live = proc && WaitForSingleObject(proc, 0) == WAIT_TIMEOUT;
    if (proc) CloseHandle(proc);
#else
    int fd = open(path, O_RDWR | O_CLOEXEC);
    if (fd >= 0) {
        live = flock(fd, LOCK_EX | LOCK_NB) != 0;
        close(fd); /* drops the lock this probe may have taken */
        return live;
    }
    live = kill((pid_t)pid, 0) == 0 || errno == EPERM;
#endif
    return live || stat(dir, &st) != 0 || time(NULL) - st.st_mtime < TEST_STALE_SECS;
}

static void Test_SweepOne(const char *root, const char *name) {
    char dir[TEST_TEMP_PATH_SIZE * 2], *end;
    long pid;
    if (strncmp(name, TEST_TEMP_PREFIX, sizeof(TEST_TEMP_PREFIX) - 1)) return;
    pid = strtol(name + sizeof(TEST_TEMP_PREFIX) - 1, &end, 10);
    /* this process's own name is Test_TempDir's to empty */
    if (*end || pid <= 0 || pid == (long)test_getpid()) return;
    if (snprintf(dir, sizeof(dir), "%s/%s", root, name) >= (int)sizeof(dir) || Test_OwnerLive(dir, pid)) return;
    Test_RemoveTree(dir);
}

/* A run that a signal, a crash, a timeout or a closing sandbox ends never reaches atexit, and its folder stayed: one
 * machine had 171 of them in /tmp in December 2026. Each run now removes those of runs that have ended. */
void Test_SweepStale(const char *root) {
#ifdef _WIN32
    char pattern[TEST_TEMP_PATH_SIZE * 2];
    WIN32_FIND_DATAA entry;
    HANDLE find = snprintf(pattern, sizeof(pattern), "%s/" TEST_TEMP_PREFIX "*", root) < (int)sizeof(pattern) ?
                  FindFirstFileA(pattern, &entry) : INVALID_HANDLE_VALUE;
    for (BOOL more = find != INVALID_HANDLE_VALUE; more; more = FindNextFileA(find, &entry))
        if (entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) Test_SweepOne(root, entry.cFileName);
    if (find != INVALID_HANDLE_VALUE) FindClose(find);
#else
    DIR *dir = opendir(root);
    struct dirent *entry;
    while (dir && (entry = readdir(dir)))
        Test_SweepOne(root, entry->d_name);
    if (dir) closedir(dir);
#endif
}

/* The owner file closes first: Windows deletes no open file. */
static void Test_RemoveTempDir(void) {
#ifdef _WIN32
    if (test_owner != INVALID_HANDLE_VALUE) CloseHandle(test_owner), test_owner = INVALID_HANDLE_VALUE;
#else
    if (test_owner >= 0) close(test_owner), test_owner = -1;
#endif
    Test_RemoveTree(test_temp_dir);
}

static const char *Test_TempDir(void) {
    char root[TEST_TEMP_PATH_SIZE];
    const char *base;
    size_t len;

    if (test_temp_dir[0]) return test_temp_dir;
#ifdef _WIN32
    base = getenv("TEMP");
#else
    base = getenv("TMPDIR");
#endif
    if (!base || !*base) base = "/tmp";
    len = strlen(base);
    while (len > 1 && (base[len - 1] == '/' || base[len - 1] == '\\')) len--;
    snprintf(root, sizeof(root), "%.*s", (int)len, base);
    Test_SweepStale(root);
    snprintf(test_temp_dir, sizeof(test_temp_dir), "%.*s/" TEST_TEMP_PREFIX "%ld", (int)len, base, (long)test_getpid());
    /* A folder of this name is an earlier process's (killed, crashed, or a pid handed out again): no live process but
     * this one has the pid, so it starts empty instead of being taken over with what that run left. */
    Test_FreshDir(test_temp_dir);
    Test_TakeOwner(test_temp_dir);
    atexit(Test_RemoveTempDir);
    return test_temp_dir;
}

const char *Test_TempPath(const char *name) {
    static char ring[TEST_TEMP_RING][TEST_TEMP_PATH_SIZE];
    static unsigned next;
    char *path = ring[next++ % TEST_TEMP_RING];
    // strlcpy is unavailable here: Windows only supplies it through the common/shared.h shim, and this
    // base-layer module cannot include common/. snprintf's return value is consumed so release
    // -Wformat-truncation stays quiet and a cut path is reported rather than handed back silently.
    int written = snprintf(path, TEST_TEMP_PATH_SIZE, "%s/%s", Test_TempDir(), name ? name : "");
    if (written < 0 || (size_t)written >= TEST_TEMP_PATH_SIZE)
        fprintf(stderr, "Test_TempPath: truncated '%s' to %d bytes\n", name ? name : "", written);
    return path;
}

int test_asserts = 0;
int test_failures = 0;

static test_t *test_head = NULL;
static void (*test_before_each)(void);
static int (*test_stop)(void);
static const char *test_current_name = NULL;
static FILE *test_junit_body = NULL;

/* Modules with stateful in-engine tests register one reset hook for their binary. */
void Test_SetBeforeEach(void (*fn)(void)) { test_before_each = fn; }
void Test_SetStop(int (*fn)(void)) { test_stop = fn; }

/* Tests run in source order on every platform: tests of one suite share engine state, and one that leaves a cvar or
 * an archive behind must not run before a test that reads the pristine value. ELF calls a module's constructors in
 * link and source order, so appending is enough there. MinGW's __do_global_ctors walks the PE .ctors list backwards,
 * so each module's tests arrive in reverse (Windows ran test-commands from its last test to its first). Modules still
 * initialise dependencies first on both, so on Windows every test is inserted at the start of its own module's run. */
void Test_Register(test_t *t) {
    test_t **at = &test_head;
#ifdef _WIN32
    static HMODULE run_mod;
    static test_t **run_at;
    HMODULE mod = NULL;
#endif

    if (!t) return;
    while (*at) at = &(*at)->next;
#ifdef _WIN32
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)t, &mod);
    if (!run_at || mod != run_mod) run_mod = mod, run_at = at;
    at = run_at;
#endif
    t->next = *at;
    *at = t;
}

static void Test_WriteXmlEscaped(FILE *out, const char *text, size_t len) {
    size_t i;

    if (!out || !text) return;
    for (i = 0; i < len; i++) {
        unsigned char c = (unsigned char)text[i];

        switch (c) {
        case '&': fputs("&amp;", out); break;
        case '<': fputs("&lt;", out); break;
        case '>': fputs("&gt;", out); break;
        case '\"': fputs("&quot;", out); break;
        case '\'': fputs("&apos;", out); break;
        default:
            if (c >= 0x20 || c == '\t' || c == '\n' || c == '\r') fputc(c, out);
            break;
        }
    }
}

static void Test_JUnitBeginCase(FILE *out, const test_t *test) {
    const char *dot;

    if (!out || !test || !test->name) return;
    dot = strchr(test->name, '.');
    fputs("  <testcase name=\"", out);
    Test_WriteXmlEscaped(out, test->name, strlen(test->name));
    fputs("\" classname=\"", out);
    if (dot) Test_WriteXmlEscaped(out, test->name, (size_t)(dot - test->name));
    else fputs("OpenWorkWork", out);
    fputs("\"", out);
    if (test->file) {
        fputs(" file=\"", out);
        Test_WriteXmlEscaped(out, test->file, strlen(test->file));
        fprintf(out, "\" line=\"%d\"", test->line);
    }
    fputs(">\n", out);
}

static void Test_WriteJUnitReport(const char *path, const char *suite_name,
                                  FILE *body, int tests, int failed_tests,
                                  int assertions) {
    FILE *out;
    char copybuf[4096];
    size_t count;

    if (!path || !path[0] || !body) return;
    out = fopen(path, "wb");
    if (!out) {
        fprintf(stderr, "warning: could not write JUnit report: %s\n", path);
        return;
    }

    fputs("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n", out);
    fputs("<testsuite name=\"", out);
    if (suite_name && suite_name[0])
        Test_WriteXmlEscaped(out, suite_name, strlen(suite_name));
    else
        fputs("OpenWorkWork", out);
    fprintf(out,
            "\" tests=\"%d\" failures=\"%d\" errors=\"0\" skipped=\"0\" assertions=\"%d\">\n",
            tests, failed_tests, assertions);

    rewind(body);
    while ((count = fread(copybuf, 1, sizeof(copybuf), body)) != 0)
        fwrite(copybuf, 1, count, out);
    fputs("</testsuite>\n", out);

    if (fclose(out) != 0)
        fprintf(stderr, "warning: failed closing JUnit report: %s\n", path);
}

void Test_Fail(const char *func, const char *file, int line, const char *expr) {
    test_failures++;
    fprintf(stderr, "    FAIL [%s] %s() [%s:%d]: %s\n",
            test_current_name ? test_current_name : "<direct>", func, file, line, expr);
    if (test_junit_body) {
        fputs("    <failure message=\"Assertion failed: ", test_junit_body);
        Test_WriteXmlEscaped(test_junit_body, expr, strlen(expr));
        fputs("\" type=\"assertion\">", test_junit_body);
        Test_WriteXmlEscaped(test_junit_body, file, strlen(file));
        fprintf(test_junit_body, ":%d: ", line);
        Test_WriteXmlEscaped(test_junit_body, expr, strlen(expr));
        fputs("</failure>\n", test_junit_body);
    }
    if (getenv("GITHUB_ACTIONS")) {
        fprintf(stderr,
                "::error file=%s,line=%d,title=Test assertion failed::%s\n",
                file, line, expr);
    }
}

/* Case-insensitive glob: "*" matches all (except stress_ and process_ suites), a trailing "*" is a
 * prefix match, otherwise an exact name match. */
static int Test_NameMatches(const char *name, const char *pattern) {
    size_t len;

    /* Slow-link stress suites only run when asked for by name. */
    if (!strncasecmp(name, "stress_", 7) && strncasecmp(pattern ? pattern : "", "stress_", 7)) return 0;
    /* Suites that load a whole map own their process and only run when asked for by name. */
    if (!strncasecmp(name, "process_", 8) && strncasecmp(pattern ? pattern : "", "process_", 8)) return 0;
    if (!pattern || !pattern[0] || !strcmp(pattern, "*")) return 1;
    len = strlen(pattern);
    if (pattern[len - 1] == '*') return !strncasecmp(name, pattern, len - 1);
    return !strcasecmp(name, pattern);
}

static double Test_NowMs(void) {
#ifdef _WIN32
    struct __timeb64 tb; // mingw-w64 declares the C11 timespec_get only for UCRT; MSVCRT uses _ftime64
    _ftime64(&tb);
    return (double)tb.time * 1000.0 + (double)tb.millitm;
#else
    struct timespec ts;

#ifdef __ANDROID__
    /* Bionic exposes timespec_get only from API 29; elapsed test timing needs no wall clock. */
    clock_gettime(CLOCK_MONOTONIC, &ts);
#else
    timespec_get(&ts, TIME_UTC);
#endif
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1.0e6;
#endif
}

/* TEST_ORDER runs the selected tests in another order, so a test that passes only because an earlier one left state
 * behind fails (docs/unit-testing-cookbook.md#order-independent-tests): "reverse"; "shuffle[:seed]", where a shuffle
 * without a seed takes the clock's and prints it, so a failing order can be run again; "list:FILE", only the selected
 * tests FILE names (one per line), in its order, to bisect which earlier test a failure needs. Returns 0 when the value
 * is unknown or FILE cannot be read. */
static int Test_Reorder(test_t **tests, int *count, const char *order) {
    unsigned long seed;

    if (!order || !order[0] || !strcmp(order, "source")) return 1;
    if (!strncmp(order, "list:", 5)) {
        FILE *list = fopen(order + 5, "r");
        char line[256]; // bytes; longer than any suite.name
        int n = 0;
        while (list && fgets(line, sizeof(line), list)) {
            line[strcspn(line, "\r\n")] = '\0';
            for (int i = n; i < *count; i++) {
                test_t *t = tests[i];
                if (strcmp(t->name, line)) continue;
                tests[i] = tests[n], tests[n++] = t; // the listed ones gather at the front, in the list's order
                break;
            }
        }
        if (!list) return 0;
        fclose(list);
        fprintf(stderr, "=== test order: %s, %d of %d test(s) ===\n", order, n, *count);
        *count = n;
        return 1;
    }
    if (!strcmp(order, "reverse")) {
        for (int i = 0, j = *count - 1; i < j; i++, j--) {
            test_t *t = tests[i];
            tests[i] = tests[j], tests[j] = t;
        }
        fprintf(stderr, "=== test order: reverse ===\n");
        return 1;
    }
    if (strncmp(order, "shuffle", 7) || (order[7] && order[7] != ':')) return 0;
    seed = order[7] ? strtoul(order + 8, NULL, 10) : (unsigned long)time(NULL);
    fprintf(stderr, "=== test order: TEST_ORDER=shuffle:%lu ===\n", seed);
    for (int i = *count - 1; i > 0; i--) {
        /* xorshift: the same seed gives the same order on every platform, unlike rand(). */
        seed ^= seed << 13, seed &= 0xffffffffUL, seed ^= seed >> 17, seed ^= seed << 5, seed &= 0xffffffffUL;
        int const j = (int)(seed % (unsigned long)(i + 1));
        test_t *t = tests[i];
        tests[i] = tests[j], tests[j] = t;
    }
    return 1;
}

int Test_Run(const char *pattern) {
    const char *junit_path = getenv("TEST_JUNIT");
    const char *slow_env = getenv("TEST_SLOW_MS");
    double slow_ms = slow_env && slow_env[0] ? atof(slow_env) : -1.0; // report tests at or above this wall time
    double run_start = Test_NowMs();
    const char *shard_env = getenv("TEST_SHARD"); // "index/count": run every count-th matching test, for parallel processes
    int shard_index = 0, shard_count = 1, matched = 0, count = 0;
    const char *order = getenv("TEST_ORDER"); // reverse, shuffle[:seed] or list:FILE; unset runs source order
    test_t **tests;
    const char *junit_suite = getenv("TEST_JUNIT_SUITE");
    FILE *junit_body = NULL;
    int total_failures = 0;
    int total_asserts = 0;
    int failed_tests = 0;
    int ran = 0;

    for (test_t *t = test_head; t; t = t->next) count++;
    tests = malloc(sizeof(*tests) * (size_t)(count ? count : 1));
    if (!tests) return fprintf(stderr, "Test_Run: out of memory for %d tests\n", count), 1;
    if (junit_path && junit_path[0]) {
        junit_body = tmpfile();
        if (!junit_body)
            fprintf(stderr, "warning: could not create temporary JUnit report body\n");
    }
    test_junit_body = junit_body;

    if (shard_env && (sscanf(shard_env, "%d/%d", &shard_index, &shard_count) != 2 ||
                      shard_count < 1 || shard_index < 0 || shard_index >= shard_count)) {
        fprintf(stderr, "warning: ignoring malformed TEST_SHARD=%s (expected index/count)\n", shard_env);
        shard_index = 0;
        shard_count = 1;
    }

    fprintf(stderr, "=== running tests: %s ===\n", pattern ? pattern : "*");
    /* The shard picks its tests in source order first, so TEST_ORDER reorders a shard without moving tests between
     * shards. */
    count = 0;
    for (test_t *t = test_head; t; t = t->next)
        if (Test_NameMatches(t->name, pattern) && matched++ % shard_count == shard_index) tests[count++] = t;
    if (!Test_Reorder(tests, &count, order))
        fprintf(stderr, "warning: ignoring TEST_ORDER=%s (expected reverse, shuffle[:seed] or a readable list:FILE)\n", order);
    for (int k = 0; k < count; k++) {
        test_t *t = tests[k];
        int before;
        double start, elapsed;

        if (test_stop && test_stop()) {
            fprintf(stderr, "=== run stopped before %s ===\n", t->name);
            total_failures++;
            break;
        }
        test_failures = 0;
        test_asserts = 0;
        before = total_failures;
        test_current_name = t->name;
        if (junit_body) Test_JUnitBeginCase(junit_body, t);
        start = Test_NowMs();
        if (test_before_each) test_before_each();
        t->fn();
        elapsed = Test_NowMs() - start;
        if (slow_ms >= 0.0 && elapsed >= slow_ms) fprintf(stderr, "  SLOW %8.1f ms  %s\n", elapsed, t->name);
        if (junit_body) fputs("  </testcase>\n", junit_body);
        test_current_name = NULL;
        total_failures += test_failures;
        total_asserts += test_asserts;
        if (total_failures != before) failed_tests++;
        ran++;
        if (total_failures != before)
            fprintf(stderr, "  %-52s FAIL\n", t->name);
    }
    free(tests);
    test_junit_body = NULL;
    fprintf(stderr, "=== %d/%d assertions passed in %d test(s)",
            total_asserts - total_failures, total_asserts, ran);
    if (total_failures) fprintf(stderr, ", %d failed", total_failures);
    if (slow_ms >= 0.0) fprintf(stderr, " in %.0f ms", Test_NowMs() - run_start);
    fprintf(stderr, " ===\n");

    if (junit_body) {
        Test_WriteJUnitReport(junit_path, junit_suite, junit_body,
                              ran, failed_tests, total_asserts);
        fclose(junit_body);
    }
    return total_failures;
}
