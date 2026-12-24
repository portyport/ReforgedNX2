#ifndef r_render_scale_h
#define r_render_scale_h

#include <math.h>

/* Scale both axes together; logical UI and input dimensions remain native. */
static inline size2_t R_RenderScaleSize(size2_t native, int percent) {
    if (percent < 50 || percent > 200) percent = 100; /* over 100: supersampling */
    return (size2_t){ MAX(1, native.width * (uint64_t)percent / 100),
                      MAX(1, native.height * (uint64_t)percent / 100) };
}

#define AUTO_SCALE_LEAST 60 // percent; below it the upscaled picture is visibly soft
#define AUTO_SCALE_STEP 5   // percent
#define AUTO_SCALE_SKIP 4   // frames after a change that are still of the size before
#define AUTO_SCALE_FRAMES 30 // frames to a decision to draw less
#define AUTO_SCALE_CALM 8   // decisions in a row with room to spare before more is drawn
#define AUTO_SCALE_AIM 0.88f // of a frame's time, for the graphics chip

/* r_auto_scale: the render scale that keeps a frame inside its time. */
typedef struct {
    int percent; /* 0: not started */
    uint32_t skip, frames, calm;
    float sum;   /* milliseconds of `frames` frames */
} autoScale_t;

/* The percentage for the next frame, up to `wanted`, after one the chip worked `gpu_ms` on. The time grows with the number
 * of pixels at most, so what is chosen fits. */
static inline int R_AutoScale(autoScale_t *scale, int wanted, float gpu_ms, float frame_ms) {
    int const least = MIN(wanted, AUTO_SCALE_LEAST);
    if (!scale->percent || scale->percent > wanted) *scale = (autoScale_t){ .percent = wanted, .skip = AUTO_SCALE_SKIP };
    if (gpu_ms <= 0) return scale->percent;
    if (scale->skip) { scale->skip--; return scale->percent; }
    scale->sum += gpu_ms;
    if (++scale->frames < AUTO_SCALE_FRAMES) return scale->percent;
    float const ms = scale->sum / scale->frames;
    scale->sum = 0, scale->frames = 0;
    int fits = (int)(scale->percent * sqrtf(frame_ms * AUTO_SCALE_AIM / ms));
    fits = MAX(least, MIN(wanted, fits < wanted ? fits - fits % AUTO_SCALE_STEP : wanted));
    if (fits > scale->percent) {
        if (++scale->calm < AUTO_SCALE_CALM) return scale->percent;
    } else {
        scale->calm = 0;
        if (fits == scale->percent || ms <= frame_ms * 0.97f) return scale->percent;
    }
    *scale = (autoScale_t){ .percent = fits, .skip = AUTO_SCALE_SKIP };
    return fits;
}
#endif
