/*
 * cl_main.c — Main client loop and initialization.
 *
 * The client is responsible for three things:
 *   1. Capturing user input and forwarding commands to the server.
 *   2. Receiving game state snapshots from the server and applying them.
 *   3. Preparing and rendering the scene each frame.
 *
 * CL_Frame() is the entry point called from the platform event loop.
 * CL_Init() sets up the renderer and input bindings at startup.
 */
#ifdef _WIN32
#include <winsock2.h>
/* These SDK aliases would rename renderer/menu API members in the unity build. */
#undef DrawText
#undef PlaySound
#else
#include <arpa/inet.h>
#endif
#include "cl_backdrop.h"
#include "cl_ground.h"
#include "client.h"
#include "cl_configstrings.h"
#include "cl_update.h"
#include "cl_statistics.h"
#include "cl_mapsite.h"
#include "cl_control_groups.h"
#include "cl_input_local.h"
#include "cl_peers.h"
#include "cl_preset.h"
#include "../common/video_modes.h"
#include "tr_public.h"
#include "ui_layout.h"
#include "sound/s_local.h"
#include "common/server_api.h"
#include "common/online.h"
#include "cl_replay.h"
#ifdef BZ_TESTS
#include "shared/test.h"
#endif

refExport_t re;
menuExport_t menu;

struct client_static cls;
struct client_state cl;

#define CL_RESTART_GUARD_MSEC 1000 // ms after a map change's restart; two of the host's repeats (BZ_RESTART_NOTICE_MSEC)
#define CL_TIMEOUT_MSEC 10000 // ms; a host silent this long in the lobby or the game is gone (connect retries too)
#define CL_LOADING_TIMEOUT_MSEC 120000 // ms; on the loading plaque: Q2's cl_timeout and the plaque's own guard (cl_scrn.c)
#define CL_LOADING_PUMP_MSEC 16 // milliseconds; one 60 Hz platform pump; bounds checkpoint overhead during loading

typedef struct { cstring_t name; xcommand_t call; } clMenuCommand_t;
static clMenuCommand_t cl_menu_commands[128];
typedef enum { CL_MENU_UNLOADED, CL_MENU_READY, CL_MENU_SUSPENDED } clMenuLife_t;
static clMenuLife_t cl_menu_life;

static uint32_t cl_last_packet_time = 0;
static uint32_t cl_realtime = 0;
static uint32_t cl_connect_started, cl_connect_retry;
static uint32_t cl_connect_attempt;
static uint32_t cl_restart_guard; /* cl_realtime until which another notice of the same map change is ignored; 0 for none */

uint32_t CL_RealTime(void) { return cl_realtime; }
#ifdef BZ_TESTS
void CL_TestAdvanceRealTime(uint32_t msec) { cl_realtime += msec; }
#endif

static sessionRequest_t cl_pending_session;
static sessionRequest_t cl_movie_deferred_action;
/* Queued in authored order: scripts can request a movie followed by a model
 * scene (or vice versa) before the same deferred map transition. */
#define CL_MAX_QUEUED_CINEMATICS 8 // scenes; bounds deferred model and movie presentation until transition completion
static struct {
    bool model;
    PATHSTR path;
} cl_cinematic_queue[CL_MAX_QUEUED_CINEMATICS];
static uint32_t cl_cinematic_queue_count;
static bool cl_cinematic_paused;
static bool cl_cinematic_previous_pause;

void Cmd_ForwardToServer(cstring_t text) {
    if (cls.state <= ca_connected || *text == '-' || *text == '+') {
        fprintf(stderr, "Unknown command \"%s\"\n", text);
        CON_printf("Unknown command \"%s\"", text);
        return;
    }
    MSG_WriteByte(&cls.netchan.message, clc_stringcmd);
    SZ_Printf(&cls.netchan.message, "%s", text);
    /* Quake 2's string commands are reliable. A button's command went out once while its window closed or turned black
     * on the spot, so a lost OK of the score screen left a guest on black for good (#3240). */
    Netchan_MessageToReliable(&cls.netchan);
}

cstring_t CL_GetConfigString(uint32_t index) {
    return cl.configstrings[index];
}

void CL_ClearState(void) {
    CL_CancelAsyncAssets();
    CL_RecordStop(); /* a guest's recording of the game it leaves becomes LastReplay.owr */
    S_StopAllSounds();
    S_ClearSoundEvents();
    CL_MusicReset();
    CL_ClearTEnts ();
    CL_WindowClear();
    CL_ChatReset();
    CL_ClearMinimap();
    CL_ClearPeers();
    cl_restart_guard = 0;

    SAFE_DELETE(cl.loading.data, MemFree);
    SAFE_DELETE(cl.fow.visible, MemFree);
    SAFE_DELETE(cl.fow.explored, MemFree);
    SAFE_DELETE(cl.fow.texture, MemFree);
    SAFE_DELETE(cl.terrain_mask.cells, MemFree);
    CL_ClearGround();
    MSG_CopyPlayerState(&cl.playerstate, &(player_t){ 0 }); /* frees its texts */
    SAFE_DELETE(cl.minimap_model, re.ReleaseModel);
    SAFE_DELETE(cl.moveConfirmation, re.ReleaseModel);
    FOR_LOOP(model, MAX_MODELS) {
        SAFE_DELETE(cl.models[model], re.ReleaseModel);
        SAFE_DELETE(cl.portraits[model], re.ReleaseModel);
    }
    FOR_LOOP(image, MAX_IMAGES) {
        if (cl.pics[image]) {
            re.ReleaseTexture((texture_t *)cl.pics[image]);
            cl.pics[image] = NULL;
        }
    }
    FOR_LOOP(image, MAX_DYNAMIC_IMAGES) {
        SAFE_DELETE(cl.dynamicPics[image], re.ReleaseTexture);
    }
    SCR_ClearLayoutResources();

    FOR_LOOP(layer, MAX_LAYOUT_LAYERS) {
        SCR_ClearLayoutLayer(layer);
    }

    /* Release per-map model ownership before advancing the renderer's
     * registration sequence, and clear any map-archive asset scope so
     * menus cannot inherit the previous level's imported overrides. */
    re.RegisterMap(NULL);

    memset(&cl, 0, sizeof(struct client_state));
    CL_ControlGroupsReset();
    CL_ResetFrameHistory();

    SZ_Clear (&cls.netchan.message);
    /* A cleared session starts a new netchan session too. On client_connect the server has just restarted the slot's
     * netchan (SV_Map rebuilds lobby slots, SV_DirectConnect a same-port reconnect); keeping the old sequence numbers
     * made each side drop the other's packets as stale and deadlocked the UDP lobby-to-game start. */
    Netchan_Reset(&cls.netchan);
    CL_MapTransferSession();
}

/* Forward declarations for UI callbacks */
static void CL_UIServerCommand(cstring_t text);
static void CL_LANRefreshServers(void);
static uint32_t CL_LANNumServers(void);
static bool CL_LANServer(uint32_t index, menuLanGame_t *out);
static void CL_LANConnectServer(uint32_t index);
static bool CL_ConnectRejoin(cstring_t host, unsigned short port, clRejoin_t const *rejoin);
static void CL_CheckTimeout(void);
static void CL_ResendConnect(void);
static void CL_Rejoin_f(void);
static refExport_t *CL_UIGetRenderer(void);
/* This uses the same deferred, map-aware path as an in-game named load. */
static void CL_UI_LoadSavedGame(cstring_t name) {
    sessionRequest_t pending = { .type = SESSION_LOAD };
    if (name && *name && strlcpy(pending.arg, name, sizeof(pending.arg)) < sizeof(pending.arg))
        cl_pending_session = pending;
}

static void CL_SuspendMenu(void) {
    if (cl_menu_life != CL_MENU_READY) return;
    menu.Shutdown();
    CL_MenuAmbient(NULL, 0); /* a screen's loop does not come back with the menu after a game */
    cl_menu_life = CL_MENU_SUSPENDED;
}

static void CL_ResumeMenu(void) {
    if (cl_menu_life != CL_MENU_SUSPENDED) return;
    menu.Init();
    cl_menu_life = CL_MENU_READY;
}

static void CL_RunMenuCommand(void) {
    if (!CL_MenuActive()) {
        fprintf(stderr, "Menu command %s rejected while a world owns presentation\n", Cmd_Argv(0));
        return;
    }
    FOR_LOOP(i, sizeof(cl_menu_commands) / sizeof(cl_menu_commands[0])) {
        if (cl_menu_commands[i].name && !strcmp(cl_menu_commands[i].name, Cmd_Argv(0))) {
            cl_menu_commands[i].call();
            return;
        }
    }
}

static void CL_AddMenuCommand(cstring_t name, xcommand_t call) {
    FOR_LOOP(i, sizeof(cl_menu_commands) / sizeof(cl_menu_commands[0])) {
        clMenuCommand_t *cmd = &cl_menu_commands[i];
        if (cmd->name && strcmp(cmd->name, name)) continue;
        if (!cmd->name) Cmd_AddCommand(name, CL_RunMenuCommand);
        *cmd = (clMenuCommand_t){ .name = name, .call = call };
        return;
    }
    Com_Error(ERR_FATAL, "Too many main-menu commands");
}

static void CL_MenuCommand(cstring_t command) {
    if (!command || !*command) {
        return;
    }
    Cbuf_AddText(command);
    Cbuf_AddText("\n");
}

/* Q2 CL_Disconnect: always tell the server, even a local one about to shut down; the server
 * discards a dead session's loopback datagrams when it next initializes. Over UDP it goes out three times, as in Q2:
 * a single lost datagram left the slot taken until the host's lobby timeout. The server ignores the copies that reach
 * the slot after the first one has freed it. */
#define CL_UDP_DISCONNECT_COPIES 3
static void CL_SendDisconnect(void) {
    if (cls.state < ca_connected || CL_ReplayActive()) return; /* a replay is connected to nothing */
    uint32_t const copies = Netchan_IsSequenced(&cls.netchan) ? CL_UDP_DISCONNECT_COPIES : 1;
    FOR_LOOP(i, copies) {
        SZ_Clear(&cls.netchan.message);
        MSG_WriteByte(&cls.netchan.message, clc_stringcmd);
        MSG_WriteString(&cls.netchan.message, "disconnect");
        Netchan_Transmit(NS_CLIENT, &cls.netchan);
    }
}

static void CL_CancelCinematicSession(void);

/* The menu's screen after leaving: the disconnect notice, the one the menu returns to after a replay (1.29.2's Single
 * Player menu, where View Replay is), or the main menu. */
static cstring_t CL_DisconnectMenu(bool notify, bool replay) {
    return notify ? "menu_disconnected" : replay ? "menu_replay_ended" : "menu_main";
}

static void CL_DisconnectInternal(cstring_t reason, bool notify, bool queue_menu) {
    bool const replay = CL_ReplayActive();
    Sys_UpdateLoadingPresentation(false, 1.0f, true);
    CL_CancelCinematicSession();
    Cbuf_ClearDefer();
    if (cls.state == ca_disconnected) {
        return;
    }

    fprintf(stderr, "CL_Disconnect: %s\n", reason && *reason ? reason : "disconnected");

    CL_SendDisconnect();
    CL_ReplayStop();
    CL_MapTransferReset();

    if (cls.netchan.remote_address.type == NA_EOS) Online_Leave();
    CL_ClearState();
    /* Forget the old remote host so a later local lobby cannot inherit NA_IP/NA_EOS (#2780). */
    cls.netchan.remote_address = (netadr_t){ 0 };
    cls.state = ca_disconnected;
    cl_last_packet_time = 0;
    CL_SetMenuBindings();

    if (!queue_menu) {
        return;
    }
    Cvar_Set("map", "");
    CL_ResumeMenu();
    CL_MenuCommand(CL_DisconnectMenu(notify, replay));
}

void CL_UseLoopback(void) {
    if (cls.netchan.remote_address.type == NA_LOOPBACK) return;
    CL_DisconnectInternal("Starting a local game.", false, false);
    cls.netchan.remote_address = (netadr_t){ .type = NA_LOOPBACK };
}

void CL_Disconnect(cstring_t reason, bool notify) {
    CL_DisconnectInternal(reason, notify, true);
}

/* UI library FS_ReadFile wrapper — tries engine filesystem first,
 * then falls back to a raw CWD fopen so share/ files written by
 * CL_UI_WriteFile (which writes relative to CWD) are readable. */
static int CL_UI_ReadFile(cstring_t fileName, void **buf) {
    int size = FS_ReadFileQ3(fileName, buf);
    if (size > 0 || !buf) return size;
    FILE *f = fopen(fileName, "rb");
    if (!f) return -1;
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (len <= 0) { fclose(f); return -1; }
    *buf = MemAlloc((size_t)len + 1);
    if (!*buf) { fclose(f); return -1; }
    if (fread(*buf, 1, (size_t)len, f) != (size_t)len) {
        MemFree(*buf);
        *buf = NULL;
        fclose(f);
        return -1;
    }
    ((char *)*buf)[len] = '\0';
    fclose(f);
    return (int)len;
}

/* Write a local file by path (relative to CWD, same as share/ configs). */
/* A file of the player's folder (the Options' Hotkeys page's CustomKeys.txt), its folder made first. It used to fail
 * silently when the folder was missing; now it makes the folder and reports a failure to the caller and on stderr. */
static bool CL_UI_WriteFile(cstring_t path, void const *data, int size) {
    PATHSTR dir;
    string_t slash;
    FILE *f;
    bool ok;
    if (!path || !data || size < 0) return false;
    snprintf(dir, sizeof(dir), "%s", path);
    if ((slash = strrchr(dir, '/'))) *slash = '\0', FS_CreateDirectoryPath(dir);
    if (!(f = fopen(path, "wb"))) {
        fprintf(stderr, "cannot write %s\n", path);
        return false;
    }
    ok = fwrite(data, 1, (size_t)size, f) == (size_t)size;
    ok = !fclose(f) && ok;
    if (!ok) fprintf(stderr, "cannot write all of %s\n", path);
    return ok;
}

static bool CL_UI_HasExtension(cstring_t name, cstring_t extension) {
    cstring_t dot;

    if (!extension || !*extension) {
        return true;
    }
    dot = strrchr(name, '.');
    return dot && !strcasecmp(dot, extension);
}

static int CL_UI_CompareFileNames(void const *a, void const *b) {
    return strcasecmp((cstring_t)a, (cstring_t)b);
}

static bool CL_UI_ListHasFile(PATHSTR *files, int count, cstring_t name) {
    for (int i = 0; i < count; i++) {
        if (!strcasecmp(files[i], name)) {
            return true;
        }
    }
    return false;
}

typedef struct {
    cstring_t extension;
    char *listbuf;
    int bufsize;
    int used;
    int count;
} clUiFileList_t;

static void CL_UI_AddMapFile(cstring_t path, void *userData) {
    clUiFileList_t *list = userData;
    int len;

    if (!list || !CL_UI_HasExtension(path, list->extension)) {
        return;
    }
    len = (int)strlen(path) + 1;
    if (list->used + len < list->bufsize) {
        memcpy(list->listbuf + list->used, path, len);
        list->used += len;
    }
    list->count++;
}

static int CL_UI_GetFileList(cstring_t path, cstring_t extension, char *listbuf, int bufsize) {
    enum { MAX_UI_FILELIST = 1024 };
    PATHSTR files[MAX_UI_FILELIST];
    char mask[MAX_PATHLEN * 2];
    sfileFindData_t find;
    handle_t handle;
    int count = 0;
    int used = 0;

    if (!path || !*path || !listbuf || bufsize <= 0) {
        return 0;
    }
    listbuf[0] = '\0';
    if (!strcasecmp(path, "Maps")) {
        clUiFileList_t list = { extension, listbuf, bufsize, 0, 0 };

        FS_ListMaps(CL_UI_AddMapFile, &list);
        if (list.used < list.bufsize) {
            list.listbuf[list.used] = '\0';
        }
        return list.count;
    }
    snprintf(mask, sizeof(mask), "%s\\*", path);

    handle = FS_FindFirstFile(mask, &find);
    while (handle && count < MAX_UI_FILELIST) {
        if (CL_UI_HasExtension(find.cFileName, extension) &&
            !CL_UI_ListHasFile(files, count, find.cFileName)) {
            strlcpy(files[count], find.cFileName, sizeof(files[count]));
            for (char *p = files[count]; *p; p++) {
                if (*p == '/') {
                    *p = '\\';
                }
            }
            count++;
        }
        if (!FS_FindNextFile(handle, &find)) {
            break;
        }
    }
    if (handle) {
        FS_FindClose(handle);
    }

    qsort(files, count, sizeof(files[0]), CL_UI_CompareFileNames);
    for (int i = 0; i < count; i++) {
        int len = (int)strlen(files[i]) + 1;
        if (used + len >= bufsize) {
            break;
        }
        memcpy(listbuf + used, files[i], len);
        used += len;
    }
    if (used < bufsize) {
        listbuf[used] = '\0';
    }
    return count;
}

static void CL_UIServerCommand(cstring_t text) {
    if (!text || !*text || *text == '-' || *text == '+') {
        return;
    }
    MSG_WriteByte(&cls.netchan.message, clc_stringcmd);
    SZ_Printf(&cls.netchan.message, "%s", text);
}

/* Renderer access callback for UI rendering */
static refExport_t *CL_UIGetRenderer(void) {
    return &re;
}

#define CL_MAX_LAN_SERVERS 64 // servers; maximum LAN hosts tracked in the browser list
#define CL_LAN_MAX_MISSED 3 // probes; drop a LAN game after this many consecutive refreshes without an info reply
#define CL_LAN_STALE_MSEC 8000 // ms; (CL_LAN_MAX_MISSED + 1) * 2 s; drop cached games left over across a closed browser

static menuLanGame_t cl_lan_servers[CL_MAX_LAN_SERVERS];
static uint8_t cl_lan_missed[CL_MAX_LAN_SERVERS];
static char cl_lan_sessions[CL_MAX_LAN_SERVERS][17];
static uint32_t cl_lan_seen[CL_MAX_LAN_SERVERS];
static uint32_t cl_num_lan_servers;
static unsigned short cl_lan_port;

static void CL_LANClearServers(void) {
    memset(cl_lan_servers, 0, sizeof(cl_lan_servers));
    memset(cl_lan_missed, 0, sizeof(cl_lan_missed));
    memset(cl_lan_sessions, 0, sizeof(cl_lan_sessions));
    memset(cl_lan_seen, 0, sizeof(cl_lan_seen));
    cl_num_lan_servers = 0;
}

static void CL_LANRemoveServer(uint32_t index) {
    if (index >= cl_num_lan_servers) return;
    uint32_t const tail = cl_num_lan_servers - index - 1;
    if (tail) {
        memmove(&cl_lan_servers[index], &cl_lan_servers[index + 1], tail * sizeof(cl_lan_servers[0]));
        memmove(&cl_lan_missed[index], &cl_lan_missed[index + 1], tail * sizeof(cl_lan_missed[0]));
        memmove(&cl_lan_sessions[index], &cl_lan_sessions[index + 1], tail * sizeof(cl_lan_sessions[0]));
        memmove(&cl_lan_seen[index], &cl_lan_seen[index + 1], tail * sizeof(cl_lan_seen[0]));
    }
    cl_num_lan_servers--;
}

/* Age listed LAN servers before a new probe; drop any that missed CL_LAN_MAX_MISSED replies in a row or sat unseen
 * past CL_LAN_STALE_MSEC while the browser was closed (#2780). */
static void CL_LANExpireServers(void) {
    for (uint32_t i = 0; i < cl_num_lan_servers; ) {
        if (cl_lan_missed[i] >= CL_LAN_MAX_MISSED || cl_realtime - cl_lan_seen[i] > CL_LAN_STALE_MSEC)
            CL_LANRemoveServer(i);
        else cl_lan_missed[i]++, i++;
    }
}

static void CL_InfoValue(cstring_t info, cstring_t key, string_t out, uint32_t out_size) {
    char needle[64];
    cstring_t cursor;
    cstring_t value;
    cstring_t end;
    size_t len;

    if (!out || out_size == 0) {
        return;
    }
    out[0] = '\0';
    if (!info || !key || !*key) {
        return;
    }

    snprintf(needle, sizeof(needle), "\\%s\\", key);
    cursor = strstr(info, needle);
    if (!cursor) {
        return;
    }
    value = cursor + strlen(needle);
    end = strchr(value, '\\');
    len = end ? (size_t)(end - value) : strlen(value);
    if (len >= out_size) {
        len = out_size - 1;
    }
    memcpy(out, value, len);
    out[len] = '\0';
}

static void CL_LANRefreshServers(void) {
    netadr_t adr;
    unsigned short port = (unsigned short)Cvar_Integer("game_port", PORT_SERVER);
    bool const open_client_socket = !NET_IsConfigured(NS_CLIENT);

    if (open_client_socket) {
        fprintf(stderr, "CL_LANRefreshServers: opening client UDP socket for LAN queries\n");
    }
    NET_ConfigSource(NS_CLIENT, true);
    if (!NET_IsConfigured(NS_CLIENT)) {
        fprintf(stderr, "CL_LANRefreshServers: client UDP socket is closed, cannot query LAN servers\n");
        return;
    }
    /* Switching game_port invalidates entries discovered on the previous port; otherwise keep answering hosts across
     * periodic refreshes instead of wiping the list on every probe (#2780). */
    if (cl_lan_port && cl_lan_port != port) CL_LANClearServers();
    cl_lan_port = port;
    CL_LANExpireServers();

    memset(&adr, 0, sizeof(adr));
    adr.type = NA_BROADCAST;
    adr.port = htons(port);
    Netchan_OutOfBandPrint(NS_CLIENT, adr, "info");
}

static uint32_t CL_LANNumServers(void) {
    return cl_num_lan_servers;
}

static bool CL_LANServer(uint32_t index, menuLanGame_t *out) {
    if (!out || index >= cl_num_lan_servers) {
        return false;
    }
    *out = cl_lan_servers[index];
    return true;
}

