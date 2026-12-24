#ifndef cl_clock_h
#define cl_clock_h

#include "client.h"

/* How long ago `since` was, in ms of `now` (cl.time). A snapshot sets the clock back to its server time, so an event
 * stamped before it in the same packet starts up to a tick in the future. Its age is 0 until the clock catches up; the
 * plain unsigned difference wrapped there and ended the event on its first frame (#2903). Counts across the wrap. */
static inline uint32_t CL_AgeAt(uint32_t now, uint32_t since) { return (int32_t)(now - since) > 0 ? now - since : 0; }

/* Now on the HUD's clock, which a pause does not hold (viewDef_t.hud_ahead). What the HUD's models count their age
 * from is stamped with it: the renderer draws them on the same clock. */
static inline uint32_t CL_HudTime(void) { return cl.time + cl.viewDef.hud_ahead; }

#endif
