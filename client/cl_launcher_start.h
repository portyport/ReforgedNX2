/* Timing shared by the launcher's Play/Editor click guard and the status display. */
#ifndef cl_launcher_start_h
#define cl_launcher_start_h
#include <stdbool.h>
#include <stdint.h>

#define LN_START_HOLD 1500 // milliseconds; ignore a second Play or Editor click within this period
#define LN_START_SHOW 8000 // milliseconds; show the pending start on the button and status line

/* Rounding even ticks up to reserve zero made elapsed time wrap on the first frame. Keep validity separate. */
typedef struct {
    uint32_t tick;
    bool valid;
    bool editor;
} launcherStart_t;

static inline bool CL_StartRecent(launcherStart_t start, uint32_t now, uint32_t limit) {
    return start.valid && now - start.tick < limit;
}
#endif
