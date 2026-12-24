/*
 * menu_map_data.c - Warcraft III map browser data loaded inside menu.dll.
 */

#include "menu_local.h"
#include "common/mpq.h"
#include "common/stb_slk.h"
#include "games/warcraft-3/common/minimap_render.h"

#include <stdlib.h>

#ifndef _WIN32
#include <strings.h>
#endif

#define UI_MAP_SIZES_MAX 16 // rows; WorldEditData.txt [MapSizes] holds 9 (NumSizes); bounds the cached table

/* One WorldEditData.txt [MapSizes] row: the largest playable area, in cells, its size label covers (UI_MapSizeName).
 * Loaded once with the string table and cleared with it (UI_ClearWorldEditStrings). */
typedef struct {
    uint32_t area;
    char key[48];
} uiMapSize_t;

#define UI_SEALS_MAX 256 // maps; the LAN list reads every map at once, and the Maps folder ships 187

/* A map file's verified strong signature (SFileVerifyStrongSignature): SHA-1 over the whole map, 20 ms for the
 * largest shipped one and about 250 ms for the 48 MB the LAN list reads, so each answer is kept until the file's
 * size or modification time changes. Menu thread only. */
typedef struct {
    PATHSTR path;
    int64_t mtime;
    uint32_t size;
    bool sealed;
} uiMapSeal_t;

static uiMapSize_t map_sizes[UI_MAP_SIZES_MAX];
static uint32_t num_map_sizes;
static bool map_sizes_read;
static uiMapSeal_t map_seals[UI_SEALS_MAX];
static uint32_t num_map_seals; /* seals ever kept; the next one replaces the oldest once the table is full */

static uint32_t UI_SFileReadStringLength(handle_t file) {
    uint32_t filePosition = SFileSetFilePointer(file, 0, 0, FILE_CURRENT);
    uint32_t stringLength = 1;
    while (true) {
        uint8_t ch = 0;
        SFileReadFile(file, &ch, 1, NULL, NULL);
        if (ch == 0)
            break;
        stringLength++;
    }
    SFileSetFilePointer(file, filePosition, 0, FILE_BEGIN);
    return stringLength;
}

static void UI_SFileReadString(handle_t file, string_t *lppString) {
    uint32_t stringLength = UI_SFileReadStringLength(file);
    *lppString = mi.MemAlloc(stringLength);
    SFileReadFile(file, *lppString, stringLength, NULL, NULL);
}

static uint32_t UI_SFileBytesRemaining(handle_t file) {
    uint32_t position = SFileSetFilePointer(file, 0, 0, FILE_CURRENT);
    uint32_t size = SFileGetFileSize(file, NULL);
    return position < size ? size - position : 0;
}

static bool UI_SFileSkipBytes(handle_t file, uint32_t count) {
    uint8_t buf[64];
    while (count > 0) {
        uint32_t chunk = count < sizeof(buf) ? count : (uint32_t)sizeof(buf);
        uint32_t actual = 0;
        if (!SFileReadFile(file, buf, chunk, &actual, NULL) || actual != chunk) return false;
        count -= chunk;
    }
    return true;
}

static bool UI_ReadBoundedCount(handle_t file, uint32_t elem_size, uint32_t *count) {
    uint32_t actual = 0, remaining;
    *count = 0;
    if (!SFileReadFile(file, count, sizeof(*count), &actual, NULL) || actual != sizeof(*count)) return false;
    remaining = UI_SFileBytesRemaining(file);
    if (elem_size && *count > remaining / elem_size) {
        *count = 0;
        return false;
    }
    return true;
}

