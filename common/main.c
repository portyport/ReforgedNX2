#include "common/common.h"
#include "common/online.h"
#include "../client/client.h"
#include "server_api.h"
#include "common/wc3data.h"
#include "common/wc3prepare.h"
#include "../client/cl_editor.h"
#include "../client/cl_update.h"
#include "test.h" /* Test_SetStop: a +test run ends with its parent too */

#include <SDL2/SDL.h>
#ifdef __ANDROID__
#include <SDL2/SDL_system.h>
#endif
#include <stdlib.h>
#include <stdio.h>
#ifdef __EMSCRIPTEN__
#include <emscripten/emscripten.h>
#include "../port/web/src/web_opfs.h"
#endif
#ifdef _WIN32
#include <conio.h>
#include <direct.h>
#else
#include <sys/select.h>
#include <unistd.h>
#endif

#if defined(__APPLE__)
#define BZ_PLATFORM "Darwin"
#elif defined(_WIN32)
#define BZ_PLATFORM "Windows"
#elif defined(__EMSCRIPTEN__)
#define BZ_PLATFORM "Emscripten"
#elif defined(__ANDROID__)
#define BZ_PLATFORM "Android"
#elif defined(__linux__)
#define BZ_PLATFORM "Linux"
#elif defined(__OpenBSD__)
#define BZ_PLATFORM "OpenBSD"
#else
#define BZ_PLATFORM "Unknown"
#endif

#if defined(__aarch64__) || defined(_M_ARM64)
#define BZ_ARCH "arm64"
#elif defined(__x86_64__) || defined(_M_X64)
#define BZ_ARCH "x86_64"
#elif defined(__i386__) || defined(_M_IX86)
#define BZ_ARCH "x86"
#else
#define BZ_ARCH "unknown"
#endif

#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
#define BZ_BYTE_ORDER "big endian"
#else
#define BZ_BYTE_ORDER "little endian"
#endif

#define USAGE \
"Usage:\n" \
"  openwarcraft3 -data <folder> +map <map>       (listen server + local client)\n" \
"  openwarcraft3 -data <folder> +dedicated 1 +map <map>  (dedicated server, no client)\n" \
"  openwarcraft3 -data <folder>                 (client menu)\n" \
"  openwarcraft3 -data <folder> -connect <host>  (remote client, default port " \
                                                    PORT_SERVER_STRING ")\n" \
"  openwarcraft3 -data <folder> -connect <host:port>\n" \
"  openwarcraft3 -data <folder> -tft             (select TFT / expose expansion MPQs)\n" \
"  openwarcraft3 -data <folder> +tft             (compatibility form; same startup selection)\n" \
"\n" \
"Examples:\n" \
"  openwarcraft3 -data /home/user/Warcraft3 +map Maps\\\\Campaign\\\\Human02.w3m\n" \
"  openwarcraft3 -data /home/user/Warcraft3 +dedicated 1 +map Maps\\\\Campaign\\\\Human02.w3m\n" \
"  openwarcraft3 -data /home/user/Warcraft3 -tft +menu_single_player_campaign\n" \
"  openwarcraft3 -data /home/user/Warcraft3 -connect 192.168.1.10\n" \
"\n" \
"Notes:\n" \
"  - The data folder should contain Warcraft III MPQs and optionally Maps/.\n" \
"  - Expansion MPQs stay hidden in RoC mode; use -tft, +tft, or +fs_expansion 1 to expose them.\n" \
"  - The data folder may also be saved as data in the generated per-build config.\n" \
"  - The map path uses the internal MPQ path format; use +map to launch one.\n" \
"  - Remote clients still need the game data for asset loading.\n" \
"  - Dedicated mode runs the server headless without renderer, sound, or UI.\n"

extern texture_t *Texture;

#ifndef __EMSCRIPTEN__
static double limiter_waited; /* milliseconds since Com_LimiterWaited was last asked */
double Com_LimiterWaited(void) { double const ms = limiter_waited; return limiter_waited = 0, ms; }

static void Com_LimitFrameRate(Uint64 frame_start, Uint64 frequency, bool dedicated) {
    int maxfps;
    Uint64 const entered = SDL_GetPerformanceCounter();
    Uint64 target_ticks;

    if (dedicated || !frequency) return;

    maxfps = Com_ShownRate(Cvar_Integer("com_maxfps", 0), Cvar_Integer("vid_refresh", 0));
    if (maxfps <= 0) return;

    target_ticks = frequency / (Uint64)maxfps;
    if (!target_ticks) return;

    for (;;) {
        Uint64 now = SDL_GetPerformanceCounter();
        Uint64 elapsed = now - frame_start;
        Uint64 remaining;
        Uint32 delay_ms;

        if (elapsed >= target_ticks) { limiter_waited += 1000.0 * (double)(now - entered) / (double)frequency; return; }

        remaining = target_ticks - elapsed;
        delay_ms = (Uint32)((remaining * 1000ULL) / frequency);

        /* Leave the final millisecond to scheduler yields so coarse sleeps do
         * not systematically push every frame far beyond the requested cap. */
        if (delay_ms > 1)
            SDL_Delay(delay_ms - 1);
        else
            SDL_Delay(0);
    }
}
#endif /* !__EMSCRIPTEN__ */

#ifdef _WIN32
static bool Sys_FileExists(cstring_t filename) {
    FILE *file = fopen(filename, "rb");

    if (!file) {
        return false;
    }
    fclose(file);
    return true;
}

