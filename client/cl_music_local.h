#ifndef cl_music_local_h
#define cl_music_local_h
/* What cl_music.c plays: the names in a list and the bytes of a track (cl_music_read.c). */
#include "client.h"
#include <SDL2/SDL.h>

#define CL_MUSIC_MAX_TRACKS 32

typedef struct {
    char paths[CL_MUSIC_MAX_TRACKS][MAX_PATHLEN];
    uint32_t count;
    bool random; /* randomizes only the initial track; progression is sequential */
    uint32_t index;
    uint32_t played_mask; /* explicit one-pass playlists; max 32 tracks */
} clMusicPlaylist_t;

/* A track is read on a thread of its own: its several megabytes held the picture for 0.6 s on a Switch 2 when a map's
 * music started. One that is no longer wanted is left to end by itself. */
typedef struct clMusicRead_s {
    PATHSTR path;
    int32_t start_ms;
    uint8_t *data;
    uint32_t size;
    SDL_Thread *thread;
    SDL_atomic_t done;
    struct clMusicRead_s *next;
} clMusicRead_t;

uint32_t CL_MusicParsePlaylist(cstring_t value, clMusicPlaylist_t *playlist);
clMusicRead_t *CL_MusicStartRead(cstring_t path, int32_t start_ms); /* NULL when there is no such file */
void CL_MusicLeaveRead(clMusicRead_t **read); /* nobody waits for it any more */
void CL_MusicEndReads(bool wait); /* frees the reads that were left; `wait` before the files change that they read */

#ifdef BZ_FFMPEG
#include <libavformat/avformat.h>
/* A track in memory, so that FFmpeg reads nothing from the disk while the game draws. */
typedef struct {
    uint8_t *data;
    uint32_t size, at;
    AVIOContext *io;
} clMusicBytes_t;
bool CL_MusicOpenFormat(clMusicBytes_t *bytes, AVFormatContext **format);
void CL_MusicFreeBytes(clMusicBytes_t *bytes); /* after the format was closed */
#endif

#endif
