#include <stdarg.h>

#include "server.h"

#define MAX_REPLAY_LIST 16384 // bytes; the replays folder's names, NUL-delimited: some 250 names of 64 bytes

/* UI layout byte tracking (legacy - now handled client-side) */
uint32_t layoutBytesWritten = 0;

void PF_Write(pfWriteType_t type, void const *value) {
    switch (type) {
        case PF_BYTE:
            MSG_WriteByte(&sv.multicast, (int)*(int32_t const *)value);
            break;
        case PF_SHORT:
            MSG_WriteShort(&sv.multicast, (int)*(int32_t const *)value);
            break;
        case PF_LONG:
            MSG_WriteLong(&sv.multicast, (int)*(int32_t const *)value);
            break;
        case PF_FLOAT:
            MSG_WriteFloat(&sv.multicast, *(float const *)value);
            break;
        case PF_STRING:
            MSG_WriteString(&sv.multicast, value ? (cstring_t)value : "");
            break;
        case PF_POSITION:
            MSG_WritePos(&sv.multicast, (vec3_t const *)value);
            break;
        case PF_DIRECTION:
            MSG_WriteDir(&sv.multicast, (vec3_t const *)value);
            break;
        case PF_ANGLE:
            MSG_WriteAngle(&sv.multicast, *(float const *)value);
            break;
        case PF_ENTITY: {
            entityState_t empty;
            memset(&empty, 0, sizeof(entityState_t));
            MSG_WriteDeltaEntity(&sv.multicast, &empty, (entityState_t const *)value, true);
            break;
        }
        case PF_UIFRAME: {
            uiFrame_t const *frame = (uiFrame_t const *)value;
            uint32_t before = sv.multicast.cursize;
            uiFrame_t empty;
            memset(&empty, 0, sizeof(uiFrame_t));
            empty.tex.coord[1] = 0xff;
            empty.tex.coord[3] = 0xff;
            MSG_WriteDeltaUIFrame(&sv.multicast, &empty, frame, true);
            MSG_WriteByte(&sv.multicast, frame->buffer.size);
            MSG_Write(&sv.multicast, frame->buffer.data, frame->buffer.size);
            if (sv.multicast.cursize >= before) {
                extern uint32_t layoutBytesWritten;
                layoutBytesWritten += sv.multicast.cursize - before;
            }
            break;
        }
        case PF_UIWINDOWFRAME: {
            uiFrame_t const *frame = (uiFrame_t const *)value;
            uiFrame_t empty = { 0 };
            empty.tex.coord[1] = empty.tex.coord[3] = 0xff;
            MSG_WriteDeltaUIWindowFrame(&sv.multicast, &empty, frame, true);
            MSG_WriteByte(&sv.multicast, frame->buffer.size);
            MSG_Write(&sv.multicast, frame->buffer.data, frame->buffer.size);
            break;
        }
        case PF_DATA: {
            pfWriteData_t const *data = value;
            if (data && data->data && data->size) {
                MSG_Write(&sv.multicast, data->data, data->size);
            }
            break;
        }
    }
}

void PF_Confignstring(uint32_t index, cstring_t value, uint32_t len) {
    SV_SetConfigString(index, value, len);
}

void PF_Configstring(uint32_t index, cstring_t value) {
    if (!value) {
        value = "";
    }

    PF_Confignstring(index, value, (uint32_t)(strlen(value) + 1));
}

cstring_t PF_GetConfigstring(uint32_t index) {
    if (index >= MAX_CONFIGSTRINGS)
        return "";
    return sv.configstrings[index];
}

uint32_t SV_GetTime(void) {
    return sv.time;
}

void SV_SetGameTime(uint32_t time) {
    sv.time = time;
}

void PF_Multicast(vec3_t const *origin, multicast_t to) {
    SV_Multicast(origin, to);
}

/* Register resources in their distinct existing configstring pools. */
static int PF_RegisterMedia(gameMediaRequest_t const *request) {
    switch (request->kind) {
    case GAME_MEDIA_MODEL: return SV_ModelIndex(request->name);
    case GAME_MEDIA_IMAGE: return SV_ImageIndex(request->name);
    case GAME_MEDIA_SOUND:
        return request->sound_alias ? SV_SoundIndexAlias(request->name, request->sound_alias) :
                                      SV_SoundIndex(request->name);
    case GAME_MEDIA_FONT: return SV_FontIndex(request->name, request->font_size);
    }
    return 0;
}

