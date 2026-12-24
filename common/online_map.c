/* The lobby map of an Internet game, SDK-free so the join rule is tested without the EOS SDK
 * (docs/architecture/epic-online-services.md, "Maps"). */
#include "common.h"
#include "online.h"
#include "online_packet.h"

_Static_assert(4 + BZ_MAPXFER_HEADER + BZ_MAPXFER_CHUNK_EOS <= ONLINE_FRAGMENT_DATA, "a map piece must fit one P2P packet");

/* CRC-32 of the installed map, read in pieces as the LAN transfer does (FS_CrcStream), so the host's published CRC,
 * the guest's join check and the "mapready" the host compares agree; a large map is never held in memory. */
bool Online_MapCrc(cstring_t path, uint32_t *crc) {
    fsStream_t file;
    if (!FS_OpenStream(path, &file)) return false;
    bool const read = file.size && FS_CrcStream(&file, crc);
    FS_CloseStream(&file);
    return read;
}

/* What a guest does about the lobby map before it joins: play its own copy, download the host's, or stay out. An
 * unreadable copy is downloaded again, as CL_MapTransferLobby does; a different copy never plays. */
onlineMap_t Online_CheckMap(cstring_t path, uint32_t host_crc) {
    uint32_t crc = 0;
    bool const read = Online_MapCrc(path, &crc);
    return Online_MapVerdict(path, read, crc, host_crc);
}

/* Online_CheckMap's rule for a copy already read (read, with its crc): the game list reads each map once
 * (Online_MapState in online_eos.c) and asks the same question of what it remembers. */
onlineMap_t Online_MapVerdict(cstring_t path, bool read, uint32_t crc, uint32_t host_crc) {
    if (read) return crc == host_crc ? ONLINE_MAP_SAME : ONLINE_MAP_DIFFERENT;
    return FS_UserMapPathValid(path) ? ONLINE_MAP_MISSING : ONLINE_MAP_UNSAFE;
}
