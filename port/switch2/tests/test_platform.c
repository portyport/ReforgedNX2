/* The Switch 2 platform layer's own logic, on a PC (port/switch2/tests/run.sh). */
#include "../src/nx_posix.c"
#include "../src/nx_audio.c"
#include "../src/nx_input.c"
#include "../src/nx_log.c"

static int failed, checked;
#define CHECK(x) (checked++, (x) ? (void)0 : (void)(failed++, printf("line %d: %s\n", __LINE__, #x)))

typeof(fake) fake;
atomic_bool nx_quit, nx_focus = true;
static bool typing;
SDL_bool SDL_IsTextInputActive(void) { return typing; }
Uint32 SDL_GetTicks(void) { return (Uint32)(fake.ns / 1000000); }
int SDL_SetError(char const *text, ...) { (void)text; return -1; }
void NX_WindowSize(int *w, int *h) { *w = 1280, *h = 720; }
void NX_RunKeyboard(void) {}
int NX_StartThread(pthread_t *out, size_t stack, void *(*run)(void *), void *arg) { (void)stack; return pthread_create(out, NULL, run, arg); }

/* ---- the log ---- */

int AddDevice(devoptab_t const *added) { return added == &device ? 5 : -1; }

/* More than fits at once, from two threads: every line is in the file, whole and in its thread's order. */
static void *Talk(void *who) {
    char line[64];
    for (int i = 0; i < 9000; i++)
        TakeText(NULL, NULL, line, (size_t)snprintf(line, sizeof(line), "%c a line of the log that is %d\n", *(char *)who, i));
    return NULL;
}
static void TestLog(char const *root) {
    char path[NX_PATH], line[64], who;
    int next[2] = { 0 }, at;
    bool good = true;
    pthread_t other;
    snprintf(path, sizeof(path), "%s/test.log", root);
    CHECK(NX_OpenLog(path) && !pthread_create(&other, NULL, Talk, "b"));
    Talk("a");
    pthread_join(other, NULL);
    NX_CloseLog();
    CHECK(TakeText(NULL, NULL, "late", 4) == 4); /* neither waits nor is written */
    FILE *file = fopen(path, "rb");
    CHECK(file != NULL);
    while (file && fgets(line, sizeof(line), file))
        good &= sscanf(line, "%c a line of the log that is %d", &who, &at) == 2 && (who == 'a' || who == 'b') && at == next[who - 'a']++;
    if (file) fclose(file);
    CHECK(good && next[0] == 9000 && next[1] == 9000);
}

/* ---- files ---- */

static bool Holds(char const *path, char const *text) {
    char got[64] = "";
    FILE *file = fopen(path, "rb");
    if (!file) return false;
    size_t const n = fread(got, 1, sizeof(got) - 1, file);
    fclose(file);
    return n == strlen(text) && !strcmp(got, text);
}
static void Put(int dir, char const *name, char const *text) {
    int const fd = openat(dir, name, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0600);
    CHECK(fd >= 0 && write(fd, text, strlen(text)) == (ssize_t)strlen(text) && !fsync(fd) && !close(fd));
}

