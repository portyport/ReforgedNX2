/*
 * cl_editor.c - the editor host (docs/editor.md): it hands the editor module the window's renderer and the file system
 * and runs its frames in the window -editor brought up (the launcher's Editor starts this program with it), until the
 * editor closes. Test-play starts this program again as a process of its own (cl_process.c). Finding and loading the
 * module is cl_editor_lib.c, scripted input cl_editor_input.c. Engine code: it names no game rule.
 */
#include "client.h"
#include "client/cl_editor.h"
#include "client/cl_process.h"
#include "sound/s_local.h"

#define EDITOR_FRAME_MS 16 // milliseconds; the editor's frame pacing, about 60 frames a second as the launcher
#define EDITOR_FIND_ROOM 1024u // paths; what FS_FindFiles' list starts with and doubles from: 1.29.2 has about
                               // 13,000 sound files

/* -editor [map]: the map is the next argument unless that is another option (- or +). */
bool CL_EditorArgs(int argc, cstring_t const *argv, cstring_t *map) {
    *map = NULL;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-editor")) continue;
        if (i + 1 < argc && argv[i + 1][0] != '-' && argv[i + 1][0] != '+') *map = argv[i + 1];
        return true;
    }
    return false;
}

/* One Windows command line from arguments, quoted the way the C runtime splits them again: an argument with a space,
 * a tab or a quote (or an empty one) goes in quotes, a quote inside it is escaped, and backslashes are doubled where
 * they precede a quote. False when it does not fit. */
bool CL_EditorCommandLine(cstring_t const *argv, uint32_t count, string_t out, size_t size) {
    size_t n = 0;
#define EDITOR_PUT(c) do { if (n + 1 >= size) return false; out[n++] = (c); } while (0)
    FOR_LOOP(i, count) {
        cstring_t arg = argv[i];
        bool const quote = !*arg || strpbrk(arg, " \t\"");
        if (i) EDITOR_PUT(' ');
        if (quote) EDITOR_PUT('"');
        for (cstring_t p = arg;; p++) {
            uint32_t slashes = 0;
            for (; *p == '\\'; p++) slashes++;
            /* Backslashes are literal unless a quote follows: the argument's own, or the closing one. */
            uint32_t const doubled = *p == '"' || (!*p && quote) ? slashes * 2 + (*p == '"') : slashes;
            FOR_LOOP(k, doubled) EDITOR_PUT('\\');
            if (!*p) break;
            EDITOR_PUT(*p);
        }
        if (quote) EDITOR_PUT('"');
    }
#undef EDITOR_PUT
    out[n] = '\0';
    return true;
}

static int CL_EditorComparePaths(void const *a, void const *b) { return strcasecmp(a, b); }

/* editorImport_t.FS_FindFiles. The file system matches a path's beginning ("Maps\*"); a mask that begins with the
 * star ("*.wav") is matched here, by the path's end. An archive lists a file under each locale it holds it for and
 * several archives hold the same path, so the paths are sorted and one found again is left out. */
uint32_t CL_EditorFindFiles(cstring_t mask, void (*callback)(cstring_t path, void *user), void *user) {
    sfileFindData_t found;
    PATHSTR *seen = NULL;
    uint32_t count = 0, room = 0, given = 0;
    cstring_t const tail = mask[0] == '*' && mask[1] ? mask + 1 : NULL;
    size_t const end = tail ? strlen(tail) : 0;
    handle_t const find = FS_FindFirstFile(tail ? "*" : mask, &found);
    for (bool more = find != NULL; more; more = FS_FindNextFile(find, &found)) {
        size_t const len = strlen(found.cFileName);
        if (len < end || strcasecmp(found.cFileName + len - end, tail ? tail : "")) continue;
        if (len >= sizeof(*seen)) {
            fprintf(stderr, "editor: %s is longer than a path the file system reads; left out\n", found.cFileName);
            continue;
        }
        PATHSTR *grown = count == room ? realloc(seen, (room = MAX(room * 2, EDITOR_FIND_ROOM)) * sizeof(*seen)) : seen;
        if (!grown) {
            fprintf(stderr, "editor: out of memory listing %s after %u files\n", mask, count);
            break;
        }
        seen = grown;
        memcpy(seen[count++], found.cFileName, len + 1);
    }
    if (find) FS_FindClose(find);
    if (count) qsort(seen, count, sizeof(*seen), CL_EditorComparePaths);
    FOR_LOOP(i, count) {
        if (i && !strcasecmp(seen[i - 1], seen[i])) continue;
        callback(seen[i], user), given++;
    }
    free(seen);
    return given;
}

static void CL_EditorListMaps(void (*callback)(cstring_t path, void *user), void *user) { FS_ListMaps(callback, user); }
bool CL_EditorPickMap(string_t out, uint32_t size) { return CL_PickPath(PICK_MAP, out, size); }
bool CL_EditorImportMap(cstring_t disk, string_t out, uint32_t size) { return FS_ImportUserMap(disk, "", out, size); }
void CL_EditorFileChanged(cstring_t name) { re.ForgetFile(name), S_ForgetFile(name); }