static void CL_LANConnectServer(uint32_t index) {
    menuLanGame_t *game;
    clRejoin_t rejoin;
    unsigned short port = (unsigned short)Cvar_Integer("game_port", PORT_SERVER);

    if (index >= cl_num_lan_servers) { /* it used to return without a word, and a Join did nothing (issue #2238) */
        fprintf(stderr, "CL_LANConnectServer: no LAN game %u, %u listed\n", (unsigned)index, (unsigned)cl_num_lan_servers);
        return;
    }
    game = &cl_lan_servers[index];
    Cvar_Set("connect", game->address);
    /* A running game is only listed with a token for it (CL_AddLANServer); joining it is a rejoin. */
    if (game->rejoin && CL_RejoinFind(game->game, &rejoin)) {
        CL_ConnectRejoin(game->address, port, &rejoin);
        return;
    }
    /* Or when it takes a late observer: a rejoin without a token, which watches (CL_RejoinUserinfo, issue #557). */
    if (game->observe) {
        rejoin = (clRejoin_t){ 0 };
        snprintf(rejoin.game, sizeof(rejoin.game), "%s", game->game);
        snprintf(rejoin.map, sizeof(rejoin.map), "%s", game->mapname);
        CL_ConnectRejoin(game->address, port, &rejoin);
        return;
    }
    CL_Connect(game->address, port);
}

/* onlineMap_t's verdicts as the menu's menuGameMap_t, whose 0 is "not checked" for LAN rows. */
static uint8_t const cl_online_maps[] = {
    [ONLINE_MAP_SAME] = MENU_GAME_MAP_SAME,
    [ONLINE_MAP_MISSING] = MENU_GAME_MAP_MISSING,
    [ONLINE_MAP_DIFFERENT] = MENU_GAME_MAP_DIFFERENT,
    [ONLINE_MAP_UNSAFE] = MENU_GAME_MAP_UNSAFE,
};

/* The Internet list's rejoin row: the newest Internet game this player holds a token for (CL_RejoinOnline), listed
 * after the service's rooms. A game in progress is private, so no search finds it: each search asks its host instead
 * ("info" over Online_Probe), and the row is listed only while the answer names that game, as the LAN list lists a
 * running game (#1236). It used to be listed until a rejoin of a game that had ended failed. cl_online_rejoin.game[0]
 * is empty for no kept game; cl_online_live.rejoin is set while the row is listed. */
static clRejoin_t cl_online_rejoin;
static menuLanGame_t cl_online_live;
static bool cl_online_answered; /* the kept game's host answered since the last search asked it */
/* The game of the room Join took when that room was listed for observers (issue #1260): the connect its host's
 * address starts (CL_OnlineConnect) asks to watch it. Empty for any other room. */
static clRejoin_t cl_online_watch;

/* A search keeps a listed row while it asks again, so the row does not blink at each refresh (15 s); a question
 * left unanswered until the next search (the game ended, or its host holds this player no more) drops it. */
static void CL_OnlineRefresh(bool full, bool rescan) {
    netadr_t host;
    if (!CL_RejoinOnline(&cl_online_rejoin)) memset(&cl_online_rejoin, 0, sizeof(cl_online_rejoin));
    if (!cl_online_answered || strcmp(cl_online_live.game, cl_online_rejoin.game))
        memset(&cl_online_live, 0, sizeof(cl_online_live));
    cl_online_answered = false;
    if (cl_online_rejoin.game[0] && NET_StringToAdr(cl_online_rejoin.host, 0, &host) && Online_Probe(&host))
        Netchan_OutOfBandPrint(NS_CLIENT, host, "info");
    Online_Refresh(full, rescan);
}

static uint32_t CL_OnlineNumGames(void) { return Online_NumGames() + cl_online_live.rejoin; }

/* Whether from is the kept Internet game's host, whom CL_OnlineRefresh asked. */
static bool CL_OnlineProbed(netadr_t const *from) {
    netadr_t host;
    return cl_online_rejoin.game[0] && NET_StringToAdr(cl_online_rejoin.host, 0, &host) && NET_CompareAdr(from, &host);
}

/* The asked host's "info" answer. A running game ("game" key) that is the kept one lists the rejoin row with the
 * answer's game name, host and players, and the kept map, which downloads on rejoining when it is not here
 * (CL_RejoinSignon). Any other answer (another game, a lobby) leaves the row out. */
static void CL_OnlineRejoinInfo(cstring_t info) {
    char id[sizeof(cl_online_live.game)], value[16];
    cstring_t const map = cl_online_rejoin.map;
    menuLanGame_t *row = &cl_online_live;

    CL_InfoValue(info, "game", id, sizeof(id));
    memset(row, 0, sizeof(*row));
    cl_online_answered = true;
    if (strcmp(id, cl_online_rejoin.game)) return;
    *row = (menuLanGame_t){ .rejoin = true, .map = FS_FileExists(map) ? MENU_GAME_MAP_SAME :
                            FS_UserMapPathValid(map) ? MENU_GAME_MAP_MISSING : MENU_GAME_MAP_UNSAFE };
    snprintf(row->address, sizeof(row->address), "%s", cl_online_rejoin.host);
    snprintf(row->game, sizeof(row->game), "%s", id);
    strlcpy(row->mapname, map, sizeof(row->mapname)); /* both PATHSTR: never cut */
    CL_InfoValue(info, "hostname", row->hostname, sizeof(row->hostname));
    CL_InfoValue(info, "host", row->host, sizeof(row->host));
    CL_InfoValue(info, "players", value, sizeof(value));
    row->players = (uint32_t)atoi(value);
    CL_InfoValue(info, "slots", value, sizeof(value));
    row->slots = (uint32_t)atoi(value);
}

static bool CL_OnlineGame(uint32_t index, menuLanGame_t *out);

/* Join on a room row: a running game listed for observers (row->observe) is watched from its room, whose members
 * reach the host as a lobby's do; the connect then asks to watch that game, as the LAN list's observe row does. */
static void CL_OnlineWatchSelect(menuLanGame_t const *row) {
    memset(&cl_online_watch, 0, sizeof(cl_online_watch));
    if (!row || !row->observe || !row->game[0]) return;
    /* With EOS enabled GCC counts the rest of the row as possible %s output. Copy the strings directly. */
    strlcpy(cl_online_watch.game, row->game, sizeof(cl_online_watch.game));
    strlcpy(cl_online_watch.host, row->address, sizeof(cl_online_watch.host));
    strlcpy(cl_online_watch.map, row->mapname, sizeof(cl_online_watch.map));
}

/* The joined room's host is reachable (Online_TakeConnection): connect, asking to watch when the room was listed for
 * observers. */
static void CL_OnlineConnect(netadr_t const *host) {
    cstring_t const address = NET_AdrToString(host);
    clRejoin_t const watch = cl_online_watch;
    memset(&cl_online_watch, 0, sizeof(cl_online_watch));
    Cvar_Set("connect", address);
    CL_ConnectRejoin(address, 0, watch.game[0] ? &watch : NULL);
}

static void CL_OnlineJoin(uint32_t index) {
    menuLanGame_t row;
    if (index != Online_NumGames() || !cl_online_live.rejoin) {
        CL_OnlineWatchSelect(CL_OnlineGame(index, &row) ? &row : NULL);
        Online_Join(index);
        return;
    }
    Cvar_Set("connect", cl_online_rejoin.host);
    CL_ConnectRejoin(cl_online_rejoin.host, 0, &cl_online_rejoin);
}

/* The menu API owns its public structure; copy a listed room's fields across that boundary. */
static void CL_OnlineCopy(onlineGame_t const *game, menuLanGame_t *out) {
    snprintf(out->address, sizeof(out->address), "%s", game->address);
    snprintf(out->hostname, sizeof(out->hostname), "%s", game->hostname);
    snprintf(out->mapname, sizeof(out->mapname), "%s", game->mapname);
    snprintf(out->host, sizeof(out->host), "%s", game->host);
    out->players = game->players; out->maxPlayers = game->maxPlayers;
    out->speed = game->speed; out->slots = game->slots;
    out->created = game->created; out->map = cl_online_maps[game->map];
    /* a running game listed for observers names itself; Join watches it (CL_OnlineWatchSelect) */
    out->observe = game->observe && game->game[0];
    snprintf(out->game, sizeof(out->game), "%s", out->observe ? game->game : "");
    out->rejoin = false;
}

static bool CL_OnlineGame(uint32_t index, menuLanGame_t *out) {
    onlineGame_t game;
    if (out && index == Online_NumGames() && cl_online_live.rejoin) return *out = cl_online_live, true;
    if (!out || !Online_Game(index, &game)) return false;
    CL_OnlineCopy(&game, out);
    return true;
}

static void CL_OnlineLeave(void) {
    bool const host = Online_IsHost();
    if (host || cls.netchan.remote_address.type == NA_EOS)
        CL_DisconnectInternal("Left Internet room.", false, false);
    if (host) SV_Shutdown();
    Online_Leave();
}

static bool CL_LANIsLinkLocal(cstring_t address) { return address && !strncmp(address, "169.254.", 8); }

static bool CL_LANMatchesInstance(uint32_t i, cstring_t session, cstring_t game) {
    return (session[0] && !strcmp(cl_lan_sessions[i], session)) || (game[0] && !strcmp(cl_lan_servers[i].game, game));
}

/* A LAN host answered "info". A lobby is listed for everyone. A running game ("game" key, protocol 29) is listed only
 * when this player holds a token for it (client/cl_rejoin.c), as a rejoin, or when it says "observe": its host lets
 * anyone join it to watch (issue #557). Multi-homed hosts reply from several IPv4 interfaces with the same "session"
 * (or "game") id; deduplicating by instance keeps one row without address flapping and lets a running-game reply on
 * any interface evict the lobby row immediately (#2780). */
static void CL_AddLANServer(netadr_t const *from, cstring_t info) {
    menuLanGame_t *game;
    char value[128], id[sizeof(((menuLanGame_t *)0)->game)], session[sizeof(cl_lan_sessions[0])];
    cstring_t address;
    bool running, rejoin, observe;
    uint32_t idx = UINT32_MAX, addr_idx = UINT32_MAX, inst_idx = UINT32_MAX;

    if (!from || !info) return;
    address = NET_AdrToString(from);
    CL_InfoValue(info, "game", id, sizeof(id));
    CL_InfoValue(info, "session", session, sizeof(session));
    running = id[0] != '\0';
    rejoin = running && CL_RejoinFind(id, NULL);
    CL_InfoValue(info, "observe", value, sizeof(value));
    observe = running && atoi(value) != 0;
    if (running && !rejoin && !observe) { /* its lobby started without us: drop every row for this host/session */
        for (uint32_t i = 0; i < cl_num_lan_servers; ) {
            if (!strcmp(cl_lan_servers[i].address, address) || CL_LANMatchesInstance(i, session, id))
                CL_LANRemoveServer(i);
            else i++;
        }
        return;
    }
    FOR_LOOP(i, cl_num_lan_servers) {
        if (addr_idx == UINT32_MAX && !strcmp(cl_lan_servers[i].address, address)) addr_idx = i;
        if (inst_idx == UINT32_MAX && CL_LANMatchesInstance(i, session, running ? id : "")) inst_idx = i;
    }
    if (inst_idx != UINT32_MAX && addr_idx != UINT32_MAX && inst_idx != addr_idx) {
        CL_LANRemoveServer(addr_idx);
        if (addr_idx < inst_idx) inst_idx--;
    }
    idx = inst_idx != UINT32_MAX ? inst_idx : addr_idx;
    if (idx != UINT32_MAX) {
        game = &cl_lan_servers[idx];
        if (strcmp(game->address, address) != 0 &&
            (cl_lan_missed[idx] > 0 || (CL_LANIsLinkLocal(game->address) && !CL_LANIsLinkLocal(address))))
            snprintf(game->address, sizeof(game->address), "%s", address);
        cl_lan_missed[idx] = 0;
        cl_lan_seen[idx] = cl_realtime;
        snprintf(cl_lan_sessions[idx], sizeof(cl_lan_sessions[idx]), "%s", session);
    } else {
        if (cl_num_lan_servers >= CL_MAX_LAN_SERVERS) {
            fprintf(stderr, "CL_AddLANServer: ignoring %s, LAN server list is full\n", address);
            return;
        }
        idx = cl_num_lan_servers++;
        game = &cl_lan_servers[idx];
        memset(game, 0, sizeof(*game));
        cl_lan_missed[idx] = 0;
        cl_lan_seen[idx] = cl_realtime;
        snprintf(cl_lan_sessions[idx], sizeof(cl_lan_sessions[idx]), "%s", session);
        snprintf(game->address, sizeof(game->address), "%s", address);
    }

    snprintf(game->game, sizeof(game->game), "%s", running ? id : "");
    game->rejoin = rejoin;
    game->observe = observe && !rejoin;
    CL_InfoValue(info, "hostname", game->hostname, sizeof(game->hostname));
    CL_InfoValue(info, "mapname", game->mapname, sizeof(game->mapname));
    CL_InfoValue(info, "host", game->host, sizeof(game->host));
    CL_InfoValue(info, "players", value, sizeof(value));
    game->players = (uint32_t)atoi(value);
    CL_InfoValue(info, "maxplayers", value, sizeof(value));
    game->maxPlayers = (uint32_t)atoi(value);
    CL_InfoValue(info, "speed", value, sizeof(value));
    game->speed = (uint32_t)atoi(value);
    CL_InfoValue(info, "slots", value, sizeof(value));
    game->slots = (uint32_t)atoi(value);
    CL_InfoValue(info, "options", value, sizeof(value));
    game->options = (uint32_t)strtoul(value, NULL, 10);
    CL_InfoValue(info, "open", value, sizeof(value));
    game->open = (uint32_t)strtoul(value, NULL, 10);
    if (!game->hostname[0]) {
        snprintf(game->hostname, sizeof(game->hostname), "%s", "OpenWarcraft3");
    }
}

static void CL_UICvarSet(cstring_t name, cstring_t value) {
    Cvar_Set(name, value);
}

static void CL_UICvarRegister(cstring_t name, cstring_t default_value, uint32_t flags) {
    Cvar_Get(name, default_value, flags);
}

void CL_SetLoadingProgress(float progress) {
    static int reported = -1;
    int percent;
    char command[32];
    if (progress < 0.0f) progress = 0.0f;
    if (progress > 1.0f) progress = 1.0f;
    if (cl.loading_progress <= 0.0f) reported = -1; /* a new map starts again from zero */
    if (progress <= cl.loading_progress) return;
    cl.loading_progress = progress;
    /* The other players' loading screens show this player's bar filling (CS_LOADING_PROGRESS), in 10% steps;
     * begin reports the rest. */
    percent = (int)(progress * 10.0f) * 10;
    if (percent != reported && percent < 100 && cls.state == ca_connected) {
        reported = percent;
        snprintf(command, sizeof(command), "loading %d", percent);
        MSG_WriteByte(&cls.netchan.message, clc_stringcmd);
        MSG_WriteString(&cls.netchan.message, command);
    }
    SCR_UpdateLoadingPlaque();
}

void CL_BeginLoadingMap(cstring_t mapName) {
    /* Drop cached pre-match LAN browser entries so returning after a match never shows old hosts (#2780). */
    CL_LANClearServers();
    /* Release glue-owned caches before the renderer registers a different world. */
    CL_SuspendMenu();
    /* Per-map input conveniences must never retain entity numbers into the
     * next world, where those numbers may refer to unrelated entities. */
    CL_ResetInput();
    CL_ControlGroupsReset();
    /* Publish the resolved map before freezing the plaque; menu launches have no startup map cvar. */
    Cvar_Set("map", mapName);
    /* Same-map load keeps CS_WORLD unchanged; forget the previous world's begin
     * so PrepRefresh sends it again and CL_ParseFrame can end the plaque. */
    CL_RestartRefresh();
    CL_MapLoadDebugBegin();
    cl.loading_progress = 0.0f;
    cl.precache_ready = false;
    cl.playerstate.client_ui_state = CLIENT_UI_LOADING;
    cls.state = ca_connected;
    CL_SetGameplayInput();
    Sys_UpdateLoadingPresentation(true, cl.loading_progress, false);
    SCR_BeginLoadingPlaque();
    /* New map baselines repopulate the compact active-entity list; drop any
     * stale entries from the previous map before they arrive. */
    cl.num_active = cl.num_modelless = 0;
    CL_ResetFrameHistory();
}

int CL_ModelIndex(cstring_t modelName) {
    /* Find or register model */
    for (uint32_t i = 1; i < MAX_MODELS; i++) {
        if (cl.models[i] == NULL) {
            cl.models[i] = re.LoadModel(modelName);
            return (int)i;
        }
        /* Check if already loaded - compare configstring */
        if (*cl.configstrings[CS_MODELS + i] && !strcmp(cl.configstrings[CS_MODELS + i], modelName)) {
            return (int)i;
        }
    }
    return 0;
}

int CL_ImageIndex(cstring_t imageName) {
    /* Find or register image */
    for (uint32_t i = 1; i < MAX_IMAGES; i++) {
        if (cl.pics[i] == NULL) {
            cl.pics[i] = re.LoadTexture(imageName);
            return (int)i;
        }
        /* Check if already loaded */
        if (*cl.configstrings[CS_IMAGES + i] && !strcmp(cl.configstrings[CS_IMAGES + i], imageName)) {
            return (int)i;
        }
    }
    return 0;
}

int CL_FontIndex(cstring_t fontName, uint32_t fontSize) {
    /* Create font spec string */
    char fontspec[256];
    snprintf(fontspec, sizeof(fontspec), "%s,%u", fontName, fontSize);
    
    /* Find or register font */
    for (uint32_t i = 1; i < MAX_FONTSTYLES; i++) {
        if (cl.fonts[i] == NULL) {
            cl.fonts[i] = re.LoadFont(fontName, fontSize);
            return (int)i;
        }
        /* Check if already loaded */
        if (*cl.configstrings[CS_FONTS + i] && !strcmp(cl.configstrings[CS_FONTS + i], fontspec)) {
            return (int)i;
        }
    }
    return 0;
}

void CL_UIMenuCommand(cstring_t command) {
    CON_printf("CL_UIMenuCommand: %s\\n", command);
    CL_MenuCommand(command);
}

static videoMode_t CL_VideoMode(void) { return *video_mode_get(Cvar_Integer("vid_mode", BZ_VIDEO_MODE_DEFAULT)); }

/* The game's display (Options, Video, Display) as the renderer's window flags: the renderer reads no display cvar, so
 * the launcher and the editor can ask for a plain window without touching the game's setting. */
static uint32_t CL_VideoFlags(void) {
    return (Cvar_Integer("vid_native", 0) ? VID_NATIVE : 0) | (Cvar_Integer("vid_fullscreen", 0) ? VID_FULLSCREEN : 0);
}

static void CL_VideoApply_f(void) {
    videoMode_t mode = CL_VideoMode();

    if (re.SetWindowSize) {
        re.SetWindowSize(mode.width, mode.height, CL_VideoFlags());
    }
    /* Mode changes resize the window without waiting for the SDL event to be polled. */
    CL_CanvasWindowChanged();
}

static cstring_t CL_RebuildMenuTarget(cstring_t target) {
    return target && *target ? target : "menu_main";
}

static void CL_RebuildMenu(cstring_t target) {
    Cvar_Set("map", "");
    CL_SuspendMenu();
    re.RegisterMap(NULL);
    /* An edition switch changes which archives are visible, which the game's canvas policy may read. */
    CL_CanvasResolvePolicy();
    CL_ResumeMenu();

    /* M_Init deliberately installs no disconnected glue screen.  Every
     * rebuild therefore has to select its destination explicitly, including
     * menu_main.  Skipping the main-menu command leaves a valid but empty UI
     * after menu_restart (for example when switching RoC/TFT editions). */
    CL_MenuCommand(CL_RebuildMenuTarget(target));
}

/* Open the writable user Maps folder (or an optional relative subfolder) in the OS file manager. */
static void CL_OpenMapsFolder_f(void) {
    PATHSTR dir;
    cstring_t const sub = Cmd_Argc() > 1 ? Cmd_ArgsFrom(1) : "";
    if (!FS_UserMapsFolder(sub, dir, sizeof(dir))) {
        fprintf(stderr, "open_maps_folder: cannot resolve user Maps folder%s%s\n", sub[0] ? " for " : "", sub);
        return;
    }
    CON_printf("Maps folder: %s", dir);
    fprintf(stderr, "open_maps_folder: %s\n", dir);
    Sys_OpenFolder(dir);
}

/* Import a dropped or external map into the user Maps folder and notify the active menu. */
bool CL_ImportDroppedMap(cstring_t disk_path) {
    PATHSTR rel;
    if (!FS_ImportUserMap(disk_path, "", rel, sizeof(rel))) {
        fprintf(stderr, "import_map: skipped %s (not a valid map)\n", disk_path ? disk_path : "");
        return false;
    }
    fprintf(stderr, "import_map: %s -> %s\n", disk_path, rel);
    CON_printf("Imported map: %s", rel);
    if (CL_MenuActive() && Cmd_Exists("menu_map_imported")) {
        char cmd[MAX_PATHLEN + 32];
        if (snprintf(cmd, sizeof(cmd), "menu_map_imported \"%s\"\n", rel) < (int)sizeof(cmd)) Cbuf_AddText(cmd);
    }
    return true;
}

static void CL_ImportMap_f(void) {
    if (Cmd_Argc() < 2) {
        fprintf(stderr, "usage: import_map <path-to-map>\n");
        return;
    }
    CL_ImportDroppedMap(Cmd_ArgsFrom(1));
}

static void CL_MenuRestart_f(void) {
    if (cls.state != ca_disconnected) {
        return;
    }
    CL_RebuildMenu("menu_main");
}

static void CL_Quit_f(void) {
    CL_Shutdown();
    Com_Quit();
}

/* "disconnect": leave the current server and tell it so. A LAN guest leaving a lobby used to only switch screens and
 * stayed connected, so the host kept its slot. From the menu the menu picks the next screen, for a guest and a host
 * alike; from a world it returns to the main menu like any other disconnect. A host leaving its own local server ends
 * it, as in Quake 2 (from a world through the game's own deferred exit); otherwise the server kept running for the
 * guests with nobody hosting. A host's disconnect from the lobby used to reset the menu to the main menu as well,
 * which overrode the screen the host's own Cancel or Escape had asked for. */