static bool UI_ReadInfoInto(handle_t archive, mapInfo_t *info) {
    handle_t file;

    if (!archive || !info)
        return false;
    if (!SFileOpenFileEx(archive, "war3map.w3i", SFILE_OPEN_FROM_MPQ, &file))
        return false;
    SFileReadFile(file, &info->fileFormat, 4, NULL, NULL);
    SFileReadFile(file, &info->numberOfSaves, sizeof(uint32_t), NULL, NULL);
    SFileReadFile(file, &info->editorVersion, sizeof(uint32_t), NULL, NULL);
    if (info->fileFormat >= 28) {
        SFileReadFile(file, &info->gameVersionMajor, sizeof(uint32_t), NULL, NULL);
        SFileReadFile(file, &info->gameVersionMinor, sizeof(uint32_t), NULL, NULL);
        SFileReadFile(file, &info->gameVersionPatch, sizeof(uint32_t), NULL, NULL);
        SFileReadFile(file, &info->gameVersionBuild, sizeof(uint32_t), NULL, NULL);
    }
    UI_SFileReadString(file, &info->mapName);
    UI_SFileReadString(file, &info->mapAuthor);
    UI_SFileReadString(file, &info->mapDescription);
    UI_SFileReadString(file, &info->playersRecommended);
    SFileReadFile(file, &info->cameraBounds, sizeof(mapCameraBounds_t), NULL, NULL);
    SFileReadFile(file, &info->playableArea, sizeof(size2_t), NULL, NULL);
    SFileReadFile(file, &info->flags, sizeof(uint32_t), NULL, NULL);
    SFileReadFile(file, &info->mainGroundType, sizeof(char), NULL, NULL);
    SFileReadFile(file, &info->campaignBackgroundNumber, sizeof(uint32_t), NULL, NULL);
    if (info->fileFormat >= 39 && !UI_SFileSkipBytes(file, 4)) goto invalid;
    if (info->fileFormat >= 25)
        UI_SFileReadString(file, &info->loadingScreenModel);
    UI_SFileReadString(file, &info->loadingScreenText);
    UI_SFileReadString(file, &info->loadingScreenTitle);
    UI_SFileReadString(file, &info->loadingScreenSubtitle);
    if (info->fileFormat >= 25)
        SFileReadFile(file, &info->gameDataSet, sizeof(uint32_t), NULL, NULL);
    else
        SFileReadFile(file, &info->loadingScreenNumber, sizeof(uint32_t), NULL, NULL);
    if (info->fileFormat >= 25)
        UI_SFileReadString(file, &info->prologueScreenModel);
    UI_SFileReadString(file, &info->prologueScreenText);
    UI_SFileReadString(file, &info->prologueScreenTitle);
    UI_SFileReadString(file, &info->prologueScreenSubtitle);
    if (info->fileFormat >= 25) {
        SFileReadFile(file, &info->fogStyle, sizeof(uint32_t), NULL, NULL);
        SFileReadFile(file, &info->fogStartZ, sizeof(float), NULL, NULL);
        SFileReadFile(file, &info->fogEndZ, sizeof(float), NULL, NULL);
        SFileReadFile(file, &info->fogDensity, sizeof(float), NULL, NULL);
        SFileReadFile(file, &info->fogColor, sizeof(color32_t), NULL, NULL);
        SFileReadFile(file, &info->weatherID, sizeof(uint32_t), NULL, NULL);
        if (info->fileFormat >= 39 && !UI_SFileSkipBytes(file, 24)) goto invalid;
        UI_SFileReadString(file, &info->soundEnvironment);
        SFileReadFile(file, &info->lightEnvironmentTileset, sizeof(uint8_t), NULL, NULL);
        SFileReadFile(file, &info->waterColor, sizeof(color32_t), NULL, NULL);
    }
    if (info->fileFormat >= 28)
        SFileReadFile(file, &info->scriptType, sizeof(uint32_t), NULL, NULL);
    if (info->fileFormat >= 31) {
        SFileReadFile(file, &info->supportedModes, sizeof(uint32_t), NULL, NULL);
        SFileReadFile(file, &info->gameDataVersion, sizeof(uint32_t), NULL, NULL);
    }
    if (info->fileFormat >= 32) {
        SFileReadFile(file, &info->defaultZoomOverride, sizeof(uint32_t), NULL, NULL);
        SFileReadFile(file, &info->maximumZoomOverride, sizeof(uint32_t), NULL, NULL);
    }
    if (info->fileFormat >= 33)
        SFileReadFile(file, &info->minimumZoomOverride, sizeof(uint32_t), NULL, NULL);
    if (info->fileFormat >= 39 && !UI_SFileSkipBytes(file, 40)) goto invalid;

    uint32_t num_players = 0;
    uint32_t const min_player = info->fileFormat >= 31 ? 41 : 33;
    if (!UI_ReadBoundedCount(file, min_player, &num_players)) goto invalid;
    FOR_LOOP(i, num_players) {
        uint32_t playerNumber = 0;
        mapPlayer_t scratch = { 0 };
        mapPlayer_t *player;

        SFileReadFile(file, &playerNumber, sizeof(uint32_t), NULL, NULL);
        player = MapInfo_W3IPlayer(info, playerNumber, &scratch);
        player->used = true;
        SFileReadFile(file, &player->playerType, sizeof(playerType_t), NULL, NULL);
        SFileReadFile(file, &player->playerRace, sizeof(playerRace_t), NULL, NULL);
        SFileReadFile(file, &player->flags, sizeof(uint32_t), NULL, NULL);
        if (info->fileFormat >= 39 && (player->flags & MAP_PLAYER_EXTRA_WORD) && !UI_SFileSkipBytes(file, 4)) goto invalid;
        UI_SFileReadString(file, &player->playerName);
        SFileReadFile(file, &player->startingPosition, sizeof(vec2_t), NULL, NULL);
        SFileReadFile(file, &player->allyLowPrioritiesFlags, sizeof(uint32_t), NULL, NULL);
        SFileReadFile(file, &player->allyHighPrioritiesFlags, sizeof(uint32_t), NULL, NULL);
        if (info->fileFormat >= 31) {
            SFileReadFile(file, &player->enemyLowPrioritiesFlags, sizeof(uint32_t), NULL, NULL);
            SFileReadFile(file, &player->enemyHighPrioritiesFlags, sizeof(uint32_t), NULL, NULL);
        }
        if (scratch.playerName)
            mi.MemFree(scratch.playerName);
    }

    if (!UI_ReadBoundedCount(file, 9, &info->num_teams)) goto invalid;
    if (info->num_teams > 0) info->teams = mi.MemAlloc(sizeof(mapTeam_t) * info->num_teams);
    FOR_LOOP(i, info->num_teams) {
        mapTeam_t *force = &info->teams[i];
        SFileReadFile(file, &force->flags, sizeof(uint32_t), NULL, NULL);
        SFileReadFile(file, &force->playerMasks, sizeof(uint32_t), NULL, NULL);
        UI_SFileReadString(file, &force->name);
    }

    SFileCloseFile(file);
    return true;
invalid:
    SFileCloseFile(file);
    return false;
}

