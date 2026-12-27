#ifndef r_render_scale_h
#define r_render_scale_h

#include <math.h>

/* Scale both axes together; logical UI and input dimensions remain native. */
static inline size2_t R_RenderScaleSize(size2_t native, int percent) {
    if (percent < 50 || percent > 200) percent = 100; /* over 100: supersampling */
    return (size2_t){ MAX(1, native.width * (uint64_t)percent / 100),
                      MAX(1, native.height * (uint64_t)percent / 100) };
}

/* What 100 percent is of a drawable: all of it, or `lines` of it where it is taller (r_view_lines; 0: no limit). The UI
 * keeps the drawable's size, and the upscale brings the 3D view to it. */
static inline size2_t R_ViewBase(size2_t native, int lines) {
    if (lines <= 0 || (uint32_t)lines >= native.height) return native;
    return (size2_t){ MAX(1, (native.width * (uint64_t)lines + native.height / 2) / native.height), (uint32_t)lines };
}

/* Levels of a texture finer than a view drawn at `percent` of its size would read by itself. */
static inline float R_TexelBias(int percent) { return log2f(percent * 0.01f); }

#define AUTO_SCALE_LEAST 60 // percent; below it the upscaled picture is visibly soft
#define AUTO_SCALE_FAST 50 // percent; the same above 60 frames a second
#define AUTO_SCALE_STEP 2   // percent
#define AUTO_SCALE_SKIP 4   // frames after a change that are still of the size before
#define AUTO_SCALE_FRAMES 30 // frames to a decision to draw less
#define AUTO_SCALE_CALM 8   // decisions in a row with room to spare before more is drawn
#define AUTO_SCALE_CALMEST 64 // the same, doubled up to here each time that more was too much, halved when it was not
#define AUTO_SCALE_ROOM 12  // percent; room for as much more is a scene that has calmed down, not a guess at the edge
#define AUTO_SCALE_HURRY 3  // decisions that one with so much room counts as
#define AUTO_SCALE_EASIER 0.8f // of what a pixel cost when more was too much: another scene, worth a new try
#define AUTO_SCALE_AIM 0.92f // of a frame's time, for the graphics chip
#define AUTO_SCALE_AIM_OVER 0.8f // the same for more than the full size, which only takes time that a fight does not need
#define AUTO_SCALE_LATE 0.97f // of a frame's time; past it less is drawn
#define AUTO_SCALE_LATE_OVER 0.88f // the same over the full size
#define AUTO_SCALE_FIXED 2.5f // milliseconds at least that do not change with it: shadows, the upscale, the UI

/* r_auto_scale: the render scale that keeps a frame inside its time. */
typedef struct {
    int percent; /* 0: not started */
    uint32_t skip, frames, calm, patience; /* `patience`: AUTO_SCALE_CALM, or more */
    bool raised;                           /* the last change was to more */
    float from, failed; /* what a pixel cost when that was decided, and when more last turned out too much; 0: never */
    float sum;   /* milliseconds of `frames` frames */
} autoScale_t;

/* The percentage for the next frame, from `least` (0: what suits the frame rate) up to `wanted`,
 * after one the chip worked `gpu_ms` on. What does not grow with the
 * number of pixels is taken for less than it is, so what is chosen fits. */
static inline int R_AutoScale(autoScale_t *scale, int wanted, int least, float gpu_ms, float frame_ms) {
    least = MIN(wanted, least > 0 ? least : frame_ms < 1000 / 61.0f ? AUTO_SCALE_FAST : AUTO_SCALE_LEAST);
    if (!scale->percent || scale->percent > wanted) *scale = (autoScale_t){ .percent = MIN(wanted, 100), .skip = AUTO_SCALE_SKIP, .patience = AUTO_SCALE_CALM };
    if (scale->percent < least) *scale = (autoScale_t){ .percent = least, .skip = AUTO_SCALE_SKIP, .patience = AUTO_SCALE_CALM }; /* another preset */
    if (gpu_ms <= 0) return scale->percent;
    if (scale->skip) { scale->skip--; return scale->percent; }
    scale->sum += gpu_ms;
    if (++scale->frames < AUTO_SCALE_FRAMES) return scale->percent;
    float const ms = scale->sum / scale->frames;
    float const cost = MAX(ms - AUTO_SCALE_FIXED, 0.1f) / (scale->percent * scale->percent);
    scale->sum = 0, scale->frames = 0;
    float const at_one = scale->percent / sqrtf(MAX(ms - AUTO_SCALE_FIXED, 0.1f));
    int fits = (int)(at_one * sqrtf(frame_ms * AUTO_SCALE_AIM - AUTO_SCALE_FIXED));
    if (fits > 100) fits = MAX(100, (int)(at_one * sqrtf(frame_ms * AUTO_SCALE_AIM_OVER - AUTO_SCALE_FIXED)));
    fits = MAX(least, MIN(wanted, fits < wanted ? fits - fits % AUTO_SCALE_STEP : wanted));
    if (fits > scale->percent) {
        bool const easier = !scale->failed || cost < scale->failed * AUTO_SCALE_EASIER;
        scale->calm += easier && fits - scale->percent >= AUTO_SCALE_ROOM ? AUTO_SCALE_HURRY : 1;
        if (scale->calm < scale->patience) return scale->percent;
    } else {
        scale->calm = 0;
        if (fits == scale->percent || ms <= frame_ms * (scale->percent > 100 ? AUTO_SCALE_LATE_OVER : AUTO_SCALE_LATE)) return scale->percent;
    }
    /* What was just raised was too much: longer until the next try, so that the picture does not go to and fro. */
    bool const more = fits > scale->percent;
    uint32_t const patience = !scale->raised ? scale->patience :
        more ? MAX(scale->patience / 2, AUTO_SCALE_CALM) : MIN(scale->patience * 2, AUTO_SCALE_CALMEST);
    *scale = (autoScale_t){ .percent = fits, .skip = AUTO_SCALE_SKIP, .patience = patience, .raised = more, .from = cost,
                             .failed = !more && scale->raised ? scale->from : more && scale->raised ? 0 : scale->failed };
    return fits;
}
#endif
