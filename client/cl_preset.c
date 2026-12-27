/* r_preset: the settings of a graphics preset, set together (docs/video-and-graphics-options.md#presets).
 *
 * The Options pages and the console only set the cvar; CL_PresetFrame sees it and sets the rest. A setting of the preset
 * that the player then changes makes it Custom, which keeps the player's own values: they come back with it. */
#include "client.h"
#include "cl_preset.h"

#ifdef __SWITCH__
#define PRESET_PICK(CONSOLE, DESKTOP) CONSOLE
int NX_ScreenRate(int want); // port/switch2/src/nx_video.c
void NX_ScreenLines(int lines);
#else
#define PRESET_PICK(CONSOLE, DESKTOP) DESKTOP
#endif
#define LEAVE (-1) // the preset has nothing to say about it: a desktop's frame limit is its screen's

/* From the fastest to the finest. A console draws the 3D view smaller by itself where a frame would take too long; a
 * desktop's renderer cannot measure that, so its faster presets draw it smaller always. From Quality on no view is drawn
 * smaller than the screen: enlarging one, by whatever means, costs more of the grass than any other setting here
 * (docs/video-and-graphics-options.md#what-scaling-costs). A console's Maximum draws more than the screen shows. */
static struct { cstring_t cvar; int value[PRESET_COUNT - 1]; } const preset_rows[] = {
    { "com_maxfps",          { PRESET_PICK(120, LEAVE), PRESET_PICK(60, LEAVE), PRESET_PICK(60, LEAVE), PRESET_PICK(60, LEAVE), PRESET_PICK(30, LEAVE) } },
    { "r_auto_scale",        { PRESET_PICK(1, LEAVE), PRESET_PICK(1, LEAVE), PRESET_PICK(1, LEAVE), PRESET_PICK(0, LEAVE), PRESET_PICK(1, LEAVE) } },
    { "r_render_scale",      { PRESET_PICK(100, 67), PRESET_PICK(100, 80), 100, 100, PRESET_PICK(150, 100) } },
    { "r_upscale",           { 1, 1, 1, 1, 1 } },
    { "r_sharpen",           { 50, 50, 50, 50, 50 } },
    { "r_fxaa",              { 1, 1, 1, 1, 1 } },
    { "r_anisotropy",        { 2, 4, 8, 16, 16 } },
    { "r_particles",         { 1, 2, 2, 2, 2 } },
    { "r_unit_shadows",      { 3, 3, 2, 4, 4 } }, /* 3 is the coarse map, 2 the middle one */
    { "r_foliage",           { 1, 2, 3, 3, 3 } },
    { "r_ambient_occlusion", { 0, 0, 1, 1, 1 } },
    { "r_point_shadows",     { 0, 1, 1, 3, 3 } },
    { "r_water_quality",     { 0, 1, 2, 2, 3 } },
    { "r_auto_scale_least",  { 0, 0, 0, 0, 100 } }, /* last: r_preset_own of older builds has no value for it */
};
#define PRESET_ROWS (sizeof(preset_rows) / sizeof(*preset_rows))

static int preset_now;     /* the one whose settings are in place */
static int preset_left;    /* a changed setting made it Custom: changed back, this is it again */
static bool preset_begun;

static void CL_PresetSet(cstring_t cvar, long value) {
    char text[16];
    snprintf(text, sizeof(text), "%ld", value);
    Cvar_Set(cvar, text);
}

static int CL_PresetValue(uint32_t row, int preset) { return preset_rows[row].value[preset - 1]; }

static bool CL_PresetHolds(int preset) {
    FOR_LOOP(i, PRESET_ROWS) {
        int const want = CL_PresetValue(i, preset);
        if (want != LEAVE && atoi(Cvar_String(preset_rows[i].cvar, "0")) != want) return false;
    }
    return true;
}

/* The player's own values, in the order of the rows. */
static void CL_PresetKeepOwn(void) {
    char text[256];
    int used = 0;
    FOR_LOOP(i, PRESET_ROWS)
        used += snprintf(text + used, sizeof(text) - used, "%s%d", i ? " " : "", atoi(Cvar_String(preset_rows[i].cvar, "0")));
    Cvar_Set("r_preset_own", text);
}

static void CL_PresetPutOwnBack(void) {
    char text[256], *at = text, *stop;
    snprintf(text, sizeof(text), "%s", Cvar_String("r_preset_own", ""));
    FOR_LOOP(i, PRESET_ROWS) {
        long const value = strtol(at, &stop, 10);
        if (stop == at && !i) return; /* nothing kept */
        at = stop; /* a row that an older build did not keep: 0, its default */
        if (atoi(Cvar_String(preset_rows[i].cvar, "0")) != value) CL_PresetSet(preset_rows[i].cvar, value);
    }
}

/* What was played with, for the frame rates that follow in the log. */
static void CL_PresetLog(void) {
    static cstring_t const names[PRESET_COUNT] = { "Custom", "Speed", "Performance", "Balanced", "Quality", "Maximum" };
    fprintf(stderr, "[preset] %s:", names[preset_now]);
    FOR_LOOP(i, PRESET_ROWS) fprintf(stderr, " %s %s", preset_rows[i].cvar, Cvar_String(preset_rows[i].cvar, "0"));
    fprintf(stderr, "\n");
}