static cstring_t UI_SkipSpace(cstring_t text) {
    while (text && (*text == ' ' || *text == '\t' || *text == '\r'))
        text++;
    return text;
}

static void UI_ReadLine(cstring_t *cursor, string_t out, uint32_t out_size) {
    uint32_t len = 0;
    cstring_t p;

    if (!cursor || !*cursor || !out || out_size == 0)
        return;
    p = *cursor;
    while (*p && *p != '\n' && *p != '\r') {
        if (len + 1 < out_size)
            out[len++] = *p;
        p++;
    }
    out[len] = '\0';
    while (*p == '\n' || *p == '\r')
        p++;
    *cursor = p;
}

static void UI_MapRemoveBom(string_t buffer) {
    unsigned char *bytes = (unsigned char *)buffer;

    if (!bytes)
        return;
    if (bytes[0] == 0xEF && bytes[1] == 0xBB && bytes[2] == 0xBF)
        memmove(buffer, buffer + 3, strlen(buffer + 3) + 1);
    /* Localized Blizzard maps carry the BOM re-encoded through CP1250 (C4 8F C2 BB C5 BC). */
    else if (bytes[0] == 0xC4 && bytes[1] == 0x8F && bytes[2] == 0xC2 && bytes[3] == 0xBB &&
             bytes[4] == 0xC5 && bytes[5] == 0xBC)
        memmove(buffer, buffer + 6, strlen(buffer + 6) + 1);
}

/* The start of the line after p's, past one "\r\n", "\n" or "\r". */
static cstring_t UI_NextLine(cstring_t p) {
    while (*p && *p != '\n' && *p != '\r') p++;
    if (*p == '\r') p++;
    if (*p == '\n') p++;
    return p;
}

/* A string's text as the file holds it, from body (the line after "{") to the line break before the first line that
 * starts with "}", as the game's CM_ParseStrings reads it: line breaks and blank lines stay, as 1.29.2 draws them. The
 * lines used to be appended with nothing between them. Returns where reading goes on. */
static cstring_t UI_ReadTrigStringText(cstring_t body, mapTrigStr_t *entry) {
    cstring_t p = body, stop, t = body;
    uint32_t len;

    while (*p) {
        for (t = p; *t == ' ' || *t == '\t'; t++);
        if (*t == '}') break;
        p = UI_NextLine(p);
    }
    stop = p;
    if (stop > body && stop[-1] == '\n') stop--;
    if (stop > body && stop[-1] == '\r') stop--;
    len = MIN((uint32_t)(stop - body), (uint32_t)sizeof(entry->text) - 1);
    memcpy(entry->text, body, len);
    entry->text[len] = '\0';
    return *p ? t + 1 : p;
}

