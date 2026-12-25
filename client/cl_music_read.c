/*
 * cl_music_read.c - the names in a list of tracks, and a track's bytes, read beside the game (cl_music.c plays them).
 */
#include "cl_music_local.h"
#include "common/audio_name.h"
#include "sound/s_local.h"
#ifdef BZ_FFMPEG
#include <libavutil/mem.h>
#endif

#define CL_MUSIC_IO_BYTES 32768 // what FFmpeg takes at a time from a track in memory

static void CL_MusicTrimPath(cstring_t start, size_t length, string_t out, size_t out_size) {
    cstring_t end = start + length;

    while (start < end && (*start == ' ' || *start == '\t' || *start == '\r' || *start == '\n')) start++;
    while (end > start && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r' || end[-1] == '\n')) end--;
    if (!out || !out_size) return;
    snprintf(out, out_size, "%.*s", (int)MIN((size_t)(end - start), out_size - 1), start);
}

uint32_t CL_MusicParsePlaylist(cstring_t value, clMusicPlaylist_t *playlist) {
    cstring_t cursor;

    if (!playlist) return 0;
    memset(playlist, 0, sizeof(*playlist));
    if (!value) return 0;

    cursor = value;
    while (*cursor && playlist->count < CL_MUSIC_MAX_TRACKS) {
        cstring_t semi = strchr(cursor, ';');
        cstring_t comma = strchr(cursor, ',');
        cstring_t separator = NULL;
        size_t length;

        if (semi && comma) separator = semi < comma ? semi : comma;
        else separator = semi ? semi : comma;
        length = separator ? (size_t)(separator - cursor) : strlen(cursor);
        CL_MusicTrimPath(cursor, length, playlist->paths[playlist->count],
                         sizeof(playlist->paths[playlist->count]));
        if (playlist->paths[playlist->count][0]) playlist->count++;
        if (!separator) break;
        cursor = separator + 1;
    }
    return playlist->count;
}

static clMusicRead_t *music_left; /* reads nobody waits for */

static int CL_MusicReadMain(void *data) {
    clMusicRead_t *const read = data;
    read->data = S_ReadAudioFile(read->path, &read->size);
    SDL_AtomicSet(&read->done, 1);
    return 0;
}

void CL_MusicLeaveRead(clMusicRead_t **read) {
    if (!*read) return;
    (*read)->next = music_left;
    music_left = *read;
    *read = NULL;
}

void CL_MusicEndReads(bool wait) {
    clMusicRead_t **link = &music_left;
    while (*link) {
        clMusicRead_t *const read = *link;
        if (!wait && !SDL_AtomicGet(&read->done)) { link = &read->next; continue; }
        *link = read->next;
        if (read->thread) SDL_WaitThread(read->thread, NULL);
        FS_FreeFile(read->data);
        free(read);
    }
}

static bool CL_MusicFileExists(cstring_t path) {
    char other[512];
    bool found = FS_FileExists(path);
    for (uint32_t i = 0; !found && Audio_OtherName(path, i, other, sizeof(other)); i++) found = FS_FileExists(other);
    return found;
}

clMusicRead_t *CL_MusicStartRead(cstring_t path, int32_t start_ms) {
    clMusicRead_t *read;
    if (!path || !*path || !CL_MusicFileExists(path) || !(read = calloc(1, sizeof(*read)))) return NULL;
    snprintf(read->path, sizeof(read->path), "%s", path);
    read->start_ms = start_ms;
    if (!(read->thread = SDL_CreateThread(CL_MusicReadMain, "music-read", read))) CL_MusicReadMain(read);
    return read;
}

#ifdef BZ_FFMPEG
static int CL_MusicReadBytes(void *user, uint8_t *out, int count) {
    clMusicBytes_t *const bytes = user;
    uint32_t const left = bytes->size - bytes->at;
    if (count <= 0 || !left) return AVERROR_EOF;
    count = (int)MIN((uint32_t)count, left);
    memcpy(out, bytes->data + bytes->at, (size_t)count);
    bytes->at += (uint32_t)count;
    return count;
}

static int64_t CL_MusicSeekBytes(void *user, int64_t offset, int whence) {
    clMusicBytes_t *const bytes = user;
    whence &= ~AVSEEK_FORCE;
    if (whence == AVSEEK_SIZE) return bytes->size;
    if (whence == SEEK_CUR) offset += bytes->at;
    else if (whence == SEEK_END) offset += bytes->size;
    else if (whence != SEEK_SET) return AVERROR(EINVAL);
    if (offset < 0 || offset > (int64_t)bytes->size) return AVERROR(EINVAL);
    bytes->at = (uint32_t)offset;
    return offset;
}

bool CL_MusicOpenFormat(clMusicBytes_t *bytes, AVFormatContext **format) {
    uint8_t *buffer = av_malloc(CL_MUSIC_IO_BYTES);
    if (!buffer) return false;
    if (!(bytes->io = avio_alloc_context(buffer, CL_MUSIC_IO_BYTES, 0, bytes, CL_MusicReadBytes, NULL, CL_MusicSeekBytes))) {
        av_free(buffer);
        return false;
    }
    if (!(*format = avformat_alloc_context())) return false;
    (*format)->pb = bytes->io;
    return avformat_open_input(format, NULL, NULL, NULL) >= 0 &&
           avformat_find_stream_info(*format, NULL) >= 0;
}

void CL_MusicFreeBytes(clMusicBytes_t *bytes) {
    if (bytes->io) av_freep(&bytes->io->buffer);
    avio_context_free(&bytes->io);
    FS_FreeFile(bytes->data);
    *bytes = (clMusicBytes_t){0};
}
#endif
