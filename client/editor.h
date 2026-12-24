/*
 * editor.h - the editor module's public interface (docs/editor.md).
 *
 * A game's editor is a library of its own (libeditor), loaded by name only when it is present, the way Quake 2 loads
 * game.dll: the engine fills editorImport_t with the window's renderer and the file system, calls the module's one
 * exported symbol GetEditorAPI and drives it through editorExport_t (client/cl_editor.c). The module never reaches the
 * server or the game module; test-play starts the game as a process of its own (StartGame). Engine code: it names no
 * game rule.
 */
#ifndef editor_h
#define editor_h

#include <SDL2/SDL.h>

#include "client/tr_public.h"

#define EDITOR_API_VERSION 17 // bumped whenever editorImport_t, editorExport_t or the refExport_t the editor is handed
                             // changes; a mismatch is refused. 2: refExport_t gained UpdateMapFile; 3: editorImport_t
                             // gained the console's commands (AddCommand to InsertText), for scripted control; 4:
                             // refExport_t gained UpdateMapFilePart, a brush stroke's rectangle; 5: editorImport_t
                             // gained FS_FindFiles and the mixer (PlaySound, StopSounds), for a sound browser; 6:
                             // editorImport_t gained Reply, structured line output for the live AI bridge; 7:
                             // editorImport_t gained BridgeBusy and ClearText, for ed_changes and ed_expect; 8:
                             // refExport_t gained TeamColor, the player's palette for the player boxes; 9:
                             // editorExport_t gained BridgeBegin and BridgeEnd, for the editor's Agent panel; 10:
                             // editorImport_t gained PickMapFile and ImportMap, for the Start panel; 11:
                             // editorImport_t gained GameLog, the test game's output for the Play tab; 12:
                             // editorImport_t gained FS_SetOverlay and FS_Changed, refExport_t ForgetFile, for a
                             // map's imported files (docs/editor/imported-assets.md); 13: editorImport_t gained
                             // FS_ForEachDiskEntry and FS_CreateDirectoryPath, for the Import Manager's folders;
                             // 14: editorExport_t gained BridgeHold, the Agent panel's Ask before applying; 15:
                             // editorImport_t gained EventScripted, the host's own input told from the user's
                             // 16: editorImport_t gained DeferCommand for a camera pan before a scripted edit;
                             // 17: refExport_t gained PaintGround, for a map script's SetTerrainType