/* Parse the body of a war3map.wts into info->strings. `buffer` is modified (BOM removed). */
void UI_ParseTrigStrings(string_t buffer, mapInfo_t *info) {
    cstring_t cursor;
    mapTrigStr_t *entry = NULL;
    char line[MAX_TRIGSTR_LENGTH];

    UI_MapRemoveBom(buffer);
    cursor = buffer;
    while (*cursor) {
        cstring_t const start = cursor, trimmed = (UI_ReadLine(&cursor, line, sizeof(line)), UI_SkipSpace(line));
        if (!strncmp(trimmed, "STRING ", 7)) {
            if (entry)
                mi.MemFree(entry);
            entry = mi.MemAlloc(sizeof(*entry));
            memset(entry, 0, sizeof(*entry));
            entry->id = (uint32_t)strtoul(trimmed + 7, NULL, 10);
        } else if (entry && *trimmed == '{') {
            cursor = UI_ReadTrigStringText(UI_NextLine(start), entry);
            ADD_TO_LIST(entry, info->strings);
            entry = NULL;
        }
    }
    if (entry)
        mi.MemFree(entry);
}

/* Both WTS and the lobby's map script are optional text members, owned by the caller. */
static string_t UI_MapText(handle_t archive, cstring_t path) {
    handle_t file;
    uint32_t size, read;
    string_t buffer;

    if (!SFileOpenFileEx(archive, path, SFILE_OPEN_FROM_MPQ, &file)) return NULL;
    size = SFileGetFileSize(file, NULL);
    buffer = size < UINT32_MAX ? mi.MemAlloc(size + 1) : NULL;
    if (!buffer || !SFileReadFile(file, buffer, size, &read, NULL) || read != size) {
        mi.Printf("UI_MapText: cannot read %s\n", path);
        if (buffer) mi.MemFree(buffer);
        buffer = NULL;
    } else {
        buffer[size] = '\0';
    }
    SFileCloseFile(file);
    return buffer;
}

/* World Editor emits literal calls in config and its InitCustomPlayerSlots helper. Only follow the helper
 * when called, in order. Never run map code in the menu or take calls from main or triggers. */
static void UI_RaceCalls(mapInfo_t *info, cstring_t body, cstring_t slots) {
    char line[256], value[6];
    unsigned p, depth = 0;

    while (body && *body) {
        int end = 0;
        UI_ReadLine(&body, line, sizeof(line));
        cstring_t const s = UI_SkipSpace(line);
        if (!strncmp(s, "endfunction", 11)) break;
        /* TODO: Computed choices need a config evaluator. Never apply both branches as unconditional picks. */
        if (!strncmp(s, "if", 2) || !strncmp(s, "loop", 4)) depth++;
        if (depth && (!strncmp(s, "endif", 5) || !strncmp(s, "endloop", 7))) depth--;
        if (depth) {
            if (strstr(s, "SetPlayerRaceSelectable") || strstr(s, "InitCustomPlayerSlots"))
                mi.Printf("UI_RaceCalls: cannot evaluate conditional race setting in config()\n");
            continue;
        }
        if (!strncmp(s, "return", 6)) break;
        if (slots) sscanf(s, "call InitCustomPlayerSlots ( )%n", &end);
        if (end) {
            UI_RaceCalls(info, slots, NULL);
            continue;
        }
        if (sscanf(s, "call SetPlayerRaceSelectable ( Player ( %2u ) , %5[a-z] )%n", &p, value, &end) != 2 ||
            !end || p >= MAX_PLAYERS) continue;
        if (!strcmp(value, "true")) info->players[p].flags |= race_selectable;
        else if (!strcmp(value, "false")) info->players[p].flags &= ~race_selectable;
    }
}