static void CL_Disconnect_f(void) {
    /* Any active local server belongs to this process: never skip SV_Shutdown if remote_address drifted (#2780). */
    bool const host = SV_IsActive();

    if (host && !CL_MenuActive()) {
        CL_RequestMenuReturn();
        return;
    }
    CL_DisconnectInternal("Disconnected.", false, !CL_MenuActive());
    if (host) SV_Shutdown();
}

/* Input can request a local return, but cannot resolve a map or execute a
 * server transition. The client only consumes typed session requests. */
void CL_RequestMenuReturn(void) {
    cl_pending_session = (sessionRequest_t){ .type = SESSION_MENU, .arg = "menu_main" };
}

static void CL_QueueCinematic(cstring_t path, bool model) {
    if (!path || !*path) return;
    if (cl_cinematic_queue_count >= CL_MAX_QUEUED_CINEMATICS) {
        fprintf(stderr, "CL_QueueCinematic: queue full, rejecting %s\n", path);
        return;
    }
    cl_cinematic_queue[cl_cinematic_queue_count].model = model;
    snprintf(cl_cinematic_queue[cl_cinematic_queue_count].path,
             sizeof(cl_cinematic_queue[cl_cinematic_queue_count].path), "%s", path);
    cl_cinematic_queue_count++;
}

static void CL_QueueMovie(cstring_t path) { CL_QueueCinematic(path, false); }
static void CL_QueueModelCinematic(cstring_t path) { CL_QueueCinematic(path, true); }

/* The client owns the session pause and deferred transition. A presentation
 * renderer may only start/stop its own asset, never change the game session. */
static void CL_CancelCinematicSession(void) {
    CL_MovieCancel();
    CL_BackdropClose();
    cl_cinematic_queue_count = 0;
    memset(&cl_movie_deferred_action, 0, sizeof(cl_movie_deferred_action));
    if (cl_cinematic_paused && SV_IsActive())
        SV_SetPaused(cl_cinematic_previous_pause);
    cl_cinematic_paused = false;
    cl_cinematic_previous_pause = false;
}

static bool CL_HasModelCinematic(void) {
    FOR_LOOP(i, cl_cinematic_queue_count)
        if (cl_cinematic_queue[i].model) return true;
    return false;
}

static bool CL_CanStartCinematic(bool transition_pending) {
    /* Model scenes may run standalone. Movie files are transition interposers
     * and must not interrupt the map's remaining scripted ending. */
    return transition_pending || CL_HasModelCinematic();
}

/* A model ending scene precedes an unlock movie queued earlier by
 * SetCinematicAvailableBJ. Preserve FIFO order within each presentation type. */
static bool CL_PopCinematic(PATHSTR path, bool *model, bool allow_movie) {
    uint32_t index = cl_cinematic_queue_count;
    FOR_LOOP(i, cl_cinematic_queue_count)
        if (cl_cinematic_queue[i].model) { index = i; break; }
    if (index == cl_cinematic_queue_count) {
        if (!allow_movie || !cl_cinematic_queue_count) return false;
        index = 0;
    }
    *model = cl_cinematic_queue[index].model;
    snprintf(path, sizeof(PATHSTR), "%s", cl_cinematic_queue[index].path);
    cl_cinematic_queue_count--;
    memmove(cl_cinematic_queue + index, cl_cinematic_queue + index + 1,
            (cl_cinematic_queue_count - index) * sizeof(cl_cinematic_queue[0]));
    return true;
}

/* Missing files are skipped, not allowed to hold a queued victory indefinitely. */
static bool CL_StartNextCinematic(bool allow_movie) {
    PATHSTR path;
    bool model;
    while (CL_PopCinematic(path, &model, allow_movie)) {
        if (model ? CL_PlayModelCinematic(path) : CL_PlayMovie(path)) return true;
    }
    return false;
}

#ifdef BZ_TESTS
TEST(client_cinematic, ending_model_precedes_unlock_movies_and_movies_wait_for_transition) {
    PATHSTR path;
    bool model;
    cl_cinematic_queue_count = 0;
    CL_QueueMovie("Movies\\OutroX.mpq");
    T_ASSERT(!CL_CanStartCinematic(false));
    CL_QueueModelCinematic("Doodads\\Cinematic\\ArthasIllidanFight\\ArthasIllidanFight.mdl");
    T_ASSERT(CL_CanStartCinematic(false));
    CL_QueueMovie("Movies\\later.mpq");
    T_ASSERT(CL_PopCinematic(path, &model, false));
    T_ASSERT(model);
    T_STREQ(path, "Doodads\\Cinematic\\ArthasIllidanFight\\ArthasIllidanFight.mdl");
    T_ASSERT(!CL_PopCinematic(path, &model, false));
    T_EQ(cl_cinematic_queue_count, 2u);
    T_ASSERT(CL_CanStartCinematic(true));
    T_ASSERT(CL_PopCinematic(path, &model, true));
    T_ASSERT(!model);
    T_STREQ(path, "Movies\\OutroX.mpq");
    T_ASSERT(CL_PopCinematic(path, &model, true));
    T_STREQ(path, "Movies\\later.mpq");
    T_ASSERT(!CL_PopCinematic(path, &model, true));
}

TEST(client_cinematic, queue_capacity_never_discards_existing_scenes) {
    PATHSTR path;
    bool model;
    cl_cinematic_queue_count = 0;
    FOR_LOOP(i, CL_MAX_QUEUED_CINEMATICS) CL_QueueMovie("movie.mpq");
    CL_QueueModelCinematic("overflow.mdl");
    T_EQ(cl_cinematic_queue_count, (uint32_t)CL_MAX_QUEUED_CINEMATICS);
    FOR_LOOP(i, CL_MAX_QUEUED_CINEMATICS) {
        T_ASSERT(CL_PopCinematic(path, &model, true));
        T_STREQ(path, "movie.mpq");
        T_ASSERT(!model);
    }
    T_ASSERT(!CL_PopCinematic(path, &model, true));
}
#endif

/* The server thread fills this mailbox during its frame; take it only between frames. While one runs the requests
 * wait for the next client frame (common/main.c). */
static void CL_TakeServerSessionRequests(void) {
    sessionRequest_t request;
    if (Com_ServerWorkerBusy()) return;
    while (SV_TakeSessionPresentation(&request)) {
        switch (request.type) {
        case SESSION_MOVIE:
            CL_QueueMovie(request.arg);
            break;
        case SESSION_MODEL_CINEMATIC:
            CL_QueueModelCinematic(request.arg);
            break;
        default:
            break;
        }
    }
    if (SV_TakeSessionTransition(&request)) cl_pending_session = request;
}

static void CL_PrepareSessionMap(cstring_t map) {
    CL_SetGameplayBindings();
    CL_BeginLoadingMap(map);
}

static void CL_ProcessSessionRequest(void) {
    sessionRequest_t pending;

    if (CL_MovieActive()) return;
    if (cl_cinematic_paused) {
        /* The previous scene completed/skipped. Keep the simulation frozen
         * while the next queued scene starts; execute transition only at EOF. */
        bool transition_pending = cl_movie_deferred_action.type != SESSION_NONE;
        if (CL_CanStartCinematic(transition_pending) &&
            CL_StartNextCinematic(transition_pending)) return;
        pending = cl_movie_deferred_action;
        memset(&cl_movie_deferred_action, 0, sizeof(cl_movie_deferred_action));
        cl_cinematic_paused = false;
        if (SV_IsActive()) SV_SetPaused(cl_cinematic_previous_pause);
        cl_cinematic_previous_pause = false;
        if (pending.type != SESSION_NONE) goto execute;
    }
    if (!CL_CanStartCinematic(cl_pending_session.type != SESSION_NONE)) return;

    pending = cl_pending_session;
    memset(&cl_pending_session, 0, sizeof(cl_pending_session));
    if (cl_cinematic_queue_count) {
        cl_movie_deferred_action = pending;
        cl_cinematic_paused = true;
        cl_cinematic_previous_pause = SV_IsActive() && Cvar_Integer("paused", 0) != 0;
        if (SV_IsActive()) SV_SetPaused(true);
        if (CL_StartNextCinematic(pending.type != SESSION_NONE)) return;
        /* Every queued asset failed. Restore the original scheduler state and
         * perform the authored transition rather than freezing the campaign. */
        if (SV_IsActive()) SV_SetPaused(cl_cinematic_previous_pause);
        cl_cinematic_previous_pause = false;
        cl_cinematic_paused = false;
        pending = cl_movie_deferred_action;
        memset(&cl_movie_deferred_action, 0, sizeof(cl_movie_deferred_action));
    }
execute:
    switch (pending.type) {
    case SESSION_MAP:
    case SESSION_LEVEL:
        if (SV_ExecuteSessionTransition(&pending, CL_PrepareSessionMap))
            CL_SetLoadingProgress(0.05f);
        break;
    case SESSION_MENU:
        CL_DisconnectInternal("Game ended.", false, false);
        SV_ExecuteSessionTransition(&pending, NULL);
        CL_RebuildMenu(pending.arg[0] ? pending.arg : "menu_main");
        break;
    case SESSION_LOAD:
        if (SV_ExecuteSessionTransition(&pending, CL_PrepareSessionMap))
            CL_ControlGroupsLoad(pending.arg);
        break;
    case SESSION_SCRIPT_LOAD:
        if (!SV_ExecuteSessionTransition(&pending, CL_PrepareSessionMap))
            fprintf(stderr, "script load: failed to restore zone %s\n", pending.arg);
        break;
    default:
        break;
    }
}

#ifdef BZ_TESTS
TEST(client_cinematic, listen_handoff_preserves_model_before_movie_and_level) {
    PATHSTR path;
    bool model;
    int const dedicated = Cvar_Integer("dedicated", 0);
    /* The in-engine test host sets dedicated when running headlessly. This
     * fixture drives its listen inbox, not the renderer or decoder. */
    Cvar_Set("dedicated", "0");
    cl_cinematic_queue_count = 0;
    cl_pending_session.type = SESSION_NONE;
    SV_RequestSession(SESSION_MOVIE, "Movies/Ending.mpq");
    SV_RequestSession(SESSION_MODEL_CINEMATIC, "Ending.mdl");
    SV_RequestSession(SESSION_LEVEL, "Maps\\Campaign\\Human02.w3m");
    T_EQ(cl_cinematic_queue_count, 0);
    T_EQ(cl_pending_session.type, SESSION_NONE);

    CL_TakeServerSessionRequests();
    T_EQ(cl_pending_session.type, SESSION_LEVEL);
    T_STREQ(cl_pending_session.arg, "Maps\\Campaign\\Human02.w3m");
    T_ASSERT(CL_PopCinematic(path, &model, false));
    T_ASSERT(model); T_STREQ(path, "Ending.mdl");
    T_ASSERT(!CL_PopCinematic(path, &model, false));
    T_ASSERT(CL_PopCinematic(path, &model, true));
    T_ASSERT(!model); T_STREQ(path, "Movies/Ending.mpq");
    T_ASSERT(!CL_PopCinematic(path, &model, true));
    cl_pending_session.type = SESSION_NONE;
    Cvar_Set("dedicated", dedicated ? "1" : "0");
}

TEST(client_loading, server_worker_requires_completed_client_activation) {
    connstate_t const saved_state = cls.state;
    bool const saved_prepped = cl.refresh_prepped, saved_precache = cl.precache_ready;
    bool const saved_waiting = cl.loading_waiting, saved_frame = cl.frame.valid;
    uint32_t const saved_ui = cl.playerstate.client_ui_state;

    cls.state = ca_connected;
    cl.refresh_prepped = cl.precache_ready = cl.frame.valid = false;
    cl.loading_waiting = false;
    cl.playerstate.client_ui_state = CLIENT_UI_LOADING;
    T_ASSERT(!CL_LocalServerWorkerReady());
    cl.precache_ready = true; T_ASSERT(!CL_LocalServerWorkerReady());
    cl.refresh_prepped = true; T_ASSERT(!CL_LocalServerWorkerReady());
    cl.frame.valid = true; T_ASSERT(!CL_LocalServerWorkerReady());
    cls.state = ca_active; T_ASSERT(!CL_LocalServerWorkerReady());
    cl.playerstate.client_ui_state = CLIENT_UI_GAME;
    T_ASSERT(CL_LocalServerWorkerReady());
    cl.playerstate.client_ui_state = CLIENT_UI_CINEMATIC;
    T_ASSERT(CL_LocalServerWorkerReady());
    cl.playerstate.client_ui_state = CLIENT_UI_GAME;
    cl.loading_waiting = true; T_ASSERT(!CL_LocalServerWorkerReady());
    cl.loading_waiting = false; T_ASSERT(CL_LocalServerWorkerReady());
    cl.precache_ready = false; T_ASSERT(!CL_LocalServerWorkerReady());
    cl.precache_ready = true; T_ASSERT(CL_LocalServerWorkerReady());
    cl.refresh_prepped = false; T_ASSERT(!CL_LocalServerWorkerReady());
    cl.refresh_prepped = true; T_ASSERT(CL_LocalServerWorkerReady());
    cl.frame.valid = false; T_ASSERT(!CL_LocalServerWorkerReady());

    cls.state = saved_state;
    cl.refresh_prepped = saved_prepped; cl.precache_ready = saved_precache;
    cl.loading_waiting = saved_waiting; cl.frame.valid = saved_frame;
    cl.playerstate.client_ui_state = saved_ui;
}

TEST(client_loading, progress_is_clamped_and_monotonic) {
    float saved = cl.loading_progress;
    uint32_t saved_disable_screen = cls.disable_screen;

    cls.disable_screen = 0;
    cl.loading_progress = 0.0f;
    CL_SetLoadingProgress(0.25f);
    T_FEQ(cl.loading_progress, 0.25f, 0.0001f);
    CL_SetLoadingProgress(0.10f);
    T_FEQ(cl.loading_progress, 0.25f, 0.0001f);
    CL_SetLoadingProgress(2.0f);
    T_FEQ(cl.loading_progress, 1.0f, 0.0001f);

    cl.loading_progress = saved;
    cls.disable_screen = saved_disable_screen;
}

static uint32_t cl_test_menu_calls;
static void CL_TestMenuCommand(void) { cl_test_menu_calls++; }
TEST(client_session, menu_commands_cannot_enter_loading_or_active_world) {
    connstate_t state = cls.state;
    uint32_t ui = cl.playerstate.client_ui_state;
    CL_AddMenuCommand("test_menu_boundary", CL_TestMenuCommand); cl_test_menu_calls = 0;
    cls.state = ca_active; cl.playerstate.client_ui_state = CLIENT_UI_GAME;
    Cmd_ExecuteString("test_menu_boundary"); T_EQ(cl_test_menu_calls, 0);
    cls.state = ca_connected; cl.playerstate.client_ui_state = CLIENT_UI_LOADING;
    Cmd_ExecuteString("test_menu_boundary"); T_EQ(cl_test_menu_calls, 0);
    cls.state = ca_disconnected; cl.playerstate.client_ui_state = CLIENT_UI_GAME;
    Cmd_ExecuteString("test_menu_boundary"); T_EQ(cl_test_menu_calls, 1);
    Cmd_RemoveCommand("test_menu_boundary");
    FOR_LOOP(i, sizeof(cl_menu_commands) / sizeof(cl_menu_commands[0]))
        if (cl_menu_commands[i].name && !strcmp(cl_menu_commands[i].name, "test_menu_boundary"))
            cl_menu_commands[i] = (clMenuCommand_t){0};
    cls.state = state; cl.playerstate.client_ui_state = ui;
}

TEST(client_session, server_map_request_is_deferred_until_host_prepare) {
    memset(&cl_pending_session, 0, sizeof(cl_pending_session));

    SV_RequestSession(SESSION_MAP, "Maps\\Campaign\\Human02.w3m");
    T_EQ(cl_pending_session.type, SESSION_NONE);
    CL_TakeServerSessionRequests();

    T_EQ(cl_pending_session.type, SESSION_MAP);
    T_STREQ(cl_pending_session.arg, "Maps\\Campaign\\Human02.w3m");

    /* Do not call CL_ProcessSessionRequest here: the regression contract is
     * specifically that requesting a session cannot enter SV_Map re-entrantly. */
    memset(&cl_pending_session, 0, sizeof(cl_pending_session));
}

TEST(client_session, script_level_change_preserves_session_action_type) {
    memset(&cl_pending_session, 0, sizeof(cl_pending_session));
    SV_RequestSession(SESSION_LEVEL, "Maps\\Campaign\\Human02.w3m");
    CL_TakeServerSessionRequests();
    T_EQ(cl_pending_session.type, SESSION_LEVEL);
    T_STREQ(cl_pending_session.arg, "Maps\\Campaign\\Human02.w3m");
    memset(&cl_pending_session, 0, sizeof(cl_pending_session));
}

TEST(client_session, script_load_uses_distinct_deferred_action) {
    memset(&cl_pending_session, 0, sizeof(cl_pending_session));
    SV_RequestSession(SESSION_SCRIPT_LOAD, "Blizzard/Zones/OrcX01_02.w3z");
    CL_TakeServerSessionRequests();
    T_EQ(cl_pending_session.type, SESSION_SCRIPT_LOAD);
    T_STREQ(cl_pending_session.arg, "Blizzard/Zones/OrcX01_02.w3z");
    /* The scriptload execution path must not call FS_ResetScriptSaveScope.
     * Do not invoke a real map load from the unit test. */
    memset(&cl_pending_session, 0, sizeof(cl_pending_session));
}

TEST(client_session, menu_action_named_load_is_deferred_until_client_frame) {
    memset(&cl_pending_session, 0, sizeof(cl_pending_session));

    CL_UI_LoadSavedGame("chapter-01");

    T_EQ(cl_pending_session.type, SESSION_LOAD);
    T_STREQ(cl_pending_session.arg, "chapter-01");

    /* Loading rebuilds the server/map, so the local load adapter must only capture the
     * selected save while the gameplay-window callback is still active. */
    memset(&cl_pending_session, 0, sizeof(cl_pending_session));
}

TEST(client_session, menu_action_menu_is_deferred_until_client_frame) {
    memset(&cl_pending_session, 0, sizeof(cl_pending_session));

    CL_RequestMenuReturn();

    T_EQ(cl_pending_session.type, SESSION_MENU);
    T_STREQ(cl_pending_session.arg, "menu_main");

    /* Client-owned leave buttons use this path so they cannot rebuild FDF/menu
     * state while the gameplay window input callback is still on the stack. */
    memset(&cl_pending_session, 0, sizeof(cl_pending_session));
}

TEST(client_session, disconnect_always_tells_the_local_server_it_left) {
    struct client_static old_cls = cls;
    uint8_t packet_data[MAX_MSGLEN];
    sizeBuf_t packet = { .data = packet_data, .maxsize = sizeof(packet_data) };
    netadr_t from;

    memset(&cls, 0, sizeof(cls));
    while (NET_GetLoopPacket(NS_SERVER, &from, &packet)) {}
    SZ_Init(&cls.netchan.message, cls.netchan.message_buf, MAX_MSGLEN);
    cls.netchan.remote_address.type = NA_LOOPBACK;
    cls.state = ca_connected;

    /* Even when SV_Shutdown follows (mission exit), the stale packet is the server's to discard
     * (server_net.stale_loopback_disconnect_does_not_drop_next_local_session). */
    CL_SendDisconnect();
    T_ASSERT(NET_GetLoopPacket(NS_SERVER, &from, &packet) > 0);
    T_EQ(MSG_ReadByte(&packet), clc_stringcmd);
    T_STREQ(MSG_ReadString2(&packet), "disconnect");
    T_EQ(NET_GetLoopPacket(NS_SERVER, &from, &packet), 0); /* loopback does not lose packets: one copy */

    cls = old_cls;
}

static uint32_t cl_test_udp_disconnects, cl_test_udp_packets;

static void CL_TestCaptureUdpDisconnect(NETSOURCE netsrc, int length, void const *data, netadr_t to) {
    uint8_t copy[MAX_MSGLEN];
    sizeBuf_t msg = { .data = copy, .maxsize = sizeof(copy) };
    cl_test_udp_packets++;
    if (netsrc != NS_CLIENT || to.type != NA_IP || length <= 8 || length > (int)sizeof(copy)) return;
    memcpy(copy, data, (size_t)length);
    msg.cursize = (uint32_t)length;
    msg.readcount = 8; /* sequence and acknowledge */
    if (MSG_ReadByte(&msg) == clc_stringcmd && !strcmp(MSG_ReadString2(&msg), "disconnect")) cl_test_udp_disconnects++;
}

/* A LAN guest's leave crosses a real network: one lost datagram used to leave its slot taken until the host's lobby
 * timeout, so it goes out three times, each in its own sequenced packet the host accepts. */
TEST(client_session, udp_disconnect_is_sent_three_times) {
    struct client_static old_cls = cls;

    memset(&cls, 0, sizeof(cls));
    SZ_Init(&cls.netchan.message, cls.netchan.message_buf, MAX_MSGLEN);
    cls.netchan.remote_address.type = NA_IP;
    cls.state = ca_connected;
    cl_test_udp_disconnects = cl_test_udp_packets = 0;
    NET_SetPacketHook(CL_TestCaptureUdpDisconnect);

    CL_SendDisconnect();
    NET_SetPacketHook(NULL);
    T_EQ(cl_test_udp_disconnects, 3);
    T_EQ(cl_test_udp_packets, 3);
    T_EQ(cls.netchan.outgoing_sequence, 3); /* distinct sequence numbers: none is dropped as a duplicate */

    cls = old_cls;
}

/* A LAN guest that quits (closes the window, Alt+F4, "quit") from the host's lobby tells the host, so its slot frees
 * at once instead of at the host's lobby timeout. CL_Shutdown releases client subsystems for good, so the test runs in
 * its own process (`make test-wc3-map-launch`). */
static void CL_TestNoShutdown(void) {}

