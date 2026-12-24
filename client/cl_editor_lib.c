/*
 * cl_editor_lib.c - finding the editor module (libeditor, docs/editor.md) beside the engine's own libraries: the
 * launcher's Editor button shows only when it is there, and -editor and that button load it and run it through
 * cl_editor.c. Kept apart from the host so the launcher's tests can say whether a module is present. Engine code: a
 * build without the module simply has no editor.
 */
#include "client.h"
#include "client/cl_editor.h"

#ifdef _WIN32
#define EDITOR_LIB "libeditor.dll"
#elif defined(__APPLE__)
#define EDITOR_LIB "libeditor.dylib"
#else
#define EDITOR_LIB "libeditor.so"
#endif

/* Where the module may be: beside the executable (a Windows release) or in ../lib (Linux, macOS, any build tree).
 * dlopen of a bare name would search SDL's own RUNPATH, not the executable's, so the path is always spelled out. */
static cstring_t const editor_dirs[] = { "", "../lib/" };

/* Open the module and find its entry point; NULL (and the library closed) when either is missing. A module that is
 * there but does not load says why. */
static getEditorAPI_t CL_EditorLoad(void **lib) {
    char *base = SDL_GetBasePath();
    *lib = NULL;
    for (size_t i = 0; base && !*lib && i < sizeof(editor_dirs) / sizeof(*editor_dirs); i++) {
        PATHSTR path;
        FILE *file;
        if (snprintf(path, sizeof(path), "%s%s%s", base, editor_dirs[i], EDITOR_LIB) >= (int)sizeof(path)) continue;
        if (!(*lib = SDL_LoadObject(path)) && (file = fopen(path, "rb")))
            fclose(file), fprintf(stderr, "editor: %s does not load: %s\n", path, SDL_GetError());
    }
    SDL_free(base);
    getEditorAPI_t get = *lib ? (getEditorAPI_t)SDL_LoadFunction(*lib, "GetEditorAPI") : NULL;
    if (*lib && !get) fprintf(stderr, "editor: %s has no GetEditorAPI\n", EDITOR_LIB), SDL_UnloadObject(*lib), *lib = NULL;
    return get;
}

bool CL_EditorPresent(void) {
    void *lib;
    bool const found = CL_EditorLoad(&lib) != NULL;
    if (lib) SDL_UnloadObject(lib);
    return found;
}

/* -editor and the launcher's Editor button: load the module and run it. */
int CL_Editor(cstring_t map) {
    void *lib;
    getEditorAPI_t const get = CL_EditorLoad(&lib);
    if (!get) {
        fprintf(stderr, "editor: %s is not part of this copy (docs/editor.md)\n", EDITOR_LIB);
        return 1;
    }
    fprintf(stderr, "editor: %s\n", map ? map : "no map");
    int const status = CL_EditorRun(get, map);
    SDL_UnloadObject(lib);
    return status;
}
