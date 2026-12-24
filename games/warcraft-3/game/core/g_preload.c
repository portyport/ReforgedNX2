#include "g_local.h"

/* Preload's record and the file PreloadGenEnd writes from it (docs/games/warcraft-3/preload-files.md). Maps keep save
 * codes in these files and the parity probes write their traces through them, so the text is 1.29.2's to the byte:
 * every Preload call is recorded, from map start and not only after PreloadGenStart; PreloadGenEnd writes the whole
 * record and keeps it. PreloadGenClear and the PreloadStart and PreloadEnd boundaries empty the map's record. */
typedef struct {
    char *text; /* the recorded "\tcall Preload( ... )\r\n" lines, heap, grown by doubling */
    uint32_t len, cap; /* bytes used and allocated in text */
    uint32_t start; /* level.time of the last PreloadGenStart, for PreloadEnd's figure */
} preloadRecord_t;

#define PRELOAD_FILE_HEAD "function PreloadFiles takes nothing returns nothing\n\r\n" // 1.29.2's first lines, mixed endings and all
#define PRELOAD_FILE_TAIL "\r\n\nendfunction\n\n\r\n" // 1.29.2's last lines after PreloadEnd's figure

static preloadRecord_t g_preload;

/* One more line: a backslash doubled, as 1.29.2 writes it, a quote left as it is (measured). */
void G_PreloadRecord(cstring_t path) {
    uint32_t need = g_preload.len + (uint32_t)strlen(path) * 2 + 24;
    if (need > g_preload.cap) {
        uint32_t cap = MAX(need, g_preload.cap * 2);
        char *text = realloc(g_preload.text, cap);
        if (!text) { fprintf(stderr, "Preload: out of memory recording %s\n", path); return; }
        g_preload.text = text, g_preload.cap = cap;
    }
    g_preload.len += (uint32_t)sprintf(g_preload.text + g_preload.len, "\tcall Preload( \"");
    for (cstring_t p = path; *p; p++) {
        if (*p == '\\') g_preload.text[g_preload.len++] = '\\';
        g_preload.text[g_preload.len++] = *p;
    }
    g_preload.len += (uint32_t)sprintf(g_preload.text + g_preload.len, "\" )\r\n");
}

void G_PreloadGenClear(void) { g_preload.len = 0; }
void G_PreloadGenStart(void) { g_preload.start = level.time; }

/* The whole record to CustomMapData/<name>; PreloadEnd's figure is the game time since PreloadGenStart, where 1.29.2
 * counts real time, the loading screen included. */
bool G_PreloadGenEnd(cstring_t name) {
    PATHSTR path;
    FILE *f;
    bool ok;
    if (!Game_StoragePath(&gi, GAME_STORAGE_MAP_DATA, GAME_STORAGE_WRITE, name, path, sizeof(path))) {
        fprintf(stderr, "PreloadGenEnd: no CustomMapData path for \"%s\"\n", name);
        return false;
    }
    if (!(f = fopen(path, "wb"))) { fprintf(stderr, "PreloadGenEnd: cannot write %s\n", path); return false; }
    ok = fputs(PRELOAD_FILE_HEAD, f) >= 0 && fwrite(g_preload.text, 1, g_preload.len, f) == g_preload.len;
    ok = fprintf(f, "\tcall PreloadEnd( %.1f )" PRELOAD_FILE_TAIL, (level.time - g_preload.start) / 1000.0f) > 0 && ok;
    if (!(ok = fclose(f) == 0 && ok)) fprintf(stderr, "PreloadGenEnd: writing %s failed\n", path);
    return ok;
}

void G_PreloadReset(void) {
    free(g_preload.text);
    memset(&g_preload, 0, sizeof(g_preload));
}