TEST(process_client_session, quit_tells_the_server_it_left) {
    struct client_static old_cls = cls;
    refExport_t old_re = re;
    menuExport_t old_menu = menu;
    uint8_t packet_data[MAX_MSGLEN];
    sizeBuf_t packet = { .data = packet_data, .maxsize = sizeof(packet_data) };
    netadr_t from;

    memset(&cls, 0, sizeof(cls));
    while (NET_GetLoopPacket(NS_SERVER, &from, &packet)) {}
    SZ_Init(&cls.netchan.message, cls.netchan.message_buf, MAX_MSGLEN);
    cls.netchan.remote_address.type = NA_LOOPBACK;
    cls.state = ca_connected;
    memset(&cl, 0, sizeof(cl)); /* no models or images to release */
    re.Shutdown = CL_TestNoShutdown; /* the headless test binary has no renderer */
    menu.Shutdown = CL_TestNoShutdown;

    CL_Shutdown();
    T_ASSERT(NET_GetLoopPacket(NS_SERVER, &from, &packet) > 0);
    T_EQ(MSG_ReadByte(&packet), clc_stringcmd);
    T_STREQ(MSG_ReadString2(&packet), "disconnect");
    T_EQ(cls.state, ca_disconnected);
    CL_Shutdown(); /* "quit" runs CL_Shutdown and then Com_Quit runs it again: nothing more is sent */
    T_EQ(NET_GetLoopPacket(NS_SERVER, &from, &packet), 0);

    menu = old_menu; re = old_re; cls = old_cls;
}

/* A LAN guest leaving its lobby from the menu runs "disconnect": the host hears it, the session ends, and the menu,
 * not the disconnect, chooses the next screen (the main-menu reset in CL_DisconnectInternal does not run). */
static void CL_TestNoRegisterMap(cstring_t map) { (void)map; }

TEST(client_session, disconnect_command_from_menu_tells_server_and_keeps_screen) {
    struct client_state *old_cl = MemAlloc(sizeof(cl));
    struct client_static old_cls = cls;
    void (*old_register_map)(cstring_t) = re.RegisterMap;
    uint8_t packet_data[MAX_MSGLEN];
    sizeBuf_t packet = { .data = packet_data, .maxsize = sizeof(packet_data) };
    netadr_t from;

    memcpy(old_cl, &cl, sizeof(cl)); memset(&cl, 0, sizeof(cl));
    re.RegisterMap = CL_TestNoRegisterMap; /* the headless test binary has no renderer */
    memset(&cls, 0, sizeof(cls));
    while (NET_GetLoopPacket(NS_SERVER, &from, &packet)) {}
    SZ_Init(&cls.netchan.message, cls.netchan.message_buf, MAX_MSGLEN);
    cls.netchan.remote_address.type = NA_LOOPBACK;
    cls.state = ca_connected;
    Cvar_Set("map", "Maps\\Lobby.w3m");
    T_ASSERT(CL_MenuActive());

    CL_Disconnect_f();
    T_ASSERT(NET_GetLoopPacket(NS_SERVER, &from, &packet) > 0);
    T_EQ(MSG_ReadByte(&packet), clc_stringcmd);
    T_STREQ(MSG_ReadString2(&packet), "disconnect");
    T_EQ(cls.state, ca_disconnected);
    T_STREQ(Cvar_String("map", ""), "Maps\\Lobby.w3m"); /* the menu-reset branch was not taken */
    CL_Disconnect_f(); /* already disconnected: nothing is sent */
    T_EQ(NET_GetLoopPacket(NS_SERVER, &from, &packet), 0);

    Cvar_Set("map", "");
    re.RegisterMap = old_register_map;
    memcpy(&cl, old_cl, sizeof(cl)); MemFree(old_cl); cls = old_cls;
}

/* "disconnect" typed into the console (or a menu click run from it) leaves the console open; closing it then lands
 * on the menu, not on the gameplay input the console was opened from. It used to close the console under the user. */
TEST(client_session, disconnect_from_open_console_keeps_it_open_and_returns_to_menu) {
    struct client_state *old_cl = MemAlloc(sizeof(cl));
    struct client_static old_cls = cls;
    void (*old_register_map)(cstring_t) = re.RegisterMap;
    uint8_t packet_data[MAX_MSGLEN];
    sizeBuf_t packet = { .data = packet_data, .maxsize = sizeof(packet_data) };
    netadr_t from;

    memcpy(old_cl, &cl, sizeof(cl)); memset(&cl, 0, sizeof(cl));
    re.RegisterMap = CL_TestNoRegisterMap;
    memset(&cls, 0, sizeof(cls));
    while (NET_GetLoopPacket(NS_SERVER, &from, &packet)) {}
    SZ_Init(&cls.netchan.message, cls.netchan.message_buf, MAX_MSGLEN);
    cls.netchan.remote_address.type = NA_LOOPBACK;
    cls.state = ca_connected;
    cls.key_dest = key_game;
    Cvar_Set("map", "Maps\\Lobby.w3m");
    CON_ToggleConsole();
    T_EQ(cls.key_dest, key_console);

    CL_Disconnect_f();
    T_EQ(cls.state, ca_disconnected);
    T_EQ(cls.key_dest, key_console);
    CON_ToggleConsole();
    T_EQ(cls.key_dest, key_menu);

    while (NET_GetLoopPacket(NS_SERVER, &from, &packet)) {}
    Cvar_Set("map", "");
    re.RegisterMap = old_register_map;
    memcpy(&cl, old_cl, sizeof(cl)); MemFree(old_cl); cls = old_cls;
}

/* A host that runs "disconnect" ends its own local server instead of leaving it to the guests with nobody hosting:
 * from a world through the deferred exit to the menu, from the lobby at once, where the menu picks the next screen
 * (the host's lobby exits run it, menu_fdf.lan_host_lobby_exits_end_the_game_and_keep_their_destinations). It starts
 * a real server, so it runs in its own process (process_ prefix, `make test-wc3-map-launch`). */
TEST(process_client_session, host_disconnect_command_ends_its_local_server) {
    struct client_state *old_cl = MemAlloc(sizeof(cl));
    struct client_static old_cls = cls;
    void (*old_register_map)(cstring_t) = re.RegisterMap;
    uint8_t packet_data[MAX_MSGLEN];
    sizeBuf_t packet = { .data = packet_data, .maxsize = sizeof(packet_data) };
    netadr_t from;

    memcpy(old_cl, &cl, sizeof(cl)); memset(&cl, 0, sizeof(cl));
    re.RegisterMap = CL_TestNoRegisterMap;
    memset(&cls, 0, sizeof(cls));
    memset(&cl_pending_session, 0, sizeof(cl_pending_session));
    SZ_Init(&cls.netchan.message, cls.netchan.message_buf, MAX_MSGLEN);
    cls.netchan.remote_address.type = NA_LOOPBACK;
    Cmd_ExecuteString("lobby_start_local Maps/Transport.w3m"); /* the single-player lobby: no UDP port */
    T_ASSERT(SV_IsActive());

    cls.state = ca_active; /* in a world: the exit is deferred to the next client frame */
    T_ASSERT(!CL_MenuActive());
    CL_Disconnect_f();
    T_EQ(cl_pending_session.type, SESSION_MENU);
    T_STREQ(cl_pending_session.arg, "menu_main");
    T_EQ(cls.state, ca_active);
    T_ASSERT(SV_IsActive());
    memset(&cl_pending_session, 0, sizeof(cl_pending_session));

    cls.state = ca_connected; /* in the lobby: the server ends now and the client leaves */
    Cvar_Set("map", "Maps\\Transport.w3m");
    CL_Disconnect_f();
    T_EQ(cls.state, ca_disconnected);
    T_ASSERT(!SV_IsActive());
    T_STREQ(Cvar_String("map", "x"), "Maps\\Transport.w3m"); /* the menu-reset branch was not taken */
    T_EQ(cl_pending_session.type, SESSION_NONE);

    Cvar_Set("map", "");
    while (NET_GetLoopPacket(NS_SERVER, &from, &packet)) {}
    while (NET_GetLoopPacket(NS_CLIENT, &from, &packet)) {}
    re.RegisterMap = old_register_map;
    memcpy(&cl, old_cl, sizeof(cl)); MemFree(old_cl); cls = old_cls;
}

void CL_ConnectionlessPacket(netadr_t const *from, sizeBuf_t *msg);

/* Ask the host at port on this machine for its game as the LAN list does, run the server as the main loop does, and
 * read the answer into the LAN list. Returns the number of games listed. */
static uint32_t CL_TestQueryLANHost(unsigned short port) {
    uint8_t packet_data[MAX_MSGLEN];
    sizeBuf_t packet = { .data = packet_data, .maxsize = sizeof(packet_data) };
    netadr_t host, from;

    CL_LANClearServers();
    if (!NET_StringToAdr("127.0.0.1", port, &host)) return 0;
    Netchan_OutOfBandPrint(NS_CLIENT, host, "info");
    FOR_LOOP(i, 200) {
        if (SV_NeedsFrame()) SV_Frame(1); /* as Main_Frame does: a server that ended reads nothing */
        while (NET_GetPacket(NS_CLIENT, &from, &packet)) CL_ConnectionlessPacket(&from, &packet);
        if (cl_num_lan_servers) break;
        SDL_Delay(1);
    }
    return cl_num_lan_servers;
}

/* A LAN host leaving its lobby (Cancel, Escape, or any other route off the lobby screen runs "disconnect":
 * menu_fdf.lan_host_lobby_exits_end_the_game_and_keep_their_destinations) ends its server, so the game no longer
 * answers the LAN list's query and leaves every list, its own included; the menu picks the next screen. Release 0.2.0
 * kept the server running and listed after the host's Cancel or Escape. Real UDP lobby: own process (process_ prefix,
 * `make test-wc3-map-launch`). */
TEST(process_client_session, host_lobby_leave_unlists_the_game) {
    struct client_state *old_cl = MemAlloc(sizeof(cl));
    struct client_static old_cls = cls;
    void (*old_register_map)(cstring_t) = re.RegisterMap;
    uint8_t packet_data[MAX_MSGLEN];
    sizeBuf_t packet = { .data = packet_data, .maxsize = sizeof(packet_data) };
    netadr_t from;
    char port_text[16];
    unsigned short port = 0;

    memcpy(old_cl, &cl, sizeof(cl)); memset(&cl, 0, sizeof(cl));
    re.RegisterMap = CL_TestNoRegisterMap;
    memset(&cls, 0, sizeof(cls));
    memset(&cl_pending_session, 0, sizeof(cl_pending_session));
    SZ_Init(&cls.netchan.message, cls.netchan.message_buf, MAX_MSGLEN);
    NET_Config(false);
    for (unsigned short p = 28210; p < 28230 && !port; p++) { /* clear of udp_connect_request_is_resent's 28190-28209 */
        snprintf(port_text, sizeof(port_text), "%u", (unsigned)p);
        Cvar_Set("game_port", port_text);
        NET_ConfigSource(NS_SERVER, true);
        if (NET_IsConfigured(NS_SERVER)) port = p;
    }
    T_ASSERT(port);
    NET_ConfigSource(NS_CLIENT, true);
    cls.netchan.remote_address.type = NA_LOOPBACK;
    Cmd_ExecuteString("lobby_prepare Maps/Transport.w3m"); /* what the LAN create screen's Play publishes */
    T_ASSERT(SV_IsActive());
    cls.state = ca_connected; /* the host's own client, in its lobby */
    Cvar_Set("map", "Maps\\Transport.w3m");
    T_EQ(CL_TestQueryLANHost(port), 1);
    T_ASSERT(strstr(cl_lan_servers[0].mapname, "Transport.w3m") != NULL);

    CL_Disconnect_f(); /* the "disconnect" the menu runs; the headless test binary registers no client commands */
    T_EQ(cls.state, ca_disconnected);
    T_ASSERT(!SV_IsActive());
    T_EQ(CL_TestQueryLANHost(port), 0);
    T_STREQ(Cvar_String("map", "x"), "Maps\\Transport.w3m"); /* the menu, not the disconnect, picks the next screen */

    NET_Config(false);
    Cvar_Set("game_port", ""); Cvar_Set("map", "");
    memset(cl_lan_servers, 0, sizeof(cl_lan_servers));
    memset(cl_lan_missed, 0, sizeof(cl_lan_missed));
    cl_num_lan_servers = 0;
    while (NET_GetLoopPacket(NS_SERVER, &from, &packet)) {}
    while (NET_GetLoopPacket(NS_CLIENT, &from, &packet)) {}
    re.RegisterMap = old_register_map;
    memcpy(&cl, old_cl, sizeof(cl)); MemFree(old_cl); cls = old_cls;
}

/* An open LAN list that refreshes periodically drops a host once its lobby cancels, without reopening or clearing
 * the list first (issue #307). Runs in its own process under `make test-wc3-map-launch`. */
TEST(process_client_session, lan_expiry_drops_cancelled_host_from_open_list) {
    struct client_state *old_cl = MemAlloc(sizeof(cl));
    struct client_static old_cls = cls;
    void (*old_register_map)(cstring_t) = re.RegisterMap;
    uint8_t packet_data[MAX_MSGLEN];
    sizeBuf_t packet = { .data = packet_data, .maxsize = sizeof(packet_data) };
    netadr_t from;
    char port_text[16];
    unsigned short port = 0;

    memcpy(old_cl, &cl, sizeof(cl)); memset(&cl, 0, sizeof(cl));
    re.RegisterMap = CL_TestNoRegisterMap;
    memset(&cls, 0, sizeof(cls));
    memset(&cl_pending_session, 0, sizeof(cl_pending_session));
    SZ_Init(&cls.netchan.message, cls.netchan.message_buf, MAX_MSGLEN);
    NET_Config(false);
    for (unsigned short p = 28230; p < 28250 && !port; p++) {
        snprintf(port_text, sizeof(port_text), "%u", (unsigned)p);
        Cvar_Set("game_port", port_text);
        NET_ConfigSource(NS_SERVER, true);
        if (NET_IsConfigured(NS_SERVER)) port = p;
    }
    T_ASSERT(port);
    NET_ConfigSource(NS_CLIENT, true);
    cls.netchan.remote_address.type = NA_LOOPBACK;
    Cmd_ExecuteString("lobby_prepare Maps/Transport.w3m");
    T_ASSERT(SV_IsActive());
    cls.state = ca_connected;
    T_EQ(CL_TestQueryLANHost(port), 1);

    CL_Disconnect_f(); /* host cancels the lobby while another player's list stays open */
    T_ASSERT(!SV_IsActive());
    T_EQ(cl_num_lan_servers, 1); /* still listed until periodic probes time it out */
    FOR_LOOP(probe, CL_LAN_MAX_MISSED + 1) {
        CL_LANRefreshServers();
        if (SV_NeedsFrame()) SV_Frame(1);
        while (NET_GetPacket(NS_CLIENT, &from, &packet)) CL_ConnectionlessPacket(&from, &packet);
    }
    T_EQ(cl_num_lan_servers, 0); /* dropped without reopening or clearing the list */

    NET_Config(false);
    Cvar_Set("game_port", ""); Cvar_Set("map", "");
    memset(cl_lan_servers, 0, sizeof(cl_lan_servers));
    memset(cl_lan_missed, 0, sizeof(cl_lan_missed));
    cl_num_lan_servers = 0;
    while (NET_GetLoopPacket(NS_SERVER, &from, &packet)) {}
    while (NET_GetLoopPacket(NS_CLIENT, &from, &packet)) {}
    re.RegisterMap = old_register_map;
    memcpy(&cl, old_cl, sizeof(cl)); MemFree(old_cl); cls = old_cls;
}

/* Hosting a LAN lobby after a previous remote UDP session (NA_IP) must switch the client back to loopback so the
 * host talks to its own server and leaving via "disconnect" shuts it down instead of leaving a zombie instance
 * (#2780). Joining a remote host while a local server is active must also shut the local server down. */
TEST(process_client_session, hosting_after_remote_session_uses_loopback_and_shuts_down_on_leave) {
    struct client_state *old_cl = MemAlloc(sizeof(cl));
    struct client_static old_cls = cls;
    int const old_dedicated = Cvar_Integer("dedicated", 0);
    void (*old_register_map)(cstring_t) = re.RegisterMap;
    uint8_t packet_data[MAX_MSGLEN];
    sizeBuf_t packet = { .data = packet_data, .maxsize = sizeof(packet_data) };
    netadr_t from;
    char port_text[16];
    unsigned short port = 0;

    memcpy(old_cl, &cl, sizeof(cl)); memset(&cl, 0, sizeof(cl));
    Cvar_Set("dedicated", "0");
    re.RegisterMap = CL_TestNoRegisterMap;
    memset(&cls, 0, sizeof(cls));
    SZ_Init(&cls.netchan.message, cls.netchan.message_buf, MAX_MSGLEN);
    NET_Config(false);
    for (unsigned short p = 28270; p < 28290 && !port; p++) {
        snprintf(port_text, sizeof(port_text), "%u", (unsigned)p);
        Cvar_Set("game_port", port_text);
        NET_ConfigSource(NS_SERVER, true);
        if (NET_IsConfigured(NS_SERVER)) port = p;
    }
    T_ASSERT(port);
    NET_ConfigSource(NS_SERVER, false);

    /* Simulate a prior remote UDP session that disconnected. */
    cls.netchan.remote_address = (netadr_t){ .type = NA_IP, .ip = { 192, 0, 2, 50 }, .port = htons(PORT_SERVER) };
    cls.state = ca_connected;
    CL_DisconnectInternal("Left remote game.", false, false);
    T_EQ(cls.netchan.remote_address.type, NA_LOOPBACK);

    /* Even if remote_address is still NA_IP when lobby_prepare runs, hosting switches to loopback and tears down cleanly. */
    cls.netchan.remote_address = (netadr_t){ .type = NA_IP, .ip = { 192, 0, 2, 51 }, .port = htons(PORT_SERVER) };
    Cmd_ExecuteString("lobby_prepare Maps/Transport.w3m");
    T_ASSERT(SV_IsActive());
    T_ASSERT(NET_IsConfigured(NS_SERVER));
    T_EQ(cls.netchan.remote_address.type, NA_LOOPBACK);

    CL_Disconnect_f();
    T_ASSERT(!SV_IsActive());
    T_ASSERT(!NET_IsConfigured(NS_SERVER));

    /* Joining a remote LAN host while a local server is still active shuts down the local server. */
    Cmd_ExecuteString("lobby_prepare Maps/Transport.w3m");
    T_ASSERT(SV_IsActive());
    CL_Connect("127.0.0.1", port);
    T_ASSERT(!SV_IsActive());
    T_ASSERT(!NET_IsConfigured(NS_SERVER));

    CL_DisconnectInternal("Cleanup", false, false);
    NET_Config(false);
    Cvar_Set("game_port", ""); Cvar_Set("map", "");
    Cvar_Set("dedicated", old_dedicated ? "1" : "0");
    while (NET_GetLoopPacket(NS_SERVER, &from, &packet)) {}
    while (NET_GetLoopPacket(NS_CLIENT, &from, &packet)) {}
    re.RegisterMap = old_register_map;
    memcpy(&cl, old_cl, sizeof(cl)); MemFree(old_cl); cls = old_cls;
}

/* End-to-end LAN discovery over the real NA_BROADCAST path (issue #309): hosts a UDP lobby, calls the real
 * CL_LANRefreshServers(), and checks the discovered entry's map, players and speed. Logs an explicit SKIP if the
 * runner's network refuses or drops UDP broadcast while unicast 127.0.0.1 reaches the same lobby. */
TEST(process_client_session, lan_broadcast_discovers_udp_lobby) {
    struct client_state *old_cl = MemAlloc(sizeof(cl));
    struct client_static old_cls = cls;
    void (*old_register_map)(cstring_t) = re.RegisterMap;
    uint8_t packet_data[MAX_MSGLEN];
    sizeBuf_t packet = { .data = packet_data, .maxsize = sizeof(packet_data) };
    netadr_t from, bcast = { .type = NA_BROADCAST };
    menuLanGame_t const *found = NULL;
    char port_text[16];
    unsigned short port = 0;

    memcpy(old_cl, &cl, sizeof(cl)); memset(&cl, 0, sizeof(cl));
    re.RegisterMap = CL_TestNoRegisterMap;
    memset(&cls, 0, sizeof(cls));
    memset(&cl_pending_session, 0, sizeof(cl_pending_session));
    SZ_Init(&cls.netchan.message, cls.netchan.message_buf, MAX_MSGLEN);
    NET_Config(false);
    for (unsigned short p = 28250; p < 28270 && !port; p++) {
        snprintf(port_text, sizeof(port_text), "%u", (unsigned)p);
        Cvar_Set("game_port", port_text);
        NET_ConfigSource(NS_SERVER, true);
        if (NET_IsConfigured(NS_SERVER)) port = p;
    }
    T_ASSERT(port);
    NET_ConfigSource(NS_CLIENT, true);
    T_ASSERT(NET_IsConfigured(NS_CLIENT));
    cls.netchan.remote_address.type = NA_LOOPBACK;
    Cmd_ExecuteString("lobby_prepare Maps/Transport.w3m");
    Cmd_ExecuteString("lobby_config 1 2 BroadcastHost"); /* non-default speed 1 and 2 slots to verify reply fields */
    T_ASSERT(SV_IsActive());
    cls.state = ca_connected;

    bcast.port = htons(port);
    if (!NET_SendPacket(NS_CLIENT, 4, "\xff\xff\xff\xff", bcast)) {
        fprintf(stderr, "SKIP [process_client_session.lan_broadcast_discovers_udp_lobby]: "
                "network refused UDP broadcast sendto on port %u\n", (unsigned)port);
        goto cleanup;
    }
    /* Drain the raw broadcast probe before running the real CL_LANRefreshServers() path. */
    if (SV_NeedsFrame()) SV_Frame(1);
    while (NET_GetPacket(NS_CLIENT, &from, &packet)) {}
    memset(cl_lan_servers, 0, sizeof(cl_lan_servers));
    cl_num_lan_servers = 0;

    CL_LANRefreshServers();
    FOR_LOOP(i, 200) {
        if (SV_NeedsFrame()) SV_Frame(1);
        while (NET_GetPacket(NS_CLIENT, &from, &packet)) CL_ConnectionlessPacket(&from, &packet);
        FOR_LOOP(s, cl_num_lan_servers)
            if (!strcmp(cl_lan_servers[s].hostname, "BroadcastHost")) { found = &cl_lan_servers[s]; break; }
        if (found) break;
        SDL_Delay(1);
    }
    if (!found && CL_TestQueryLANHost(port) > 0) {
        fprintf(stderr, "SKIP [process_client_session.lan_broadcast_discovers_udp_lobby]: "
                "network dropped UDP broadcast to 255.255.255.255:%u (unicast 127.0.0.1 succeeded)\n", (unsigned)port);
        goto cleanup;
    }
    T_NOT_NULL(found);
    if (found) {
        T_ASSERT(strstr(found->mapname, "Transport.w3m") != NULL);
        T_EQ(found->players, 1u);
        T_EQ(found->speed, 1u);
        T_EQ(found->slots, 2u);
    }

cleanup:
    CL_Disconnect_f();
    NET_Config(false);
    Cvar_Set("game_port", ""); Cvar_Set("map", "");
    memset(cl_lan_servers, 0, sizeof(cl_lan_servers));
    cl_num_lan_servers = 0;
    while (NET_GetLoopPacket(NS_SERVER, &from, &packet)) {}
    while (NET_GetLoopPacket(NS_CLIENT, &from, &packet)) {}
    re.RegisterMap = old_register_map;
    memcpy(&cl, old_cl, sizeof(cl)); MemFree(old_cl); cls = old_cls;
}