void CL_ScreenRateFrame(void) {
#ifdef __SWITCH__
    static uint32_t next;
    static int asked = -1, lines;
    int const limit = Cvar_Integer("com_maxfps", 0), want = limit <= 0 || limit > 60 || 60 % limit ? 120 : 60, tv = Cvar_Integer("vid_tv_lines", 1080);
    if (want == asked && tv == lines && (int32_t)(SDL_GetTicks() - next) < 0) return;
    /* The system changes the screen's rate some pictures later, or not at all: a television of 60 Hz, or a setting of the console. */
    int const shown = NX_ScreenRate(want);
    if (shown != Cvar_Integer("vid_refresh", 0)) CL_PresetSet("vid_refresh", shown);
    NX_ScreenLines(tv);
    asked = want, lines = tv, next = SDL_GetTicks() + 1000;
#endif
}

void CL_PresetFrame(void) {
    int wanted = atoi(Cvar_String("r_preset", "0"));
    if (wanted < 0 || wanted >= PRESET_COUNT) wanted = PRESET_CUSTOM;
    int const before = preset_now;
    if (wanted == preset_now) {
        if (wanted != PRESET_CUSTOM && !CL_PresetHolds(wanted)) {
            preset_left = wanted, preset_now = PRESET_CUSTOM;
            Cvar_Set("r_preset", "0");
        } else if (preset_left && CL_PresetHolds(preset_left)) {
            preset_now = preset_left, preset_left = 0;
            CL_PresetSet("r_preset", preset_now);
        }
        if (!preset_begun || preset_now != before) CL_PresetLog();
        preset_begun = true;
        return;
    }
    /* A saved preset is set again at the start, so that a new build's values for it arrive. */
    if (wanted == PRESET_CUSTOM) CL_PresetPutOwnBack();
    else {
        if (preset_now == PRESET_CUSTOM && (preset_begun || !*Cvar_String("r_preset_own", ""))) CL_PresetKeepOwn();
        FOR_LOOP(i, PRESET_ROWS) {
            int const want = CL_PresetValue(i, wanted);
            if (want != LEAVE && atoi(Cvar_String(preset_rows[i].cvar, "0")) != want) CL_PresetSet(preset_rows[i].cvar, want);
        }
    }
    preset_now = wanted, preset_left = 0, preset_begun = true;
    CL_PresetLog();
}

#ifdef BZ_TESTS
#include "shared/test.h"
static int preset_cvar(cstring_t name) { return atoi(Cvar_String(name, "0")); }

/* A preset sets its settings together; a change makes it Custom, changed back it is the preset again; Custom picked
 * brings back what the player had before the presets. */
TEST(client_preset, sets_its_settings_and_leaves_the_players_own_alone) {
    char kept[PRESET_ROWS][32];
    FOR_LOOP(i, PRESET_ROWS) snprintf(kept[i], sizeof(kept[i]), "%s", Cvar_String(preset_rows[i].cvar, "0"));
    Cvar_Set("r_preset", "0"), Cvar_Set("r_foliage", "2"), Cvar_Set("r_sharpen", "25"), Cvar_Set("r_anisotropy", "1");
    preset_now = preset_left = 0, preset_begun = false;
    CL_PresetFrame();
    T_EQ(preset_cvar("r_foliage"), 2); /* no preset: nothing is touched */

    Cvar_Set("r_preset", "1"), CL_PresetFrame();
    T_EQ(preset_cvar("r_foliage"), 1); T_EQ(preset_cvar("r_upscale"), 1); T_EQ(preset_cvar("r_ambient_occlusion"), 0);
    Cvar_Set("r_preset", "4"), CL_PresetFrame();
    T_EQ(preset_cvar("r_foliage"), 3); T_EQ(preset_cvar("r_point_shadows"), 3); T_EQ(preset_cvar("r_preset"), 4);

    Cvar_Set("r_foliage", "0"), CL_PresetFrame();
    T_EQ(preset_cvar("r_preset"), 0); T_EQ(preset_cvar("r_foliage"), 0); T_EQ(preset_cvar("r_point_shadows"), 3);
    Cvar_Set("r_foliage", "3"), CL_PresetFrame(), CL_PresetFrame();
    T_EQ(preset_cvar("r_preset"), 4);

    Cvar_Set("r_preset", "0"), CL_PresetFrame();
    T_EQ(preset_cvar("r_foliage"), 2); T_EQ(preset_cvar("r_sharpen"), 25); T_EQ(preset_cvar("r_anisotropy"), 1);
    T_EQ(preset_cvar("r_preset"), 0);

    /* A saved one at the start: its values, and what was there is not taken for the player's own. */
    preset_now = 0, preset_begun = false;
    Cvar_Set("r_preset", "2"), CL_PresetFrame();
    T_EQ(preset_cvar("r_foliage"), 2); T_EQ(preset_cvar("r_upscale"), 1);
    Cvar_Set("r_preset", "99"), CL_PresetFrame();
    T_EQ(preset_cvar("r_sharpen"), 25);

    Cvar_Set("r_preset", "0"), Cvar_Set("r_preset_own", "");
    preset_now = preset_left = 0, preset_begun = false;
    FOR_LOOP(i, PRESET_ROWS) Cvar_Set(preset_rows[i].cvar, kept[i]);
}
#endif