/* Quake 2's PF_error: the game's error drops the session and never returns (docs/architecture/runtime.md#errors). It
 * used to print and return, so the game ran on with the state it had just refused (issue #479). */
void PF_error(cstring_t fmt, ...) {
    char msg[MAXPRINTMSG];
    va_list argptr;
    va_start(argptr,fmt);
    vsnprintf(msg, sizeof(msg), fmt, argptr);
    va_end(argptr);
    Com_Error(ERR_DROP, "Game Error: %s", msg);
}


static bool PF_RequestExternalTransition(gameExternalAction_t action, cstring_t map) {
    switch (action) {
    case GAME_EXTERNAL_MAP:
        return SV_RequestMap(map);
    case GAME_EXTERNAL_QUIT:
        SV_RequestQuit();
        return true;
    }
    return false;
}

static bool PF_AccessAsset(cstring_t path, gameAssetMode_t mode, gameAssetIO_t *io) {
    if (!path || !*path) return false;
    if (mode == GAME_ASSET_PROBE) return FS_FileExists(path);
    if (!io) return false;
    switch (mode) {
    case GAME_ASSET_READ:
    case GAME_ASSET_READ_MAP:
        io->size = 0;
        io->bytes = mode == GAME_ASSET_READ ? FS_ReadFile(path, &io->size) :
                                              FS_ReadPriorityFile(path, &io->size);
        return io->bytes != NULL;
    case GAME_ASSET_READ_HEAD:
        io->bytes = FS_ReadFileHead(path, io->size, &io->size);
        return io->bytes != NULL;
    case GAME_ASSET_LAYERS:
        if (!io->visit) return false;
        FS_ReadFileAll(path, io->visit, io->context);
        return true;
    case GAME_ASSET_CONTAINER:
        io->bytes = FS_GetMapContainer(path);
        return io->bytes != NULL;
    default:
        return false;
    }
}

/* Save Replay can descend into an existing directory, never outside the replay tree. */
static bool PF_ReplayPath(cstring_t name, bool write, string_t out, uint32_t size) {
    if (!name || !*name || name[strlen(name) - 1] == '/') return false;
    FS_ReplayPath(name, write, out, size);
    return out[0] != '\0';
}

/* Keep the folder markers that the menu and the in-game chooser both use. */
static uint32_t PF_VisitReplays(cstring_t dir, gameCatalogVisit_t visit, void *context) {
    char names[MAX_REPLAY_LIST];
    PATHSTR rel;
    uint32_t count = 0;
    if (!dir || !FS_ReplayDirectory(dir, rel, sizeof(rel))) return 0;
    FS_ListUserFiles(rel, BZ_REPLAY_EXTENSION, names, sizeof(names));
    for (cstring_t name = names; *name; name += strlen(name) + 1)
        visit(name, context), count++;
    return count;
}

static bool PF_StoragePath(gameStorageKind_t kind, gameStorageAccess_t access,
                           cstring_t name, string_t out, uint32_t size) {
    if (!name || !*name) return false;
    if (kind == GAME_STORAGE_SCRIPT_SAVE && access == GAME_STORAGE_PROBE)
        return FS_ScriptSaveExists(name);
    if (!out || !size) return false;
    out[0] = '\0';
    if (access != GAME_STORAGE_READ && access != GAME_STORAGE_WRITE) return false;
    switch (kind) {
    case GAME_STORAGE_USER: FS_UserPath(name, out, size); return out[0] != '\0';
    case GAME_STORAGE_SAVE:
    case GAME_STORAGE_MULTIPLAYER_SAVE:
        if (!strcmp(name, ".") || !strcmp(name, "..") || strpbrk(name, "/\\")) return false;
        (kind == GAME_STORAGE_SAVE ? FS_SavePath : FS_MultiplayerSavePath)(name, out, size);
        return out[0] != '\0';
    case GAME_STORAGE_SCRIPT_SAVE:
        return access == GAME_STORAGE_WRITE && FS_ScriptSavePath(name, out, size);
    case GAME_STORAGE_SCRIPT_CACHE:
        return access == GAME_STORAGE_WRITE ? FS_ScriptCachePath(name, out, size) :
                                              FS_ScriptCacheReadPath(name, out, size);
    case GAME_STORAGE_MAP_DATA: return access == GAME_STORAGE_WRITE && FS_MapDataPath(name, out, size);
    case GAME_STORAGE_REPLAY: return PF_ReplayPath(name, access == GAME_STORAGE_WRITE, out, size);
    default: return false;
    }
}