static uint32_t cl_test_menu_shutdown_count;
static uint32_t cl_test_menu_init_count;
static uint32_t cl_test_register_map_count;
static bool cl_test_register_map_was_null;

static void CL_TestMenuShutdown(void) {
    cl_test_menu_shutdown_count++;
}

static void CL_TestMenuInit(void) {
    cl_test_menu_init_count++;
}

static void CL_TestRegisterMap(cstring_t map) {
    cl_test_register_map_count++;
    cl_test_register_map_was_null = map == NULL;
}

/* Dedicated test runs have no renderer; the menu rebuild re-resolves the canvas, which pushes its scene. */
static void CL_TestSetUIScene(rect_t const *scene) { (void)scene; }

TEST(client_session, menu_resources_suspend_once_and_resume_once) {
    clMenuLife_t old_life = cl_menu_life;
    struct client_state *old_cl = MemAlloc(sizeof(cl));
    struct client_static old_cls = cls;
    PATHSTR old_map;
    memcpy(old_cl, &cl, sizeof(cl)); memset(&cl, 0, sizeof(cl));
    snprintf(old_map, sizeof(old_map), "%s", Cvar_String("map", ""));
    cls.state = ca_disconnected; cls.disable_screen = 1;
    menuExport_t old_menu = menu;
    menu.Shutdown = CL_TestMenuShutdown; menu.Init = CL_TestMenuInit;
    cl_test_menu_shutdown_count = cl_test_menu_init_count = 0;
    cl_menu_life = CL_MENU_UNLOADED;
    CL_SuspendMenu(); CL_ResumeMenu();
    T_EQ(cl_test_menu_shutdown_count, 0); T_EQ(cl_test_menu_init_count, 0);
    cl_menu_life = CL_MENU_READY;
    CL_BeginLoadingMap("test.map"); CL_BeginLoadingMap("test.map");
    T_EQ(cl_test_menu_shutdown_count, 1); T_EQ(cl_menu_life, CL_MENU_SUSPENDED);
    CL_ResumeMenu(); CL_ResumeMenu();
    T_EQ(cl_test_menu_init_count, 1); T_EQ(cl_menu_life, CL_MENU_READY);
    menu = old_menu; cl_menu_life = old_life;
    memcpy(&cl, old_cl, sizeof(cl)); MemFree(old_cl); cls = old_cls; Cvar_Set("map", old_map);
}

TEST(client_session, menu_rebuild_defaults_to_main_menu_target) {
    T_STREQ(CL_RebuildMenuTarget(NULL), "menu_main");
    T_STREQ(CL_RebuildMenuTarget(""), "menu_main");
    T_STREQ(CL_RebuildMenuTarget("menu_main"), "menu_main");
    T_STREQ(CL_RebuildMenuTarget("menu_single_player_campaign"),
            "menu_single_player_campaign");
}

/* Leaving a replay returns to the menu's screen for it (1.29.2's Single Player menu), a game to the main menu. */
TEST(client_session, leaving_a_replay_returns_to_the_menus_replay_screen) {
    T_STREQ(CL_DisconnectMenu(false, true), "menu_replay_ended");
    T_STREQ(CL_DisconnectMenu(false, false), "menu_main");
    T_STREQ(CL_DisconnectMenu(true, true), "menu_disconnected");
}

TEST(client_session, menu_rebuild_clears_world_scope_before_returning_to_menu) {
    clMenuLife_t old_life = cl_menu_life;
    cl_menu_life = CL_MENU_READY;
    void (*old_shutdown)(void) = menu.Shutdown;
    void (*old_init)(void) = menu.Init;
    void (*old_register_map)(cstring_t) = re.RegisterMap;
    void (*old_set_scene)(rect_t const *) = re.SetUIScene;

    cl_test_menu_shutdown_count = 0;
    cl_test_menu_init_count = 0;
    cl_test_register_map_count = 0;
    cl_test_register_map_was_null = false;
    menu.Shutdown = CL_TestMenuShutdown;
    menu.Init = CL_TestMenuInit;
    re.RegisterMap = CL_TestRegisterMap;
    re.SetUIScene = CL_TestSetUIScene;
    Cvar_Set("map", "maps/test.map");

    CL_RebuildMenu("menu_main");

    T_STREQ(Cvar_String("map", NULL), "");
    T_EQ(cl_test_menu_shutdown_count, 1);
    T_EQ(cl_test_register_map_count, 1);
    T_ASSERT(cl_test_register_map_was_null);
    T_EQ(cl_test_menu_init_count, 1);

    cl_menu_life = old_life;
    menu.Shutdown = old_shutdown;
    menu.Init = old_init;
    re.RegisterMap = old_register_map;
    re.SetUIScene = old_set_scene;
}

#endif


/* A NULL origin is a screen-space (UI) presentation sound and plays without distance attenuation. */
static void CL_RendererPlaySoundAt(cstring_t path, vec3_t const *origin, float volume) {
    S_PlaySoundPacket(path, origin, origin != NULL, CHAN_AUTO, volume, 1.0f, 0.0f);
}

/* The renderer comes up once, in a window of the given size (or vid_mode's when 0) and display flags (videoFlag_t):
 * the game's from CL_Init, VID_WINDOWED from the launcher (cl_launcher.c) and the editor (cl_editor.c). */
static bool cl_renderer_ready;
void CL_InitRendererSized(uint32_t width, uint32_t height, uint32_t flags) {
    if (cl_renderer_ready) return;
    re = R_GetAPI((refImport_t) {
        .MemAlloc = MemAlloc,
        .MemFree = MemFree,
        .FS_ReadFile = FS_ReadFileQ3,
        .FS_FreeFile = FS_FreeFile,
        .FS_IsArchiveMounted = FS_IsArchiveMounted,
        .FS_MmapFile = FS_MmapFile,
        .FS_MunmapFile = FS_MunmapFile,
        .FileExtract = FS_ExtractFile,
        .LoadSlk = Stb_SlkLoad,
        .CvarString = Cvar_String,
        .PlaySoundAt = CL_RendererPlaySoundAt,
        .error = CON_printf,
    });
    if (!width || !height) {
        videoMode_t const mode = CL_VideoMode();
        width = mode.width, height = mode.height;
    }
    re.Init(width, height, flags);
    cl_renderer_ready = true;
}

void CL_InitRenderer(uint32_t flags) {
    CL_InitRendererSized(0, 0, flags);
}

bool CL_QueryDisplayBounds(size2_t *out) {
    SDL_Rect area;
    if (!SDL_WasInit(SDL_INIT_VIDEO) && SDL_InitSubSystem(SDL_INIT_VIDEO)) return false;
    if (SDL_GetDisplayUsableBounds(0, &area) || area.w <= 0 || area.h <= 0) return false;
    *out = (size2_t){ (uint32_t)area.w, (uint32_t)area.h };
    return true;
}

/* Desktop UI scale for desktop apps (the launcher): X11/XWayland reports physical pixels and writes the user's scale
 * into Xft.dpi (e.g. 192 at 200% on a 2880x1920 laptop); matches games/warcraft-3/editor/ed_gl.c's EdGL_Scale.
 * Native Wayland, macOS and Windows scale logical points themselves, so they stay 1. */
float CL_DisplayScale(void) {
    float dpi = 0;
#ifdef SDL_VIDEO_DRIVER_X11
    cstring_t const drv = SDL_GetCurrentVideoDriver();
    void *x11 = drv && !strcmp(drv, "x11") ? SDL_LoadObject("libX11.so.6") : NULL;
    void *(*xopen)(char const *) = x11 ? (void *(*)(char const *))SDL_LoadFunction(x11, "XOpenDisplay") : NULL;
    char *(*xres)(void *) = x11 ? (char *(*)(void *))SDL_LoadFunction(x11, "XResourceManagerString") : NULL;
    int (*xclose)(void *) = x11 ? (int (*)(void *))SDL_LoadFunction(x11, "XCloseDisplay") : NULL;
    void *dpy = xopen && xres && xclose ? xopen(NULL) : NULL;
    char const *db = dpy ? xres(dpy) : NULL, *at = db ? strstr(db, "Xft.dpi:") : NULL;
    if (at) sscanf(at, "Xft.dpi: %f", &dpi);
    if (dpy) xclose(dpy);
    if (x11) SDL_UnloadObject(x11);
#endif
    return dpi > 96.0f ? MIN(4.0f, dpi / 96.0f) : 1.0f;
}

/* "continue_loading": the key press that leaves a finished loading screen (cl_loading_wait), for scripted runs. */
static void CL_ContinueLoading_f(void) {
    if (!CL_ContinueLoading(SDL_GetTicks())) fprintf(stderr, "continue_loading: the loading screen is not waiting\n");
}

/* wait_map: the rest of the command buffer runs once a map is loaded and played, however long that takes. A loading
 * screen that waits for a key goes on. */
static void CL_WaitMap_f(void) {
    CL_ContinueLoading(SDL_GetTicks());
    if (cls.state == ca_active && cl.playerstate.client_ui_state != CLIENT_UI_LOADING) return;
    Cbuf_InsertText("wait\nwait_map");
}

/* hold_game [0]: the logic stands still while the picture is drawn on, for measuring one view; 0 lets it go on. */
static void CL_HoldGame_f(void) { if (SV_IsActive()) SV_SetPaused(strcmp(Cmd_Argv(1), "0") != 0); }

void CL_Init(void) {
    videoMode_t mode;

    CON_printf("Open Work Work %s", BZ_VERSION);
    fprintf(stderr, "Console initialized.\n");

    Cmd_AddCommand("vid_apply", CL_VideoApply_f);
    (void)mode;
    CL_InitRenderer(CL_VideoFlags() | (Cvar_Integer("r_hdr", 0) ? VID_HDR : 0));
    CL_CanvasInit();
    
    if (S_Init()) S_ReadsBehind();
    CL_MusicInit();
    CL_MovieInit();
    CL_ReplayInit();
    CL_UpdateInit(); /* already started when the launcher showed */
    CL_MapSiteInit();

    /* Initialize UI library */
    menu = M_GetAPI((menuImport_t) {
        .FS_ReadFile = CL_UI_ReadFile,
        .FS_FreeFile = FS_FreeFile,
        .FS_IsArchiveMounted = FS_IsArchiveMounted,
        .FS_FileTime = FS_LooseFileTime,
        .MapHeaderName = FS_MapHeaderName,
        .FS_GetFileList = CL_UI_GetFileList,
        .FS_RegisterArchiveMapSource = FS_RegisterArchiveMapSource,
        .FS_WriteFile = CL_UI_WriteFile,
        .SavePath = FS_SavePath,
        .UserPath = FS_UserPath,
        .ListSaves = FS_ListSaves,
        .GetSaveMap = SV_GetSaveMap,
        .ListMultiplayerSaves = FS_ListMultiplayerSaves,
        .ReadMultiplayerSave = SV_ReadMultiplayerSave,
        .DeleteSave = FS_DeleteSave,
        .LoadSavedGame = CL_UI_LoadSavedGame,
        .ListReplays = CL_ReplayList,
        .ReadReplay = CL_ReplayReadHeader,
        .MemAlloc = MemAlloc,
        .MemFree = MemFree,
        .ImageIndex = CL_ImageIndex,
        .ModelIndex = CL_ModelIndex,
        .FontIndex = CL_FontIndex,
        .Cmd_AddCommand = CL_AddMenuCommand,
        .Cmd_Argc = Cmd_Argc,
        .Cmd_Argv = Cmd_Argv,
        .Cmd_ArgsFrom = Cmd_ArgsFrom,
        .Cmd_ExecuteText = Cbuf_AddText,
        .ServerCommand = CL_UIServerCommand,
        .Cvar_String = Cvar_String,
        .Cvar_Set = CL_UICvarSet,
        .Cvar_Register = CL_UICvarRegister,
        .GetConfigString = CL_GetConfigString,
        .LAN_RefreshServers = CL_LANRefreshServers,
        .LAN_NumServers = CL_LANNumServers,
        .LAN_Server = CL_LANServer,
        .LAN_ConnectServer = CL_LANConnectServer,
        .LAN_Addresses = NET_LocalAddresses,
        .Online_Begin = Online_Begin,
        .Online_Status = Online_Status,
        .Online_Ready = Online_Ready,
        .Online_HostReady = Online_HostReady,
        .Online_Refresh = CL_OnlineRefresh,
        .Online_NumGames = CL_OnlineNumGames,
        .Online_Game = CL_OnlineGame,
        .Online_Join = CL_OnlineJoin,
        .Online_Leave = CL_OnlineLeave,
        .GetRenderer = CL_UIGetRenderer,
        .Printf = CON_printf,
        .version = BZ_VERSION,
        .PlaySound = S_PlaySound,
        .PlaySoundByName = S_PlaySoundByName,
        .AudioDevice = S_DeviceName,
        .PlayMusic = CL_MusicPlayMenu,
        .StopMusic = CL_MusicStopMenu,
        .PlayAmbient = CL_MenuAmbient,
        .PlayMovie = CL_PlayMovie,
        .DrawBackdrop = CL_DrawBackdrop,
        .MapSiteStatus = CL_MapSiteStatus,
        .MapSiteRow = CL_MapSiteRow,
        .SetTextInput = CL_SetMenuTextInput,
    });
    
    cl_menu_life = CL_MENU_SUSPENDED;
    CL_ResumeMenu();

    SZ_Init(&cls.netchan.message, cls.netchan.message_buf, MAX_MSGLEN);
    
    CL_ClearState();

    Cmd_AddCommand("quit", CL_Quit_f);
    Cmd_AddCommand("disconnect", CL_Disconnect_f);
    Cmd_AddCommand("rejoin", CL_Rejoin_f);
    Cmd_AddCommand("continue_loading", CL_ContinueLoading_f);
    if (!Cmd_Exists("screenshot")) Cmd_AddCommand("screenshot", CL_Screenshot_f);
    if (!Cmd_Exists("wait_map")) Cmd_AddCommand("wait_map", CL_WaitMap_f);
    if (!Cmd_Exists("hold_game")) Cmd_AddCommand("hold_game", CL_HoldGame_f);
    Cmd_AddCommand("menu_restart", CL_MenuRestart_f);
    Cmd_AddCommand("open_maps_folder", CL_OpenMapsFolder_f);
    Cmd_AddCommand("import_map", CL_ImportMap_f);

    CON_Init();
    Cvar_Get("ui_skip_transitions", "0", CVAR_ARCHIVE);
    CL_InitInput();

    CL_SetMenuBindings();
    cls.state = ca_disconnected;
    scr_initialized = true;
    CL_MenuCommand(Cvar_String("cl_start_menu", "menu_main"));
    CL_StatisticsEvent(STATS_GAME);
}

void CL_ConnectionlessPacket(netadr_t const *from, sizeBuf_t *msg) {
    char payload[1024] = { 0 };
    char command[256] = { 0 };
    char *info;
    uint32_t length;
    int protocol = 0;
    unsigned attempt = 0;

    if (msg->cursize <= 4) {
        return;
    }
    if (CL_MapTransferPacket(from, msg)) {
        return;
    }
    length = msg->cursize - 4;
    if (length >= sizeof(payload)) {
        length = sizeof(payload) - 1;
    }
    memcpy(payload, msg->data + 4, length);
    sscanf(payload, "%255s %d %u", command, &protocol, &attempt);
    if (!strcmp(command, "info")) {
        info = strchr(payload, '\n');
        if (from->type == NA_IP) CL_AddLANServer(from, info ? info + 1 : "");
        else if (CL_OnlineProbed(from)) CL_OnlineRejoinInfo(info ? info + 1 : "");
        return;
    }
    /* The host refused this connect (a rejoin it does not accept): say why instead of timing out. */
    if (!strcmp(command, "client_reject")) {
        /* a connect over EOS carries no attempt (CL_SendConnectRequest), so the host's refusal names attempt 0; it
         * used to be ignored, and an Internet guest waited for the timeout instead of reading the reason */
        uint32_t const want = cls.netchan.remote_address.type == NA_IP ? cl_connect_attempt : 0;
        if (protocol != BZ_PROTOCOL_VERSION || cls.state != ca_connecting || attempt != want ||
            !NET_CompareAdr(from, &cls.netchan.remote_address)) return;
        info = strchr(payload, '\n');
        CL_RejoinFailed();
        Cvar_Set("cl_reject_reason", info && info[1] ? info + 1 : "The host refused the connection.");
        CL_Disconnect(Cvar_String("cl_reject_reason", ""), true);
        return;
    }
    if (strcmp(command, "client_connect")) {
        return;
    }
    if (protocol != BZ_PROTOCOL_VERSION) {
        fprintf(stderr, "CL_ConnectionlessPacket: server protocol %d does not match %d\n", protocol, BZ_PROTOCOL_VERSION);
        return;
    }
    /* Only this client's own server starts its session. A reply without an attempt was taken from any machine while
     * that server was on loopback. */
    if (!NET_CompareAdr(from, &cls.netchan.remote_address)) return;
    if (attempt && (cls.state != ca_connecting || attempt != cl_connect_attempt)) return;
    /* A map change's notice names no attempt. The host repeats it to a guest it takes for one that missed it
     * (SV_AnnounceRestart): a copy that comes just after this guest has started again is that repeat, overtaken. */
    if (!attempt && Netchan_IsSequenced(&cls.netchan) && cl_realtime < cl_restart_guard) return;

    /* Q2 resets the client at the new connection boundary. The server sends
     * the complete configstring/baseline stream again, so old media indices
     * must not be retained or rebound after a same-map save/load. */
    CL_ClearState();
    CL_RestartRefresh();
    if (cls.state < ca_connected) {
        cls.state = ca_connected;
    }
    cl_restart_guard = !attempt && Netchan_IsSequenced(&cls.netchan) ? cl_realtime + CL_RESTART_GUARD_MSEC : 0;
    CL_RejoinSignon(); /* "new", or for a rejoin without the map: the download first */
}

#ifdef BZ_TESTS
TEST(client_session, connection_reply_requires_matching_protocol) {
    struct client_state *old_cl = MemAlloc(sizeof(cl));
    struct client_static old_cls = cls;
    void (*old_register_map)(cstring_t) = re.RegisterMap;
    netadr_t loopback = { .type = NA_LOOPBACK };
    cstring_t replies[] = { "client_connect", "client_connect 14",
        "client_connect " BZ_XSTR(BZ_PROTOCOL_VERSION) };
    memcpy(old_cl, &cl, sizeof(cl)); memset(&cl, 0, sizeof(cl));
    re.RegisterMap = CL_TestRegisterMap;
    SZ_Init(&cls.netchan.message, cls.netchan.message_buf, MAX_MSGLEN);
    FOR_LOOP(i, 3) {
        uint8_t bytes[128]; sizeBuf_t msg = { .data = bytes, .maxsize = sizeof(bytes) };
        cls.state = ca_connecting; SZ_Clear(&cls.netchan.message);
        MSG_WriteLong(&msg, -1); MSG_WriteString(&msg, replies[i]);
        CL_ConnectionlessPacket(&loopback, &msg);
        T_EQ(cls.state, i == 2 ? ca_connected : ca_connecting);
        if (i < 2) T_EQ(cls.netchan.message.cursize, 0);
        else {
            cls.netchan.message.readcount = 0;
            T_EQ(MSG_ReadByte(&cls.netchan.message), clc_stringcmd);
            T_STREQ(MSG_ReadString2(&cls.netchan.message), "new");
        }
    }
    re.RegisterMap = old_register_map;
    memcpy(&cl, old_cl, sizeof(cl)); MemFree(old_cl); cls = old_cls;
}

/* A UDP lobby that starts its game, or a same-port reconnect, rebuilds the server's slot and netchan at sequence 0 and
 * announces it with client_connect. The client must restart its own netchan there too: otherwise it drops every server
 * packet as stale and the server drops its "new" as acknowledging packets never sent. */