/* WarChasers' v18 W3I lacks the selectable bit even on players its config explicitly unlocks (#1010, #1019). */
static void UI_ReadRaceChoices(handle_t archive, mapInfo_t *info) {
    string_t script = UI_MapText(archive, "war3map.j");
    cstring_t slots = NULL, config = NULL;
    char name[32], line[256];

    if (!script) script = UI_MapText(archive, "scripts\\war3map.j");
    if (!script) return;
    UI_MapRemoveBom(script);
    for (cstring_t s = script; *s;) {
        UI_ReadLine(&s, line, sizeof(line));
        if (sscanf(UI_SkipSpace(line), "function %31s", name) != 1) continue;
        if (!strcmp(name, "InitCustomPlayerSlots")) slots = s;
        if (!strcmp(name, "config")) config = s;
        if (slots && config) break;
    }
    UI_RaceCalls(info, config, slots);
    mi.MemFree(script);
}

/* Reads the map file and opens it as an archive; returns its size in bytes, 0 when it cannot. */
static uint32_t UI_OpenMapArchive(cstring_t mapFilename, handle_t *mapArchive, void **mapData) {
    int mapSize;

    if (!mapFilename || !mapArchive || !mapData || !mi.FS_ReadFile || !mi.FS_FreeFile)
        return 0;
    *mapArchive = NULL;
    *mapData = NULL;
    mapSize = mi.FS_ReadFile(mapFilename, mapData);
    if (!*mapData || mapSize <= 0)
        return 0;
    if (!SFileOpenArchiveFromMemory(*mapData, (uint32_t)mapSize, 0, mapArchive)) {
        mi.FS_FreeFile(*mapData);
        *mapData = NULL;
        return 0;
    }
    return (uint32_t)mapSize;
}

/* Whether the map shows the Blizzard seal: its strong signature verifies, from map_seals while the file's size and
 * modification time are unchanged. A file the engine finds no time for (a member of an archive) is verified anew. */
static bool UI_MapSealed(cstring_t mapFilename, handle_t mapArchive, uint32_t size) {
    uiMapSeal_t *seal;
    int64_t mtime;

    if (!mi.FS_FileTime(mapFilename, &mtime))
        return SFileVerifyStrongSignature(mapArchive, mapFilename);
    FOR_LOOP(i, MIN(num_map_seals, UI_SEALS_MAX)) {
        seal = &map_seals[i];
        if (seal->mtime == mtime && seal->size == size && !strcmp(seal->path, mapFilename))
            return seal->sealed;
    }
    seal = &map_seals[num_map_seals++ % UI_SEALS_MAX];
    *seal = (uiMapSeal_t){ .mtime = mtime, .size = size };
    snprintf(seal->path, sizeof(seal->path), "%s", mapFilename);
    return seal->sealed = SFileVerifyStrongSignature(mapArchive, mapFilename);
}

bool UI_ReadMapInfo(cstring_t mapFilename, mapInfo_t *info, bool lobby) {
    handle_t mapArchive;
    void *mapData;
    uint32_t size;

    if (!info)
        return false;
    memset(info, 0, sizeof(*info));
    if (!(size = UI_OpenMapArchive(mapFilename, &mapArchive, &mapData)))
        return false;
    if (!UI_ReadInfoInto(mapArchive, info)) {
        SFileCloseArchive(mapArchive);
        mi.FS_FreeFile(mapData);
        return false;
    }
    string_t strings = UI_MapText(mapArchive, "war3map.wts");
    if (strings) {
        UI_ParseTrigStrings(strings, info);
        mi.MemFree(strings);
    }
    if (lobby && (info->flags & fixed_player_setting_for_custom_forces)) UI_ReadRaceChoices(mapArchive, info);
    info->strongSigned = UI_MapSealed(mapFilename, mapArchive, size);
    SFileCloseArchive(mapArchive);
    mi.FS_FreeFile(mapData);
    return true;
}

/* The picture every map-info screen (Custom Game, LAN, map browser) shows for a map on disk: none when its W3I hides
 * the minimap in preview screens, else the first of wc3_map_pictures with any bytes. The screens used to check the
 * flag themselves, and the map browser did not; an empty member used to be taken (Uther Party's war3mapMap.blp). */
bool UI_FindMapPreviewTexture(cstring_t mapFilename, string_t out, uint32_t out_size) {
    mapInfo_t info = { 0 };
    cstring_t image = NULL;
    handle_t mapArchive;
    void *mapData;

    if (!out || out_size == 0)
        return false;
    out[0] = '\0';
    if (!UI_OpenMapArchive(mapFilename, &mapArchive, &mapData))
        return false;
    if (UI_ReadInfoInto(mapArchive, &info) && !(info.flags & hide_minimap_in_preview_screens))
        image = wc3_map_picture(mapArchive, wc3_map_pictures, mapFilename);
    if (image)
        snprintf(out, out_size, "%s\\%s", mapFilename, image);
    UI_FreeMapInfo(&info);
    SFileCloseArchive(mapArchive);
    mi.FS_FreeFile(mapData);
    return image != NULL;
}

