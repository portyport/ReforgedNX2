#ifndef frame_stats_h
#define frame_stats_h

#include <stdint.h>

/* Renderer submissions since BeginFrame, sampled by the screen overlay and profiler before drawing the cursor. */
typedef struct {
    uint64_t draws, vertices, triangles, instances;
    float gpu_ms; /* what the graphics chip worked on the last frame it finished; 0 where that is not known */
    float wait_ms; /* what the last frame's drawing waited for the graphics chip and the display; 0 where that is not known */
    int scale;    /* percent of the window's size the 3D view is drawn at */
} frameStats_t;

#endif