TEST(client_session, connection_reply_restarts_sequenced_netchan) {
    static struct netchan server;
    static uint8_t packet[MAX_MSGLEN];
    struct client_state *old_cl = MemAlloc(sizeof(cl));
    struct client_static old_cls = cls;
    void (*old_register_map)(cstring_t) = re.RegisterMap;
    netadr_t const host = { .type = NA_IP, .ip = { 127, 0, 0, 1 }, .port = 0x1234 };
    uint8_t bytes[128];
    sizeBuf_t oob = { .data = bytes, .maxsize = sizeof(bytes) }, msg = { .data = packet, .maxsize = sizeof(packet) };
    uint32_t const old_attempt = cl_connect_attempt;
    memcpy(old_cl, &cl, sizeof(cl)); memset(&cl, 0, sizeof(cl));
    re.RegisterMap = CL_TestRegisterMap;
    cls.netchan.remote_address = host;
    SZ_Init(&cls.netchan.message, cls.netchan.message_buf, MAX_MSGLEN);
    Netchan_Reset(&cls.netchan);
    memset(&server, 0, sizeof(server));
    server.remote_address = host;
    SZ_Init(&server.message, server.message_buf, MAX_MSGLEN);
    cls.state = ca_connected;
    FOR_LOOP(i, 4) { /* the lobby: both ends advance their sequences */
        MSG_WriteByte(&server.message, svc_nop);
        msg.cursize = Netchan_BuildPacket(&server, packet, sizeof(packet));
        T_ASSERT(Netchan_Process(&cls.netchan, &msg));
        CL_UIServerCommand("lobby_say hi");
        msg.cursize = Netchan_BuildPacket(&cls.netchan, packet, sizeof(packet));
        T_ASSERT(Netchan_Process(&server, &msg));
    }
    /* A delayed reply to the current connection attempt must not reset either sequence. */
    cl_connect_attempt = 42;
    MSG_WriteLong(&oob, -1); MSG_WriteString(&oob, "client_connect " BZ_XSTR(BZ_PROTOCOL_VERSION) " 42");
    CL_ConnectionlessPacket(&host, &oob);
    T_EQ(cls.netchan.incoming_sequence, 4);
    T_EQ(cls.netchan.outgoing_sequence, 4);
    SZ_Clear(&oob);
    Netchan_Reset(&server); /* SV_Map announces the new world without an attempt ID. */
    MSG_WriteLong(&oob, -1); MSG_WriteString(&oob, "client_connect " BZ_XSTR(BZ_PROTOCOL_VERSION));
    CL_ConnectionlessPacket(&host, &oob);
    msg.cursize = Netchan_BuildPacket(&cls.netchan, packet, sizeof(packet));
    T_ASSERT(Netchan_Process(&server, &msg));
    T_EQ(MSG_ReadByte(&msg), clc_stringcmd);
    T_STREQ(MSG_ReadString2(&msg), "new");
    MSG_WriteByte(&server.message, svc_nop);
    msg.cursize = Netchan_BuildPacket(&server, packet, sizeof(packet));
    T_ASSERT(Netchan_Process(&cls.netchan, &msg));
    /* The host repeats the notice until it hears the new session (#2997): a copy that comes just after this restart, or
     * one from another host, must not start the session again and lose the pages already here. */
    uint32_t const sent = cls.netchan.outgoing_sequence;
    netadr_t stranger = host;
    stranger.port++;
    CL_ConnectionlessPacket(&host, &oob);
    T_EQ(cls.netchan.outgoing_sequence, sent);
    cl_realtime += CL_RESTART_GUARD_MSEC;
    CL_ConnectionlessPacket(&stranger, &oob);
    T_EQ(cls.netchan.outgoing_sequence, sent);
    CL_ConnectionlessPacket(&host, &oob); /* the next map change */
    T_EQ(cls.netchan.outgoing_sequence, 0);
    cl_connect_attempt = old_attempt;
    cl_restart_guard = 0;
    re.RegisterMap = old_register_map;
    memcpy(&cl, old_cl, sizeof(cl)); MemFree(old_cl); cls = old_cls;
}

/* An EOS connect carries no attempt, so one repeated before a slow relay brought the first answer gets a second
 * client_connect, after the lobby setup. The new session confirms the lobby map again, and once only. */
TEST(client_session, a_repeated_connection_reply_confirms_the_lobby_map_again) {
    struct client_state *old_cl = MemAlloc(sizeof(cl));
    struct client_static old_cls = cls;
    void (*old_register_map)(cstring_t) = re.RegisterMap;
    netadr_t host;
    memcpy(old_cl, &cl, sizeof(cl)); memset(&cl, 0, sizeof(cl));
    re.RegisterMap = CL_TestRegisterMap;
    T_ASSERT(NET_StringToAdr("eos:0002aaaaaaaaaaaaaaaaaaaaaaaaaaaa", 0, &host));
    cls.netchan.remote_address = host, cls.state = ca_connecting;
    SZ_Init(&cls.netchan.message, cls.netchan.message_buf, MAX_MSGLEN);
    CL_RejoinSelect(NULL);
    CL_MapTransferReset();
    FOR_LOOP(i, 2) {
        uint8_t bytes[128];
        sizeBuf_t oob = { .data = bytes, .maxsize = sizeof(bytes) };
        MSG_WriteLong(&oob, -1); MSG_WriteString(&oob, "client_connect " BZ_XSTR(BZ_PROTOCOL_VERSION));
        CL_ConnectionlessPacket(&host, &oob);
        FOR_LOOP(j, 2) CL_MapTransferLobby("Maps/Transport.w3m"); /* the setup "new" asks for, and a later broadcast */
        cls.netchan.message.readcount = 0;
        T_EQ(MSG_ReadByte(&cls.netchan.message), clc_stringcmd);
        T_STREQ(MSG_ReadString2(&cls.netchan.message), "new");
        T_EQ(MSG_ReadByte(&cls.netchan.message), clc_stringcmd);
        T_ASSERT(!strncmp(MSG_ReadString2(&cls.netchan.message), "mapready ", 9));
        T_EQ(cls.netchan.message.readcount, cls.netchan.message.cursize);
    }
    CL_MapTransferReset();
    re.RegisterMap = old_register_map;
    memcpy(&cl, old_cl, sizeof(cl)); MemFree(old_cl); cls = old_cls;
}
#endif

static void CL_ReadPacketMessage(netadr_t const *from, sizeBuf_t *msg, int length) {
    bool const from_server = NET_CompareAdr(from, &cls.netchan.remote_address);
    if ((from->type == NA_EOS || (cls.state != ca_disconnected && cls.netchan.remote_address.type == NA_EOS)) &&
        !from_server) {
        int32_t hdr = 0;
        if (length >= 4) memcpy(&hdr, msg->data, sizeof(hdr));
        /* the Internet rejoin row's host answering "info" (CL_OnlineRefresh), only out of band and only outside a game */
        if (cls.state == ca_disconnected && hdr == -1 && CL_OnlineProbed(from)) CL_ConnectionlessPacket(from, msg);
        else fprintf(stderr, "CL_ReadPackets: rejected packet outside the connected Internet host\n");
        return;
    }
    if (from_server) cl_last_packet_time = cl_realtime; /* any machine's packet kept a silent host from timing out */
    if (length >= 4) {
        int hdr;

        memcpy(&hdr, msg->data, sizeof(hdr));
        if (hdr == -1) {
            CL_ConnectionlessPacket(from, msg);
            return;
        }
    }
    /* Q2: only the connected server's packets count, and over UDP stale or duplicated ones are dropped. The sender was
     * checked for a server on UDP alone. A client whose server is its own (a host's, a single player's, the menu's) is
     * on loopback, and its UDP socket stays open after the LAN list: any machine's packet there was read as the
     * server's, and so were the late copies of a host's goodbye. */
    if (!from_server || (Netchan_IsSequenced(&cls.netchan) && !Netchan_Process(&cls.netchan, msg))) return;
    CL_ParseServerMessage(msg);
}

#ifdef BZ_TESTS
TEST(client_session, lan_discovery_survives_leaving_online_but_foreign_host_packets_are_rejected) {
    struct client_static old_cls = cls;
    uint32_t old_count = cl_num_lan_servers, old_time = cl_last_packet_time;
    menuLanGame_t *saved = malloc(sizeof(cl_lan_servers));
    T_NOT_NULL(saved); if (!saved) return;
    memcpy(saved, cl_lan_servers, sizeof(cl_lan_servers));
    cl_num_lan_servers = 0;
    netadr_t udp = { .type = NA_IP, .ip = {127, 0, 0, 1}, .port = htons(28000) };
    uint8_t bytes[128]; sizeBuf_t message;
    SZ_Init(&message, bytes, sizeof(bytes));
    MSG_WriteLong(&message, -1);
    MSG_WriteString(&message, "info\n\\hostname\\LAN Test\\mapname\\Test.w3m");
    cls.state = ca_disconnected;
    T_ASSERT(NET_StringToAdr("eos:0123456789abcdef0123456789abcdef", 0, &cls.netchan.remote_address));
    CL_ReadPacketMessage(&udp, &message, message.cursize);
    T_EQ(cl_num_lan_servers, 1); T_STREQ(cl_lan_servers[0].hostname, "LAN Test");
    cls.state = ca_connecting; udp.port = htons(28001); cl_last_packet_time = 37;
    CL_ReadPacketMessage(&udp, &message, message.cursize);
    T_EQ(cl_num_lan_servers, 1); T_EQ(cl_last_packet_time, 37);
    CL_ReadPacketMessage(&cls.netchan.remote_address, &message, message.cursize);
    T_EQ(cl_num_lan_servers, 1); /* EOS info cannot enter LAN discovery. */
    cls = old_cls; cl_last_packet_time = old_time; cl_num_lan_servers = old_count;
    memcpy(cl_lan_servers, saved, sizeof(cl_lan_servers)); free(saved);
}
#endif

#ifdef BZ_TESTS
static void CL_TestLanInfo(netadr_t const *from, cstring_t info) {
    uint8_t bytes[256]; sizeBuf_t message;
    SZ_Init(&message, bytes, sizeof(bytes));
    MSG_WriteLong(&message, -1);
    MSG_WriteString(&message, info);
    CL_ReadPacketMessage(from, &message, message.cursize);
}

/* Like the original LAN list, a game in progress is not joinable, so it is not listed; a player holding a token for
 * it (client/cl_rejoin.c) sees it as a rejoin. A lobby that starts without us leaves the list. */
TEST(client_session, lan_list_shows_running_games_only_as_rejoins) {
    struct client_static old_cls = cls;
    uint32_t old_count = cl_num_lan_servers;
    menuLanGame_t *saved = malloc(sizeof(cl_lan_servers));
    netadr_t a = { .type = NA_IP, .ip = {127, 0, 0, 1}, .port = htons(28100) }, b = a;
    clRejoin_t entry = { .game = "00000000000000aa", .token = "00000000000000bb", .host = "127.0.0.1:28100",
                         .name = "Dave", .map = "Maps\\Test.w3m" };
    PATHSTR old_home;
    T_NOT_NULL(saved); if (!saved) return;
    memcpy(saved, cl_lan_servers, sizeof(cl_lan_servers));
    strlcpy(old_home, FS_HomePath(), sizeof(old_home));
    FS_SetHomeDirectory(Test_TempPath("lan-rejoin-home"));
    CL_RejoinStore(&entry);
    cl_num_lan_servers = 0;
    cls.state = ca_disconnected;
    b.port = htons(28101);
    CL_TestLanInfo(&a, "info\n\\hostname\\Lobby\\mapname\\Test.w3m");
    CL_TestLanInfo(&b, "info\n\\hostname\\Stranger\\mapname\\Test.w3m\\game\\00000000000000cc\\away\\1");
    T_EQ(cl_num_lan_servers, 1); T_STREQ(cl_lan_servers[0].hostname, "Lobby"); T_ASSERT(!cl_lan_servers[0].rejoin);
    CL_TestLanInfo(&a, "info\n\\hostname\\Lobby\\mapname\\Test.w3m\\game\\00000000000000dd\\away\\0");
    T_EQ(cl_num_lan_servers, 0); /* our lobby started without us */
    CL_TestLanInfo(&b, "info\n\\hostname\\Ours\\mapname\\Test.w3m\\game\\00000000000000aa\\away\\1");
    T_EQ(cl_num_lan_servers, 1); T_STREQ(cl_lan_servers[0].hostname, "Ours");
    T_ASSERT(cl_lan_servers[0].rejoin); T_STREQ(cl_lan_servers[0].game, "00000000000000aa");
    FS_SetHomeDirectory(old_home);
    cls = old_cls; cl_num_lan_servers = old_count;
    memcpy(cl_lan_servers, saved, sizeof(cl_lan_servers)); free(saved);
}

/* A running game whose host takes a late observer ("observe", issue #557) is listed to everyone as one to watch, and
 * leaves the list when it stops taking one; a game this player can rejoin stays a rejoin. */
TEST(client_session, lan_list_shows_a_running_game_that_takes_observers) {
    struct client_static old_cls = cls;
    uint32_t old_count = cl_num_lan_servers;
    menuLanGame_t *saved = malloc(sizeof(cl_lan_servers));
    netadr_t a = { .type = NA_IP, .ip = {127, 0, 0, 1}, .port = htons(28102) };
    T_NOT_NULL(saved); if (!saved) return;
    memcpy(saved, cl_lan_servers, sizeof(cl_lan_servers));
    cl_num_lan_servers = 0;
    cls.state = ca_disconnected;
    CL_TestLanInfo(&a, "info\n\\hostname\\Cast\\mapname\\Maps/Test.w3m\\game\\00000000000000ee\\away\\0\\observe\\1");
    T_EQ(cl_num_lan_servers, 1);
    T_ASSERT(cl_lan_servers[0].observe && !cl_lan_servers[0].rejoin);
    T_STREQ(cl_lan_servers[0].game, "00000000000000ee"); T_STREQ(cl_lan_servers[0].mapname, "Maps/Test.w3m");
    CL_TestLanInfo(&a, "info\n\\hostname\\Cast\\mapname\\Maps/Test.w3m\\game\\00000000000000ee\\away\\0");
    T_EQ(cl_num_lan_servers, 0); /* no seat left, or the host's game stopped taking observers */
    cls = old_cls; cl_num_lan_servers = old_count;
    memcpy(cl_lan_servers, saved, sizeof(cl_lan_servers)); free(saved);
}

/* A LAN row keeps its map's whole path (issue #2910): cut at 79 characters it named no map. */
TEST(client_session, lan_list_keeps_a_map_path_of_a_deep_folder) {
    static cstring_t const path = "Maps/epicwar/Tower Defense/A Map With A Rather Long Name For A Folder/AMapWithARatherLongFileName-v1.28.w3x";
    struct client_static old_cls = cls;
    uint32_t old_count = cl_num_lan_servers;
    menuLanGame_t *saved = malloc(sizeof(cl_lan_servers));
    netadr_t a = { .type = NA_IP, .ip = {127, 0, 0, 1}, .port = htons(28102) };
    char info[220];
    T_NOT_NULL(saved); if (!saved) return;
    memcpy(saved, cl_lan_servers, sizeof(cl_lan_servers));
    cl_num_lan_servers = 0;
    cls.state = ca_disconnected;
    snprintf(info, sizeof(info), "info\n\\hostname\\Deep\\mapname\\%s\\host\\hosty", path);
    CL_TestLanInfo(&a, info);
    T_EQ(cl_num_lan_servers, 1);
    T_STREQ(cl_lan_servers[0].mapname, path); T_STREQ(cl_lan_servers[0].host, "hosty");
    cls = old_cls; cl_num_lan_servers = old_count;
    memcpy(cl_lan_servers, saved, sizeof(cl_lan_servers)); free(saved);
}

/* A LAN reply names its host player ("host", issue #730), after whom the game's browser names the game; a reply
 * without the key, from a host before it, names no one. */
TEST(client_session, lan_reply_names_its_host_player) {
    struct client_static old_cls = cls;
    uint32_t old_count = cl_num_lan_servers;
    menuLanGame_t *saved = malloc(sizeof(cl_lan_servers));
    netadr_t a = { .type = NA_IP, .ip = {127, 0, 0, 1}, .port = htons(28120) };
    T_NOT_NULL(saved); if (!saved) return;
    memcpy(saved, cl_lan_servers, sizeof(cl_lan_servers));
    cl_num_lan_servers = 0;
    cls.state = ca_disconnected;
    CL_TestLanInfo(&a, "info\n\\hostname\\Twin Rivers\\mapname\\Test.w3m\\host\\hosty");
    T_EQ(cl_num_lan_servers, 1); T_STREQ(cl_lan_servers[0].host, "hosty");
    T_STREQ(cl_lan_servers[0].hostname, "Twin Rivers");
    CL_TestLanInfo(&a, "info\n\\hostname\\Twin Rivers\\mapname\\Test.w3m");
    T_EQ(cl_num_lan_servers, 1); T_STREQ(cl_lan_servers[0].host, "");
    cls = old_cls; cl_num_lan_servers = old_count;
    memcpy(cl_lan_servers, saved, sizeof(cl_lan_servers)); free(saved);
}

/* Periodic LAN refreshes keep answering hosts, tolerate up to CL_LAN_MAX_MISSED missed replies (packet loss),
 * reset the miss counter when a host replies again, and drop a silent host once it misses too many in a row. */
TEST(client_session, lan_refresh_expires_silent_hosts_after_missed_probes) {
    struct client_static old_cls = cls;
    uint32_t old_count = cl_num_lan_servers;
    menuLanGame_t *saved = malloc(sizeof(cl_lan_servers));
    uint8_t saved_missed[CL_MAX_LAN_SERVERS];
    netadr_t a = { .type = NA_IP, .ip = {127, 0, 0, 1}, .port = htons(28110) }, b = a;
    T_NOT_NULL(saved); if (!saved) return;
    memcpy(saved, cl_lan_servers, sizeof(cl_lan_servers));
    memcpy(saved_missed, cl_lan_missed, sizeof(saved_missed));
    memset(cl_lan_servers, 0, sizeof(cl_lan_servers));
    memset(cl_lan_missed, 0, sizeof(cl_lan_missed));
    cl_num_lan_servers = 0;
    cls.state = ca_disconnected;
    b.port = htons(28111);

    CL_TestLanInfo(&a, "info\n\\hostname\\Steady\\mapname\\Test.w3m");
    CL_TestLanInfo(&b, "info\n\\hostname\\Flaky\\mapname\\Test.w3m");
    T_EQ(cl_num_lan_servers, 2u);

    /* Two missed probes do not drop Flaky, and a reply on the next probe resets its counter. */
    FOR_LOOP(i, CL_LAN_MAX_MISSED - 1) {
        CL_LANExpireServers();
        CL_TestLanInfo(&a, "info\n\\hostname\\Steady\\mapname\\Test.w3m");
    }
    T_EQ(cl_num_lan_servers, 2u);
    CL_TestLanInfo(&b, "info\n\\hostname\\Flaky\\mapname\\Test.w3m");
    T_EQ(cl_lan_missed[1], 0u);

    /* Now Flaky goes silent: it survives CL_LAN_MAX_MISSED probes, then drops on the next refresh while Steady stays. */
    FOR_LOOP(i, CL_LAN_MAX_MISSED) {
        CL_LANExpireServers();
        CL_TestLanInfo(&a, "info\n\\hostname\\Steady\\mapname\\Test.w3m");
        T_EQ(cl_num_lan_servers, 2u);
    }
    CL_LANExpireServers();
    T_EQ(cl_num_lan_servers, 1u);
    T_STREQ(cl_lan_servers[0].hostname, "Steady");

    cls = old_cls; cl_num_lan_servers = old_count;
    memcpy(cl_lan_servers, saved, sizeof(cl_lan_servers));
    memcpy(cl_lan_missed, saved_missed, sizeof(cl_lan_missed));
    free(saved);
}

/* Multi-homed hosts answer broadcast probes from several IPv4 interfaces; deduplicating by \session\ (or \game\)
 * keeps one row per hosted instance, avoids address flapping, upgrades from 169.254.* link-local, fails over when
 * the first IP goes silent, and evicts the lobby row when a running-game reply arrives on another interface (#2780). */
TEST(client_session, lan_list_deduplicates_multi_interface_replies_by_session_and_game) {
    struct client_static old_cls = cls;
    uint32_t old_count = cl_num_lan_servers;
    menuLanGame_t *saved = malloc(sizeof(cl_lan_servers));
    uint8_t saved_missed[CL_MAX_LAN_SERVERS];
    char saved_sessions[CL_MAX_LAN_SERVERS][17];
    uint32_t saved_seen[CL_MAX_LAN_SERVERS];
    netadr_t lan_a = { .type = NA_IP, .ip = { 192, 168, 1, 10 }, .port = htons(27910) };
    netadr_t vpn_a = { .type = NA_IP, .ip = { 10, 8, 0, 2 }, .port = htons(27910) };
    netadr_t docker_a = { .type = NA_IP, .ip = { 172, 17, 0, 1 }, .port = htons(27910) };
    netadr_t linklocal = { .type = NA_IP, .ip = { 169, 254, 1, 5 }, .port = htons(27910) };
    netadr_t lan_b = { .type = NA_IP, .ip = { 192, 168, 1, 20 }, .port = htons(27910) };
    T_NOT_NULL(saved); if (!saved) return;
    memcpy(saved, cl_lan_servers, sizeof(cl_lan_servers));
    memcpy(saved_missed, cl_lan_missed, sizeof(saved_missed));
    memcpy(saved_sessions, cl_lan_sessions, sizeof(saved_sessions));
    memcpy(saved_seen, cl_lan_seen, sizeof(saved_seen));
    CL_LANClearServers();
    cls.state = ca_disconnected;

    /* Same lobby replying from Ethernet and VPN deduplicates to one row and keeps the primary IP stable. */
    CL_TestLanInfo(&lan_a, "info\n\\hostname\\HostA\\mapname\\Test.w3m\\session\\0000000000000101");
    CL_TestLanInfo(&vpn_a, "info\n\\hostname\\HostA\\mapname\\Test.w3m\\session\\0000000000000101");
    T_EQ(cl_num_lan_servers, 1u);
    T_STREQ(cl_lan_servers[0].address, "192.168.1.10:27910");

    /* Link-local (169.254.*) upgrades to a routable LAN IP for the same session. */
    CL_TestLanInfo(&linklocal, "info\n\\hostname\\HostB\\mapname\\Test.w3m\\session\\0000000000000202");
    CL_TestLanInfo(&lan_b, "info\n\\hostname\\HostB\\mapname\\Test.w3m\\session\\0000000000000202");
    T_EQ(cl_num_lan_servers, 2u);
    T_STREQ(cl_lan_servers[1].address, "192.168.1.20:27910");

    /* If Ethernet misses a probe while VPN still answers, the row fails over to the live VPN IP. */
    CL_LANExpireServers();
    CL_TestLanInfo(&vpn_a, "info\n\\hostname\\HostA\\mapname\\Test.w3m\\session\\0000000000000101");
    T_EQ(cl_num_lan_servers, 2u);
    T_STREQ(cl_lan_servers[0].address, "10.8.0.2:27910");
    T_EQ(cl_lan_missed[0], 0u);

    /* HostA starts the game and a non-joinable reply arrives from a third interface: HostA leaves immediately. */
    CL_TestLanInfo(&docker_a, "info\n\\hostname\\HostA\\mapname\\Test.w3m\\session\\0000000000000101\\game\\0000000000000999\\away\\0");
    T_EQ(cl_num_lan_servers, 1u);
    T_STREQ(cl_lan_servers[0].hostname, "HostB");

    /* Observable running game without \session\ still deduplicates across interfaces by \game\. */
    CL_TestLanInfo(&lan_a, "info\n\\hostname\\Cast\\mapname\\Test.w3m\\game\\0000000000000888\\away\\0\\observe\\1");
    CL_TestLanInfo(&vpn_a, "info\n\\hostname\\Cast\\mapname\\Test.w3m\\game\\0000000000000888\\away\\0\\observe\\1");
    T_EQ(cl_num_lan_servers, 2u);
    T_STREQ(cl_lan_servers[1].address, "192.168.1.10:27910");

    cls = old_cls; cl_num_lan_servers = old_count;
    memcpy(cl_lan_servers, saved, sizeof(cl_lan_servers));
    memcpy(cl_lan_missed, saved_missed, sizeof(cl_lan_missed));
    memcpy(cl_lan_sessions, saved_sessions, sizeof(cl_lan_sessions));
    memcpy(cl_lan_seen, saved_seen, sizeof(cl_lan_seen));
    free(saved);
}

