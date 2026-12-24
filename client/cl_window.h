#ifndef cl_window_h
#define cl_window_h

#include "common/shared.h"

/* True once a modal presentation window finished fading to black and forwarded its continue command. */
bool CL_WindowBlackoutSent(void);

#endif
