/* The small parts of SDL's interface: errors, strings, start-up flags and what a console has no use for. */
#include "nx.h"
#include <ctype.h>
#include <stdarg.h>

static _Thread_local char error_text[256];
static Uint32 started; /* SDL_INIT_* */

int SDL_SetError(char const *format, ...) {
    va_list args;
    va_start(args, format);
    vsnprintf(error_text, sizeof(error_text), format, args);
    va_end(args);
    return -1;
}
char const *SDL_GetError(void) { return error_text; }

int SDL_InitSubSystem(Uint32 flags) {
    if (flags & (SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER | SDL_INIT_JOYSTICK | SDL_INIT_EVENTS)) NX_InitInput();
    started |= flags;
    return 0;
}
int SDL_Init(Uint32 flags) { return SDL_InitSubSystem(flags); }
void SDL_QuitSubSystem(Uint32 flags) { started &= ~flags; }
void SDL_Quit(void) { started = 0; }
Uint32 SDL_WasInit(Uint32 flags) { return flags ? started & flags : started; }

SDL_bool SDL_SetHint(char const *name, char const *value) {
    if (!strcmp(name, "BZ_JOYCON_MOUSE")) atomic_store(&nx_joycon_speed, value ? atoi(value) : 100);
    return SDL_TRUE;
}
char *SDL_getenv(char const *name) { return getenv(name); }
int SDL_setenv(char const *name, char const *value, int overwrite) { return setenv(name, value, overwrite); }
void SDL_free(void *memory) { free(memory); }
int SDL_strncasecmp(char const *a, char const *b, size_t n) { return strncasecmp(a, b, n); }
char *SDL_GetBasePath(void) { return strdup("romfs:/"); }
char const *SDL_GetPlatform(void) { return "Nintendo Switch 2"; }
void SDL_GetVersion(SDL_version *version) { SDL_VERSION(version); }
int SDL_GetCPUCount(void) {
    u64 cores = 0;
    svcGetInfo(&cores, InfoType_CoreMask, CUR_PROCESS_HANDLE, 0);
    return cores ? __builtin_popcountll(cores) : 1;
}
void *SDL_LoadObject(char const *name) { SDL_SetError("no library %s on this system", name); return NULL; }
void *SDL_LoadFunction(void *object, char const *name) { (void)object, (void)name; return NULL; }
void SDL_UnloadObject(void *object) { (void)object; }
int SDL_OpenURL(char const *url) { return SDL_SetError("this system opens no pages (%s)", url); }
int SDL_ShowSimpleMessageBox(Uint32 flags, char const *title, char const *message, SDL_Window *window) {
    ErrorApplicationConfig config;
    (void)flags, (void)window;
    if (R_FAILED(errorApplicationCreate(&config, title, message))) return -1;
    return R_FAILED(errorApplicationShow(&config)) ? -1 : 0;
}

static char *clipboard;
SDL_bool SDL_HasClipboardText(void) { return clipboard && *clipboard ? SDL_TRUE : SDL_FALSE; }
char *SDL_GetClipboardText(void) { return strdup(clipboard ? clipboard : ""); }
int SDL_SetClipboardText(char const *text) {
    free(clipboard);
    clipboard = strdup(text ? text : "");
    return 0;
}
