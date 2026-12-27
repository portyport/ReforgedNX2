/* The program's start and end on the Switch 2: the log, the folders, the game's thread and the system's requests. */
#include "nx.h"
#include <dirent.h>
#include <sys/stat.h>

#define NX_MIN_MEMORY 1500 // MiB; the album's mode has a few hundred, a game's several thousand

int SDL_main(int argc, char **argv);
void __real_exit(int code) __attribute__((noreturn));

atomic_bool nx_quit, nx_focus = true;
static atomic_bool game_done;
static int game_code;
static pthread_t game_thread;
static bool game_running;

static bool Exists(char const *path) {
    struct stat st;
    return !stat(path, &st);
}

/* A dialog of the system, for what goes wrong before there is a picture or ends the game. */
static void ShowProblem(char const *text, char const *detail) {
    ErrorApplicationConfig config;
    fprintf(stderr, "[nx] %s %s\n", text, detail);
    if (R_FAILED(errorApplicationCreate(&config, text, detail))) return;
    errorApplicationSetNumber(&config, 1);
    errorApplicationShow(&config);
}

/* The settings a console starts with. They are the player's from then on, so they are written once: to a new file, or
 * after the lines of one from a build whose defaults were others (nx_defaults, which the game saves with the rest). */
#define NX_DEFAULTS "seta nx_defaults \"7\"\nseta scr_showfps \"2\"\nseta scr_fps_log \"5\""

static bool FileHas(char const *path, char const *text) {
    char line[512];
    bool found = false;
    FILE *file = fopen(path, "r");
    while (file && !found && fgets(line, sizeof(line), file)) found = strstr(line, text);
    if (file) fclose(file);
    return found;
}

static void WriteFirstConfig(void) {
    char const *const path = NX_ROOT "/save/config.cfg";
    bool const old = Exists(path);
    if (old && FileHas(path, "nx_defaults \"7\"")) return;
    bool const sixth = old && FileHas(path, "nx_defaults \"6\"");
    bool const fifth = old && FileHas(path, "nx_defaults \"5\"");
    bool const fourth = old && FileHas(path, "nx_defaults \"4\"");
    bool const third = old && FileHas(path, "nx_defaults \"3\"");
    FILE *file = fopen(path, "a");
    if (!file) { fprintf(stderr, "[nx] cannot write %s: %s\n", path, strerror(errno)); return; }
    /* The seventh has presets. A saved file starts with the finest at 60 frames a second, which is the nearest to what the
     * builds before set; its own settings stay behind Custom. */
    fprintf(file, "\nseta r_preset \"%d\"", old ? 4 : 3);
    if (sixth || fifth) { /* the sixth measures */
        fputs("\n" NX_DEFAULTS "\n", file);
        fclose(file);
        return;
    }
    /* The fifth's stick speeds and dead zone are in the Handheld profile, for whoever plays with it. */
    if (fourth) {
        if (FileHas(path, "cl_gamepad_profile \"1\"")) fputs("\nexec pad_handheld.cfg", file);
        fputs("\nseta r_auto_scale \"1\"\n" NX_DEFAULTS "\n", file);
        fclose(file);
        return;
    }
    if (!old) fputs("\nseta vid_native \"1\"\nseta vid_fullscreen \"1\"\nseta r_vsync \"1\"\nseta cl_gamepad \"1\"\n"
                    "seta cl_launcher \"0\"\n", file);
    if (!third && (!old || !FileHas(path, "r_graphics \"2\""))) fputs("\nseta r_graphics \"1\"", file);
    if (!third && (!old || !FileHas(path, "nx_defaults \"2\"")))
        fputs("\nseta cl_gamepad_profile \"1\"\nexec pad_handheld.cfg", file);
    else if (FileHas(path, "cl_gamepad_profile \"1\""))
        fputs("\nexec pad_handheld.cfg", file);
    fputs("\n" NX_DEFAULTS "\nseta r_auto_scale \"1\"\n", file);
    /* The third's lines may have been changed by the player since; only what is new follows them. */
    fputs(third ? "seta r_foliage \"3\"\nseta r_anisotropy \"8\"\nseta r_fxaa \"1\"\n" : "exec reforged_defaults.cfg\n", file);
    fclose(file);
}