/* Fill a MapInfoPane MinimapImage from `preview`: UI_FindMapPreviewTexture's "<map>\war3mapMap.*" or
 * "<map>\war3mapPreview.tga", another picture (a map site's), or "" for none and for a map whose W3I hides its
 * minimap in preview screens. The generated war3mapMap is drawn by the renderer's static minimap with the map's
 * war3map.mmp gold mines, neutral buildings and start locations, as retail 1.29.2's previews show them; any other
 * picture, a custom war3mapPreview.tga included, is shown as authored. */
void UI_ShowMapPreview(frameDef_t *image, cstring_t preview) {
    char const *const generated = strstr(preview, "\\war3mapMap.");
    if (!image) return;
    UI_SetHidden(image, !preview[0]);
    image->ui_flags &= ~UIFLAG_MINIMAP_PREVIEW;
    image->Texture.Image = 0;
    if (generated)
        image->ui_flags |= UIFLAG_MINIMAP_PREVIEW, UI_SetText(image, "%.*s", (int)(generated - preview), preview);
    else if (preview[0])
        UI_SetTexture(image, preview, false);
}

void UI_FreeMapInfo(mapInfo_t *mapInfo) {
    mapTrigStr_t *string = mapInfo ? mapInfo->strings : NULL;

    if (!mapInfo)
        return;
    FOR_LOOP(i, MAX_PLAYERS) SAFE_DELETE(mapInfo->players[i].playerName, mi.MemFree);
    FOR_LOOP(i, mapInfo->num_teams) SAFE_DELETE(mapInfo->teams[i].name, mi.MemFree);
    SAFE_DELETE(mapInfo->mapName, mi.MemFree);
    SAFE_DELETE(mapInfo->mapAuthor, mi.MemFree);
    SAFE_DELETE(mapInfo->mapDescription, mi.MemFree);
    SAFE_DELETE(mapInfo->playersRecommended, mi.MemFree);
    SAFE_DELETE(mapInfo->loadingScreenModel, mi.MemFree);
    SAFE_DELETE(mapInfo->loadingScreenText, mi.MemFree);
    SAFE_DELETE(mapInfo->loadingScreenTitle, mi.MemFree);
    SAFE_DELETE(mapInfo->loadingScreenSubtitle, mi.MemFree);
    SAFE_DELETE(mapInfo->prologueScreenModel, mi.MemFree);
    SAFE_DELETE(mapInfo->prologueScreenText, mi.MemFree);
    SAFE_DELETE(mapInfo->prologueScreenTitle, mi.MemFree);
    SAFE_DELETE(mapInfo->prologueScreenSubtitle, mi.MemFree);
    SAFE_DELETE(mapInfo->soundEnvironment, mi.MemFree);
    SAFE_DELETE(mapInfo->teams, mi.MemFree);
    while (string) {
        mapTrigStr_t *next = string->next;
        mi.MemFree(string);
        string = next;
    }
    memset(mapInfo, 0, sizeof(*mapInfo));
}

static cstring_t UI_PathBaseFileName(cstring_t path) {
    cstring_t base = path ? path : "";

    for (cstring_t p = base; *p; p++) {
        if (*p == '\\' || *p == '/')
            base = p + 1;
    }
    return base;
}

void UI_DefaultMapName(cstring_t path, string_t out, uint32_t out_size) {
    uint32_t len;

    if (!out || out_size == 0)
        return;
    snprintf(out, out_size, "%s", UI_PathBaseFileName(path));
    len = (uint32_t)strlen(out);
    if (len > 4 && out[len - 4] == '.')
        out[len - 4] = '\0';
}

void UI_ResolveMapInfoString(mapInfo_t const *info, cstring_t text, string_t out, uint32_t out_size) {
    uint32_t id;

    if (!out || out_size == 0)
        return;
    if (!text) {
        out[0] = '\0';
        return;
    }
    if (strncmp(text, "TRIGSTR_", 8)) {
        snprintf(out, out_size, "%s", text);
        return;
    }
    id = (uint32_t)strtoul(text + 8, NULL, 10);
    for (mapTrigStr_t const *string = info ? info->strings : NULL; string; string = string->next) {
        if (string->id == id) {
            snprintf(out, out_size, "%s", string->text);
            return;
        }
    }
    snprintf(out, out_size, "%s", text);
}