/* What the engine gives the editor: everything it reads or starts goes through here. */
typedef struct {
    uint32_t version;     /* EDITOR_API_VERSION the engine was built with */
    refExport_t const *re; /* the window's renderer, already up, with the game data mounted */
    /* A file of the mounted data, of a map folder or inside a map archive the data holds; -1 when there is none. */
    int (*FS_ReadFile)(cstring_t name, void **buf);
    void (*FS_FreeFile)(void *buf);
    /* Every map the game can start, by the path +map takes. */
    void (*FS_ListMaps)(void (*callback)(cstring_t path, void *user), void *user);
    /* The disk file behind a game path, when it is a loose file (not inside an archive). */
    bool (*FS_LoosePath)(cstring_t name, string_t out, uint32_t size);
    /* The disk file in the user's own folder for a map path (Maps\...\name.w3x), its folders created; the game finds
     * it there again by that path. False for a path that is not a map below Maps. */
    bool (*FS_UserMapPath)(cstring_t name, string_t out, uint32_t size);
    cstring_t (*CvarString)(cstring_t name, cstring_t def);
    /* Start this program again as a separate process with these arguments; does not wait for it. Its stdout and
     * stderr come to GameLog. */
    bool (*StartGame)(cstring_t const *args, uint32_t count);
    /* What the last StartGame's process wrote since the last call, up to size bytes, without waiting: the bytes, 0 for
     * none yet, -1 once it ended (or none was started). */
    int (*GameLog)(char *buf, uint32_t size);
    /* The console's commands, for scripted control (docs/editor/scripted-control.md), as Quake 3's cgame adds its own:
     * the module adds its commands at Init and removes them at Shutdown; Argc and Argv read the one running;
     * InsertText puts lines before the rest of the command buffer, as Quake 2's exec does, so a command hands its
     * steps (the host's input commands, wait) to the frames ahead of the script's next line. */
    void (*AddCommand)(cstring_t name, void (*func)(void));
    void (*RemoveCommand)(cstring_t name);
    int (*Argc)(void);
    cstring_t (*Argv)(int arg);
    void (*InsertText)(cstring_t text);
    /* Before a buffered command acts, put its original line back for the next frame. False outside dispatch. */
    bool (*DeferCommand)(void);
    /* Every file of the mounted data a mask finds, by its path, sorted, each path once; how many. A mask is a
     * path's beginning ("Maps\*") or, begun with the star, its end ("*.wav"). */
    uint32_t (*FS_FindFiles)(cstring_t mask, void (*callback)(cstring_t path, void *user), void *user);
    /* A sound file of the mounted data through the mixer, at full volume; every playing sound stopped. */
    void (*PlaySound)(cstring_t path);
    void (*StopSounds)(void);
    /* One line of structured output from an editor command to an active AI bridge request (cl_editor_bridge.c). */
    void (*Reply)(cstring_t line);
    /* Whether an AI bridge request is running: an edit made now is the AI's, not the user's (ed_changes). */
    bool (*BridgeBusy)(void);
    /* Whether the event Event is handling now is one a script queued (ed_click, ed_key, ed_stroke: cl_editor_input.c),
     * not the user's: an edit the user makes by hand while an AI request runs is the user's, not the request's. */
    bool (*EventScripted)(void);
    /* Drop the rest of the command buffer: the lines of a request after one that refused it (ed_expect). */
    void (*ClearText)(void);
    /* The system's picker for a map file anywhere on disk: its disk path into out; false when cancelled or there is
     * none. Such a file, or one dropped onto the window, into the user's Maps folder: its game path into out, the
     * file it came from untouched; a file already in a folder the game reads gives its own path. */
    bool (*PickMapFile)(string_t out, uint32_t size);
    bool (*ImportMap)(cstring_t disk, string_t out, uint32_t size);
    /* Files read before all mounted data, by FS_ReadFile above, the renderer and the mixer alike: read answers a name
     * with bytes the editor keeps (the open map's files), which are copied. NULL clears. FS_Changed: such a file has
     * new bytes or is gone, so the renderer's models and textures and the mixer's sounds cached under its name are
     * let go and the next use reads it again. */
    void (*FS_SetOverlay)(bool (*read)(cstring_t name, void const **data, uint32_t *size, void *user), void *user);
    void (*FS_Changed)(cstring_t name);
    /* Each entry of a disk folder, not below it: its name, its disk path, whether it is a folder or a file; false
     * when the path opens as no folder (a file, or nothing there). FS_CreateDirectoryPath: a disk folder and the
     * folders above it made; whether it can be written to. */
    bool (*FS_ForEachDiskEntry)(cstring_t dir, void (*func)(cstring_t name, cstring_t path, bool dir, bool file, void *user), void *user);
    bool (*FS_CreateDirectoryPath)(cstring_t dir);
} editorImport_t;

/* What the editor gives the engine. Init and Shutdown pair once; Event and Frame run in between. */
typedef struct {
    uint32_t version; /* EDITOR_API_VERSION the module was built with */
    /* Open the editor; map (a game path) is opened at once when given. False: it could not start. */
    bool (*Init)(cstring_t map);
    void (*Shutdown)(void);
    /* One window event, as SDL_PollEvent returned it. A quit request is the editor's to answer (unsaved work). */
    void (*Event)(SDL_Event const *event);
    /* Draw one frame between the renderer's BeginFrame and EndFrame. False: the editor has closed. */
    bool (*Frame)(uint32_t msec);
    /* An AI bridge request (cl_editor_bridge.c) begins, before its first command runs: id is the client's "// id:"
     * token (empty without one), cmds the request's text. Two requests can run in back-to-back frames, so watching
     * BridgeBusy cannot tell where one ends and the next begins. BridgeEnd once its response is written: ok false
     * when a line of it was an error. */
    void (*BridgeBegin)(cstring_t id, cstring_t cmds);
    void (*BridgeEnd)(bool ok);
    /* Asked once a request's commands, input and screenshots are done: true while the module holds its answer, the
     * user reviewing its edits. The host then answers it pending and reads no next request until this is false. */
    bool (*BridgeHold)(void);
} editorExport_t;

typedef editorExport_t (*getEditorAPI_t)(editorImport_t const *import);

/* The module's one exported symbol. */
editorExport_t GetEditorAPI(editorImport_t const *import);

#endif