/* The program with the Quenching Mod inside starts with it on. The other one saves r_quenching 0 without anyone having
 * chosen so: this comes once, whatever is saved, and from then on the setting is the player's. */
#define NX_QUENCHING "seta nx_quenching \"1\""

static void BeginWithQuenching(void) {
    char const *const path = NX_ROOT "/save/config.cfg";
    if (!Exists("romfs:/share/quenching/files.txt") || FileHas(path, NX_QUENCHING)) return;
    FILE *file = fopen(path, "a");
    if (!file) { fprintf(stderr, "[nx] cannot write %s: %s\n", path, strerror(errno)); return; }
    fputs("\nseta r_quenching \"1\"\n" NX_QUENCHING "\n", file);
    fclose(file);
}

/* A script of console commands on the card, test.cfg, is run once, over a copy of the player's settings: what it changes
 * and the pictures it takes stay in the folder test (docs/nx/switch2.md#a-test-that-runs-by-itself). */
#define NX_TEST NX_ROOT "/test"
static bool testing;

static void CopySettings(char const *from, char const *to) {
    char bytes[4096];
    size_t got;
    FILE *in = fopen(from, "rb"), *out = in ? fopen(to, "wb") : NULL;
    while (out && (got = fread(bytes, 1, sizeof(bytes), in)) > 0) fwrite(bytes, 1, got, out);
    if (out) fclose(out);
    if (in) fclose(in);
}

static bool PrepareTest(void) {
    if (!Exists(NX_ROOT "/test.cfg")) return false;
    mkdir(NX_TEST, 0777), mkdir(NX_TEST "/save", 0777);
    remove(NX_TEST "/run.cfg");
    if (rename(NX_ROOT "/test.cfg", NX_TEST "/run.cfg")) { fprintf(stderr, "[nx] test.cfg: %s\n", strerror(errno)); return false; }
    CopySettings(NX_ROOT "/save/config.cfg", NX_TEST "/save/config.cfg");
    chdir("sdmc:" NX_TEST); /* where pictures go */
    fprintf(stderr, "[nx] test.cfg runs; settings and saves are those of " NX_TEST "\n");
    return true;
}

static void *RunGame(void *unused) {
    char *argv[] = { NX_ROOT "/reforged.nro", "-play", "-data", NX_ROOT "/game", "+set", "com_cmdfile", "sdmc:" NX_TEST "/run.cfg", NULL };
    (void)unused;
    exit(SDL_main(testing ? 7 : 4, argv)); /* exit is ours, below */
    return NULL;
}

/* A thread other than the main one must not end the program: control goes back to the program that started this one,
 * on the calling thread's stack. The game's thread leaves its code and ends; main does the rest. */
__attribute__((noreturn)) void __wrap_exit(int code) {
    if (!game_running || !pthread_equal(pthread_self(), game_thread)) __real_exit(code);
    game_code = code;
    atomic_store(&game_done, true);
    NX_LeaveThread();
}

/* The way back to the program that started this one, with none of our threads left. */
static int End(int code) {
    int const left = NX_WaitForThreads(1, 2000); /* the log's */
    fprintf(stderr, "[nx] ended with %d", code);
    if (left > 0) fprintf(stderr, ", %d threads still run", left);
    fputc('\n', stderr);
    socketExit();
    romfsExit();
    fflush(NULL);
    NX_CloseLog();
    return code;
}

/* How fast a core runs, by additions that each wait for the one before: one a cycle. The best of a few, since another
 * thread may come between. A whole session once ran at half speed (docs/nx/performance.md), and nothing in the log said so. */
