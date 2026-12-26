#ifndef __common_h__
#define __common_h__

#include <stddef.h>
#include <stdlib.h>
#include <setjmp.h>

#include "shared.h"
#include "net.h"
#include "mpq.h"
#include "mapinfo.h"
#include "terrain_mask.h"

#define MAP_VERTEX_FILE_SIZE 7
#define MAX_SHEET_LINE 1024
#define MAX_COMMAND_ENTITIES 64
#define CMDARG_LEN 64
#define MAX_CMDARGS 64
#define UPDATE_BACKUP 16
#define UPDATE_MASK (UPDATE_BACKUP-1)
#define U_REMOVE 31
#define FOW_CELLS_PER_TILE_SIDE 2
#define FOW_CELL_SIZE (TILE_SIZE / FOW_CELLS_PER_TILE_SIDE)
#define FOW_CHUNK_TARGET_BYTES 8192
#define MAX_GAME_DATAGRAM_SIZE 8192 // bytes; bounds game-owned per-frame payloads appended after entity state

enum {
    FOW_MSG_FULL = 1 << 0,
    FOW_MSG_VISIBLE_PLANE = 1 << 1,
    FOW_MSG_EXPLORED_PLANE = 1 << 2,
    FOW_MSG_RLE = 1 << 3,
};