static bool Sys_IsWarcraftDataDirectory(cstring_t dirname) {
    PATHSTR archive;

    if (!dirname || !*dirname) {
        return false;
    }
    snprintf(archive, sizeof(archive), "%s/war3.mpq", dirname);
    return Sys_FileExists(archive);
}

static bool Sys_TryWarcraftDataDirectory(cstring_t dirname,
                                         string_t result,
                                         size_t result_size) {
    if (!Sys_IsWarcraftDataDirectory(dirname)) {
        return false;
    }
    strlcpy(result, dirname, result_size);
    return true;
}

static bool Sys_DiscoverWarcraftDataDirectory(string_t result, size_t result_size) {
    static cstring_t relative_candidates[] = {
        ".",
        "data",
        "Warcraft III",
        NULL
    };
    static cstring_t drive_candidates[] = {
        "%c:/Warcraft III",
        "%c:/Games/Warcraft III",
        "%c:/Program Files/Warcraft III",
        "%c:/Program Files (x86)/Warcraft III",
        NULL
    };
    cstring_t environment_path = getenv("WARCRAFT_III_PATH");
    string_t executable_path = SDL_GetBasePath();
    unsigned long drives = _getdrives();
    PATHSTR candidate;

    if (Sys_TryWarcraftDataDirectory(environment_path, result, result_size)) {
        SDL_free(executable_path);
        return true;
    }
    if (executable_path) {
        if (Sys_TryWarcraftDataDirectory(executable_path, result, result_size)) {
            SDL_free(executable_path);
            return true;
        }
        snprintf(candidate, sizeof(candidate), "%sdata", executable_path);
        if (Sys_TryWarcraftDataDirectory(candidate, result, result_size)) {
            SDL_free(executable_path);
            return true;
        }
        SDL_free(executable_path);
    }
    for (cstring_t *path = relative_candidates; *path; path++) {
        if (Sys_TryWarcraftDataDirectory(*path, result, result_size)) {
            return true;
        }
    }
    for (int drive = 0; drive < 26; drive++) {
        if (!(drives & (1UL << drive))) {
            continue;
        }
        for (cstring_t *format = drive_candidates; *format; format++) {
            snprintf(candidate, sizeof(candidate), *format, 'A' + drive);
            if (Sys_TryWarcraftDataDirectory(candidate, result, result_size)) {
                return true;
            }
        }
    }
    return false;
}

static void Sys_ShowStartupError(cstring_t message) {
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR,
                             "OpenWarcraft3 could not start",
                             message,
                             NULL);
}
#endif

#if defined(__APPLE__)
#include <TargetConditionals.h>
#if TARGET_OS_IPHONE || TARGET_IPHONE_SIMULATOR
#include <dirent.h>
#include <strings.h>
#endif
#endif

/* iPad sandbox: the Files-visible Documents directory is both the data import
 * drop point (copy War3.mpq et al via Files/AirDrop) and, lacking XDG, the
 * writable home. $HOME is the sandbox root, so Documents is $HOME/Documents. */
#if defined(__APPLE__) && (TARGET_OS_IPHONE || TARGET_IPHONE_SIMULATOR)
static bool Sys_iOSDocumentsDir(string_t out, size_t out_size) {
    cstring_t home = getenv("HOME");
    if (!home || !*home) return false;
    snprintf(out, out_size, "%s/Documents", home);
    return true;
}

/* The Documents folder always exists, so FS_AddDataDirectory succeeds even
 * before the user has copied any data in; check for war3.mpq explicitly
 * (any case: the iOS filesystem is case-sensitive). */
static bool Sys_iOSHasWarcraftArchive(cstring_t dirname) {
    DIR *dir = opendir(dirname);
    struct dirent *entry;
    bool found = false;

    if (!dir) return false;
    while (!found && (entry = readdir(dir)) != NULL) {
        found = !strcasecmp(entry->d_name, "war3.mpq");
    }
    closedir(dir);
    return found;
}
#endif

/* Anchor the read-only share/ tree at the executable's location so the binary
 * finds its configs regardless of the working directory. Probes three layouts:
 * flat portable (share/ beside the exe), the FHS build tree (share/ beside
 * bin/), and the in-tree CWD fallback. */
static void Sys_ResolveShareDirectory(void) {
#ifdef __ANDROID__
    /* APK assets are installed into this app-owned tree before SDL starts the engine. */
    PATHSTR android_share;
    snprintf(android_share, sizeof(android_share), "%s/share", SDL_AndroidGetInternalStoragePath());
    FS_SetShareDirectory(android_share);
    return;
#endif
#ifdef __EMSCRIPTEN__
    FS_SetShareDirectory("/share");
    return;
#endif
    string_t base = SDL_GetBasePath();

    if (base) {
        PATHSTR share;
        snprintf(share, sizeof(share), "%sshare", base);
        FS_SetShareDirectory(share);
        snprintf(share, sizeof(share), "%s../share", base);
        FS_SetShareDirectory(share);
        SDL_free(base);
    }
    FS_SetShareDirectory("share");
}

/* Resolve writable per-user game data: RECOMPLAUNCHER_DATA when RecompLauncher started the game, else XDG_DATA_HOME
 * (or ~/.local/share) on Unix, APPDATA on Windows. Only adopted if creatable and writable. */