static void TestFiles(char const *root) {
    struct stat st;
    char path[NX_PATH];
    int const dir = open(root, O_RDONLY | O_DIRECTORY);
    CHECK(dir >= FOLDER_FIRST);
    CHECK(!mkdirat(dir, "live", 0700) && !fstatat(dir, "live", &st, 0) && S_ISDIR(st.st_mode));
    int const live = openat(dir, "live", O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
    CHECK(live >= FOLDER_FIRST && live != dir && !fstat(live, &st) && S_ISDIR(st.st_mode) && !fsync(live));
    Put(live, "a.sav", "first"), Put(live, "b.sav", "second");
    CHECK(openat(live, "a.sav", O_RDONLY | O_DIRECTORY) < 0 && errno == ENOTDIR);
    CHECK(openat(live, "none", O_RDONLY) < 0 && errno == ENOENT);
    CHECK(!renameat(live, "b.sav", live, "a.sav"));
    snprintf(path, sizeof(path), "%s/live/a.sav", root), CHECK(Holds(path, "second"));
    CHECK(fstatat(live, "b.sav", &st, 0) < 0 && fstatat(live, "a.sav.replaced", &st, 0) < 0);
    CHECK(renameat(live, "none", live, "a.sav") < 0 && Holds(path, "second"));
    int const file = openat(live, "a.sav", O_RDONLY);
    char part[4] = "", next[2] = "";
    CHECK(pread(file, part, 3, 2) == 3 && !strcmp(part, "con") && read(file, next, 1) == 1 && next[0] == 's');
    close(file);
    int const scan = openat(dir, "live", O_RDONLY | O_DIRECTORY);
    DIR *entries = fdopendir(scan);
    int seen = 0;
    CHECK(entries != NULL);
    for (struct dirent *entry; entries && (entry = readdir(entries));) seen += !strcmp(entry->d_name, "a.sav");
    CHECK(seen == 1 && !closedir(entries) && close(scan) < 0); /* fdopendir took it over */
    CHECK(unlinkat(dir, "live", AT_REMOVEDIR) < 0 && !unlinkat(live, "a.sav", 0) && !unlinkat(dir, "live", AT_REMOVEDIR));
    CHECK(!close(live) && !close(dir) && close(dir) < 0 && errno == EBADF);
    for (int i = 0; i < FOLDERS; i++) CHECK(!folders[i]);
}

/* ---- sound ---- */

static s16 heard[48000 * 2];
static size_t heard_frames;
static AudioOutBuffer *waiting[8];
static unsigned put, took;
Result audoutInitialize(void) { return 0; }
void audoutExit(void) {}
Result audoutStartAudioOut(void) { return 0; }
Result audoutStopAudioOut(void) { return 0; }
Result audoutAppendAudioOutBuffer(AudioOutBuffer *b) { waiting[put++ % 8] = b; return 0; }
Result audoutWaitPlayFinish(AudioOutBuffer **b, u32 *n, u64 ns) { (void)b, (void)ns; *n = 0; return 0; }
Result audoutGetReleasedAudioOutBuffer(AudioOutBuffer **b, u32 *n) {
    *n = took != put;
    if (!*n) return 0;
    *b = waiting[took++ % 8];
    size_t const frames = SDL_min((size_t)(*b)->data_size / 4, SDL_arraysize(heard) / 2 - heard_frames);
    memcpy(heard + 2 * heard_frames, (*b)->buffer, frames * 4), heard_frames += frames;
    if (!frames) svcSleepThread(1000000);
    return 0;
}
static double played;
static void Tone(void *unused, Uint8 *out, int bytes) { /* 1000 Hz left, 9000 Hz right */
    (void)unused;
    for (int i = 0; i < bytes / 4; i++, played++) {
        ((s16 *)out)[2 * i] = (s16)lrint(20000 * sin(2 * M_PI * 1000 * played / 44100));
        ((s16 *)out)[2 * i + 1] = (s16)lrint(20000 * sin(2 * M_PI * 9000 * played / 44100));
    }
}
/* The tone's strength, and what else is there, in the heard samples of one side. */
static void Measure(int side, double hz, double *tone, double *rest) {
    double s = 0, c = 0, all = 0;
    int const from = 4800, n = 38400; /* whole periods of both tones */
    for (int i = 0; i < n; i++) {
        double const v = heard[2 * (from + i) + side], a = 2 * M_PI * hz * i / 48000;
        s += v * sin(a), c += v * cos(a), all += v * v;
    }
    *tone = 2 * hypot(s, c) / n;
    *rest = sqrt(fmax(0, all / n - *tone * *tone / 2));
}
static void TestSound(void) {
    SDL_AudioSpec want = { .freq = 44100, .format = AUDIO_S16SYS, .channels = 2, .samples = 512, .callback = Tone }, have;
    double tone, rest;
    CHECK(!SDL_OpenAudioDevice(NULL, 1, &want, &have, 0));
    SDL_AudioDeviceID const device = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
    CHECK(device && have.freq == 44100 && have.size == 2048);
    CHECK(!SDL_OpenAudioDevice(NULL, 0, &want, &have, 0));
    SDL_PauseAudioDevice(device, 0);
    for (int i = 0; i < 5000 && __atomic_load_n(&heard_frames, __ATOMIC_RELAXED) < 48000; i++) svcSleepThread(1000000);
    SDL_CloseAudioDevice(device);
    CHECK(heard_frames == 48000);
    Measure(0, 1000, &tone, &rest), printf("1000 Hz: %.0f, rest %.1f\n", tone, rest), CHECK(fabs(tone - 20000) < 100 && rest < 20);
    Measure(1, 9000, &tone, &rest), printf("9000 Hz: %.0f, rest %.1f\n", tone, rest), CHECK(fabs(tone - 20000) < 400 && rest < 40);
}

/* ---- input ---- */

static SDL_Event got[64];
static int Pump(void) {
    int n = 0;
    fake.ns += 5000000;
    while (n < 64 && SDL_PollEvent(got + n)) n++;
    return n;
}
static void TestInput(void) {
    NX_InitInput();
    CHECK(Pump() == 1 && got[0].type == SDL_CONTROLLERDEVICEADDED);
    CHECK(!Pump());
    fake.held = HidNpadButton_A | HidNpadButton_ZL, fake.stick[0].y = 32767;
    CHECK(Pump() == 3 && got[0].type == SDL_CONTROLLERBUTTONDOWN && got[0].cbutton.button == SDL_CONTROLLER_BUTTON_A &&
          got[1].caxis.axis == SDL_CONTROLLER_AXIS_LEFTY && got[1].caxis.value == -32767 && got[2].caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERLEFT);
    atomic_store(&nx_focus, false); /* the home menu: nothing stays held */
    CHECK(Pump() == 4 && got[0].window.event == SDL_WINDOWEVENT_FOCUS_LOST && got[1].type == SDL_CONTROLLERBUTTONUP);
    atomic_store(&nx_focus, true), fake.held = 0, fake.stick[0].y = 0, Pump();

    int x, y;
    SDL_PushEvent(&(SDL_Event){ .motion = { .type = SDL_MOUSEMOTION, .x = 100, .y = 50 } }), Pump(); /* the game's stick cursor */
    fake.joycon = (PadPointer){ .active = true, .engaged = true, .side = PadPointerSide_Right, .delta_x = 15, .delta_y = -6, .buttons_cur = 1 };
    fake.held = HidNpadButton_R | HidNpadButton_L;
    CHECK(Pump() == 3 && got[0].type == SDL_MOUSEMOTION && got[0].motion.x == 110 && got[0].motion.y == 46 && got[0].motion.xrel == 10 &&
          got[1].type == SDL_MOUSEBUTTONDOWN && got[1].button.button == SDL_BUTTON_LEFT && got[1].button.x == 110 &&
          got[2].cbutton.button == SDL_CONTROLLER_BUTTON_LEFTSHOULDER);
    CHECK(SDL_GetMouseState(&x, &y) == SDL_BUTTON_LMASK && x == 110 && y == 46);
    atomic_store(&nx_joycon_speed, 200); /* its speed in percent, from the options */
    CHECK(Pump() == 1 && got[0].motion.x == 130 && got[0].motion.y == 38);
    atomic_store(&nx_joycon_speed, 0); /* no mouse: the shoulder button is the controller's again */
    Pump();
    CHECK(SDL_GetMouseState(&x, &y) == 0 && x == 130 && y == 38);
    atomic_store(&nx_joycon_speed, 100), Pump();
    fake.joycon = (PadPointer){ 0 }, fake.held = 0;
    CHECK(Pump() == 2 && got[0].type == SDL_MOUSEBUTTONUP);

    fake.touch.count = 2, fake.touch.touches[0] = (HidTouchState){ .finger_id = 7, .x = 640, .y = 360 };
    fake.touch.touches[1] = (HidTouchState){ .finger_id = 9, .x = 320, .y = 180 };
    CHECK(Pump() == 2 && got[0].type == SDL_FINGERDOWN && got[0].tfinger.x == 0.5f && got[1].tfinger.fingerId == 9);
    fake.touch.count = 1, fake.touch.touches[0] = fake.touch.touches[1], fake.touch.touches[0].x = 640;
    CHECK(Pump() == 2 && got[0].type == SDL_FINGERUP && got[0].tfinger.fingerId == 7 && got[1].type == SDL_FINGERMOTION && got[1].tfinger.dx == 0.25f);
    fake.touch.count = 0, CHECK(Pump() == 1 && got[0].type == SDL_FINGERUP && got[0].tfinger.fingerId == 9);

    typing = true, fake.keys.modifiers = HidKeyboardModifier_Shift, fake.keys.keys[0] = 1ull << SDL_SCANCODE_1;
    CHECK(Pump() == 2 && got[0].key.keysym.sym == SDLK_1 && got[0].key.keysym.mod == KMOD_LSHIFT && !strcmp(got[1].text.text, "!"));
    fake.keys.modifiers = 0, fake.keys.keys[0] = 1ull << SDL_SCANCODE_SLASH;
    CHECK(Pump() == 3 && !strcmp(got[2].type == SDL_TEXTINPUT ? got[2].text.text : got[1].text.text, "/"));
    fake.keys.keys[0] = 1ull << SDL_SCANCODE_SPACE, CHECK(Pump() == 3);
    bool space = false;
    for (int i = 0; i < 3; i++) space |= got[i].type == SDL_TEXTINPUT && !strcmp(got[i].text.text, " ");
    CHECK(space);
    CHECK(SDL_GetScancodeFromName("F10") == SDL_SCANCODE_F10 && SDL_GetKeyFromName("a") == SDLK_a && SDL_GetKeyFromName("Escape") == SDLK_ESCAPE);
    CHECK(KeyOf(SDL_SCANCODE_F1) == SDLK_F1 && KeyOf(SDL_SCANCODE_KP_1) == SDLK_KP_1);

    mouse_sample = 5, fake.mouse = (HidMouseState){ .sampling_number = 6, .wheel_delta_y = 120 };
    bool wheel = false;
    for (int i = 0, n = Pump(); i < n; i++) wheel |= got[i].type == SDL_MOUSEWHEEL && got[i].wheel.y == 1;
    CHECK(wheel);
    CHECK(Pump() == 0);
    atomic_store(&nx_quit, true), CHECK(Pump() == 1 && got[0].type == SDL_QUIT), CHECK(!Pump());
    for (int i = 0; i < NX_EVENTS + 5; i++) SDL_PushEvent(&(SDL_Event){ .type = SDL_USEREVENT });
    int n = 0;
    while (TakeEvent(got)) n++;
    CHECK(n == NX_EVENTS);
}

int main(int argc, char **argv) {
    TestFiles(argc > 1 ? argv[1] : "."), TestSound(), TestInput(), TestLog(argc > 1 ? argv[1] : ".");
    printf("%d of %d checks passed\n", checked - failed, checked);
    return failed != 0;
}