static int CoreMHz(void) {
    u64 best = UINT64_MAX;
    for (int i = 0; i < 5; i++) {
        u64 n = 1000, sum = 0;
        u64 const start = armGetSystemTick();
        __asm__ volatile("1:\n.rept 100\nadd %1, %1, %0\n.endr\nsubs %0, %0, #1\nb.ne 1b\n" : "+r"(n), "+r"(sum) : : "cc");
        u64 const ns = armTicksToNs(armGetSystemTick() - start);
        if (ns < best) best = ns;
    }
    return best ? (int)(100000000ull / best) : 0;
}

/* What the system says of a clock, in MHz, or -1 where it does not tell. Nothing is set. */
static int ClockMHz(PcvModuleId module) {
    ClkrstSession session;
    u32 hz = 0;
    if (R_FAILED(clkrstOpenSession(&session, module, 3))) return -1;
    bool const told = R_SUCCEEDED(clkrstGetClockRate(&session, &hz));
    clkrstCloseSession(&session);
    return told ? (int)(hz / 1000000) : -1;
}

/* A line when the speed, the system's clocks, the charger or the battery's state is another than the last one told. */
static void TellSpeed(void) {
    typedef struct { int mhz, config, charger, state, cpu, gpu, memory; } speed_t;
    static speed_t told;
    speed_t now = { CoreMHz(), 0, -1, -1, -1, -1, -1 };
    u32 config = 0, charge = 0;
    PsmChargerType charger;
    PsmBatteryVoltageState state;
    appletGetCurrentPerformanceConfiguration(&config);
    now.config = (int)config;
    bool power = R_SUCCEEDED(psmInitialize()); /* a system that does not let us ask says so, and the line says -1 */
    if (power) {
        if (R_SUCCEEDED(psmGetChargerType(&charger))) now.charger = (int)charger;
        if (R_SUCCEEDED(psmGetBatteryVoltageState(&state))) now.state = (int)state;
        power = R_SUCCEEDED(psmGetBatteryChargePercentage(&charge));
        psmExit();
    }
    if (R_SUCCEEDED(clkrstInitialize())) {
        now.cpu = ClockMHz(PcvModuleId_CpuBus), now.gpu = ClockMHz(PcvModuleId_GPU), now.memory = ClockMHz(PcvModuleId_EMC);
        clkrstExit();
    }
    if (abs(now.mhz - told.mhz) * 20 <= told.mhz) now.mhz = told.mhz; /* a measurement is never twice the same */
    if (!memcmp(&now, &told, sizeof(now))) return;
    fprintf(stderr, "[nx] a core runs at %d MHz, configuration %#x, battery %d%% in state %d, charger %d; the system's clocks: %d, graphics %d, memory %d\n",
            now.mhz, (unsigned)now.config, power ? (int)charge : -1, now.state, now.charger, now.cpu, now.gpu, now.memory);
    told = now;
}

/* A memory clock that another program raised stays raised when that program ends, and with it the console runs at
 * half speed on battery. Put back to the system's own rate at the start and when the console is
 * docked or undocked; never above it, and no more often, so that a tool the player set up for this keeps the last word. */
static void ResetMemoryClock(void) {
    static int mode = -1;
    static bool ours;
    int const now = (int)appletGetOperationMode();
    if (now == mode) return;
    mode = now;
    int const usual = now == (int)AppletOperationMode_Console ? 3200 : 2133;
    ClkrstSession session;
    if (R_FAILED(clkrstInitialize())) return;
    int const before = ClockMHz(PcvModuleId_EMC);
    if ((before > usual + 10 || (ours && before >= 0 && before < usual - 10)) && R_SUCCEEDED(clkrstOpenSession(&session, PcvModuleId_EMC, 3))) {
        Result const set = clkrstSetClockRate(&session, (u32)usual * 1000000u);
        clkrstCloseSession(&session);
        ours |= R_SUCCEEDED(set);
        fprintf(stderr, "[nx] the memory clock was %d MHz, usual is %d: set back (%#x), now %d\n", before, usual, (unsigned)set, ClockMHz(PcvModuleId_EMC));
    }
    clkrstExit();
}