static void Sys_ResolveHomeDirectory(void) {
#ifdef __ANDROID__
    PATHSTR android_home;
    snprintf(android_home, sizeof(android_home), "%s/user", SDL_AndroidGetInternalStoragePath());
    FS_SetHomeDirectory(android_home);
    return;
#endif
#ifdef __EMSCRIPTEN__
    /* WasmFS mounts OPFS before home-directory resolution; keep saves and
     * user settings on the persistent backend, not the ephemeral root. */
    FS_SetHomeDirectory("/opfs/oww/user");
    return;
#endif
    PATHSTR dir;

#if defined(__APPLE__) && (TARGET_OS_IPHONE || TARGET_IPHONE_SIMULATOR)
    if (Sys_iOSDocumentsDir(dir, sizeof(dir))) {
        FS_SetHomeDirectory(dir);
        return;
    }
#endif
    /* RecompLauncher (docs/recomplauncher.md) passes the game's own data folder, which it moves, backs up and keeps
     * through updates: config.cfg, saves, profiles and downloaded maps all go there instead of the per-user home. */
    cstring_t launcher = getenv("RECOMPLAUNCHER_DATA");
    if (launcher && *launcher) {
        FS_SetHomeDirectory(launcher);
        if (!FS_HomePath()[0]) fprintf(stderr, "RECOMPLAUNCHER_DATA %s cannot be written: settings stay beside the game\n", launcher);
        return;
    }
#ifdef _WIN32
    cstring_t home = getenv("APPDATA");
    if (!home || !*home) {
        return;
    }
    snprintf(dir, sizeof(dir), "%s/%s", home, BZ_GAME);
#else
    cstring_t data_home = getenv("XDG_DATA_HOME");
    if (data_home && data_home[0] == '/') {
        snprintf(dir, sizeof(dir), "%s/%s", data_home, BZ_GAME);
    } else {
        cstring_t home = getenv("HOME");
        if (!home || !*home) return;
        snprintf(dir, sizeof(dir), "%s/.local/share/%s", home, BZ_GAME);
    }
#endif
    FS_SetHomeDirectory(dir);
}

static unsigned short Sys_GamePort(void) {
    int port = Cvar_Integer("game_port", PORT_SERVER);

    if (port <= 0 || port > 65535) {
        fprintf(stderr,
                "Invalid game_port %d, using default %u\n",
                port,
                (unsigned)PORT_SERVER);
        Cvar_Set("game_port", PORT_SERVER_STRING);
        port = PORT_SERVER;
    }
    return (unsigned short)port;
}

void Sys_Quit(void) {
    CL_UpdateRelaunchIfAsked(); /* the updater's Restart: returns only when the game could not start again */
    Sys_Exit(0);
}

/* A web page in the system's browser (the launcher's release notes); a failure is logged, the game goes on. */
void Sys_OpenURL(cstring_t url) {
    if (SDL_OpenURL(url)) fprintf(stderr, "Sys_OpenURL: cannot open %s: %s\n", url, SDL_GetError());
}

/* A local folder in the system's file manager (open_maps_folder); false when unsupported or failed. */
bool Sys_OpenFolder(cstring_t path) {
#if defined(__EMSCRIPTEN__) || defined(__ANDROID__)
    (void)path;
    return false;
#else
    char target[MAX_PATHLEN * 3];
    if (!path || !path[0]) return false;
#ifdef _WIN32
    if (snprintf(target, sizeof(target), "%s", path) >= (int)sizeof(target)) return false;
    for (char *p = target; *p; p++)
        if (*p == '/') *p = '\\';
#else
    if (!FS_PathToFileURL(path, target, sizeof(target))) return false;
#endif
    if (SDL_OpenURL(target)) return fprintf(stderr, "Sys_OpenFolder: cannot open %s: %s\n", path, SDL_GetError()), false;
    return true;
#endif
}

/* The browser supplies frame scheduling; never busy-wait on its event thread.
 * Keep the real client/server frame order identical to the native loop. */
typedef struct {
    uint32_t previous_time;
    uint32_t frame_count;
    bool dedicated;
} main_frame_state_t;

static main_frame_state_t frame_state;

/* The local server's thread (docs/architecture/threads.md). The main thread hands it one SV_FrameWorker call at a time
 * and keeps preparing and drawing client frames while it runs; it waits for a running call only before it touches
 * server state itself (Com_ServerWorkerJoin). Every field is the main thread's except the semaphores' handoff:
 * msec goes to the worker before work is posted, last_ms comes back before done is posted. */
typedef struct {
    SDL_Thread *thread;
    SDL_sem *work;
    SDL_sem *done;
    bool stop;
    bool pending;   /* posted and not yet collected */
    uint32_t msec;  /* milliseconds the posted call advances the server */
    uint32_t owed;  /* milliseconds that passed while a call was running, given to the next one */
    Uint64 waited;  /* what the main thread waited in Com_ServerWorkerJoin, in SDL's ticks */
    double last_ms; /* wall time of the last call, for com_profile */
    int error;      /* Com_Error's code + 1 when the last call ended in one, 0 otherwise; raised again at collect */
    char errmsg[MAXPRINTMSG]; /* its text: the worker's com_errormsg is its own thread's */
} server_worker_t;

#define SLOW_LOGIC_MS 60 // a call of the server that long is named in the log
static server_worker_t server_worker;
static _Thread_local bool com_in_server_worker;
static bool com_server_worker_failed; /* thread creation failed once: stay serial instead of retrying every frame */

typedef struct comLocalCheckpoint {
    struct comLocalCheckpoint *next;
    char name[];
} comLocalCheckpoint_t;

/* The worker only appends; the host only takes the list after joining its tick.
 * Unlike the cinematic FIFO this cannot silently discard a committed save. */
static comLocalCheckpoint_t *com_checkpoint_head, *com_checkpoint_tail;

