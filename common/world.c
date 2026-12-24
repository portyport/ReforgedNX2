#include "common.h"

struct world_state world = { 0 };
static PATHSTR cm_loaded_map = { 0 };
static uint32_t cm_map_checksum;

#define CM_MAP_CRC32_POLY 0xedb88320u // CRC-32 polynomial; identifies the authoritative bytes accepted by the map loader

/* Hash the exact virtual map file supplied to the format loader for Q2-style client map validation. */
static uint32_t CM_CalcMapChecksum(uint8_t const *bytes, uint32_t size) {
    uint32_t crc = 0xffffffffu;

    FOR_LOOP(i, size) {
        uint32_t bit;
        crc ^= bytes[i];
        for (bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ (CM_MAP_CRC32_POLY & (uint32_t)-(int32_t)(crc & 1));
    }
    return ~crc;
}

uint32_t SFileReadStringLength(handle_t file) {
    uint32_t filePosition = SFileSetFilePointer(file, 0, 0, FILE_CURRENT);
    uint32_t stringLength = 1;
    /* Scan in blocks: a 1-byte SFileReadFile re-inflates the whole sector, which made
     * maps with large object data (e.g. 500 KB of w3a strings) load for many minutes. */
    while (true) {
        char chunk[512];
        uint32_t got = 0;
        if (!SFileReadFile(file, chunk, sizeof(chunk), &got, NULL) && got == 0) {
            break;
        }
        if (got == 0) {
            break;
        }
        char const *nul = memchr(chunk, 0, got);
        if (nul) {
            stringLength += (uint32_t)(nul - chunk);
            break;
        }
        stringLength += got;
    }
    SFileSetFilePointer(file, filePosition, 0, FILE_BEGIN);
    return stringLength;
}

void SFileReadString(handle_t file, string_t *lppString) {
    uint32_t stringLength = SFileReadStringLength(file);
    *lppString = MemAlloc(stringLength);
    SFileReadFile(file, *lppString, stringLength, NULL, NULL);
    /* A truncated map may end without the requested NUL. */
    (*lppString)[stringLength - 1] = '\0';
}

/* A drop in CM_LoadMapFormat leaves the name and checksum of the map it refused; CM_IsMapLoaded still answers false,
 * since the half-read map is cleared first, and the next load sets both again. */
void CM_LoadMap(cstring_t mapFilename, cmLoadYield_t yield) {
    handle_t data;
    uint32_t size = 0;

    cm_map_checksum = 0;
    snprintf(cm_loaded_map, sizeof(cm_loaded_map), "%s", mapFilename ? mapFilename : "");
    data = FS_ReadFile(mapFilename, &size);
    if (data && size) {
        cm_map_checksum = CM_CalcMapChecksum((uint8_t const *)data, size);
        FS_FreeFile(data);
    } else {
        fprintf(stderr, "CM_LoadMap: unable to read map bytes for checksum %s\n", mapFilename ? mapFilename : "");
        if (data) FS_FreeFile(data);
    }
    yield();
    CM_LoadMapFormat(mapFilename, yield);
}

uint32_t CM_GetMapChecksum(void) { return cm_map_checksum; }

bool CM_IsMapLoaded(cstring_t mapFilename) {
    return world.map && mapFilename && !strcmp(cm_loaded_map, mapFilename);
}

doodad_t *CM_GetDoodads(void) {
    return world.doodads;
}

uint32_t CM_GetLocalPlayerNumber(void) {
    FOR_LOOP(i, MAX_PLAYERS) {
        mapPlayer_t const *player = world.info.players + i;
        if (player->playerType == kPlayerTypeHuman)
            return i;
    }
    return 0;
}

mapInfo_t const *CM_GetMapInfo(void) {
    return &world.info;
}

void CM_ReleaseModel(void) {
    CM_FreeMapInfo(&world.info);
}