static bool PF_EditStorage(gameStorageKind_t kind, gameStorageEdit_t edit,
                           cstring_t name, cstring_t destination) {
    if (!name || !*name) return false;
    if (kind == GAME_STORAGE_SAVE)
        return edit == GAME_STORAGE_REMOVE && !destination && FS_DeleteSave(name);
    if (kind == GAME_STORAGE_MULTIPLAYER_SAVE)
        return edit == GAME_STORAGE_REMOVE && !destination && FS_DeleteMultiplayerSave(name);
    if (kind == GAME_STORAGE_REPLAY) {
        PATHSTR from, to;
        if (!PF_ReplayPath(name, false, from, sizeof(from))) return false;
        if (edit == GAME_STORAGE_REMOVE && !destination)
            return !remove(from) || (fprintf(stderr, "PF_EditStorage: cannot remove %s\n", from), false);
        return edit == GAME_STORAGE_COPY && destination && PF_ReplayPath(destination, true, to, sizeof(to)) &&
               Replay_Copy(from, to);
    }
    if (kind != GAME_STORAGE_SCRIPT_SAVE) return false;
    switch (edit) {
    case GAME_STORAGE_COPY: return destination && FS_ScriptCopySave(name, destination);
    case GAME_STORAGE_RENAME: return destination && FS_ScriptRenameDirectory(name, destination);
    case GAME_STORAGE_REMOVE: return !destination && FS_ScriptRemoveDirectory(name);
    default: return false;
    }
}

static uint32_t PF_VisitCatalog(gameCatalogKind_t kind, cstring_t dir, gameCatalogVisit_t visit,
                                void *context) {
    switch (kind) {
    case GAME_CATALOG_MAPS: return FS_ListMaps(visit, context);
    case GAME_CATALOG_SAVES: return FS_VisitSaveNames(visit, context);
    case GAME_CATALOG_MULTIPLAYER_SAVES: return FS_VisitMultiplayerSaveNames(visit, context);
    case GAME_CATALOG_REPLAYS: return PF_VisitReplays(dir, visit, context);
    default: return 0;
    }
}

static bool PF_ClientIsLocal(edict_t *ent) { return SV_ClientIsLocal(ent); }

void SV_InitGameProgs(void) {
    struct game_import import = { 0 };
    
    import.multicast = PF_Multicast;
    import.unicast = PF_Unicast;
    import.UnicastView = PF_UnicastView;
    import.ViewName = PF_ViewName;

    import.MemAlloc = MemAlloc;
    import.MemFree = MemFree;
    import.RegisterMedia = PF_RegisterMedia;
    import.EmitSound = SV_StartSoundPlayback;
    import.MinimapPing = SV_MinimapPing;
    import.GetTime = SV_GetTime;
    import.MonotonicMilliseconds = Com_MonotonicMilliseconds;
    import.SetGameTime = SV_SetGameTime;
    import.SetPaused = SV_SetPaused;
    import.RequestExternalTransition = PF_RequestExternalTransition;
    import.SetPriorityArchive = FS_SetPriorityArchive;
    import.error = PF_error;
    import.LinkEntity = SV_LinkEntity;
    import.UnlinkEntity = SV_UnlinkEntity;
    import.BoxEdicts = SV_AreaEdicts;
    import.RequestSession = SV_RequestSession;
    import.ResolveMap = Com_ResolveMapArgument;
    import.ClearWorld = SV_ClearWorld;
    import.configstring = PF_Configstring;
    import.GetConfigstring = PF_GetConfigstring;
    import.Write = PF_Write;
    import.ApplyLobbySettings = SV_ApplyLobbySettings;
    import.MovePlayerToTeam = SV_LobbyMovePlayerToTeam;
    import.CvarString = Cvar_String;
    import.AccessAsset = PF_AccessAsset;
    import.StoragePath = PF_StoragePath;
    import.EditStorage = PF_EditStorage;
    import.VisitCatalog = PF_VisitCatalog;
    import.ScriptScopeIdentity = FS_ScriptScopeIdentity;
    import.ClientIsLocal = PF_ClientIsLocal;
    import.FinishReplay = SV_ReplayFinish;
    import.SendStorage = SV_SendStorage;

    ge = GetGameAPI(&import);
    ge->Init();
}