static void Com_WriteLocalCheckpoint(cstring_t name) {
    if (!CL_ControlGroupsSave(name))
        fprintf(stderr, "save: could not persist local control groups for %s\n", name);
}

void Com_CommitLocalCheckpoint(cstring_t name) {
    if (Cvar_Integer("dedicated", 0)) return;
    if (!com_in_server_worker) {
        /* A subsequent console command can immediately load/reset the groups. */
        Com_WriteLocalCheckpoint(name);
        return;
    }

    size_t len = strlen(name) + 1;
    comLocalCheckpoint_t *checkpoint = malloc(sizeof(*checkpoint) + len);
    if (!checkpoint) {
        fprintf(stderr, "save: could not queue local control groups for %s\n", name);
        return;
    }
    checkpoint->next = NULL;
    memcpy(checkpoint->name, name, len);
    if (com_checkpoint_tail) com_checkpoint_tail->next = checkpoint;
    else com_checkpoint_head = checkpoint;
    com_checkpoint_tail = checkpoint;
}

static void Com_FinishLocalCheckpoints(void) {
    comLocalCheckpoint_t *checkpoint = com_checkpoint_head;
    com_checkpoint_head = com_checkpoint_tail = NULL;
    while (checkpoint) {
        comLocalCheckpoint_t *next = checkpoint->next;
        Com_WriteLocalCheckpoint(checkpoint->name);
        free(checkpoint);
        checkpoint = next;
    }
}

/* A Com_Error on this thread unwinds to its own frame here, fatal ones too: a longjmp cannot reach the main thread's
 * stack, and this thread can neither wait for itself in a shutdown nor touch client state. The main thread raises it
 * again when it collects the call (Com_ServerWorkerCollect), where a drop disconnects and a fatal error exits. */
static int Com_ServerWorkerMain(void *unused) {
    jmp_buf frame;
    (void)unused;
    com_in_server_worker = true;
    com_abortframe = &frame, com_fatalunwinds = true;
    for (;;) {
        SDL_SemWait(server_worker.work);
        if (server_worker.stop) break;
        Uint64 start = SDL_GetPerformanceCounter();
        double const busy = Sys_ThreadMs();
        Sys_WatchBegin();
        if ((server_worker.error = setjmp(frame)))
            snprintf(server_worker.errmsg, sizeof(server_worker.errmsg), "%s", com_errormsg);
        else
            SV_FrameWorker(server_worker.msec);
        Uint64 end = SDL_GetPerformanceCounter();
        Uint64 frequency = SDL_GetPerformanceFrequency();
        server_worker.last_ms = frequency ? (double)(end - start) * 1000.0 / frequency : 0.0;
        char read[96];
        double read_ms;
        uint32_t const reads = FS_TakeReads(read, &read_ms);
        bool const slow = server_worker.last_ms > SLOW_LOGIC_MS && Cvar_Integer("scr_fps_log", 0);
        if (slow) {
            fprintf(stderr, "[slow] the logic took %.0f ms for %u ms of the game", server_worker.last_ms, (unsigned)server_worker.msec);
            if (busy >= 0) fprintf(stderr, ", %.0f of them at work", Sys_ThreadMs() - busy); /* the rest it waited */
            if (reads) fprintf(stderr, "; it read %u files in %.0f ms (the last: %s)", (unsigned)reads, read_ms, read);
            fputc('\n', stderr);
        }
        Sys_WatchEnd(slow);
        SDL_SemPost(server_worker.done);
    }
    return 0;
}

static bool Com_ServerWorkerStart(void) {
    if (server_worker.thread) return true;
    if (com_server_worker_failed) return false;
    server_worker.work = SDL_CreateSemaphore(0);
    server_worker.done = SDL_CreateSemaphore(0);
    if (!server_worker.work || !server_worker.done) goto fail;
    /* From here on a cvar the main thread replaces may still be read by the server thread. */
    Cvar_SetConcurrent(true);
    server_worker.thread = SDL_CreateThread(Com_ServerWorkerMain, "server-frame", NULL);
    if (!server_worker.thread) goto fail;
    return true;
fail:
    fprintf(stderr, "Server thread unavailable (%s); the server runs on the main thread\n", SDL_GetError());
    com_server_worker_failed = true;
    Cvar_SetConcurrent(false);
    if (server_worker.work) SDL_DestroySemaphore(server_worker.work);
    if (server_worker.done) SDL_DestroySemaphore(server_worker.done);
    server_worker.work = server_worker.done = NULL;
    return false;
}

/* Finish a posted call: wait for it, or with wait false only take it when it is done. Returns false while it is
 * still running. What the call left for the main thread (control-group checkpoints, the paused cvar) is settled
 * here, before input, commands, map changes or shutdown can act on server state. */
static bool Com_ServerWorkerCollect(bool wait) {
    if (!server_worker.pending) return true;
    if (wait) SDL_SemWait(server_worker.done);
    else if (SDL_SemTryWait(server_worker.done) != 0) return false;
    server_worker.pending = false;
    CL_CountLogic(server_worker.last_ms); /* the calls a command waited for too, which the frame's own collect never sees */
    if (server_worker.error) {
        int const code = server_worker.error - 1;
        server_worker.error = 0;
        Com_Error((errorCode_t)code, "%s", server_worker.errmsg);
    }
    Com_FinishLocalCheckpoints();
    SV_ApplyDeferredPauseCvar();
    return true;
}

bool Com_ServerWorkerBusy(void) {
    return !com_in_server_worker && server_worker.pending;
}

/* Called by every main-thread path that reads or changes server state outside a server frame: console commands
 * (Cmd_ExecuteString), shutdown, map and save loads, pause and session transitions (server/sv_*.c). The server
 * thread's own calls through the game import pass straight through. */