/* Run the editor in this window until it closes; get is the module's entry point. Returns the exit status. */
int CL_EditorRun(getEditorAPI_t get, cstring_t map) {
    static editorImport_t import;
    import = (editorImport_t){
        .version = EDITOR_API_VERSION,
        .re = &re,
        .FS_ReadFile = FS_ReadFileQ3,
        .FS_FreeFile = FS_FreeFile,
        .FS_ListMaps = CL_EditorListMaps,
        .FS_LoosePath = FS_ResolveLoosePath,
        .FS_UserMapPath = FS_UserMapDiskPath,
        .CvarString = Cvar_String,
        .StartGame = CL_StartSelfLogged,
        .GameLog = CL_ReadSelfLog,
        .AddCommand = Cmd_AddCommand,
        .RemoveCommand = Cmd_RemoveCommand,
        .Argc = Cmd_Argc,
        .Argv = Cmd_Argv,
        .InsertText = Cbuf_InsertText,
        .DeferCommand = Cbuf_DeferCurrent,
        .FS_FindFiles = CL_EditorFindFiles,
        .PlaySound = S_PlaySoundFile,
        .StopSounds = S_StopAllSounds,
        .Reply = CL_EditorBridgeReply,
        .BridgeBusy = CL_EditorBridgeBusy,
        .EventScripted = CL_EditorEventScripted,
        .ClearText = Cbuf_Clear,
        .PickMapFile = CL_EditorPickMap,
        .ImportMap = CL_EditorImportMap,
        .FS_SetOverlay = FS_SetOverlay,
        .FS_Changed = CL_EditorFileChanged,
        .FS_ForEachDiskEntry = FS_ForEachDiskEntry,
        .FS_CreateDirectoryPath = FS_CreateDirectoryPath,
    };
    if (!Cmd_Exists("screenshot")) Cmd_AddCommand("screenshot", CL_Screenshot_f);
    CL_EditorInputInit();
    CL_EditorBridgeInit();
    CL_InitRenderer(VID_WINDOWED); /* a desktop program's window, not the game's borderless one */
    re.SetWindowState(WINDOW_MAXIMIZED); /* it comes up at the game's window size: a desktop tool fills the screen */
    SDL_StartTextInput(); /* the editor's fields read typed text (SDL_TEXTINPUT), which SDL sends only while on */
    editorExport_t const ed = get(&import);
    if (ed.version != EDITOR_API_VERSION) {
        fprintf(stderr, "editor: the module speaks version %u, this program %u\n", ed.version, EDITOR_API_VERSION);
        return 1;
    }
    if (!ed.Init(map)) return 1;
    if (!S_Init()) fprintf(stderr, "editor: no sound device; sounds will not play\n"); /* S_Shutdown takes that too */
    Cbuf_AddLateCommands(); /* +screenshot, +com_frame_limit and the like, as a game start runs them */
    Cbuf_Execute();
    uint32_t last = SDL_GetTicks(), frames = 0;
    for (bool open = true; open;) {
        SDL_Event event;
        while (SDL_PollEvent(&event)) {
            if (event.type == SDL_WINDOWEVENT && (event.window.event == SDL_WINDOWEVENT_RESIZED ||
                event.window.event == SDL_WINDOWEVENT_SIZE_CHANGED || event.window.event == SDL_WINDOWEVENT_MOVED))
                re.WindowChanged();
            ed.Event(&event);
            if (event.type == SDL_DROPFILE) SDL_free(event.drop.file); /* SDL hands the dropped path to the program */
        }
        /* The buffer runs once a frame, so a script's wait holds it to the next frame: a command file that came runs
         * itself (it used to run a second time here, and its first wait went by in the same frame). Then what the
         * commands queued (cl_editor_input.c), so this frame draws it and the line after the input's wait sees it. */
        CL_EditorBridgePoll(&ed);
        if (!Com_RunCommandFile()) Cbuf_Execute();
        CL_EditorInputFrame(ed.Event);
        uint32_t const now = SDL_GetTicks();
        re.BeginFrame();
        open = ed.Frame(now - last);
        if (CL_ScreenshotReady()) re.Screenshot();
        re.EndFrame();
        CL_EditorBridgeFrame(&ed);
        last = now;
        int const limit = Cvar_Integer("com_frame_limit", 0);
        if (limit > 0 && ++frames >= (uint32_t)limit) open = false;
        if (Com_ParentGone(now)) open = false; /* a hidden, scripted editor whose script is gone (sys_parent.c) */
        CL_ReapProcesses(); /* a test-play game that ended */
        uint32_t const spent = SDL_GetTicks() - now;
        if (open && spent < EDITOR_FRAME_MS) SDL_Delay(EDITOR_FRAME_MS - spent);
    }
    Cbuf_Execute(); /* what the last frame queued, such as the folder a save on Exit went to (the user's config) */
    CL_EditorBridgeShutdown();
    ed.Shutdown();
    S_Shutdown();
    return 0;
}