int main(int argc, char **argv) {
    (void)argc, (void)argv;
    chdir("sdmc:/"); /* before any path without a device */
    mkdir("/switch", 0777), mkdir(NX_ROOT, 0777), mkdir(NX_ROOT "/save", 0777), mkdir(NX_ROOT "/game", 0777);
    if (Exists(NX_ROOT "/reforged.log")) remove(NX_ROOT "/reforged-previous.log"), rename(NX_ROOT "/reforged.log", NX_ROOT "/reforged-previous.log");
    if (NX_OpenLog(NX_ROOT "/reforged.log") && freopen("log:", "w", stderr)) {
        setvbuf(stderr, NULL, _IOLBF, 4096);
        dup2(fileno(stderr), STDOUT_FILENO);
        setvbuf(stdout, NULL, _IOLBF, 4096);
    }
    u64 cores = 0, total = 0;
    svcGetInfo(&cores, InfoType_CoreMask, CUR_PROCESS_HANDLE, 0);
    svcGetInfo(&total, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0);
    fprintf(stderr, "[nx] Reforged NX, applet type %d, core mask %#llx, memory %llu MiB\n", (int)appletGetAppletType(),
            (unsigned long long)cores, (unsigned long long)(total >> 20));
    Result const files = romfsInit();
    if (R_FAILED(files)) { ShowProblem("The program file is damaged.", "Its built-in files could not be opened. Copy reforged.nro again."); return End(1); }
    if (R_FAILED(socketInitializeDefault())) fprintf(stderr, "[nx] no sockets: network games are unavailable\n");
    if (total >> 20 < NX_MIN_MEMORY) {
        ShowProblem("There is too little memory in this mode.",
                    "Start the homebrew menu from a game and not from the album: hold R while you open the game.");
        return End(1);
    }
    if (!Exists(NX_ROOT "/game/Data") && !Exists(NX_ROOT "/game/War3.mpq") && !Exists(NX_ROOT "/game/war3.mpq")) {
        ShowProblem("Warcraft III was not found.",
                    "Copy the Warcraft III folder's contents (Data, .build.info and the rest) to\n\n"
                    "SD card: /switch/reforged-nx/game");
        return End(1);
    }
    WriteFirstConfig();
    BeginWithQuenching();
    testing = PrepareTest();
    setenv("RECOMPLAUNCHER_DATA", testing ? NX_TEST "/save" : NX_ROOT "/save", 1); /* common/main.c: the folder of everything the player owns */
    setenv("BZ_VK_CACHE", NX_ROOT "/save/pipelines.bin", 1);
    u32 speed = 0; /* names the clocks the system gives the program */
    bool const told = R_SUCCEEDED(appletGetCurrentPerformanceConfiguration(&speed));
    fprintf(stderr, "[nx] docked=%d, performance mode %d, configuration %#x%s\n", appletGetOperationMode() == AppletOperationMode_Console,
            (int)appletGetPerformanceMode(), (unsigned)speed, told ? "" : " (not told)");
    appletSetFocusHandlingMode(AppletFocusHandlingMode_SuspendHomeSleep);

    game_running = true;
    int const failed = NX_StartThread(&game_thread, NX_GAME_STACK, RunGame, NULL);
    if (failed) { ShowProblem("The game could not start.", strerror(failed)); return End(1); }
    int waited = 0;
    for (u32 pass = 0; !atomic_load(&game_done); pass++) {
        if (pass % 250 == 0) TellSpeed(), ResetMemoryClock(); /* every 5 s, 0.5 ms of work; the log has the speed before and after */
        if (!atomic_load(&nx_quit) && !appletMainLoop()) atomic_store(&nx_quit, true);
        else atomic_store(&nx_focus, appletGetFocusState() == AppletFocusState_InFocus);
        if (atomic_load(&nx_quit) && ++waited > 250) { /* the system closes the program: nothing goes on after it */
            fprintf(stderr, "[nx] the game did not end in 5 s\n");
            NX_CloseLog();
            svcExitProcess();
        }
        svcSleepThread(20000000);
    }
    pthread_join(game_thread, NULL);
    if (game_code) ShowProblem("The game stopped because of an error.", "The last lines of /switch/reforged-nx/reforged.log say which.");
    return End(game_code);
}