void Com_ServerWorkerJoin(void) {
    if (com_in_server_worker || !server_worker.pending) return;
    Uint64 const start = SDL_GetPerformanceCounter();
    Com_ServerWorkerCollect(true);
    server_worker.waited += SDL_GetPerformanceCounter() - start;
}

double Com_ServerWorkerWaited(void) {
    double const ms = 1000.0 * (double)server_worker.waited / (double)SDL_GetPerformanceFrequency();
    server_worker.waited = 0;
    return ms;
}

void Com_ServerWorkerShutdown(void) {
    if (!server_worker.thread) return;
    Com_ServerWorkerCollect(true);
    server_worker.stop = true;
    SDL_SemPost(server_worker.work);
    SDL_WaitThread(server_worker.thread, NULL);
    SDL_DestroySemaphore(server_worker.work);
    SDL_DestroySemaphore(server_worker.done);
    memset(&server_worker, 0, sizeof(server_worker));
    Cvar_ReleaseRetired();
    Cvar_SetConcurrent(false);
}

/* Server map loads yield to the host, not directly into a client. */
void Com_PumpMapPresentation(void) {
    if (!Cvar_Integer("dedicated", 0)) CL_LoadingFrame();
}

/* What only the main thread's settings decide. Dedicated servers, Internet (EOS) sessions and fast-forward runs keep
 * the server on the main thread: fast-forward promises one tick per loop. */
static bool Com_ServerWorkerWanted(main_frame_state_t const *state) {
    return !state->dedicated && Cvar_Integer("com_server_worker", 0) && !Cvar_Integer("online_mode", 0) &&
        !Cvar_Integer("com_fast_forward", 0) && !Cvar_Integer("com_fixed_msec", 0);
}

/* What the server and client state decide; read only while no server frame runs. Signon, loading, map changes and
 * externally driven sessions (SC2API) stay serial until the local client is in the world. */
static bool Com_ServerWorkerReady(void) {
    return !SV_HasExternalControl() && SV_NeedsFrame() && SV_LocalClientReadyForWorker() &&
        CL_LocalServerWorkerReady();
}

/* Give the server the time owed to it: on its thread when it may run there, else here. Returns true when it went
 * to the thread. Requests a finished server frame left (a map change, quit) come first, as in SV_Frame. */
static bool Com_ServerStep(main_frame_state_t const *state, bool thread) {
    uint32_t const msec = Cvar_Integer("com_fast_forward", 0) ? FRAMETIME : server_worker.owed;
    server_worker.owed = 0;
    if (thread && server_worker.thread && SV_ProcessPendingRequests()) return false;
    if (thread && Com_ServerWorkerWanted(state) && Com_ServerWorkerReady() && Com_ServerWorkerStart()) {
        server_worker.msec = msec;
        server_worker.pending = true;
        SDL_SemPost(server_worker.work);
        return true;
    }
    if (SV_NeedsFrame()) SV_Frame(msec);
    return false;
}

/* One pass of the main loop. With the server thread the order is: take a finished server frame, prepare the client
 * (input, snapshots, commands), hand the server its next frame, draw. A server frame still running at the start
 * keeps running through this pass; the client draws the last snapshot it has and the server gets the time later. */
static void Main_FrameRun(void *argument) {
    main_frame_state_t *state = (main_frame_state_t *)argument;
    uint32_t current_time = SDL_GetTicks();
    int const fixed = Cvar_Integer("com_fixed_msec", 0); /* every run then shows the same frames, to compare pictures */
    uint32_t const passed = fixed > 0 ? (uint32_t)fixed : current_time - state->previous_time;
    uint32_t const elapsed = state->dedicated ? passed : CL_FrameTime(passed);
    bool profile = Cvar_Integer("com_profile", 0) != 0;
    Uint64 start = profile ? SDL_GetPerformanceCounter() : 0;
    bool const wanted = Com_ServerWorkerWanted(state), was_pending = server_worker.pending;
    bool async_server = false, prepared = false;
    double const worker_ms = was_pending && Com_ServerWorkerCollect(!wanted) ? server_worker.last_ms : 0.0;
    if (!server_worker.pending) Cvar_ReleaseRetired(); /* nothing on the server thread can hold an old value now */
    if (server_worker.thread && !server_worker.pending && SV_ProcessPendingRequests()) {
        state->previous_time = current_time;
        state->frame_count++;
        return;
    }
    Uint64 wait_end = profile ? SDL_GetPerformanceCounter() : 0;
    Online_Frame(passed);
    Uint64 online_end = profile ? SDL_GetPerformanceCounter() : 0, prepare_end = online_end;
    server_worker.owed += elapsed;
    if (wanted && (server_worker.pending || Com_ServerWorkerReady())) {
        CL_FramePrepare(elapsed); /* a command or transition in here may wait for the server thread */
        prepared = true;
        prepare_end = profile ? SDL_GetPerformanceCounter() : 0;
        if (!server_worker.pending) async_server = Com_ServerStep(state, true);
    } else {
        Com_ServerStep(state, false);
    }
    Uint64 server_end = profile ? SDL_GetPerformanceCounter() : 0;
    if (!state->dedicated) {
        if (prepared) CL_FrameRender(passed);
        else CL_Frame(passed);
    } else {
#ifndef __EMSCRIPTEN__
        string_t cmd = Sys_ConsoleInput();
        if (cmd && *cmd) {
            Cbuf_AddText(cmd);
            Cbuf_AddText("\n");
            Cbuf_Execute();
        }
#endif
    }
#ifndef __EMSCRIPTEN__
    Com_RunCommandFile();
#endif
    Com_ProfileFrame(profile, async_server, worker_ms, start, wait_end, online_end, prepare_end, server_end, profile ? SDL_GetPerformanceCounter() : 0);
    state->previous_time = current_time;
    state->frame_count++;
    if (Cvar_Integer("com_frame_limit", 0) > 0 &&
        state->frame_count >= (uint32_t)Cvar_Integer("com_frame_limit", 0))
        Com_Quit();
    if (Com_ParentGone(current_time)) Com_Quit(); /* a hidden or test run whose starter is gone (sys_parent.c) */
}

