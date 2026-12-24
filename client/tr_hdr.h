#ifndef tr_hdr_h
#define tr_hdr_h

/* Test patterns and comparison with the saved calibration last exactly one presented frame. */
typedef enum { HDR_SCENE, HDR_WHITE, HDR_HIGHLIGHTS, HDR_SHADOWS } hdrPage_t;
typedef struct {
    hdrPage_t page;
    float white, peak;
} hdrCalibration_t;

/* A compositor can return the entire PQ encoding range instead of a panel measurement. In that case start
 * at 1,000 cd/m² and let the player calibrate. An explicit setting can never exceed the known output range. */
static inline int HDR_Peak(int display, int setting) {
    int const maximum = display > 10000 ? 10000 : display;
    if (setting < 300) return maximum == 10000 ? 1000 : maximum;
    return setting < maximum ? setting : maximum;
}

#endif
