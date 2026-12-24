#ifndef r_hdr_display_h
#define r_hdr_display_h

#include <stdbool.h>
#include <SDL2/SDL.h>

/* Platform boundary for a PQ / Rec.2020 drawable. Zero peak always means present the normal SDR frame. */
#if defined(BZ_HDR_WAYLAND) && defined(SDL_VIDEO_DRIVER_WAYLAND)
bool R_HDRRequest10(void);
void R_HDRDisplayInit(SDL_Window *window);
float R_HDRDisplayPeak(void);
void R_HDRSignal(bool enabled);
void R_HDRDisplayShutdown(void);
#else
static inline bool R_HDRRequest10(void) { return false; }
static inline void R_HDRDisplayInit(SDL_Window *window) { (void)window; }
static inline float R_HDRDisplayPeak(void) { return 0; }
static inline void R_HDRSignal(bool enabled) { (void)enabled; }
static inline void R_HDRDisplayShutdown(void) {}
#endif

#endif