/* ERR_DROP caught on the main thread (Quake 2's CL_Drop and SV_Shutdown): the client leaves for the menu's disconnect
 * screen and the local server ends. The frame is disarmed first, so an error in here is fatal instead of looping. */
static void Com_Drop(main_frame_state_t const *state) {
    com_abortframe = NULL;
    Com_ServerWorkerJoin();
    if (!state->dedicated) CL_Disconnect(com_errormsg, true);
    SV_Shutdown();
}

/* Quake 2's abortframe: a Com_Error(ERR_DROP) anywhere in a frame on this thread unwinds to here. Armed only while a
 * frame runs, so a drop during start-up, in the editor or in a +test run, which never get here, is fatal. */
static void Main_Frame(void *argument) {
    jmp_buf frame;
    if (setjmp(frame)) {
        Com_Drop(argument);
        return;
    }
    com_abortframe = &frame;
    Main_FrameRun(argument);
    com_abortframe = NULL;
}

/* Between two tests of a `+test` run, which never reaches the main loop. */
static int Com_TestParentGone(void) { return Com_ParentGone(SDL_GetTicks()); }

int main(int argc, string_t argv[]) {
    bool data = 0, editor = false; /* the launcher chose the editor (docs/editor.md) */
    Sys_ParentRemember(); /* first, so the parent has had the least time to end (common/sys_parent.c) */
    Sys_LogBuffer(); /* before the first line: MinGW wrote unbuffered stderr a character at a time (common/sys_log.c) */
#ifdef __ANDROID__
    /* Native stdio is otherwise invisible after SDLActivity starts its thread; retain startup failures in app storage. */
    PATHSTR android_log;
    snprintf(android_log, sizeof(android_log), "%s/engine.log", SDL_AndroidGetInternalStoragePath());
    if (!freopen(android_log, "w", stderr)) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "Cannot open engine log: %s", android_log);
        return 1;
    }
    dup2(fileno(stderr), STDOUT_FILENO);
    setvbuf(stderr, NULL, _IONBF, 0);
#endif
#ifdef _WIN32
    PATHSTR discovered_data_dir = { 0 };
#endif

    for (int i = 1; i < argc; i++)
        if (!strcmp(argv[i], "-version")) return printf("%s\n", BZ_VERSION), 0;
    cstring_t prepare_data = NULL;
    if (WC3Prepare_ParseArgs(argc, (cstring_t const *)argv, &prepare_data)) {
        Sys_ResolveHomeDirectory();
        cstring_t const rl_data = getenv("RECOMPLAUNCHER_DATA");
        return WC3Prepare_Run(prepare_data, rl_data && *rl_data ? rl_data : FS_HomePath(), stdout);
    }
#if !defined(_WIN32) && !defined(__APPLE__) && !defined(__ANDROID__) && !defined(__EMSCRIPTEN__)
    /* Set before any SDL_InitSubSystem(SDL_INIT_VIDEO) (e.g. CL_QueryDisplayBounds) so X11/Wayland docks match
     * open-work-work.desktop (or the Flatpak ID when sandboxed) and show the app icon. */
    cstring_t const flatpak_id = SDL_getenv("FLATPAK_ID");
    SDL_setenv("SDL_VIDEO_X11_WMCLASS", flatpak_id && *flatpak_id ? flatpak_id : "open-work-work", 0);
#endif
    SDL_SetHint("SDL_APP_NAME", "Open Work Work"); /* SDL_HINT_APP_NAME (2.0.18+); compiles on bullseye SDL 2.0.14 */
    /* Windows: the process declares itself per-monitor DPI aware (v2) when SDL's video starts, so the game, the
     * launcher and the editor draw at the screen's real pixels instead of Windows stretching a smaller frame at
     * 125-200% display scaling. SDL then keeps window sizes and mouse positions in scaled points and hands a larger
     * drawable, as macOS does, which every window-to-drawable mapping here already handles. Set before the first
     * SDL_InitSubSystem(SDL_INIT_VIDEO), which reads it (docs/windows-build.md). Windows only: the hint is SDL 2.24's,
     * and Linux builds against older system SDL2 (Ubuntu 22.04 ships 2.0.20) that lacks it. */
#ifdef _WIN32
    SDL_SetHint(SDL_HINT_WINDOWS_DPI_SCALING, "1");
#endif
    fprintf(stderr,
            "\nOpen Work Work %s\n"
            "Platform: %s\n"
            "Architecture: %s\n"
            "Byte ordering: %s\n\n",
            BZ_VERSION,
            BZ_PLATFORM,
            BZ_ARCH,
            BZ_BYTE_ORDER);

#ifdef __EMSCRIPTEN__
    if (!WebOPFS_Mount()) return 1;
