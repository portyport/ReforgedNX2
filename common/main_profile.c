/* com_profile: what the main loop's stages cost, one line a second (common/main.c takes the times). */
#include "common.h"
#include <SDL2/SDL.h>

/* Stage wall time includes driver waits; loop calls are not necessarily rendered frames. */
void Com_ProfileFrame(bool enabled, bool async_server, double worker_ms, uint64_t start, uint64_t wait_end, uint64_t online_end, uint64_t prepare_end,
                      uint64_t server_end, uint64_t client_end) {
    static struct {
        bool active;
        Uint64 start, frequency, wait, online, prepare, server, client, server_max;
        double worker;
        uint32_t loops;
    } sample;
    if (!enabled) {
        if (sample.active) memset(&sample, 0, sizeof(sample));
        return;
    }
    if (!sample.active) {
        sample.active = true; sample.start = start; sample.frequency = SDL_GetPerformanceFrequency();
    }
    if (!sample.frequency) return;
    sample.loops++;
    sample.wait += wait_end - start;
    sample.online += online_end - wait_end;
    sample.prepare += prepare_end - online_end;
    sample.server += server_end - prepare_end;
    sample.client += client_end - server_end;
    sample.worker += worker_ms;
    sample.server_max = MAX(sample.server_max, server_end - prepare_end);
    Uint64 elapsed = client_end - sample.start;
    if (elapsed < sample.frequency) return;
    double ms = 1000.0 / sample.frequency;
    fprintf(stderr, "[COM_FRAME] loops=%u elapsed_ms=%.3f wait_ms=%.3f online_ms=%.3f prepare_ms=%.3f server_main_ms=%.3f server_main_max_ms=%.3f client_ms=%.3f server_worker_ms=%.3f async=%d\n",
        sample.loops, elapsed * ms, sample.wait * ms, sample.online * ms, sample.prepare * ms, sample.server * ms, sample.server_max * ms, sample.client * ms, sample.worker, async_server);
    sample.start = client_end; sample.loops = 0;
    sample.wait = sample.online = sample.prepare = sample.server = sample.client = sample.server_max = 0; sample.worker = 0.0;
}