#define SFileReadArray(file, object, variable, elemsize, alloc) \
SFileReadFile(file, &object->num_##variable, 4, NULL, NULL); \
if (object->num_##variable > 0) {object->variable = alloc(object->num_##variable * elemsize); \
SFileReadFile(file, object->variable, object->num_##variable * elemsize, NULL, NULL); }

/* Com_Error's codes (docs/architecture/runtime.md#errors). Quake 2's ERR_DISCONNECT has no user here; the unused
 * ERR_QUIT ("not an error, a normal exit") went with the change that made Com_Error never return: quit is Com_Quit. */
typedef enum {
    ERR_FATAL,        // shut down what is up and exit with status 1
    ERR_DROP,         // print, unwind the frame, disconnect and shut the local server down; back to the menu
} errorCode_t;

// server to client
enum svc_ops {
    svc_bad,
// these ops are known to the game dll
//    svc_muzzleflash,
//    svc_muzzleflash2,
    svc_temp_entity,
    svc_layout,
    svc_playerinfo,
    svc_cursor,
    svc_cursor_splat,

// the rest are private to the client and server
//    svc_nop,
//    svc_disconnect,
//    svc_reconnect,
    svc_sound,                    // [byte flags] [short sound] [optional volume/attenuation/offset/entity/position]
    svc_music,                    // [byte musicCommand_t] [command-specific reliable presentation payload]
    svc_minimap_ping,             // [vec2 position] [float seconds] [rgba] [byte flags]
//    svc_print,                    // [byte] id [string] null terminated string
//    svc_stufftext,                // [string] stuffed into client's console buffer, should be \n terminated
//    svc_serverdata,                // [long] protocol ...
    svc_configstring,            // [short] [string]
    svc_spawnbaseline,
//    svc_centerprint,            // [string] to put in center of the screen
//    svc_download,                // [short] size [size bytes]
//    svc_playerinfo,                // variable
    svc_packetentities,            // [...]
//    svc_deltapacketentities,    // [...]
    svc_frame,
    svc_mirror,
    svc_lobby_setup,            // [string map] [string name] [byte speed] [long options] [byte slots] [byte local_slot] [long revision] [byte starting] [byte countdown] [byte teams] [slots: byte visible, occupied, client, map_player, type, race, team, color, difficulty, handicap, picks; string name]
    svc_fogofwar,
    
// Unit UI data (Phase 8: HUD migration)
    svc_unit_ui,                 // [byte num_units] for each unit: [short entity] [byte num_buttons] [buttons] [byte num_inventory] [inventory] [byte num_queue] [queue]
    svc_window,                  // [byte open] [long id] [long class, long flags, frames, long text size, text]
    svc_ui_window,               // [string window_id] [byte show] legacy menu-module-owned named XML window toggle
    svc_disconnect,               // server is closing or dropped this client
    svc_lobby_chat,              // [byte own] [string text]
    svc_set_selection,           // [byte count] [count * long entity]
    svc_console_print,           // [string text] server/game command feedback for the local console
    svc_nop,                     // transport keepalive; no payload or presentation change
    svc_loading_screen,          // [long total] [long offset] [long size] [size bytes of zlib loading layout]
    svc_ui_entity_stats,         // [byte clear] [byte count] [count * (short entity, byte hp, mana, has_mana)]
    svc_rejoin,                  // [string game] [string token] [string name] what a LAN player keeps to rejoin
    svc_save_offer,              // [byte gameStorageKind_t] [string name] a stored file to fetch with "getsave"
    svc_sound_bus_gain,          // [byte bus or S_BUS_COUNT + policy group] [byte linear gain in 1/255 units]
    svc_sound_control,           // [byte operation] [long group] [long sequence ceiling] [operation payload]
    svc_ground,                  // [byte reset: back to the map's own ground] [short count] [count * (short x, y, byte ground, variation)]
    svc_frames,                  // [byte SVFRAMES_*] [if ORDER: short count, count * short id and SVFRAME_* bits]
                                 // [short count] [count * (short id, 4 * short x, y, w, h in 1/SVFRAME_UNITS)]
                                 // [svc_layout's frames, number the id, parent the frame the pointer is on; terminator]
};

// client to server
enum clc_ops {
    clc_bad,
//    clc_nop,
    clc_camera_position,
//    clc_userinfo,            // [[userinfo string]
    clc_stringcmd,           // [string] message

    clc_request_unit_ui = 3, // [byte num_selected] [num_selected * short entity_nums]
    clc_input = 4,           // typed focus/view/movement/pointer input; see MSG_ReadInput
    clc_user_text = 5,       // [long size] [size bytes]: a text of the player's own, before begin (CL_GameUserText)
};

#define BZ_USER_TEXT_MAX (128 * 1024) // bytes; clc_user_text's largest text: CustomKeysSample.txt, every section, is 60 KB

typedef enum t_attrib_id {
    attrib_position,
    attrib_color,
    attrib_texcoord,
    attrib_normal,
    attrib_skin1,
    //attrib_skin2,        /* removed: unified shader uses top-4 bones only */
    attrib_boneWeight1,
    //attrib_boneWeight2,  /* removed: unified shader uses top-4 bones only */
    attrib_particleAxis,
    attrib_particleSize,
    attrib_particleTail,
    attrib_particleQuadRight,
    attrib_particleQuadUp,
    attrib_tangent, /* models with normal maps: direction, and the side of the third axis */
    attrib_count,
} t_attrib_id;

struct texture;
struct font;
struct m2Model_s;

typedef void (*xcommand_t)(void);
typedef void (*cmdListFunc_t)(cstring_t name, void *userData);
typedef void (*fsMapListFunc_t)(cstring_t path, void *userData);
typedef void (*fsDiskEntryFunc_t)(cstring_t name, cstring_t path, bool isDirectory, bool isFile, void *userData);

typedef enum {
    FS_MAP_RESOLVE_OK,
    FS_MAP_RESOLVE_NOT_FOUND,
    FS_MAP_RESOLVE_AMBIGUOUS,
} fsMapResolve_t;

typedef struct cvar_s {
    struct cvar_s *next, *same_slot; /* of all, and of a slot of the name table */
    cstring_t name;
    string_t string;
    float value;
    int integer;
    uint32_t flags;
    bool modified;
    cstring_t description; /* shown on tab-complete; set via Cvar_Describe */
    string_t saved; /* CVAR_CMDLINE: the value before the command line set it, which config.cfg keeps; NULL when no
                     * config had set it, and config.cfg then leaves it out */
} cvar_t;

enum {
    FLAG(CVAR_ARCHIVE, 0),
    FLAG(CVAR_UI, 1), /* preference that server-authored UI controls may edit; see docs/architecture/client-windows.md */
    FLAG(CVAR_USERINFO, 2), /* preference the game is told: "userinfo <name> <value>" before begin and on each change
                             * in a game (client/cl_userinfo.c, Quake 2's userinfo cvars) */
    FLAG(CVAR_CMDLINE, 3), /* value from the command line (+set, +<cvar> value), for this run only: config.cfg writes
                            * `saved` instead, until any other set (a config, Options, the console) clears it */
};

typedef struct model {
    unsigned int modeltype;
    struct mdxModel_s *mdx;
    struct m3Model_s *m3;
    struct m2Model_s *m2;
} model_t;

KNOWN_AS(model, model_t);
KNOWN_AS(texture, texture_t);
KNOWN_AS(font, font_t);
KNOWN_AS(War3MapVertex, war3mapVertex_t);
KNOWN_AS(war3map, war3map_t);
KNOWN_AS(TerrainInfo, terrainInfo_t);
KNOWN_AS(CliffInfo, cliffInfo_t);

#include "cmodel.h"

/* Game identity ("warcraft-3"), defined by games/warcraft-3/game.mk. Used to
 * scope share/<game>/ defaults and writable user data. */
#ifndef BZ_GAME
#define BZ_GAME "openwarcraft3"
#endif

// common.c
void Com_Init(int argc, cstring_t *argv);
void Com_ExecConfigs(void); /* Com_Init's config files: the shipped defaults, the player's, autoexec.cfg */
#define MAXPRINTMSG 4096 // bytes; one formatted console or error message, as Quake 2's; also com_errormsg's size
/* Com_Error never returns (docs/architecture/runtime.md#errors). ERR_DROP longjmps to *com_abortframe with ERR_DROP + 1
 * and the armed site cleans up: Main_Frame disconnects and shuts the server down, the server thread's frame hands the
 * error to the main thread, a test checks it. The frame, the message and com_fatalunwinds are per thread, since a
 * longjmp may only return into its own thread's stack; a drop where no frame is armed is fatal. ERR_FATAL shuts down
 * what is up and exits with status 1 (Quake 2's Sys_Error); where com_fatalunwinds is set (the server thread, which
 * cannot shut itself down, and the test harness's hook) it unwinds like a drop with ERR_FATAL + 1 instead. */
extern _Thread_local jmp_buf *com_abortframe;
extern _Thread_local char com_errormsg[MAXPRINTMSG];
extern _Thread_local bool com_fatalunwinds;
void Com_Error(errorCode_t code, cstring_t fmt, ...) __attribute__((noreturn, format(printf, 2, 3)));
void LoadMap(cstring_t pFilename);
bool Com_ResolveMapArgument(cstring_t arg, string_t out, uint32_t out_size);

void FS_Init(void);
bool FS_CreateDirectoryPath(cstring_t dir);
void FS_SetShareDirectory(cstring_t dir);
void FS_SetHomeDirectory(cstring_t dir);
cstring_t FS_BasePath(void);
cstring_t FS_HomePath(void);
void FS_UserPath(cstring_t rel, string_t out, uint32_t out_size);
bool FS_MapDataPath(cstring_t name, string_t out, uint32_t out_size);
bool FS_CreateDirectoryPath(cstring_t dir);
void FS_ConfigPath(cstring_t rel, string_t out, uint32_t out_size);
void FS_SavePath(cstring_t rel, string_t out, uint32_t out_size);
void FS_MultiplayerSavePath(cstring_t rel, string_t out, uint32_t out_size); /* <save dir>/multiplayer/<rel>.sav */
bool FS_ReplayDirectory(cstring_t dir, string_t rel, uint32_t size);
void FS_ReplayPath(cstring_t name, bool create, string_t out, uint32_t out_size); /* <home>/replays/<name>.owr */
/* JASS-only filesystem API: engine-scoped sandbox, not the manual save area. */
void FS_ResetScriptSaveScope(void);
bool FS_BindScriptSaveScope(cstring_t manual_name);
bool FS_RestoreScriptSaveScope(cstring_t manual_name);
cstring_t FS_ScriptScopeIdentity(void);
bool FS_ScriptSavePath(cstring_t name, string_t out, uint32_t out_size);
bool FS_ScriptCachePath(cstring_t name, string_t out, uint32_t out_size);
bool FS_ScriptCacheReadPath(cstring_t name, string_t out, uint32_t out_size);
bool FS_ScriptSaveExists(cstring_t name);
bool FS_ScriptCopySave(cstring_t source, cstring_t target);
bool FS_ScriptRenameDirectory(cstring_t source, cstring_t target);
bool FS_ScriptRemoveDirectory(cstring_t name);
uint32_t FS_ListSaves(string_t out, uint32_t out_size);
/* NUL-delimited: the folder's folders by name, each with a trailing '/', then its files newest first */
uint32_t FS_ListUserFiles(cstring_t rel, cstring_t ext, string_t out, uint32_t out_size);
bool FS_DeleteSave(cstring_t rel);
bool FS_DeleteMultiplayerSave(cstring_t rel);
void FS_Shutdown(void);
BOMStatus PF_TextRemoveBom(string_t buffer);

void Com_Quit(void);
void Sys_Quit(void);
string_t Sys_ConsoleInput(void); /* sys_console.c: a dedicated server's stdin line, NULL while none is complete */
/* com_exit_with_parent (common/sys_parent.c): remember the parent first thing in main, register the cvar after
 * Com_Init, then ask once a frame from the main thread; true means the parent has gone and the run should end. */
void Sys_ParentRemember(void);
void Com_ParentWatchInit(void);
bool Com_ParentGone(uint32_t now);
bool Sys_ProcessAlive(int pid); /* common/sys_parent.c: a process with that id runs */
void Sys_OpenURL(cstring_t url);
bool Sys_OpenFolder(cstring_t path);
/* stderr gets a buffer on Windows and is flushed by a timer, exit, a crash and abort (common/sys_log.c); main calls it
 * once, before anything is written there. */
void Sys_LogBuffer(void);
double Sys_ThreadMs(void); /* the processor time the calling thread has had, below 0 where the system does not say */
/* Work of the calling thread that should be short begins and ends. On the console a watcher looks where the thread is
 * when it takes long; `tell` puts what it saw in the log. */
void Sys_WatchBegin(void);
void Sys_WatchEnd(bool tell);
#ifdef __EMSCRIPTEN__
void Sys_UpdateLoadingPresentation(bool active, float progress, bool loading_screen_submitted);
#else
static inline void Sys_UpdateLoadingPresentation(bool active, float progress, bool loading_screen_submitted) {
    (void)active;
    (void)progress;
    (void)loading_screen_submitted;
}
#endif

/* Android runs native code beside Java/HWUI threads in an isolated game process.
 * C++ static teardown during exit races those live threads; callers own engine cleanup. */
static inline __attribute__((noreturn)) void Sys_Exit(int status) {
#ifdef __ANDROID__
    fflush(NULL);
    _Exit(status);
#else
    exit(status);
#endif
}

handle_t FS_AddArchive(cstring_t filename);
/* Close one archive FS_AddArchive opened (the first-run setup borrows art from a found install). */
void FS_RemoveArchive(handle_t archive);
bool FS_IsArchiveMounted(cstring_t archive_name);
bool FS_AddDataDirectory(cstring_t dirname);
bool FS_ArchiveFileVisible(cstring_t archive, cstring_t filename);
/* Highest-priority open archive for FS_OpenFile/FS_ReadFile (e.g. current map MPQ). NULL clears. */
void FS_SetPriorityArchive(handle_t archive);
handle_t FS_GetPriorityArchive(void);
/* A map stored inside another archive file (Campaigns\\X.w3n\\Map.w3x) mounts that file as a layer between the map
 * and the data while it plays; any other map, or NULL, closes it. FS_GetMapContainer: the mounted file when `map` is
 * stored in it, else NULL. */
void FS_UseGraphics(int forced); /* r_graphics (or, from 0 up, this mode) and r_reduced_violence take effect */
void FS_SetMapContainer(cstring_t map);
handle_t FS_GetMapContainer(cstring_t map);
handle_t FS_OpenFile(cstring_t fileName);
void FS_CloseFile(handle_t file);
handle_t FS_ReadLooseFile(cstring_t filename, uint32_t *size, uint32_t extraBytes);
bool FS_ExtractFile(cstring_t toExtract, cstring_t extracted);
bool FS_FileExists(cstring_t fileName);
bool FS_ResolveLoosePath(cstring_t fileName, string_t out, uint32_t out_size);
bool FS_LooseFileTime(cstring_t fileName, int64_t *mtime);
handle_t FS_ReadFile(cstring_t filename, uint32_t *size);
handle_t FS_ReadFileHead(cstring_t filename, uint32_t max, uint32_t *size); /* at most max bytes from the start */
/* Files read before every mounted one: a program that holds files in memory (the map editor's open map) answers
 * FS_ReadFile and FS_FileExists with its bytes, which FS_ReadFile copies. NULL clears. Set only by a program whose
 * files are read on one thread: the overlay is called without the file system's lock. */
typedef bool (*fsOverlay_t)(cstring_t name, void const **data, uint32_t *size, void *user);
void FS_SetOverlay(fsOverlay_t read, void *user);
handle_t FS_ReadPriorityFile(cstring_t filename, uint32_t *size);
void FS_ReadFileAll(cstring_t filename, void (*callback)(handle_t buf, uint32_t size, void *ud), void *ud);

// Quake 3-style file API (returns file size, allocates buffer)
int FS_ReadFileQ3(cstring_t filename, void **buf);
void FS_FreeFile(void *buf);
// mmap-backed read for loose files (PROT_READ, MAP_PRIVATE); free with FS_MunmapFile
void *FS_MmapFile(cstring_t filename, uint32_t *out_size);
void  FS_MunmapFile(void *ptr);
handle_t FS_FindFirstFile(cstring_t mask, sfileFindData_t *findData);
bool FS_FindNextFile(handle_t find, sfileFindData_t *findData);
bool FS_FindClose(handle_t find);
uint32_t FS_VisitSaveNames(fsMapListFunc_t func, void *userData);
uint32_t FS_VisitMultiplayerSaveNames(fsMapListFunc_t func, void *userData);
uint32_t FS_ListMultiplayerSaves(string_t out, uint32_t out_size);
uint32_t FS_ListMaps(fsMapListFunc_t func, void *userData);
void FS_AddUserMapsDirectory(void);
bool FS_UserMapPathValid(cstring_t path);
/* Resolve and create <home>/Maps (or <home>/Maps/<subdir>) on disk for opening in the OS file manager. */
bool FS_UserMapsFolder(cstring_t subdir, string_t out, uint32_t out_size);
/* Percent-encoded file:// URI for a local filesystem path (for SDL_OpenURL on POSIX/macOS). */
bool FS_PathToFileURL(cstring_t path, string_t out, uint32_t out_size);
/* True when the file on disk begins with an HM3W map header or raw MPQ archive header. */
bool FS_IsMapHeader(cstring_t disk_path);
/* Validate and copy an external map file into <home>/Maps[/<subdir>], deduplicating identical files; returns its Maps\... path. */
bool FS_ImportUserMap(cstring_t src_disk_path, cstring_t subdir, string_t out_rel_path, uint32_t out_size);
/* <home>/<path> for a path FS_UserMapPathValid accepts, its folders created (the editor's Save As). */
bool FS_UserMapDiskPath(cstring_t path, string_t out, uint32_t out_size);
/* A file received in pieces: FS_CreatePartFile opens <path>.part for writing; FS_ClosePartFile closes it and, with
 * keep, renames it to <path> (false when that fails), else deletes it. */
FILE *FS_CreatePartFile(cstring_t path);
bool FS_ClosePartFile(cstring_t path, FILE *file, bool keep);
/* A received map is written to <home>/<path>.part as it arrives and renamed into place only once complete, so a
 * broken transfer never looks like a map. NULL for a path FS_UserMapPathValid refuses or a file that cannot be made. */
FILE *FS_CreateUserMap(cstring_t path);
/* Close what FS_CreateUserMap opened. keep: rename it to <home>/<path> (false when that fails); else delete it. */
bool FS_CloseUserMap(cstring_t path, FILE *part, bool keep);

/* A file read in pieces at any offset, never whole (the LAN map transfer's host and its CRC): an archive member
 * through its MPQ handle, else the loose file, found in FS_ReadFile's order. Sizes past 4 GiB are refused. */
typedef struct {
    FILE *disk;
    handle_t member;
    uint32_t size;
} fsStream_t;
bool FS_OpenStream(cstring_t name, fsStream_t *out);
bool FS_ReadStream(fsStream_t *stream, uint32_t offset, void *buf, uint32_t len); /* false unless all len bytes came */
bool FS_CrcStream(fsStream_t *stream, uint32_t *crc); /* CRC-32 (zlib's) of the whole file */
void FS_CloseStream(fsStream_t *stream);
/* The name in the 512-byte HM3W header World Editor writes before a map's or a campaign's archive, read through a
 * stream as FS_OpenStream finds the file; false, out empty, for a file without one (1.29.2 lists no such .w3n). */
bool FS_MapHeaderName(cstring_t name, string_t out, uint32_t out_size);
/* Each entry of one folder on disk, not below it; false when dirname is no folder that opens (a file, nothing). */
bool FS_ForEachDiskEntry(cstring_t dirname, fsDiskEntryFunc_t func, void *userData);
uint32_t FS_GameDirectories(PATHSTR *out, uint32_t max);
fsMapResolve_t FS_ResolveMapPath(cstring_t name, string_t out, uint32_t out_size);
/* Register one generic archive manifest that exposes map basenames below a virtual path. */
void FS_RegisterArchiveMapSource(cstring_t archive, cstring_t manifest,
                                 cstring_t virtual_prefix, cstring_t archive_prefix);

typedef struct {
    handle_t (*ReadFile)(cstring_t filename, uint32_t *size);
    void (*FreeFile)(handle_t file);
    handle_t (*MemAlloc)(long size);
    void (*MemFree)(handle_t mem);
} sheetHost_t;

void FS_SetSheetHost(sheetHost_t const *host);

void CL_Init(void);
/* What the launcher (client/cl_launcher.c, docs/first-run-setup.md) asks common/main.c to do next. */
typedef enum {
    LAUNCH_PLAY,   /* a start past the launcher (-play, +map, ...): mount data and go on into the game */
    LAUNCH_EDITOR, /* -editor with its module present: the editor (docs/editor.md) */
    LAUNCH_QUIT,   /* the launcher's window closed (its Play and Editor start processes of their own), or Restart */
} launchResult_t;
launchResult_t CL_Launcher(int argc, cstring_t *argv);
bool Com_RunCommandFile(void); /* cmd.c: com_cmdfile's script into the command buffer; true when one came */
void CL_Frame(uint32_t msec);
void CL_FramePrepare(uint32_t msec);
void CL_FrameRender(uint32_t msec); /* `msec` as the clock has it, for the frame rate */
uint32_t CL_FrameTime(uint32_t msec); /* what of a pass's time the game goes on by */
void CL_CountLogic(double ms); /* what one frame of the local server took on its thread, for the frame rate's lines */
void CL_Stage(char const *name, uint32_t message); /* the client begins a job; NULL: none */
void CL_StagesDone(void); /* a pass of the main loop ends: its jobs are those of the frame the next one is told of */
uint32_t FS_TakeReads(char last[96], double *ms); /* files this thread read since the last call, and how long that took (or NULL) */
void CL_SendCameraPreference(void);
void CL_SendUserText(void);
void CL_SendUserinfo(bool begin);
bool CL_LocalServerWorkerReady(void); /* Client has completed local world loading and begin handshake. */
void CL_Shutdown(void);

/* Sound (sound/s_sound.c) */
bool S_Init(void);
void S_Shutdown(void);
void S_ReadsBehind(void); /* from now on a sound that a running game first names is read on a thread of its own */
void S_Frame(void);       /* starts the sounds that waited for their file */
void S_PlaySound(uint32_t kit_id);
void S_PlaySoundByName(cstring_t name);
void S_StopAllSounds(void);
/* The mixer's buses: each sound plays on one, scaled by its volume (docs/gameplay-and-sound-options.md). Streams
 * (music, movies) carry their own volume; master scales everything. */
typedef enum { S_BUS_EFFECTS, S_BUS_VOICE, S_BUS_AMBIENT, S_BUS_INTERFACE, S_BUS_COUNT } soundBus_t;
/* Policy gains multiply the user bus. Unaddressed groups retain unity gain. */
enum { S_GAIN_GROUPS = 16, S_GAIN_COUNT = S_BUS_COUNT + S_GAIN_GROUPS };
/* Audio Mode: how much the mix's loud and quiet parts are brought together (s_dynamics). */
typedef enum { S_RANGE_WIDE, S_RANGE_NORMAL, S_RANGE_NIGHT, S_RANGE_COUNT } soundRange_t;
/* The player's mix, from the s_* cvars (client/cl_sound.c); the mixer applies it from its next block. */
typedef struct {
    float master, bus[S_BUS_COUNT]; /* 0..1 */
    uint8_t group_loss[S_GAIN_GROUPS]; /* attenuation in 1/255 units, zero by default */
    soundRange_t range;
    bool mono;                      /* both ears hear the sum of left and right */
    bool centred;                   /* a sound in the world grows faint with distance but comes from no side */
} soundMix_t;
void S_SetMix(soundMix_t const *mix);
void S_MuteSounds(uint16_t flags); /* policy flags (SOUND_RESPONSE) whose sounds S_PlaySoundPolicy refuses */
cstring_t S_DeviceName(uint32_t index); /* the index-th output device, NULL past the last */
void S_SetDevice(cstring_t name);       /* reopen the output on the named device; "" is the system's default */
void S_BeginRegistration(void);
void S_EndRegistration(void);
void CL_Connect(cstring_t host, unsigned short port);
void CL_UseLoopback(void);
void CL_SetMenuBindings(void);
void CL_SetGameplayBindings(void);
void CL_BeginLoadingMap(cstring_t mapName);
bool CL_ControlGroupsSave(cstring_t name);
void CL_ControlGroupsLoad(cstring_t name);
void CL_LoadingFrame(void);
void Com_PumpMapPresentation(void);
void Com_CommitLocalCheckpoint(cstring_t name);

void SV_Init(void);
void SV_Frame(uint32_t msec);
void SV_FrameWorker(uint32_t msec);
bool SV_ProcessPendingRequests(void);
void SV_ApplyDeferredPauseCvar(void);
void Com_ServerWorkerShutdown(void);
void Com_ServerWorkerJoin(void); /* wait for a running server-thread frame; no-op on the server thread */
void Com_ProfileFrame(bool enabled, bool async_server, double worker_ms, uint64_t start, uint64_t wait_end, uint64_t online_end, uint64_t prepare_end,
                      uint64_t server_end, uint64_t client_end); /* main_profile.c */
/* The frame limit that is of use on a screen that shows `refresh` pictures a second; 0: not known. */
static inline int Com_ShownRate(int limit, int refresh) { return refresh > 0 && limit > refresh ? refresh : limit; }
double Com_LimiterWaited(void); /* milliseconds this thread slept for com_maxfps since the last call */
double Com_ServerWorkerWaited(void); /* milliseconds this thread waited for one since the last call */
bool Com_ServerWorkerBusy(void); /* a server-thread frame is running and must not be raced from this thread */
void SV_Shutdown(void);
void SV_StartLobby(cstring_t pFilename);
void SV_Map(cstring_t pFilename);
bool SV_GetSaveMap(cstring_t name, string_t map, uint32_t map_size);
bool SV_LoadGame(cstring_t name, cstring_t map);
bool SV_GetScriptSaveMap(cstring_t name, string_t map, uint32_t map_size);
bool SV_LoadScriptGame(cstring_t name, cstring_t map);
bool SV_ReadMultiplayerSave(cstring_t name, saveLobby_t *out); /* a multiplayer save's lobby (server/sv_lobby_load.c) */
bool SV_LoadMultiplayerGame(cstring_t name, cstring_t map);
void SV_LobbyBroadcastChat(cstring_t sender, cstring_t text);
void SV_LobbyBroadcastChatFrom(uint32_t sender_client, cstring_t sender, cstring_t text);

handle_t MemAlloc(long size);
void MemFree(handle_t mem);

struct edict_s;
uint32_t CM_BuildHeatmap(struct edict_s *goalentity);
uint32_t CM_BuildHeatmapForRadius(struct edict_s *goalentity, float radius);
uint32_t CM_RequestHeatmapForRadius(struct edict_s *goalentity, float radius);
uint32_t CM_RequestHeatmapForRadiusFlags(struct edict_s *goalentity, float radius, uint8_t blocked_flags);
uint32_t CM_RequestHeatmapForMoverFlags(struct edict_s *requester, struct edict_s *goalentity,
                                        float radius, uint8_t blocked_flags);
uint32_t CM_RequestHeatmapForPointFlags(struct edict_s *requester, vec2_t const *point, float radius,
                                        uint8_t blocked_flags);
bool CM_FlowEndForRadiusFlags(vec2_t const *point, float radius, uint8_t blocked_flags, vec2_t *out);
void  CM_ProcessPathJobs(uint32_t work_budget);
typedef struct {
    bool active, started;
    int target_cell_x, target_cell_y, radius_cells;
    uint8_t blocked_flags;
    uint32_t pending_cells, pending_jobs, work_done;
    uint32_t requester_number, goal_number;
} cmPathJobStatus_t;
void CM_GetPathJobStatus(cmPathJobStatus_t *status);
bool  CM_FindPathWaypoint(pathAccelParams_t const *params, vec2_t *out);
bool CM_GetTerrainPathingFlagsAt(vec2_t const *location, uint8_t *flags);
float CM_PathDistanceForRadiusFlags(vec2_t const *from, vec2_t const *target, float radius, uint8_t blocked_flags);
bool  CM_ActivateCachedFlow(uint32_t generation);
bool  CM_ActivateCachedFlowForFlags(uint32_t generation, uint8_t blocked_flags);
bool  CM_FlowReachedGoal(uint32_t generation, float x, float y);
bool  CM_FlowCanReach(uint32_t generation, float x, float y);
vec2_t get_flow_direction(uint32_t heatmapindex, float fnx, float fny);
bool CM_FlowStraightStep(uint32_t generation, vec2_t const *from, vec2_t *dir);
void CM_BakeStaticObstacles(void);
void CM_InvalidatePathCache(void);
void CM_SetupPathMap(uint32_t width, uint32_t height, uint8_t const *cells);
bool CM_IsMapLoaded(cstring_t mapFilename);
bool CM_ClosestPathablePoint(vec2_t const *location, vec2_t *out);
bool CM_ClosestPathablePointForRadius(vec2_t const *location, float radius, vec2_t *out);
bool CM_ClosestPathablePointForRadiusFlags(vec2_t const *location, float radius, uint8_t blocked_flags,
                                           vec2_t *out);
bool CM_ClosestReachablePointForRadius(vec2_t const *from, vec2_t const *target, float radius, vec2_t *out);
bool CM_ClosestReachablePointForRadiusFlags(vec2_t const *from, vec2_t const *target, float radius,
                                            uint8_t blocked_flags, vec2_t *out);
bool CM_ClosestReachablePointWithinForRadiusFlags(vec2_t const *from, vec2_t const *target, float radius,
                                                  uint8_t blocked_flags, float reach, vec2_t *out);
bool CM_FindDirectApproachPointForRadius(vec2_t const *from, vec2_t const *target, float range, float radius, vec2_t *out);
float CM_PathCellWorldSize(void);
bool CM_FindApproachPointToFootprintForRadius(struct edict_s const *target, vec2_t const *from, float range, float radius, vec2_t *out);
bool CM_FindInnerApproachPointToFootprintForRadius(struct edict_s const *target, vec2_t const *from, float range, float radius, vec2_t *out);
float CM_GetHeightAtPoint(float sx, float sy);
float CM_GetWaterHeightAtPoint(float sx, float sy);
int32_t CM_GetCliffLevelAtPoint(float sx, float sy);
bool CM_TerrainPointIsWalkable(vec2_t const *location);
bool CM_TerrainPointIsSwimmable(vec2_t const *location);
/* The ground the game camera's target stands on: the game's own smoothing of the terrain, not CM_GetHeightAtPoint. */
float CM_GetCameraHeightAtPoint(float sx, float sy);
float CM_GetCameraHeightOffset(void);
box2_t CM_GetWorldBounds(void);

struct world_state {
    war3map_t *map;
    mapInfo_t info;
    struct Doodad *doodads;
};

typedef struct {
    vec3_t target;
    float distance, pitch, yaw, fov, znear, zfar, height_offset;
} gameCamera_t;

/* Games must author fov/znear/zfar together; the client copies all three like distance. */
static inline void player_set_lens(player_t *ps, gameCamera_t const *cam) {
    ps->fov = cam->fov;
    ps->znear = cam->znear;
    ps->zfar = cam->zfar;
}

/* Per-game startup diagnostics run after the configured data directory is mounted. */
void Game_StartupDiagnostics(void);

bool CL_GameDefaultCamera(gameCamera_t *camera);
/* The selected game may expose player-local zoom preferences to the universal
 * client for input prediction and its typed signon preference message. */
bool CL_GameCameraPreferences(float *user_default, float *user_maximum);
/* The selected game may give the universal client a text of the player's own to send before begin, which the game
 * reads for that player (WC3: CustomKeys.txt); NULL for none. The client frees it with free(). */
char *CL_GameUserText(uint32_t *size);
typedef struct {
    float minimum, default_distance, maximum;
} gameCameraZoomPolicy_t;
/* Optional game-specific policy for player-controlled orbit zoom. Scripted camera
 * fields remain game-owned and are not clamped through this presentation hook. */
bool CL_GameCameraZoomPolicy(gameCameraZoomPolicy_t *policy, float user_default, float user_maximum);
bool CL_GameCameraUsesWorldUp(void);
float CL_GameLerpDegrees(float a, float b, float fraction);
cstring_t CL_GameOrderQueueReleaseCommand(void);
bool CL_GameBuildCursorBlocked(vec3_t const *origin);
/* Whether the held structure, one built on another, goes on the structure `target`. */
bool CL_GameCursorFitsOn(entityState_t const *target);
void CL_GamePositionModel(entityState_t const *state, vec3_t *origin);
/* Moves the build cursor's ghost to where the game will build a structure whose footprint is WIDTH x HEIGHT pathing
 * cells (0 x 0 for none), so the snap rule stays the game's. */
void CL_GameSnapBuildCursor(vec3_t *origin, uint32_t width, uint32_t height);
void CL_GameModifyBuildPathing(vec2_t const *point, uint8_t *flags);
bool CL_GameBuildPathingBlocked(vec2_t const *point,
                                uint8_t pathing,
                                uint8_t prevented,
                                uint8_t required);
typedef struct {
    uint32_t anchor;
    uint32_t const *visible;
    uint32_t visible_count, limit;
    string_t command;
    uint32_t command_size;
} gameSameTypeSelection_t;
bool CL_GameBuildSameTypeSelection(gameSameTypeSelection_t *selection);
/* Resolved from the mounted archives once per session and after an edition switch; see common/ui_canvas.h. */
UICANVASPOLICY CL_GameCanvasPolicy(void);

extern struct world_state world;

/* Implemented by the selected game's common/world_*.c. A map it cannot load raises ERR_DROP and does not return. */
void     CM_LoadMapFormat(cstring_t mapFilename, cmLoadYield_t yield);
double   Com_MonotonicMilliseconds(void);
vec2_t  CM_GetNormalizedMapPosition(float x, float y);
vec2_t  CM_GetDenormalizedMapPosition(float x, float y);

// games/warcraft-3/sheet/parser.c
string_t ParserGetTokenEx(parser_t *p, bool sameLine);
string_t ParserGetToken(parser_t *p);
string_t FS_ReadFileIntoString(cstring_t fileName);
void FS_FreeFileString(string_t buffer);
void ParserError(parser_t *p);

// cmd.c
void Cbuf_Init(void);
void Cbuf_AddText(cstring_t text);
void Cbuf_InsertText(cstring_t text);
bool Cbuf_DeferCurrent(void);
void Cbuf_Execute(void);
void Cbuf_ExecuteNow(cstring_t text);
bool Cbuf_IsEmpty(void);
void Cbuf_Clear(void);
void Cbuf_CopyToDefer(void);
void Cbuf_InsertFromDefer(void);
void Cbuf_ClearDefer(void);
void Cbuf_AddEarlyCommands(bool clear);
bool Cbuf_AddLateCommands(void);
int Cmd_Argc(void);
cstring_t Cmd_Argv(int arg);
cstring_t Cmd_ArgsFrom(int arg);
void Cmd_AddCommand(cstring_t cmd_name, xcommand_t function);
void Cmd_RemoveCommand(cstring_t cmd_name);
bool Cmd_Exists(cstring_t cmd_name);
void Cmd_ExecuteString(cstring_t text);
void Cmd_ForwardToServer(cstring_t text);
void Cmd_ForEachCommand(cmdListFunc_t func, void *userData);
int Cmd_CompleteCommand(cstring_t partial, string_t out, uint32_t out_size, bool print);

// common.c command-line args
#define MAX_NUM_ARGVS 1024 // arguments on one command line, argv[0] included; Quake 2's 50 (64 here) was too few for
                           // a scripted run's "+screenshot N +wait N" steps, four arguments each: 1024 holds 250 of
                           // them, a longer script goes into a config file run with +exec. COM_InitArgv refuses more
bool COM_InitArgv(int argc, cstring_t *argv);
int COM_Argc(void);
cstring_t COM_Argv(int arg);
void COM_ClearArgv(int arg);

// cvar.c
void Cvar_Init(void);
void Cvar_EndConfig(void);
/* Com_ExecConfigs's steps around the player's own file, beside keys.h's: a default this version changed reaches the
 * player whose file still holds the one it replaced (docs/architecture/runtime.md#changed-defaults). */
void Cvar_BeginConfigs(void);
void Cvar_KeepDefaults(void);
void Cvar_DropOldDefaults(void);
void Cvar_SetConcurrent(bool concurrent); /* true while a server thread may read cvars */
void Cvar_ReleaseRetired(void); /* free values Cvar_Set replaced; only while no server frame runs */
cvar_t *Cvar_Get(cstring_t name, cstring_t value, uint32_t flags);
cvar_t *Cvar_GetD(cstring_t name, cstring_t value, uint32_t flags, cstring_t description);
cvar_t *Cvar_Set(cstring_t name, cstring_t value);
cvar_t *Cvar_SetCommandLine(cstring_t name, cstring_t value); /* a run-only value: config.cfg keeps the config's */
cvar_t *Cvar_SetValue(cstring_t name, float value);
cstring_t Cvar_String(cstring_t name, cstring_t fallback);
int Cvar_Integer(cstring_t name, int fallback);
float Cvar_Value(cstring_t name, float fallback);
uint32_t Cvar_Flags(cstring_t name);
bool Cvar_LoadConfig(cstring_t filename);
void Cvar_WriteConfig(cstring_t filename);
void Cvar_ApplyConfigCommandLine(int argc, cstring_t *argv);
void Cvar_ApplyCommandLine(int argc, cstring_t *argv);
bool Cvar_ApplyBooleanCommandLineFlag(cstring_t name);
bool Cvar_Command(void);
void Cvar_ForEachVariable(cmdListFunc_t func, void *userData);
int Cvar_CompleteVariable(cstring_t partial, string_t out, uint32_t out_size, bool print);
void Cvar_Describe(cstring_t name, cstring_t description);

#endif
