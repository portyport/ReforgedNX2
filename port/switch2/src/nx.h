/* The Switch 2 platform layer: what it shares between its files. The engine is written against SDL 2; Horizon has no
 * SDL that draws with Vulkan, so these files are the part of SDL's interface that the engine calls (docs/nx/switch2.md). */
#pragma once
#include <SDL2/SDL.h>
#include <SDL2/SDL_vulkan.h>
#include <switch.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

/* The card is the default device, so a path may start with a slash; the engine takes "sdmc:/..." for a relative one. */
#define NX_ROOT "/switch/reforged-nx" // the folder on the SD card: game files, saves, settings and logs
#define NX_SCREEN_W 1920                   // the picture handed to the system; also what "play as docked" shows
#define NX_SCREEN_H 1080
#define NX_THREAD_STACK (4u << 20)         // bytes; Linux threads have 8 MiB, Horizon's default of 128 KiB is too small
#define NX_GAME_STACK (32u << 20)          // bytes; the game's own thread

extern atomic_bool nx_quit;  /* the system asked the program to end */
extern atomic_int nx_joycon_speed; /* nx_input.c */
extern atomic_bool nx_focus; /* the program has the screen and the controllers */

/* threads (nx_thread.c) */
int NX_StartThread(pthread_t *out, size_t stack, void *(*run)(void *), void *arg);
__attribute__((noreturn)) void NX_LeaveThread(void); /* ends the calling thread, however deep it is */
int NX_WaitForThreads(int but, int ms); /* for all to end but so many, the main one not counted; how many more are left */

void NX_StopWatch(void); /* nx_watch.c: its thread ends */

/* the log (nx_log.c): what is written to "log:" */
bool NX_OpenLog(char const *path);
void NX_CloseLog(void);

/* input (nx_input.c) */
void NX_InitInput(void);
bool NX_HasKeyboard(void);

/* video (nx_video.c) */
void NX_WindowSize(int *w, int *h);
void NX_RunKeyboard(void); /* the system's on-screen keyboard, when the game waits for typed text */