bool UI_MapNameMatchesFile(cstring_t name, cstring_t path) {
    PATHSTR base;
    size_t len;

    if (!name || !path || !*name)
        return false;
    snprintf(base, sizeof(base), "%s", UI_PathBaseFileName(path));
    len = strlen(base);
    if (len > 4 && (!strcasecmp(base + len - 4, ".w3m") || !strcasecmp(base + len - 4, ".w3x")))
        base[len - 4] = '\0';
    return !strcasecmp(name, base);
}

/* Map size and tileset labels live in UI\WorldEditGameStrings.txt ("KEY=value" lines, localized per client). */
static char *world_edit_strings;

void UI_ClearWorldEditStrings(void) {
    if (world_edit_strings)
        mi.MemFree(world_edit_strings);
    world_edit_strings = NULL;
    num_map_sizes = 0, map_sizes_read = false;
}

/* Read the size bands the game names a map's size by, once: [MapSizes] NumSizes rows "Size00=<max area>,<key>". */
static bool UI_LoadMapSizes(void) {
    stbIniCache_t ini = { 0 };
    void *data = NULL;
    cstring_t count;
    char name[16];

    if (map_sizes_read)
        return num_map_sizes > 0;
    map_sizes_read = true;
    if (!mi.FS_ReadFile || mi.FS_ReadFile("UI\\WorldEditData.txt", &data) <= 0 || !data) {
        fprintf(stderr, "UI_LoadMapSizes: cannot read UI\\WorldEditData.txt\n");
        return false;
    }
    Stb_IniCacheLoadBuffer(&ini, data);
    mi.FS_FreeFile(data);
    count = Stb_IniCacheFind(&ini, "MapSizes", "NumSizes");
    FOR_LOOP(i, MIN(count ? (uint32_t)atoi(count) : 0, UI_MAP_SIZES_MAX)) {
        uiMapSize_t *size = &map_sizes[num_map_sizes];
        cstring_t row = (snprintf(name, sizeof(name), "Size%02u", (unsigned)i), Stb_IniCacheFind(&ini, "MapSizes", name));
        if (row && sscanf(row, "%u,%47s", &size->area, size->key) == 2)
            num_map_sizes++;
        else
            fprintf(stderr, "UI_LoadMapSizes: invalid [MapSizes] %s=%s\n", name, row ? row : "(missing)");
    }
    Stb_IniCacheFree(&ini);
    if (!num_map_sizes)
        fprintf(stderr, "UI_LoadMapSizes: UI\\WorldEditData.txt has no [MapSizes] rows\n");
    return num_map_sizes > 0;
}

static bool UI_LoadWorldEditStrings(void) {
    void *data = NULL;
    int size;

    if (world_edit_strings)
        return true;
    if (!mi.FS_ReadFile || !mi.FS_FreeFile || !mi.MemAlloc || !mi.MemFree)
        return false;
    size = mi.FS_ReadFile("UI\\WorldEditGameStrings.txt", &data);
    if (!data || size <= 0)
        return false;
    world_edit_strings = mi.MemAlloc((size_t)size + 1);
    if (!world_edit_strings) {
        mi.FS_FreeFile(data);
        return false;
    }
    memcpy(world_edit_strings, data, (size_t)size);
    world_edit_strings[size] = '\0';
    mi.FS_FreeFile(data);
    UI_MapRemoveBom(world_edit_strings);
    return true;
}

/* Copy the value of `key` into out; false when the table or the key is missing. */
static bool UI_WorldEditString(cstring_t key, string_t out, uint32_t out_size) {
    size_t const key_len = strlen(key);

    if (!UI_LoadWorldEditStrings())
        return false;
    for (cstring_t line = world_edit_strings; *line;) {
        cstring_t const end = line + strcspn(line, "\r\n");

        if (!strncmp(line, key, key_len) && line[key_len] == '=') {
            snprintf(out, out_size, "%.*s", (int)(end - (line + key_len + 1)), line + key_len + 1);
            return true;
        }
        line = end;
        while (*line == '\r' || *line == '\n')
            line++;
    }
    return false;
}

