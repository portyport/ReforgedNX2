/*
 * cl_editor.h - the editor host (client/cl_editor.c, docs/editor.md): finding the editor module, running it in the
 * launcher's window, and starting the game for its test-play. Engine code: it names no game rule.
 */
#ifndef cl_editor_h
#define cl_editor_h

#include "client/editor.h"

/* The module (libeditor) is beside the engine's libraries and has its entry point: the launcher's Editor button
 * (cl_editor_lib.c, like CL_Editor). */
bool CL_EditorPresent(void);
/* -editor [map]: true when the start asks for the editor; *map is the map after it, or NULL. */
bool CL_EditorArgs(int argc, cstring_t const *argv, cstring_t *map);
/* Load the module and run it in this window until it closes; the process's exit status. */
int CL_Editor(cstring_t map);
/* The loop CL_Editor runs, for a module entry point already at hand (tests link the editor in). */
int CL_EditorRun(getEditorAPI_t get, cstring_t map);
/* editorImport_t.FS_FindFiles: every path of the mounted data a mask finds, once, sorted; how many. */
uint32_t CL_EditorFindFiles(cstring_t mask, void (*callback)(cstring_t path, void *user), void *user);
/* editorImport_t.PickMapFile and ImportMap: the system's picker for a map file, and that file put into the user's
 * Maps folder as a map dropped onto the game's menu is (FS_ImportUserMap). */
bool CL_EditorPickMap(string_t out, uint32_t size);
bool CL_EditorImportMap(cstring_t disk, string_t out, uint32_t size);
/* editorImport_t.FS_Changed: the renderer and the mixer let go of what they cached under the file's name. */
void CL_EditorFileChanged(cstring_t name);
/* Scripted input (cl_editor_input.c, docs/editor/scripted-control.md): Init adds ed_move, ed_click, ed_key, ed_type,
 * ed_paste and the rest and forgets what an earlier run queued; Frame hands the editor what the frame's commands
 * queued, in order, after the window's own events. */
void CL_EditorInputInit(void);
void CL_EditorInputFrame(void (*event)(SDL_Event const *e));
bool CL_EditorInputIdle(void);
bool CL_EditorEventScripted(void); /* editorImport_t.EventScripted: CL_EditorInputFrame hands a queued event now */
/* SDL_PollEvent for the game: the queued events first (tools/oww_input.py drives the game through the same commands). */
int CL_ScriptedInputPoll(SDL_Event *e);
/* Live AI bridge (cl_editor_bridge.c, docs/editor/ai-bridge.md): atomic request/reply mailbox over ed_bridge. Poll
 * and Frame tell the module a request's begin and end (editorExport_t.BridgeBegin, BridgeEnd). */
void CL_EditorBridgeInit(void);
void CL_EditorBridgePoll(editorExport_t const *ex);
void CL_EditorBridgeFrame(editorExport_t const *ex);
void CL_EditorBridgeShutdown(void);
void CL_EditorBridgeReply(cstring_t line);
bool CL_EditorBridgeBusy(void);
/* Arguments as one Windows command line, quoted the way the C runtime splits them again; false when it does not fit. */
bool CL_EditorCommandLine(cstring_t const *argv, uint32_t count, string_t out, size_t size);

#endif
