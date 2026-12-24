#ifndef frame_stats_h
#define frame_stats_h

#include <stdint.h>

#define FRAME_PARTS 16 // at most; the renderer names them

/* Renderer submissions since BeginFrame, sampled by the screen overlay and profiler before drawing the cursor. */
typedef struct {
    uint64_t draws, vertices, triangles, instances;
    float gpu_ms; /* what the graphics chip worked on the last frame it finished; 0 where that is not known */
    float wait_ms; /* what the last frame's drawing waited for the graphics chip and the display; 0 where that is not known */
    int scale;    /* percent of the window's size the 3D view is drawn at */
    /* The last whole frame in parts, in milliseconds: the drawing thread's (from one frame's end to the next, waits
     * included) and the chip's, 0 where that is not known. */
    uint32_t num_parts;
    char const *const *part_names;
    float part_ms[FRAME_PARTS], part_gpu_ms[FRAME_PARTS];
    /* Models and textures that frame loaded on the drawing thread, how long that took, the last one's name, and how long
     * the device took to give memory. */
    uint32_t loads;
    float load_ms, memory_ms;
    char const *loaded;
} frameStats_t;

#endif