/* Returns the localized label, or `fallback` when the string table has no such key. */
static cstring_t UI_LocalizedMapLabel(cstring_t key, cstring_t fallback) {
    static char labels[4][64];
    static uint32_t cursor;
    string_t out = labels[cursor++ & 3];

    return UI_WorldEditString(key, out, sizeof(labels[0])) && out[0] ? out : fallback;
}

cstring_t UI_MapTilesetName(uint8_t tileset) {
    switch (tileset) {
        case 'A': return UI_LocalizedMapLabel("WESTRING_LOCALE_ASHENVALE", "Ashenvale");
        case 'B': return UI_LocalizedMapLabel("WESTRING_LOCALE_BARRENS", "Barrens");
        case 'C': return UI_LocalizedMapLabel("WESTRING_LOCALE_FELWOOD", "Felwood");
        case 'D': return UI_LocalizedMapLabel("WESTRING_LOCALE_DUNGEON", "Dungeon");
        case 'F': return UI_LocalizedMapLabel("WESTRING_LOCALE_LORDAERON_FALL", "Lordaeron Fall");
        case 'G': return UI_LocalizedMapLabel("WESTRING_LOCALE_DUNGEON2", "Underground");
        case 'I': return UI_LocalizedMapLabel("WESTRING_LOCALE_ICECROWN", "Icecrown Glacier");
        case 'J': return UI_LocalizedMapLabel("WESTRING_LOCALE_DALARANRUINS", "Dalaran Ruins");
        case 'K': return UI_LocalizedMapLabel("WESTRING_LOCALE_BLACKCITADEL", "Black Citadel");
        case 'L': return UI_LocalizedMapLabel("WESTRING_LOCALE_LORDAERON_SUMMER", "Lordaeron Summer");
        case 'N': return UI_LocalizedMapLabel("WESTRING_LOCALE_NORTHREND", "Northrend");
        case 'O': return UI_LocalizedMapLabel("WESTRING_LOCALE_OUTLAND", "Outland");
        case 'Q': return UI_LocalizedMapLabel("WESTRING_LOCALE_VILLAGEFALL", "Village Fall");
        case 'V': return UI_LocalizedMapLabel("WESTRING_LOCALE_VILLAGE", "Village");
        case 'W': return UI_LocalizedMapLabel("WESTRING_LOCALE_LORDAERON_WINTER", "Lordaeron Winter");
        case 'X': return UI_LocalizedMapLabel("WESTRING_LOCALE_DALARAN", "Dalaran");
        case 'Y': return UI_LocalizedMapLabel("WESTRING_LOCALE_CITYSCAPE", "Cityscape");
        case 'Z': return UI_LocalizedMapLabel("WESTRING_LOCALE_RUINS", "Sunken Ruins");
        default: return NULL;
    }
}

/* The game names a map's size by the first WorldEditData.txt [MapSizes] band whose area (cells) holds the playable
 * area, the nine bands the World Editor shows; hand-picked limits named (2)BootyBay "Small" where retail says "Extra
 * Small". A missing label shows its key, so the gap stays visible. */
cstring_t UI_MapSizeName(uint32_t width, uint32_t height) {
    uint64_t const area = (uint64_t)width * height;

    if (!UI_LoadMapSizes())
        return UI_GetString("UNKNOWNMAP_MAPSIZE");
    FOR_LOOP(i, num_map_sizes - 1) {
        if (area <= map_sizes[i].area)
            return UI_LocalizedMapLabel(map_sizes[i].key, map_sizes[i].key);
    }
    return UI_LocalizedMapLabel(map_sizes[num_map_sizes - 1].key, map_sizes[num_map_sizes - 1].key);
}

void UI_SanitizeMapListField(string_t text) {
    if (!text)
        return;
    for (string_t p = text; *p; p++) {
        if (*p == '\n' || *p == '\r' || *p == '\t')
            *p = ' ';
    }
}

void UI_SanitizeMapInfoText(string_t text) {
    string_t out = text;
    bool after_cr = false;

    if (!text)
        return;
    for (cstring_t p = text; *p; p++) {
        bool const skip = *p == '\n' && after_cr;

        after_cr = *p == '\r';
        if (skip)
            continue;
        /* CRLF collapses to one break; a stray CR renders as a missing glyph. */
        *out++ = *p == '\t' ? ' ' : *p == '\r' ? '\n' : *p;
    }
    *out = '\0';
}