#endif
    Sys_ResolveShareDirectory();
    Sys_ResolveHomeDirectory();
    CL_UpdateStartup(argv); /* a release downloaded last time goes in before anything is loaded (docs/updates.md) */
    Com_Init(argc, (cstring_t *)argv);
    Com_ParentWatchInit();
    Test_SetStop(Com_TestParentGone);

#ifdef __EMSCRIPTEN__
    /* The browser launcher passes its validated OPFS generation as argv
     * because PROXY_TO_PTHREAD runs main in a worker. */
    const char *web_data_dir = NULL;
    for (int i = 1; i < argc; i++) {
        static const char data_prefix[] = "+oww-data=";
        if (!strncmp(argv[i], data_prefix, sizeof(data_prefix) - 1)) {
            web_data_dir = argv[i] + sizeof(data_prefix) - 1;
            break;
        }
    }
    if (!web_data_dir || !*web_data_dir) {
        fprintf(stderr, "Open Work Work: no validated browser installation\n");
        return 1;
    }
    Cvar_Set("data", web_data_dir);
#endif
    cstring_t data_dir = Cvar_String("data", "");
#if defined(__APPLE__) && (TARGET_OS_IPHONE || TARGET_IPHONE_SIMULATOR)
    /* iOS has no command line: default to the Files-visible Documents folder
     * so a user-supplied War3.mpq Tree (Files/AirDrop/USB) just works. The
     * archived `data` cvar is an absolute container path, and iOS moves the
     * container on reinstall, so a saved path without war3.mpq is stale. */
    PATHSTR ios_data_dir = { 0 };
    if ((!data_dir || !*data_dir || !Sys_iOSHasWarcraftArchive(data_dir)) &&
        Sys_iOSDocumentsDir(ios_data_dir, sizeof(ios_data_dir))) {
        Cvar_Set("data", ios_data_dir);
        data_dir = Cvar_String("data", "");
        fprintf(stderr, "iOS data directory: %s\n", data_dir);
    }
    if (data_dir && *data_dir && !Sys_iOSHasWarcraftArchive(data_dir)) {
        fprintf(stderr, "No war3.mpq in %s\n", data_dir);
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR,
                                 "Warcraft III data not found",
                                 "Copy War3.mpq and War3Local.mpq (plus War3x.mpq and "
                                 "War3xLocal.mpq for The Frozen Throne) into "
                                 "On My iPad > OpenWarcraft3 using the Files app or "
                                 "Finder, then relaunch OpenWarcraft3.",
                                 NULL);
        return 1;
    }
#endif
#ifdef _WIN32
    if ((!data_dir || !*data_dir) &&
        Sys_DiscoverWarcraftDataDirectory(discovered_data_dir,
                                          sizeof(discovered_data_dir))) {
        Cvar_Set("data", discovered_data_dir);
        /* The desktop entry point presents the Frozen Throne glue UI.  A
         * first-run double-click therefore needs the expansion archives too;
         * command-line launches retain their explicit -tft/-roc choice. */
        Cvar_Set("fs_expansion", "1");
        data_dir = Cvar_String("data", "");
        fprintf(stderr, "Discovered Warcraft III data: %s\n", data_dir);
    }
#endif
#if !defined(__EMSCRIPTEN__) && !(defined(__APPLE__) && (TARGET_OS_IPHONE || TARGET_IPHONE_SIMULATOR)) && !defined(__ANDROID__)
    /* The launcher (docs/first-run-setup.md): the install, the edition, Play, updates and news, at every start that
     * does not go straight into the game. Its Play and Editor start this program again past it (-play, -editor) in
     * processes of their own, so a start that shows it ends when its window closes. A start past it sets data and
     * fs_expansion here; a dedicated server never shows it. */
    switch (CL_Launcher(argc, (cstring_t *)argv)) {
    case LAUNCH_PLAY:
        break;
    case LAUNCH_EDITOR: /* the editor (client/cl_editor.c) runs once the data is mounted */
        editor = true;
        break;
    case LAUNCH_QUIT:
        Sys_Quit(); /* the launcher's Restart starts the updated game again from here */
        break;
    }
    data_dir = Cvar_String("data", "");
