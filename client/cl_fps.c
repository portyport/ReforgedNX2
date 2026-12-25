/* The local performance overlay measures rendered frames, independent of server ticks and com_profile. */
#include "client.h"
#include <inttypes.h>
#include <SDL2/SDL.h>

#define FPS_SAMPLE_MS 500 // milliseconds; refresh twice a second so the numbers stay readable
#define FPS_SLOW_MS 40 // milliseconds; a frame of as many is one a player sees
#define FPS_SLOW_LINES 6 // of them in the log for each line of the frame rate
#define FPS_GLYPH 8 // pixels; DrawString uses the renderer's square system font
#define FPS_STEP 12 // pixels; leave four pixels between text rows

/* The screen retains one completed timing sample while accumulating the next. Times are in milliseconds. */
typedef struct {
    uint32_t elapsed, frames, slowest;
} fpsSample_t;

/* DrawString takes pixels, DrawFill takes scene units. Keep the text legible over light terrain, and on the small
 * screen of a handheld with as many pixels as a monitor. */
static void SCR_DrawFPSLines(char const lines[][96], int count) {
    uiCanvas_t const *canvas = CL_Canvas();
    size2_t const size = canvas->window;
    if (!size.width || !size.height) return;
    int const scale = MAX(1, (int)size.height / 500), step = FPS_STEP * scale;
    int const y = MAX(0, (int)size.height - count * step);
    int width = 0;
    for (int i = 0; i < count; i++) width = MAX(width, (int)strlen(lines[i]) * FPS_GLYPH * scale);
    float const dx = canvas->scene.w / size.width, dy = canvas->scene.h / size.height;
    rect_t const box = { 6 * dx, (y - 3) * dy, (width + 8) * dx, (count * step + 2) * dy };
    re.DrawFill(&box, MAKE(color32_t, 0, 0, 0, 175));
    for (int i = 0; i < count; i++) re.DrawString(10, y + i * step, lines[i], scale);
}

/* The game logic's time on its thread, by frame of the server, since the log's last line and in the last one. */
static struct {
    double sum, longest, last;
    uint32_t count;
} logic;

void CL_CountLogic(double ms) { logic.sum += ms, logic.last = ms, logic.longest = MAX(logic.longest, ms), logic.count++; }

/* What the client does between two pictures, job by job: a slow frame's line in the log names the longest. */
typedef struct {
    char const *name;
    uint32_t message, reads;
    uint64_t ticks;
    double logic_ms;
    char read[96];
} fpsPass_t;
static struct {
    char const *name;
    uint32_t message;
    uint64_t start;
    fpsPass_t now, last; /* `last`: the pass whose time SCR_DrawFPS is given, one behind the jobs that are running */
} stage;

void CL_Stage(char const *name, uint32_t message) {
    uint64_t const now = SDL_GetPerformanceCounter();
    if (stage.name && now - stage.start > stage.now.ticks)
        stage.now.ticks = now - stage.start, stage.now.name = stage.name, stage.now.message = stage.message;
    stage.name = name, stage.message = message, stage.start = now;
}

void CL_StagesDone(void) {
    stage.now.logic_ms = Com_ServerWorkerWaited();
    stage.now.reads = FS_TakeReads(stage.now.read);
    stage.last = stage.now;
    stage.now = (fpsPass_t){0};
}

static void SCR_LogParts(char const *what, double const *sum, frameStats_t const *stats, uint32_t frames) {
    fprintf(stderr, "[parts] %s:", what);
    for (uint32_t i = 0; i < stats->num_parts; i++)
        if (sum[i] / frames >= 0.05) fprintf(stderr, " %s %.1f", stats->part_names[i], sum[i] / frames);
    fputc('\n', stderr);
}

/* A frame that took much longer than those around it, and what of. */
static void SCR_LogSlow(uint32_t msec, frameStats_t const *stats) {
    fprintf(stderr, "[slow] a frame of %u ms, %.1f of it waiting, %.1f for memory, %.1f for %u loads", (unsigned)msec,
            stats->wait_ms, stats->memory_ms, stats->load_ms, (unsigned)stats->loads);
    if (stats->loads) fprintf(stderr, " (the last: %s)", stats->loaded);
    for (uint32_t i = 0; i < stats->num_parts; i++)
        if (stats->part_ms[i] >= 2) fprintf(stderr, ", %s %.1f", stats->part_names[i], stats->part_ms[i]);
    fpsPass_t const *pass = &stage.last;
    if (pass->name)
        fprintf(stderr, "; the client's longest job: %s %u, %.1f ms, and %.1f ms for the logic", pass->name, (unsigned)pass->message,
                1000.0 * (double)pass->ticks / (double)SDL_GetPerformanceFrequency(), pass->logic_ms);
    if (pass->reads) fprintf(stderr, "; it read %u files (the last: %s)", (unsigned)pass->reads, pass->read);
    fputc('\n', stderr);
}

