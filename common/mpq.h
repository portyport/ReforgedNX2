#ifndef MPQ_H
#define MPQ_H

#include "shared.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SFILE_OPEN_FROM_MPQ 0
#define SFILE_INVALID_POS ((uint32_t)-1)

#ifndef MAX_PATH
#define MAX_PATH 260
#endif

#ifndef FILE_BEGIN
#define FILE_BEGIN 0
#endif

#ifndef FILE_CURRENT
#define FILE_CURRENT 1
#endif

#ifndef FILE_END
#define FILE_END 2
#endif

typedef struct {
    char cFileName[MAX_PATH];
    char *szPlainName;
    uint32_t dwHashIndex;
    uint32_t dwBlockIndex;
    uint32_t dwFileSize;
    uint32_t dwFileFlags;
    uint32_t dwCompSize;
    uint32_t dwFileTimeLo;
    uint32_t dwFileTimeHi;
    uint32_t lcLocale;
} sfileFindData_t;

bool SFileOpenArchive(cstring_t filename, uint32_t priority, uint32_t flags, handle_t *archive);
bool SFileOpenArchiveFromMemory(void const *data, uint32_t size, uint32_t flags, handle_t *archive);
bool SFileCloseArchive(handle_t archive);
/* SFileOpenArchive also opens the folder of a Reforged install, whose CASC storage then answers as one archive
 * (common/casc_reader.inc). True for a folder that is one, and for an archive opened from one. */
bool SFileIsStorageFolder(cstring_t folder);
/* Which of 3.0's three sets of art a storage opened from now on shows, and whether in its less bloody variant. */
typedef enum { GRAPHICS_CLASSIC, GRAPHICS_REFORGED, GRAPHICS_DEFINITIVE, GRAPHICS_MODES } graphicsMode_t;
void SFileSetGraphics(graphicsMode_t mode, bool teen);
/* What keeps Classic's art under another set: the options Classic Cursor and Classic Sound. Taken like the set. */
#define CLASSIC_ART_CURSOR 1u
#define CLASSIC_ART_SOUND 2u
void SFileSetClassicArt(uint32_t art);
#define CLASSIC_ART_PREFIX "Classic.art\\" /* before a name: the Classic file, whatever the set; only a storage has it */
/* The Quenching Mod (docs/nx/quenching.md): the folder tools/quenching/setup.py made, read when a storage opens, and the
 * look shown from then on, taken like the set. The Classic graphics never show it. */
typedef enum { QUENCHING_OFF, QUENCHING_VERSUS, QUENCHING_STANDARD, QUENCHING_RPG, QUENCHING_LOOKS } quenchingLook_t;
void SFileSetQuenching(cstring_t folder, quenchingLook_t look, bool light); /* light: its trees of fewer triangles */
quenchingLook_t SFileQuenching(handle_t archive);       /* what an open storage shows */
cstring_t SFileQuenchingVersion(handle_t archive);      /* "" when the folder is not there */
bool SFileQuenchingIn(handle_t archive, graphicsMode_t mode); /* whether it has what these graphics need */
/* The languages of words and of voices, as "dede"; "" or one not installed is the install's own. Taken as graphics are. */
void SFileSetLanguages(cstring_t text, cstring_t speech);
cstring_t SFileInstalledLanguages(handle_t archive, bool speech); /* "enus dede "; "" for an archive with no such thing */
/* The graphics of an open storage; Classic for any other archive. */
void SFileUseGraphics(handle_t archive); /* an open storage takes what SFileSetGraphics asked for since */
graphicsMode_t SFileGraphics(handle_t archive);
bool SFileIsStorage(handle_t archive);
uint32_t SFileCountFiles(handle_t archive);
/* True when the archive ends in Blizzard's strong signature and it verifies against the Warcraft III map key over the
 * file and `name`'s plain file name: retail's test for the Blizzard seal. `name` is the map's path on disk. */
bool SFileVerifyStrongSignature(handle_t archive, cstring_t name);

bool SFileCreateArchive(cstring_t filename, uint32_t flags, uint32_t maxFiles, handle_t *archive);
bool SFileCreateArchiveWithPrefix(cstring_t filename, void const *prefix, uint32_t prefixSize, uint32_t maxFiles,
                                  handle_t *archive);
bool SFileAddFile(handle_t archive, cstring_t sourceFile, cstring_t archivedName);
bool SFileAddFileFromBuffer(handle_t archive, cstring_t archivedName, void const *data, uint32_t size);

bool SFileOpenFileEx(handle_t archive, cstring_t fileName, uint32_t searchScope, handle_t *file);
bool SFileOpenFileFromArchiveMemory(uint8_t *data, uint32_t size, cstring_t fileName, uint32_t searchScope, handle_t *file);
bool SFileCloseFile(handle_t file);

bool SFileReadFile(handle_t file, void *buffer, uint32_t toRead, uint32_t *bytesRead, void *overlapped);
uint32_t SFileGetFileSize(handle_t file, uint32_t *highSize);
uint32_t SFileSetFilePointer(handle_t file, int32_t distance, int32_t *distanceHigh, uint32_t moveMethod);

bool SFileExtractFile(handle_t archive, cstring_t toExtract, cstring_t extracted, uint32_t flags);

handle_t SFileFindFirstFile(handle_t archive, cstring_t mask, sfileFindData_t *findData, cstring_t listFile);
bool SFileFindNextFile(handle_t find, sfileFindData_t *findData);
bool SFileFindClose(handle_t find);

#ifdef MPQ_TEST_API
bool Mpq_TestDecompressSector(uint8_t const *src, uint32_t src_size, uint8_t *dst, uint32_t dst_size, uint32_t *out_size);
uint32_t Mpq_TestHashString(char const *str, uint32_t hash_type);
bool Mpq_TestEncryptBlock(uint8_t *data, uint32_t size, uint32_t seed);
bool Mpq_TestDecryptBlock(uint8_t *data, uint32_t size, uint32_t seed);
/* Replaces Blizzard's map key in SFileVerifyStrongSignature with a test key: its modulus and private exponent, 64
 * words each, least significant first, the exponent for Mpq_TestSignStrong. NULL restores Blizzard's. */
void Mpq_TestSetStrongKey(uint32_t const *n, uint32_t const *d);
/* A 3.x object table with its skin's columns (common/casc_tables.inc); the caller frees it. */
char *Mpq_TestMergeTable(cstring_t name, cstring_t text, cstring_t skin, cstring_t balance, graphicsMode_t graphics);
void Mpq_TestSha1(void const *data, size_t size, uint8_t out[20]);
bool Mpq_TestSignStrong(uint8_t *map, uint32_t size, cstring_t name);
#endif

#ifdef __cplusplus
}
#endif

#endif
