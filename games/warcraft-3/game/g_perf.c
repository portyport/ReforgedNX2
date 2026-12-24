/*
 * g_perf.c - per-section timing of the game frame, for long games with many units (docs/performance.md).
 *
 * `wc3_frame_profile <seconds>` prints one line per interval: frames, average and worst frame time per section of
 * G_RunFrame, live units and edicts, and the record pools that are filling up. 0 (the default) costs one cvar read
 * per frame. The sections follow G_RunFrame's order; G_PerfMark closes the running section and opens the next.
 * `jass` is the time the JASS VM ran in any section (jass_profile), so it overlaps them: a trigger fired by a dying
 * unit counts in `entities` and in `jass`. A value shorter than a frame (0.000001) prints every frame, which is what
 * `tools/oww.py tick` reads (docs/games/warcraft-3/server-tick.md).
 */

#include "g_local.h"
#include "jass/jass.h"

static cstring_t const perf_names[G_PERF_COUNT] = {
    "scripts", "ai", "clients", "entities", "path", "ui", "collide", "frees", "fow", "select",
};

static struct {
    double interval_ms;   /* report period; 0 = off */
    double frame_start, section_start, report_start;
    gPerfSection_t section;
    uint32_t frames;
    double total_sum, total_max, jass_sum, jass_max;
    double sum[G_PERF_COUNT], max[G_PERF_COUNT], frame[G_PERF_COUNT];
} perf;

static double G_PerfNow(void) {
    return gi.MonotonicMilliseconds ? gi.MonotonicMilliseconds() : 0.0;
}

void G_PerfBeginFrame(void) {
    cstring_t value = gi.CvarString ? gi.CvarString("wc3_frame_profile", "0") : "0";
    double const interval = value ? atof(value) * 1000.0 : 0.0;
    if (interval != perf.interval_ms) {
        memset(&perf, 0, sizeof(perf));
        perf.interval_ms = interval > 0 ? interval : 0;
        if (!perf.interval_ms) jass_profile(false);
    }
    if (!perf.interval_ms) return;
    perf.frame_start = perf.section_start = G_PerfNow();
    if (!perf.report_start) perf.report_start = perf.frame_start;
    perf.section = G_PERF_SCRIPTS;
    memset(perf.frame, 0, sizeof(perf.frame));
    jass_profile(true); /* drops what ran between frames (map init, console commands) */
}

void G_PerfMark(gPerfSection_t next) {
    double now;
    if (!perf.interval_ms) return;
    now = G_PerfNow();
    perf.frame[perf.section] += now - perf.section_start;
    perf.section_start = now;
    perf.section = next;
}

static void G_PerfReport(double now) {
    char line[1024], pools[512];
    size_t used;
    uint32_t units = 0, edicts = 0;
    FOR_LOOP(i, globals.num_edicts) {
        edict_t const *ent = g_edicts + i;
        if (!ent->inuse) continue;
        edicts++;
        if (ent->s.flags & EF_UNIT) units++;
    }
    used = (size_t)snprintf(line, sizeof(line), "WC3 frame profile: %.0fs frames=%u avg=%.2fms max=%.2fms units=%u edicts=%u/%u | jass %.2f/%.2f |", (now - perf.report_start) / 1000.0, perf.frames, perf.total_sum / MAX(1u, perf.frames), perf.total_max, units, edicts, (unsigned)globals.max_edicts, perf.jass_sum / MAX(1u, perf.frames), perf.jass_max);
    FOR_LOOP(s, G_PERF_COUNT) {
        if (used >= sizeof(line)) break;
        used += (size_t)snprintf(line + used, sizeof(line) - used, " %s %.2f/%.2f", perf_names[s],
                                 perf.sum[s] / MAX(1u, perf.frames), perf.max[s]);
    }
    G_PoolsDescribe(pools, sizeof(pools));
    fprintf(stderr, "%s | pools%s\n", line, pools[0] ? pools : " -");
    perf.report_start = now;
    perf.frames = 0;
    perf.total_sum = perf.total_max = perf.jass_sum = perf.jass_max = 0;
    memset(perf.sum, 0, sizeof(perf.sum));
    memset(perf.max, 0, sizeof(perf.max));
}

void G_PerfEndFrame(void) {
    double now, total, jass;
    if (!perf.interval_ms) return;
    G_PerfMark(perf.section);
    now = perf.section_start;
    total = now - perf.frame_start;
    jass = jass_profile(true);
    perf.frames++;
    perf.total_sum += total;
    perf.total_max = MAX(perf.total_max, total);
    perf.jass_sum += jass;
    perf.jass_max = MAX(perf.jass_max, jass);
    FOR_LOOP(s, G_PERF_COUNT) {
        perf.sum[s] += perf.frame[s];
        perf.max[s] = MAX(perf.max[s], perf.frame[s]);
    }
    if (now - perf.report_start >= perf.interval_ms) G_PerfReport(now);
}
