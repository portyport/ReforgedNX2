#ifndef cl_window_h
#define cl_window_h

#include "common/shared.h"

/* True once a modal presentation window finished fading to black and forwarded its continue command. */
bool CL_WindowBlackoutSent(void);

/* Once a popup the D-pad was in has closed: where the pointer at `from` goes back to. */
bool CL_WindowPadPopupClosed(vec2_t from, vec2_t *to);

bool CL_WindowStepTab(int step); /* cl_options_window.inc: -1 or 1; false in a window without tabs */

#endif