/* Stale LAN entries clear when game_port changes, when entering a map, or when elapsed time exceeds the expiry
 * window while the browser was closed (#2780). */
TEST(client_session, lan_list_clears_stale_entries_on_port_change_map_load_and_elapsed_time) {
    struct client_state *old_cl = MemAlloc(sizeof(cl));
    struct client_static old_cls = cls;
    uint32_t const old_realtime = cl_realtime;
    uint32_t old_count = cl_num_lan_servers;
    unsigned short const old_port = cl_lan_port;
    menuLanGame_t *saved = malloc(sizeof(cl_lan_servers));
    uint8_t saved_missed[CL_MAX_LAN_SERVERS];
    char saved_sessions[CL_MAX_LAN_SERVERS][17];
    uint32_t saved_seen[CL_MAX_LAN_SERVERS];
    clMenuLife_t const old_life = cl_menu_life;
    PATHSTR old_map;
    netadr_t a = { .type = NA_IP, .ip = { 192, 168, 1, 30 }, .port = htons(27910) };
    T_NOT_NULL(saved); if (!saved) { MemFree(old_cl); return; }
    memcpy(old_cl, &cl, sizeof(cl)); memset(&cl, 0, sizeof(cl));
    snprintf(old_map, sizeof(old_map), "%s", Cvar_String("map", ""));
    memcpy(saved, cl_lan_servers, sizeof(cl_lan_servers));
    memcpy(saved_missed, cl_lan_missed, sizeof(cl_lan_missed));
    memcpy(saved_sessions, cl_lan_sessions, sizeof(saved_sessions));
    memcpy(saved_seen, cl_lan_seen, sizeof(saved_seen));
    CL_LANClearServers();
    cl_lan_port = 0;
    cl_menu_life = CL_MENU_UNLOADED;
    cls.state = ca_disconnected;

    /* Stale timestamp expiry: returning after a long gap drops old entries on the first refresh. */
    cl_realtime = 1000;
    CL_TestLanInfo(&a, "info\n\\hostname\\OldHost\\mapname\\Test.w3m");
    T_EQ(cl_num_lan_servers, 1u);
    cl_realtime = 1000 + CL_LAN_STALE_MSEC + 1;
    CL_LANExpireServers();
    T_EQ(cl_num_lan_servers, 0u);

    /* Loading a map clears the pre-match LAN browser cache. */
    CL_TestLanInfo(&a, "info\n\\hostname\\PreMatch\\mapname\\Test.w3m");
    T_EQ(cl_num_lan_servers, 1u);
    CL_BeginLoadingMap("Maps\\Test.w3m");
    T_EQ(cl_num_lan_servers, 0u);

    /* Changing game_port clears entries discovered on the previous port. */
    cls.state = ca_disconnected;
    Cvar_Set("game_port", "27910");
    CL_LANRefreshServers();
    CL_TestLanInfo(&a, "info\n\\hostname\\OldPort\\mapname\\Test.w3m");
    T_EQ(cl_num_lan_servers, 1u);
    Cvar_Set("game_port", "27911");
    CL_LANRefreshServers();
    T_EQ(cl_num_lan_servers, 0u);

    NET_Config(false);
    Cvar_Set("game_port", ""); Cvar_Set("map", old_map);
    cl_menu_life = old_life; cl_realtime = old_realtime; cl_lan_port = old_port;
    cls = old_cls; cl_num_lan_servers = old_count;
    memcpy(cl_lan_servers, saved, sizeof(cl_lan_servers));
    memcpy(cl_lan_missed, saved_missed, sizeof(cl_lan_missed));
    memcpy(cl_lan_sessions, saved_sessions, sizeof(saved_sessions));
    memcpy(cl_lan_seen, saved_seen, sizeof(saved_seen));
    free(saved);
    memcpy(&cl, old_cl, sizeof(cl)); MemFree(old_cl);
}

/* A refused rejoin ends the connect at once and keeps the host's reason for the menu; a reject for another attempt,
 * or from another host, is ignored. */
TEST(client_session, rejoin_refusal_disconnects_with_the_hosts_reason) {
    struct client_state *old_cl = MemAlloc(sizeof(cl));
    struct client_static old_cls = cls;
    uint32_t const old_attempt = cl_connect_attempt;
    void (*old_register_map)(cstring_t) = re.RegisterMap;
    netadr_t host = { .type = NA_IP, .ip = {127, 0, 0, 1}, .port = htons(28102) }, other = host;
    uint8_t bytes[256]; sizeBuf_t msg;
    memcpy(old_cl, &cl, sizeof(cl)); memset(&cl, 0, sizeof(cl));
    re.RegisterMap = CL_TestRegisterMap;
    other.port = htons(28103);
    SZ_Init(&cls.netchan.message, cls.netchan.message_buf, MAX_MSGLEN);
    cls.netchan.remote_address = host; cls.state = ca_connecting; cl_connect_attempt = 42;
    Cvar_Set("cl_reject_reason", "");
    SZ_Init(&msg, bytes, sizeof(bytes)); MSG_WriteLong(&msg, -1);
    MSG_WriteString(&msg, "client_reject " BZ_XSTR(BZ_PROTOCOL_VERSION) " 41\nnot this attempt");
    CL_ConnectionlessPacket(&host, &msg);
    T_EQ(cls.state, ca_connecting);
    SZ_Init(&msg, bytes, sizeof(bytes)); MSG_WriteLong(&msg, -1);
    MSG_WriteString(&msg, "client_reject " BZ_XSTR(BZ_PROTOCOL_VERSION) " 42\nThis game has ended.");
    CL_ConnectionlessPacket(&other, &msg);
    T_EQ(cls.state, ca_connecting);
    CL_ConnectionlessPacket(&host, &msg);
    T_EQ(cls.state, ca_disconnected);
    T_STREQ(Cvar_String("cl_reject_reason", ""), "This game has ended.");
    Cvar_Set("cl_reject_reason", "");
    re.RegisterMap = old_register_map; cl_connect_attempt = old_attempt;
    memcpy(&cl, old_cl, sizeof(cl)); MemFree(old_cl); cls = old_cls;
}

/* A connection lost mid-game offers the game on the disconnect notice ("cl_rejoin_game") while rejoin.txt holds its
 * token, and "rejoin" (the notice's Rejoin) connects to its host with the token. A LAN rejoin that times out offers
 * it again; the host's own disconnect offers nothing, and "rejoin" with nothing offered says so (#1237). */
TEST(client_session, a_lost_game_is_offered_and_rejoin_reconnects_with_its_token) {
    struct client_state *old_cl = MemAlloc(sizeof(cl));
    struct client_static const old_cls = cls;
    uint32_t const old_realtime = cl_realtime, old_packet = cl_last_packet_time;
    void (*old_register_map)(cstring_t) = re.RegisterMap;
    clRejoin_t const entry = { .game = "00000000000000c1", .token = "00000000000000c2", .host = "127.0.0.1:28104",
                               .name = "Cid", .map = "Maps\\Download\\Lost.w3x" };
    netadr_t host;
    PATHSTR old_home;
    char info[256];
    uint8_t bytes[256]; sizeBuf_t msg;

    memcpy(old_cl, &cl, sizeof(cl)); memset(&cl, 0, sizeof(cl));
    re.RegisterMap = CL_TestRegisterMap;
    strlcpy(old_home, FS_HomePath(), sizeof(old_home));
    FS_SetHomeDirectory(Test_TempPath("rejoin-offer-home"));
    T_ASSERT(NET_StringToAdr(entry.host, PORT_SERVER, &host));
    Cvar_Set("cl_reject_reason", "");
    FOR_LOOP(round, 2) { /* round 0: the guest's link times out; round 1: the host ends the game (svc_disconnect) */
        CL_RejoinSelect(NULL); /* the ordinary join that started this session */
        SZ_Init(&cls.netchan.message, cls.netchan.message_buf, MAX_MSGLEN);
        cls.netchan.remote_address = host; cls.state = ca_active;
        strlcpy(cl.configstrings[CS_WORLD], entry.map, sizeof(cl.configstrings[CS_WORLD]));
        SZ_Init(&msg, bytes, sizeof(bytes)); /* svc_rejoin, as the host sends it when the player begins */
        MSG_WriteString(&msg, entry.game); MSG_WriteString(&msg, entry.token); MSG_WriteString(&msg, entry.name);
        CL_ParseRejoin(&msg);
        cl_last_packet_time = cl_realtime = 1000;
        if (round) CL_Disconnect("Server disconnected.", true);
        else cl_realtime += CL_TIMEOUT_MSEC + 1, CL_CheckTimeout();
        T_EQ(cls.state, ca_disconnected);
        T_STREQ(Cvar_String("cl_rejoin_game", ""), round ? "" : entry.game);
    }
    Cvar_Set("cl_rejoin_game", entry.game);
    CL_Rejoin_f();
    T_EQ(cls.state, ca_connecting);
    T_ASSERT(NET_CompareAdr(&cls.netchan.remote_address, &host));
    T_STREQ(Cvar_String("connect", ""), entry.host);
    CL_RejoinUserinfo("Renamed", info, sizeof(info));
    T_STREQ(info, "\\name\\Cid\\game\\00000000000000c1\\rejoin\\00000000000000c2");
    T_STREQ(Cvar_String("cl_rejoin_game", ""), ""); /* offered once */
    cl_realtime += CL_TIMEOUT_MSEC + 1; CL_ResendConnect(); /* nobody answered: the LAN token stays, offered again */
    T_EQ(cls.state, ca_disconnected);
    T_STREQ(Cvar_String("cl_rejoin_game", ""), entry.game);

    Cvar_Set("cl_rejoin_game", "");
    CL_Rejoin_f();
    T_EQ(cls.state, ca_disconnected);
    T_STREQ(Cvar_String("cl_reject_reason", ""), "The game cannot be rejoined now.");

    Cvar_Set("cl_reject_reason", "");
    CL_RejoinSelect(NULL);
    NET_Config(false);
    FS_SetHomeDirectory(old_home);
    cl_realtime = old_realtime; cl_last_packet_time = old_packet; re.RegisterMap = old_register_map;
    memcpy(&cl, old_cl, sizeof(cl)); MemFree(old_cl); cls = old_cls;
}

/* The Internet list offers the newest kept Internet game as a rejoin row after the service's rooms, and Join on it
 * rejoins. Its host's refusal over EOS (attempt 0: an EOS connect carries none) ends the connect with the reason and
 * forgets the game, so the row goes. */
/* An out-of-band "info" answer from host through the client's real packet entry, while disconnected. */
static void CL_TestOnlineInfo(cstring_t host, cstring_t info) {
    netadr_t from;
    uint8_t bytes[512]; sizeBuf_t msg;
    SZ_Init(&msg, bytes, sizeof(bytes)); MSG_WriteLong(&msg, -1); MSG_WriteString(&msg, info);
    T_ASSERT(NET_StringToAdr(host, 0, &from));
    cls.state = ca_disconnected;
    CL_ReadPacketMessage(&from, &msg, msg.cursize);
}

/* The Internet list asks the kept game's host ("info" over P2P, Online_Probe) and lists the rejoin row only while
 * the answer names that game, with the answer's game name, host and players. An answer naming another game, one
 * from another host, or none (a game that ended, a slot given up) leaves it out; each search asks again (#1236). */
TEST(client_session, internet_rejoin_row_is_listed_only_while_its_host_runs_the_game) {
    struct client_static const old_cls = cls;
    clRejoin_t entry = { .game = "00000000000000f1", .token = "00000000000000f2", .name = "Fay",
                         .host = "eos:0002ffffffffffffffffffffffffffff", .map = "Maps\\Download\\Frenzy.w3x" };
    PATHSTR old_home;
    menuLanGame_t row;

    strlcpy(old_home, FS_HomePath(), sizeof(old_home));
    FS_SetHomeDirectory(Test_TempPath("online-rejoin-live-home"));
    T_ASSERT(NET_StringToAdr("eos:0002eeeeeeeeeeeeeeeeeeeeeeeeeeee", 0, &cls.netchan.remote_address)); /* a past host */
    CL_RejoinStore(&entry);
    cl_online_answered = false; /* no search asked before this one */
    CL_OnlineRefresh(false, false);
    T_EQ(CL_OnlineNumGames(), Online_NumGames()); /* not before the host answers */
    CL_TestOnlineInfo("eos:0002eeeeeeeeeeeeeeeeeeeeeeeeeeee", "info\n\\hostname\\Other\\game\\00000000000000f1");
    T_EQ(CL_OnlineNumGames(), Online_NumGames());
    CL_TestOnlineInfo(entry.host, "info\n\\hostname\\Frenzy\\game\\00000000000000a9"); /* another game of that host */
    T_EQ(CL_OnlineNumGames(), Online_NumGames());
    CL_TestOnlineInfo(entry.host, "info\n\\hostname\\Footmen Frenzy\\host\\Ann\\players\\3\\slots\\8"
                                  "\\game\\00000000000000f1\\away\\1");
    T_EQ(CL_OnlineNumGames(), Online_NumGames() + 1);
    T_ASSERT(CL_OnlineGame(Online_NumGames(), &row));
    T_ASSERT(row.rejoin); T_STREQ(row.address, entry.host); T_STREQ(row.game, entry.game);
    T_STREQ(row.hostname, "Footmen Frenzy"); T_STREQ(row.host, "Ann"); T_EQ(row.players, 3); T_EQ(row.slots, 8);
    T_STREQ(row.mapname, entry.map); T_EQ(row.map, MENU_GAME_MAP_MISSING);
    CL_TestOnlineInfo(entry.host, "info\n\\hostname\\Footmen Frenzy\\players\\3\\slots\\8"); /* back in a lobby */
    T_EQ(CL_OnlineNumGames(), Online_NumGames());
    CL_TestOnlineInfo(entry.host, "info\n\\hostname\\Footmen Frenzy\\game\\00000000000000f1");
    CL_OnlineRefresh(false, false); /* the next search keeps the row while it asks again */
    T_EQ(CL_OnlineNumGames(), Online_NumGames() + 1);
    CL_OnlineRefresh(false, false); /* that question went unanswered: the game ended or holds this player no more */
    T_EQ(CL_OnlineNumGames(), Online_NumGames());

    FS_SetHomeDirectory(old_home);
    CL_OnlineRefresh(false, false);
    cls = old_cls;
}

TEST(client_session, internet_list_offers_a_rejoin_and_a_refusal_forgets_it) {
    struct client_state *old_cl = MemAlloc(sizeof(cl));
    struct client_static old_cls = cls;
    uint32_t const old_attempt = cl_connect_attempt;
    void (*old_register_map)(cstring_t) = re.RegisterMap;
    clRejoin_t entry = { .game = "00000000000000e1", .token = "00000000000000e2", .name = "Eve",
                         .host = "eos:0002dddddddddddddddddddddddddddd", .map = "Maps\\Download\\Rejoin.w3x" };
    PATHSTR old_home;
    menuLanGame_t row;
    uint8_t bytes[256]; sizeBuf_t msg;

    memcpy(old_cl, &cl, sizeof(cl)); memset(&cl, 0, sizeof(cl));
    re.RegisterMap = CL_TestRegisterMap;
    strlcpy(old_home, FS_HomePath(), sizeof(old_home));
    FS_SetHomeDirectory(Test_TempPath("online-rejoin-home"));
    CL_RejoinStore(&entry);
    CL_OnlineRefresh(false, false);
    CL_TestOnlineInfo(entry.host, "info\n\\hostname\\Rejoin\\game\\00000000000000e1"); /* its host still runs it */
    T_EQ(CL_OnlineNumGames(), Online_NumGames() + 1);
    T_ASSERT(CL_OnlineGame(Online_NumGames(), &row));
    T_ASSERT(row.rejoin); T_STREQ(row.address, entry.host); T_STREQ(row.game, entry.game);
    T_STREQ(row.mapname, entry.map); T_EQ(row.map, MENU_GAME_MAP_MISSING); /* it downloads on rejoining */

    /* as Join's rejoin leaves the connect when the transport has a room for it (this build has no EOS) */
    CL_RejoinSelect(&entry);
    SZ_Init(&cls.netchan.message, cls.netchan.message_buf, MAX_MSGLEN);
    T_ASSERT(NET_StringToAdr(entry.host, 0, &cls.netchan.remote_address));
    cls.state = ca_connecting; cl_connect_attempt = 42;
    SZ_Init(&msg, bytes, sizeof(bytes)); MSG_WriteLong(&msg, -1);
    MSG_WriteString(&msg, "client_reject " BZ_XSTR(BZ_PROTOCOL_VERSION) " 0\nThis game has ended.");
    CL_ConnectionlessPacket(&cls.netchan.remote_address, &msg);
    T_EQ(cls.state, ca_disconnected);
    T_STREQ(Cvar_String("cl_reject_reason", ""), "This game has ended.");
    T_ASSERT(!CL_RejoinFind(entry.game, NULL));
    CL_OnlineRefresh(false, false);
    T_EQ(CL_OnlineNumGames(), Online_NumGames());

    Cvar_Set("cl_reject_reason", "");
    CL_RejoinSelect(NULL);
    FS_SetHomeDirectory(old_home);
    CL_OnlineRefresh(false, false);
    re.RegisterMap = old_register_map; cl_connect_attempt = old_attempt;
    memcpy(&cl, old_cl, sizeof(cl)); MemFree(old_cl); cls = old_cls;
}

/* A room the service lists for observers (issue #1260): its row names the running game, Join on it remembers that
 * game, and the connect to the room's host asks to watch it, with no token and through the room (Online_Rejoin is
 * for a token). Join on any other room forgets it, and that connect asks for nothing. */
TEST(client_session, internet_observe_row_connects_to_watch_its_game) {
    struct client_static const old_cls = cls;
    onlineGame_t const room = { .address = "eos:0002cccccccccccccccccccccccccccc", .hostname = "Twisted Meadows",
                                .mapname = "Maps\\(2)TwistedMeadows.w3x", .players = 2, .slots = 2,
                                .game = "0000000000000e0b", .observe = 1 };
    menuLanGame_t row = { 0 };
    char info[256];
    netadr_t host;

    CL_OnlineCopy(&room, &row);
    T_ASSERT(row.observe); T_STREQ(row.game, room.game); T_ASSERT(!row.rejoin);
    T_ASSERT(NET_StringToAdr(room.address, 0, &host));
    CL_OnlineWatchSelect(&row);
    T_STREQ(cl_online_watch.game, room.game);
    T_STREQ(cl_online_watch.host, room.address);
    T_STREQ(cl_online_watch.map, room.mapname);
    CL_OnlineConnect(&host); /* this build has no EOS room, so no packet leaves; the request is what it would send */
    T_STREQ(Cvar_String("connect", ""), room.address);
    CL_RejoinUserinfo("Caster", info, sizeof(info));
    T_STREQ(info, "\\name\\Caster\\game\\0000000000000e0b\\observe\\1");
    CL_OnlineConnect(&host); /* a later room's connect: the watch was used up */
    CL_RejoinUserinfo("Caster", info, sizeof(info));
    T_STREQ(info, "\\name\\Caster");
    CL_OnlineCopy(&(onlineGame_t){ .address = "eos:0002dd", .game = "0000000000000e0b" }, &row); /* no observe */
    T_ASSERT(!row.observe); T_STREQ(row.game, "");
    CL_OnlineWatchSelect(&row);
    CL_OnlineConnect(&host);
    CL_RejoinUserinfo("Caster", info, sizeof(info));
    T_STREQ(info, "\\name\\Caster");

    CL_RejoinSelect(NULL); Cvar_Set("connect", "");
    cls = old_cls;
}

/* A rejoin whose map is not here asks for it (getmap) before it asks for the game; "new" follows the download. With
 * the map here, it asks for the game at once, like an ordinary join. */
TEST(client_session, rejoin_without_the_map_downloads_it_before_new) {
    struct client_state *old_cl = MemAlloc(sizeof(cl));
    struct client_static old_cls = cls;
    clRejoin_t entry = { .game = "00000000000000aa", .token = "00000000000000bb", .name = "Eve",
                         .map = "Maps\\Download\\NotHere.w3x" };
    memcpy(old_cl, &cl, sizeof(cl)); memset(&cl, 0, sizeof(cl));
    SZ_Init(&cls.netchan.message, cls.netchan.message_buf, MAX_MSGLEN);
    cls.netchan.remote_address = (netadr_t){ .type = NA_IP, .ip = {127, 0, 0, 1}, .port = htons(28104) };
    cls.state = ca_connected;
    NET_ConfigSource(NS_CLIENT, true);
    CL_RejoinSelect(&entry);
    sizeBuf_t *msg = Netchan_Reliable(&cls.netchan); /* over UDP "new" is resent until the host has it (#2997) */
    SZ_Clear(msg);
    CL_RejoinSignon();
    T_EQ(msg->cursize, 0); T_EQ(cls.netchan.message.cursize, 0); /* no "new" yet: the map comes first */
    CL_RejoinMapReady();
    msg->readcount = 0;
    T_EQ(MSG_ReadByte(msg), clc_stringcmd);
    T_STREQ(MSG_ReadString2(msg), "new");
    SZ_Clear(msg);
    CL_RejoinMapReady(); /* once */
    T_EQ(msg->cursize, 0);
    CL_MapTransferReset();
    CL_RejoinSelect(NULL);
    CL_RejoinSignon();
    msg->readcount = 0;
    T_EQ(MSG_ReadByte(msg), clc_stringcmd);
    T_STREQ(MSG_ReadString2(msg), "new");
    NET_ConfigSource(NS_CLIENT, false);
    memcpy(&cl, old_cl, sizeof(cl)); MemFree(old_cl); cls = old_cls;
}
#endif