/* The frame rate of a game in the log, for a player's report: a line every scr_fps_log seconds of it. Whichever of the
 * chip, the drawing thread without its waits, and the logic is near the frame's time holds the game back. */
static void SCR_LogFPS(uint32_t msec) {
    static fpsSample_t sample;
    static uint64_t draws;
    static double gpu, wait, part[FRAME_PARTS], part_gpu[FRAME_PARTS];
    static uint32_t slow; /* lines of slow frames since the last of all */
    uint32_t const every = (uint32_t)MAX(Cvar_Integer("scr_fps_log", 0), 0) * 1000;
    if (!every || cls.state != ca_active) {
        sample = (fpsSample_t){0}, draws = 0, gpu = wait = 0, slow = 0;
        memset(part, 0, sizeof(part)), memset(part_gpu, 0, sizeof(part_gpu));
        return;
    }
    sample.frames++, sample.elapsed += msec, sample.slowest = MAX(sample.slowest, msec);
    frameStats_t const stats = re.GetFrameStats();
    draws += stats.draws, gpu += stats.gpu_ms, wait += stats.wait_ms;
    for (uint32_t i = 0; i < stats.num_parts; i++) part[i] += stats.part_ms[i], part_gpu[i] += stats.part_gpu_ms[i];
    if (msec >= FPS_SLOW_MS && msec * (sample.frames - 1) > 2 * (sample.elapsed - msec) && slow++ < FPS_SLOW_LINES) SCR_LogSlow(msec, &stats);
    if (sample.elapsed < every) return;
    fprintf(stderr, "[fps] %.1f a second over %.0f s, slowest frame %u ms, %.0f draw calls, graphics chip %.1f ms, 3D at %d%%, "
            "drawing thread %.1f ms and %.1f ms of waiting, logic %.1f ms, longest %.1f ms\n",
            1000.0 * sample.frames / sample.elapsed, sample.elapsed / 1000.0, (unsigned)sample.slowest,
            (double)draws / sample.frames, gpu / sample.frames, stats.scale,
            (sample.elapsed - wait) / sample.frames, wait / sample.frames, logic.count ? logic.sum / logic.count : 0, logic.longest);
    if (gpu > 0) SCR_LogParts("chip", part_gpu, &stats, sample.frames);
    if (stats.num_parts) SCR_LogParts("drawing thread, waits included", part, &stats, sample.frames);
    sample = (fpsSample_t){0}, draws = 0, gpu = wait = 0, slow = 0;
    memset(part, 0, sizeof(part)), memset(part_gpu, 0, sizeof(part_gpu));
    logic.sum = logic.longest = 0, logic.count = 0;
}

/* Sample before drawing the overlay so the selected level never counts its own draw calls. */
void SCR_DrawFPS(uint32_t msec) {
    static fpsSample_t sample, pending;
    int const mode = Cvar_Integer("scr_showfps", 0);
    SCR_LogFPS(msec);
    if (mode < 1 || mode > 3) {
        sample = pending = (fpsSample_t){0};
        return;
    }
    /* Once timing starts, count even frames that share a tick on the millisecond clock. */
    if (msec || sample.frames) {
        pending.frames++;
        pending.elapsed += msec;
        pending.slowest = MAX(pending.slowest, msec);
        if (!sample.frames || pending.elapsed >= FPS_SAMPLE_MS) sample = pending;
        if (pending.elapsed >= FPS_SAMPLE_MS) pending = (fpsSample_t){0};
    }

    char lines[3][96] = { "FPS --" };
    if (sample.frames) {
        double const avg = (double)sample.elapsed / sample.frames;
        snprintf(lines[0], sizeof(lines[0]), "FPS %.0f", 1000.0 / avg);
        if (mode >= 2) {
            frameStats_t const stats = re.GetFrameStats();
            size_t const n = strlen(lines[0]);
            snprintf(lines[0] + n, sizeof(lines[0]) - n, "  %.1f ms  Draw calls %" PRIu64, avg, stats.draws);
            if (mode == 3) {
                snprintf(lines[1], sizeof(lines[1]), "Vertices %" PRIu64 "  Triangles %" PRIu64, stats.vertices, stats.triangles);
                size_t const m = snprintf(lines[2], sizeof(lines[2]), "Instances %" PRIu64 "  Slowest %u ms", stats.instances, sample.slowest);
                if (stats.gpu_ms > 0) snprintf(lines[2] + m, sizeof(lines[2]) - m, "  GPU %.1f ms  3D %d%%  Logic %.1f ms", stats.gpu_ms, stats.scale, logic.last);
            }
        }
    }
    SCR_DrawFPSLines(lines, mode == 3 && sample.frames ? 3 : 1);
}