#endif
    if (data_dir && *data_dir) {
        if (!FS_AddDataDirectory(data_dir)) {
            fprintf(stderr, "Failed to add data directory: %s\n", data_dir);
#ifdef _WIN32
            Sys_ShowStartupError(
                "The configured Warcraft III folder is unavailable.\n\n"
                "Start OpenWarcraft3 with:\n"
                "  openwarcraft3.exe -data \"C:\\path\\to\\Warcraft III\"\n\n"
                "The folder must contain war3.mpq.");
#endif
            return 1;
        }
        data = 1;
    }

    cstring_t extra_data_dir = Cvar_String("extra_data", "");
    if (extra_data_dir && *extra_data_dir) {
        FS_AddDataDirectory(extra_data_dir);
    }
    /* After the data folders: <home>/Maps holds the user's own maps and those received from LAN hosts. */
    FS_AddUserMapsDirectory();

    if (!data) {
        printf(USAGE);
#ifdef _WIN32
        Sys_ShowStartupError(
            "A compatible Warcraft III installation was not found.\n\n"
            "Install Warcraft III Classic, put openwarcraft3.exe in its folder, "
            "or start it with:\n"
            "  openwarcraft3.exe -data \"C:\\path\\to\\Warcraft III\"\n\n"
            "You can also set the WARCRAFT_III_PATH environment variable.");
#endif
        return 1;
    }
    if (editor) {
        /* The editor takes the launcher's window and renderer and runs no server or game module (docs/editor.md). */
        cstring_t editor_map;
        CL_EditorArgs(argc, (cstring_t const *)argv, &editor_map);
        Sys_Exit(CL_Editor(editor_map));
    }

    Game_StartupDiagnostics();

    PATHSTR resolved_map;
    PATHSTR load_map;
    cstring_t map = Cvar_String("map", "");
    cstring_t connect_addr = Cvar_String("connect", "");
    bool has_map = map && *map;
    bool has_connect_addr = connect_addr && *connect_addr;
    bool menu_mode = !has_map && !has_connect_addr;
    bool listen_server_mode = has_map && !has_connect_addr;
    bool load_map_from_save = false;
    unsigned short game_port = Sys_GamePort();

    if (has_map) {
        if (!Com_ResolveMapArgument(map, resolved_map, sizeof(resolved_map))) {
            return 1;
        }
        map = resolved_map;
    }
    if (!has_map) {
        for (int i = 1; i + 1 < COM_Argc(); i++) {
            if (strcmp(COM_Argv(i), "+load")) continue;
            if (SV_GetSaveMap(COM_Argv(i + 1), load_map, sizeof(load_map))) {
                map = load_map; has_map = true; listen_server_mode = !has_connect_addr; load_map_from_save = true;
            }
            break;
        }
    }
    bool dedicated = Cvar_Integer("dedicated", 0) != 0;

    /* Dedicated server mode: follow the Quake 2 convention of running the
     * server without the client stack.  Unlike Quake 2 which uses a
     * compile-time cl_null.c stub, we use runtime checks here because the
     * codebase is not yet structured for a separate dedicated target and
     * runtime branching keeps a single binary for both modes. */
    cls.key_dest = dedicated ? key_game : (menu_mode ? key_menu : key_game);
    cls.state = ca_disconnected;

    NET_Init();

    /* Headless test mode: `+test <pattern>` runs the in-engine test registry
     * without a map.  The game module is a link dependency, so its TEST()
     * constructors have already registered by the time we get here. */
    bool run_tests = false;
    bool run_online_check = false;
    bool has_load = false;
    for (int i = 1; i < COM_Argc(); i++) {
#if defined(BZ_EOS) && defined(BZ_TESTS)
        if (!strcmp(COM_Argv(i), "+online_acceptance")) run_online_check = true;
#endif
        if (!strcmp(COM_Argv(i), "+test")) { run_tests = true; break; }
        if (!strcmp(COM_Argv(i), "+load")) has_load = true;
    }

    if (dedicated) {
        // Dedicated server mode: no client stack, no SDL window.
        SV_Init();
        if (!has_map && !run_tests && !run_online_check && !has_load) {
            SV_InitGameProgs();
            if (!SV_HasExternalControl()) {
                fprintf(stderr, "Dedicated server requires +map <map> unless an external controller is active\n");
                return 1;
            }
        }
        if (has_map) {
            fprintf(stderr, "Dedicated server starting on map: %s\n", map);
            /* Call SV_Map directly instead of routing through the 'map' command,
             * because Com_Map_f -> CL_BeginLoadingMap requires the
             * client stack which is not initialized in dedicated mode. */
            SV_Map(map);
        }
        if (run_tests) {
            /* Bring up the real game module (gi + globals via GetGameAPI, then
             * ge->Init) so in-engine tests exercise the actual server import
             * table and can spawn entities / register models from the mounted
             * archives.  When a map was loaded, SV_Map already did this. */
            if (!has_map) {
                SV_InitGameProgs();
            }
            /* Fire the queued `test` command; Com_Test_f exits with the
             * failure count once the registry has run. */
            Cbuf_AddLateCommands();
            Cbuf_Execute();
        } else {
            Cbuf_AddLateCommands();
            Cbuf_Execute();
        }
    } else {
        SV_Init();
        CL_Init();
        if (load_map_from_save) {
            CL_BeginLoadingMap(map);
            SV_Map(map);
            if (SV_IsActive()) CL_SetLoadingProgress(0.05f);
        }
        Cbuf_AddLateCommands();

        if (has_connect_addr) {
            // Remote-client mode: skip the local server, connect over UDP.
            CL_Connect(connect_addr, game_port);
        } else if (listen_server_mode) {
            // Listen-server mode: show the client loading screen before the
            // synchronous server map load, mirroring Quake's loading plaque flow.
            /* Save-only startup has already prepared its map above; the late load command restores it. */
            if (!SV_IsActive()) {
                SV_Init();
                CL_BeginLoadingMap(map);
                SCR_UpdateScreen(0);
                SV_Map(map);
                if (SV_IsActive()) CL_SetLoadingProgress(0.05f);
            }
        }
        /* Startup map selectors are early CVars. Load first so the whole late command tail is deferred. */
        Cbuf_Execute();
        // Menu mode: UI runs client-side, no server connection needed (Quake 3 pattern)
    }

    fprintf(stderr, "OpenWarcraft3 initialized.\n\n");

    frame_state.previous_time = SDL_GetTicks();
    frame_state.frame_count = 0;
    frame_state.dedicated = dedicated;
#ifdef __EMSCRIPTEN__
    /* The launcher and storage mount must be ready before main() executes.
     * Browser scheduling yields to input, rendering and other page tasks. */
    emscripten_set_main_loop_arg(Main_Frame, &frame_state, 0, 1);
#else
    Uint64 performanceFrequency = SDL_GetPerformanceFrequency();
    while (true) {
        Uint64 frame_start = SDL_GetPerformanceCounter();
        Main_Frame(&frame_state);
        Com_LimitFrameRate(frame_start, performanceFrequency, dedicated);
    }
#endif

    return 0;
}
