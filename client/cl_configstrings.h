#ifndef cl_configstrings_h
#define cl_configstrings_h

#include <stdint.h>

/* Async asset-load draining and cancellation for client configstring slots (#2308). */
uint32_t CL_PollAsyncAssets(double budget_ms);
void CL_FlushAsyncAssets(void);
void CL_CancelAsyncAssets(void);

#endif