/* Read all available server packets from the network buffer and dispatch each
 * message type to the appropriate CL_Parse* handler in cl_parse.c. */
void CL_ReadPackets(void) {
    static uint8_t net_message_buffer[MAX_MSGLEN];
    static sizeBuf_t net_message = {
        .data = net_message_buffer,
        .maxsize = MAX_MSGLEN,
        .cursize = 0,
        .readcount = 0,
    };
    netadr_t from;
    int r;

    while ((r = NET_GetLoopPacket(NS_CLIENT, &from, &net_message)) != 0) {
        CL_ReadPacketMessage(&from, &net_message, r);
    }
    while ((r = NET_GetPacket(NS_CLIENT, &from, &net_message)) != 0) {
        CL_ReadPacketMessage(&from, &net_message, r);
    }
}

/* A synchronous listen-server load may pump presentation packets and native
 * window events, but never commands or game frames.  SDL_PumpEvents services
 * the platform window manager without consuming queued gameplay input. */
void CL_LoadingFrame(void) {
    static uint32_t last_pump;
    uint32_t now;

    if (!scr_initialized || Cvar_Integer("dedicated", 0)) return;
    now = SDL_GetTicks();
    if (!last_pump || now - last_pump >= CL_LOADING_PUMP_MSEC) {
        SDL_PumpEvents();
        last_pump = now;
    }
    CL_ReadPackets();
}

void CL_SendCmd(void) {
    if (cls.state == ca_disconnected || cls.state == ca_connecting) {
        return;
    }
    if (CL_ReplayActive()) { /* watching is read-only: what the client would tell a server goes nowhere */
        SZ_Clear(&cls.netchan.message);
        SZ_Clear(Netchan_Reliable(&cls.netchan));
        return;
    }
    Netchan_Transmit(NS_CLIENT, &cls.netchan);
}

/* A host loading the map, and a saved game after it, sends nothing until it is done: on a busy or slow machine that
 * passed 10 s and every guest left the starting game (#883). On the loading plaque a guest waits as the plaque does.
 * A server of the client's own cannot be gone while it runs. Its silence is this process standing still, as when the
 * computer hangs, and the client's next frame comes before the server's: a host and a single player lost their game. */
static bool CL_HostTimedOut(void) {
    uint32_t const limit = cls.disable_screen ? CL_LOADING_TIMEOUT_MSEC : CL_TIMEOUT_MSEC;
    return cls.state >= ca_connected && !cl_replay.active && cl_last_packet_time && cl_realtime - cl_last_packet_time > limit &&
           !(cls.netchan.remote_address.type == NA_LOOPBACK && SV_IsActive());
}

static void CL_CheckTimeout(void) {
    if (CL_HostTimedOut()) CL_RejoinOffer(), CL_Disconnect("Connection to host timed out.", true);
}

#ifdef BZ_TESTS
TEST(client_session, a_loading_guest_waits_for_a_host_still_loading) {
    struct client_static old_cls = cls;
    uint32_t old_time = cl_last_packet_time, old_real = cl_realtime;
    cls.state = ca_connected, cls.disable_screen = 1, cl_last_packet_time = 1000;
    cl_realtime = cl_last_packet_time + CL_TIMEOUT_MSEC + 5000; /* the host is still loading a save */
    T_ASSERT(!CL_HostTimedOut());
    cl_realtime = cl_last_packet_time + CL_LOADING_TIMEOUT_MSEC + 1;
    T_ASSERT(CL_HostTimedOut());
    cls.state = ca_active, cls.disable_screen = 0; /* in the game, 10 s of silence still ends it */
    cl_realtime = cl_last_packet_time + CL_TIMEOUT_MSEC + 1;
    T_ASSERT(CL_HostTimedOut());
    cl_replay.active = true; /* a recording has no host: the last game's silence does not end it */
    T_ASSERT(!CL_HostTimedOut());
    cl_replay.active = false;
    cl_realtime = cl_last_packet_time + CL_TIMEOUT_MSEC;
    T_ASSERT(!CL_HostTimedOut());
    cls = old_cls, cl_last_packet_time = old_time, cl_realtime = old_real;
}
#include "cl_packet_sender_test.inc"
#endif

/* Set up the netchan to point at a remote server and send an initial
 * connection request.  The server will respond with an out-of-band
 * "client_connect" packet which triggers CL_ConnectionlessPacket(). */
static void CL_SanitizeUserinfoValue(cstring_t in, string_t out, uint32_t out_size) {
    uint32_t write = 0;

    if (!out || out_size == 0) {
        return;
    }
    out[0] = '\0';
    if (!in) {
        return;
    }
    for (; *in && write + 1 < out_size; in++) {
        unsigned char c = (unsigned char)*in;

        if (c == '\\' || c == '\n' || c == '\r') {
            c = ' ';
        }
        if (c < 32) {
            continue;
        }
        out[write++] = (char)c;
    }
    out[write] = '\0';
}

static void CL_SendConnectRequest(netadr_t address) {
    UINAME name;
    char userinfo[256];
    CL_SanitizeUserinfoValue(Cvar_String("name", "Player"), name, sizeof(name));
    CL_RejoinUserinfo(name[0] ? name : "Player", userinfo, sizeof(userinfo));
    if (address.type == NA_IP)
        Netchan_OutOfBandPrint(NS_CLIENT, address, "connect %d %u\n%s", BZ_PROTOCOL_VERSION, cl_connect_attempt, userinfo);
    else
        Netchan_OutOfBandPrint(NS_CLIENT, address, "connect %d\n%s", BZ_PROTOCOL_VERSION, userinfo);
}

/* A connect request is one datagram. Over UDP and EOS it is sent again every second until the host answers: a lost
 * request used to leave a LAN guest connecting for good, and a host ignores a request from an address it dropped less
 * than BZ_CLIENT_ZOMBIE_MSEC ago (a guest rejoining right after leaving). Loopback cannot lose it. */
static void CL_ResendConnect(void) {
    if (cls.state != ca_connecting || cls.netchan.remote_address.type == NA_LOOPBACK) return;
    if (cl_realtime - cl_connect_started > CL_TIMEOUT_MSEC) {
        CL_RejoinFailed(), CL_RejoinOffer(); /* a LAN rejoin nobody answered keeps its token: Rejoin tries again */
        CL_Disconnect(cls.netchan.remote_address.type == NA_EOS ? "Internet host connection timed out." : "Connection to host timed out.", true);
    } else if (cl_realtime - cl_connect_retry >= 1000) {
        cl_connect_retry = cl_realtime;
        CL_SendConnectRequest(cls.netchan.remote_address);
    }
}

/* Connect to a host; rejoin names the running game this player takes its slot back in (NULL: an ordinary join). False,
 * logged, when the connect could not start. */
static bool CL_ConnectRejoin(cstring_t host, unsigned short port, clRejoin_t const *rejoin) {
    netadr_t adr;

    CL_RejoinSelect(rejoin);
    if (!NET_StringToAdr(host, port, &adr)) {
        fprintf(stderr, "CL_Connect: bad server address \"%s\"\n", host);
        return false;
    }
    // Loopback (localhost) needs no UDP socket — packets go through the
    // in-memory ring buffer.  Only open the socket for remote addresses.
    /* An Internet rejoin reaches its host without a room: the room went private when the game started. A watcher
     * (no token) reaches it through the room it joined (issue #1260). */
    if (adr.type == NA_EOS && !(rejoin && rejoin->token[0] ? Online_Rejoin(&adr) : Online_Ready() && Online_InLobby())) {
        fprintf(stderr, "CL_Connect: %s\n", rejoin && rejoin->token[0] ? "cannot rejoin the Internet game now" : "join an Internet room before connecting to its host");
        return false;
    }
    if (adr.type == NA_IP || adr.type == NA_BROADCAST) {
        NET_ConfigSource(NS_CLIENT, true);
        if (!NET_IsConfigured(NS_CLIENT)) {
            fprintf(stderr, "CL_Connect: client UDP socket is closed, cannot connect\n");
            return false;
        }
    }
    /* Joining a remote server ends any active local server so it cannot linger as a zombie host (#2780). */
    if (adr.type != NA_LOOPBACK && SV_IsActive()) SV_Shutdown();
    cls.netchan.remote_address = adr;
    SZ_Init(&cls.netchan.message, cls.netchan.message_buf, MAX_MSGLEN);
    Netchan_Reset(&cls.netchan);
    CL_ResetFrameHistory();
    Cbuf_CopyToDefer();
    cls.state = ca_connecting;
    // Send an out-of-band "connect" request; the server will register this
    // client slot and reply with "client_connect".
    cl_connect_started = cl_connect_retry = cl_realtime;
    uint32_t const attempt = (uint32_t)SDL_GetPerformanceCounter();
    cl_connect_attempt = attempt ? attempt : 1;
    CL_SendConnectRequest(adr);
    if (adr.type == NA_LOOPBACK)
        fprintf(stderr, "CL_Connect: connecting to local server via loopback\n");
    else
        fprintf(stderr, "CL_Connect: %s %s\n", !rejoin ? "connecting to" : rejoin->token[0] ? "rejoining the game at" :
                "joining the game to watch it at", NET_AdrToString(&adr));
    return true;
}

void CL_Connect(cstring_t host, unsigned short port) {
    CL_ConnectRejoin(host, port, NULL);
}

/* "rejoin": the disconnect notice's Rejoin. Takes this player's slot back in the game a lost connection offered
 * ("cl_rejoin_game", CL_RejoinOffer), as Join on its list row does: Quake 2's "reconnect" for a held slot. A rejoin
 * that cannot start puts the notice back with why. */
static void CL_Rejoin_f(void) {
    clRejoin_t entry;

    if (cls.state == ca_disconnected && CL_RejoinFind(Cvar_String("cl_rejoin_game", ""), &entry)) {
        Cvar_Set("connect", entry.host);
        if (CL_ConnectRejoin(entry.host, (unsigned short)Cvar_Integer("game_port", PORT_SERVER), &entry)) return;
    }
    fprintf(stderr, "CL_Rejoin: no game to rejoin now\n");
    Cvar_Set("cl_reject_reason", "The game cannot be rejoined now.");
    CL_MenuCommand("menu_disconnected");
}

#ifdef BZ_TESTS
/* Wait briefly for one datagram on the test host socket; returns its length or 0. */
static int CL_TestHostReceive(sizeBuf_t *packet, netadr_t *from) {
    FOR_LOOP(i, 200) {
        int r = NET_GetPacket(NS_SERVER, from, packet);
        if (r) return r;
        SDL_Delay(1);
    }
    return 0;
}

static bool CL_TestHostConnectRequest(sizeBuf_t *packet, netadr_t *from) {
    packet->cursize = packet->readcount = 0;
    if (CL_TestHostReceive(packet, from) <= 4 || MSG_ReadLong(packet) != -1) return false;
    return !strncmp(MSG_ReadString2(packet), "connect ", 8);
}

/* A LAN guest that rejoins right after leaving reaches a host that still ignores its address, and a request can be
 * lost: the connect request goes out again every second, and the guest gives up after CL_TIMEOUT_MSEC. */
TEST(client_session, udp_connect_request_is_resent_until_answered) {
    struct client_state *old_cl = MemAlloc(sizeof(cl));
    struct client_static old_cls = cls;
    void (*old_register_map)(cstring_t) = re.RegisterMap;
    uint32_t const old_realtime = cl_realtime;
    uint8_t packet_data[MAX_MSGLEN];
    sizeBuf_t packet = { .data = packet_data, .maxsize = sizeof(packet_data) };
    netadr_t from;
    char port_text[16];
    unsigned short port = 0;

    memcpy(old_cl, &cl, sizeof(cl)); memset(&cl, 0, sizeof(cl));
    re.RegisterMap = CL_TestNoRegisterMap; /* the headless test binary has no renderer */
    memset(&cls, 0, sizeof(cls));
    NET_Config(false);
    for (unsigned short p = 28190; p < 28210 && !port; p++) { /* classic and TFT shards run side by side */
        snprintf(port_text, sizeof(port_text), "%u", (unsigned)p);
        Cvar_Set("game_port", port_text);
        NET_ConfigSource(NS_SERVER, true);
        if (NET_IsConfigured(NS_SERVER)) port = p;
    }
    T_ASSERT(port);
    Cvar_Set("map", "Maps\\Lobby.w3m");

    CL_Connect("127.0.0.1", port);
    T_EQ(cls.state, ca_connecting);
    T_ASSERT(CL_TestHostConnectRequest(&packet, &from));
    cl_realtime += 999; CL_ResendConnect();
    T_EQ(CL_TestHostReceive(&packet, &from), 0); /* not before a second has passed */
    cl_realtime += 1; CL_ResendConnect();
    T_ASSERT(CL_TestHostConnectRequest(&packet, &from));
    cl_realtime += 1000; CL_ResendConnect();
    T_ASSERT(CL_TestHostConnectRequest(&packet, &from)); /* every second */

    cls.state = ca_connected; /* the host answered */
    cl_realtime += 1000; CL_ResendConnect();
    T_EQ(CL_TestHostReceive(&packet, &from), 0);

    cls.state = ca_connecting; /* never answered: give up */
    cl_realtime += CL_TIMEOUT_MSEC; CL_ResendConnect();
    T_EQ(cls.state, ca_disconnected);

    NET_Config(false);
    Cvar_Set("game_port", ""); Cvar_Set("map", "");
    re.RegisterMap = old_register_map;
    cl_realtime = old_realtime;
    memcpy(&cl, old_cl, sizeof(cl)); MemFree(old_cl); cls = old_cls;
}
#endif

/* Quitting (the window closed, Alt+F4, "quit") tells the server too, as Q2's CL_Quit_f does: a LAN guest that quit
 * from the host's lobby used to keep its slot until the host's lobby timeout. */
void CL_Shutdown(void) {
    CL_UpdateCancel();
    CL_StatisticsShutdown();
    CL_UpdateShutdown();
    CL_MapSiteShutdown();
    CL_SendDisconnect();
    CL_RecordStop();
    cls.state = ca_disconnected;
    Sys_UpdateLoadingPresentation(false, 1.0f, true);
    CL_CancelCinematicSession();
    CL_SuspendMenu();
    cl_menu_life = CL_MENU_UNLOADED;
    CL_CancelAsyncAssets();
    FOR_LOOP(modelIndex, MAX_MODELS) {
        SAFE_DELETE(cl.models[modelIndex], re.ReleaseModel);
        SAFE_DELETE(cl.portraits[modelIndex], re.ReleaseModel);
    }
    SAFE_DELETE(cl.minimap_model, re.ReleaseModel);
    FOR_LOOP(imageIndex, MAX_DYNAMIC_IMAGES) {
        SAFE_DELETE(cl.dynamicPics[imageIndex], re.ReleaseTexture);
    }
    CL_MovieShutdown();
    CL_BackdropClose();
    CL_MusicShutdown();
    V_Shutdown();
    re.Shutdown();
    S_Shutdown();
}

void CL_SendCommand(void) {
    CL_SendCmd();

    Cbuf_Execute();
}

/* Main client tick called from the platform event loop.
 * Advances the client clock, applies incoming server state, samples input,
 * sends commands, and renders the current frame. */
static void CL_SendSoundEvents(void) {
    soundEvent_t event;
    if (cls.state == ca_connected) return; /* retain loading-time events until active */
    while (cls.state != ca_active || cls.netchan.message.cursize + 64 < cls.netchan.message.maxsize) {
        if (!S_PollSoundEvent(&event)) break;
        if (cls.state != ca_active) continue;
        MSG_WriteByte(&cls.netchan.message, clc_stringcmd);
        SZ_Printf(&cls.netchan.message, "sound_event %u %u %u", event.user, event.request, event.event);
    }
}

/* Only overlap a local server tick after the client has completed asset
 * registration, the begin handshake, and its first playable snapshot. */
bool CL_LocalServerWorkerReady(void) {
    return cls.state == ca_active && cl.precache_ready && cl.refresh_prepped &&
        cl.frame.valid && !cl.loading_waiting &&
        cl.playerstate.client_ui_state != CLIENT_UI_LOADING; /* a scene in the map too: its steps cost frames there */
}

void CL_FramePrepare(uint32_t msec) {
    cl_realtime += msec;
    cl.time += msec;

    CL_Stage("session", 0);
    CL_StagesDone();
    netadr_t online_host;
    if (Online_TakeConnection(&online_host)) CL_OnlineConnect(&online_host);
    if (cls.netchan.remote_address.type == NA_EOS && cls.state != ca_disconnected && !Online_InLobby())
        CL_RejoinOffer(), CL_Disconnect("The Internet room has closed.", true); /* the guest's P2P link to it is gone */
    CL_TakeServerSessionRequests();
    NET_WatchInterfaces(msec);
    CL_MapTransferFrame();
    CL_ProcessSessionRequest();
    CL_Stage("input", 0);
    CL_Input();
    CL_PresetFrame();
    CL_ScreenRateFrame();
    CL_CanvasWindowChanged();
    CL_SendUserinfo(false);
    CL_MovieUpdate();
    CL_Stage("packets", 0);
    CL_ReadPackets();
    CL_Stage("assets", 0);
    CL_PollAsyncAssets(2.0);
    CL_ReplayFrame(msec);
    CL_UpdateCursorGrab(); /* after the input poll and the server's windows of this frame */
    CL_ResendConnect();
    CL_Stage("music", 0);
    CL_MusicUpdate();
    CL_Stage("sound", 0);
    CL_SoundFrame();
    S_Frame();
    CL_SendSoundEvents();
    CL_CheckTimeout();
    CL_Stage("commands", 0);
    CL_SendCommand();
    /* Live configstring updates apply immediately in CL_ParseConfigString -> CL_UpdateConfigString once
     * cl.refresh_prepped is true; re-running CL_PrepRefresh every active frame rescanned all tables and
     * reloaded CS_ORDER_MARKER from MPQ every frame. */
    if ((cls.state == ca_connected || cls.state == ca_active) && !cl.refresh_prepped) {
        CL_PrepRefresh();
    }
}

#include "cl_first_pictures.inc"

void CL_FrameRender(uint32_t msec) {
    /* Drain pending async model/texture decodes before capturing a screenshot so frames never miss new assets. */
    if (CL_ScreenshotPending()) CL_FlushAsyncAssets();
    CL_Stage(NULL, 0);
    bool const hold = CL_HoldPicture(CL_ShownScene(), SDL_GetTicks());
    if (hold && re.HoldPicture) re.HoldPicture(true);
    SCR_UpdateScreen(msec);
    if (hold && re.HoldPicture) re.HoldPicture(false); /* a map's loading screen draws from within the next pass */
    if (hold) CL_PictureDrawn(re.GetFrameStats().loads);
    CL_Stage("loop", 0);
}

void CL_Frame(uint32_t msec) {
    CL_FramePrepare(CL_FrameTime(msec));
    CL_FrameRender(msec);
}

#if defined(BZ_TESTS) && defined(BZ_CLIENT_WORLD)
#include "shared/test.h"
TEST(client_sound, playback_receipts_are_reliable_ordered_and_wait_for_buffer_space) {
    sState_t *saved = malloc(sizeof(s));
    sizeBuf_t old_message = cls.netchan.message;
    int old_state = cls.state;
    uint8_t bytes[256]; int16_t out[2];
    sfxcache_t sample = { .length = 1, .loopstart = -1, .data = {1000} };
    soundPolicy_t policy = { .user = 24, .request = 731, .max_channel = 3, .max_total = 24, .max_duplicates = 4 };
    T_NOT_NULL(saved); if (!saved) return;
    *saved = s; memset(&s, 0, sizeof(s)); S_ClearSoundEvents();
    s.initialized = true; s.known_sfx = calloc(1, sizeof(*s.known_sfx)); /* S_FindSfx may grow it: heap only */
    T_NOT_NULL(s.known_sfx);
    if (!s.known_sfx) { s = *saved; free(saved); return; }
    ARRAY_COUNT(s.known_sfx) = s.known_sfx_capacity = 1;
    strcpy(s.known_sfx[0].path, "receipt-test.wav"); s.known_sfx[0].cache = &sample;
    SZ_Init(&cls.netchan.message, bytes, 1); cls.state = ca_active;
    T_ASSERT(S_PlaySoundPolicy("receipt-test.wav", NULL, false, 0, 1, 0, 0, &policy));
    S_TestMix(out, 1);
    CL_SendSoundEvents(); T_EQ(cls.netchan.message.cursize, 0); /* full buffer retains events */
    SZ_Init(&cls.netchan.message, bytes, sizeof(bytes));
    cls.state = ca_connected; CL_SendSoundEvents(); T_EQ(cls.netchan.message.cursize, 0);
    cls.state = ca_active; CL_SendSoundEvents();
    FOR_LOOP(i, 3) {
        char expected[64]; snprintf(expected, sizeof(expected), "sound_event 24 731 %u", i + 1);
        T_EQ(MSG_ReadByte(&cls.netchan.message), clc_stringcmd);
        char actual[64]; MSG_ReadString(&cls.netchan.message, actual);
        T_STREQ(actual, expected);
    }
    T_EQ(cls.netchan.message.readcount, cls.netchan.message.cursize);
    S_ClearSoundEvents(); free(s.known_sfx); s = *saved; free(saved); cls.netchan.message = old_message; cls.state = old_state;
}
#endif
