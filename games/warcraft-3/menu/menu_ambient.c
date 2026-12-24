/*
 * menu_ambient.c — a glue screen's looping ambient sound by its UI\SoundInfo\AmbienceSounds.slk name, as the campaign
 * screen plays its campaign's AmbientSound (UI\CampaignStrings.txt: "you can set which ambient sound to play on this
 * screen using the AmbientSound key"; #857). The client loops the file on the ambient bus (menu.h PlayAmbient).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "menu_local.h"
#include "common/stb_slk.h"

typedef struct {
    cstring_t name, FileNames, DirectoryBase;
    float     Volume;
} menuAmbience_t;

static slkField_t const ambience_schema[] = {
    { "",              offsetof(menuAmbience_t, name),          STB_SLK_STR   },
    { "FileNames",     offsetof(menuAmbience_t, FileNames),     STB_SLK_STR   },
    { "DirectoryBase", offsetof(menuAmbience_t, DirectoryBase), STB_SLK_STR   },
    { "Volume",        offsetof(menuAmbience_t, Volume),        STB_SLK_FLOAT },
    { NULL },
};

/* Plays AmbienceSounds.slk's row `name` as the screen's loop: DirectoryBase and its first file (every glue screen loop
 * names one) at Volume over 127, the SLK's scale. NULL or "" stops it, and so does a name the table lacks, with a
 * warning, so a screen never keeps the loop of the one before it. */
void UI_PlayAmbient(cstring_t name) {
    menuAmbience_t *rows = NULL;
    void *buffer = NULL;
    uint32_t count = 0;
    PATHSTR path = "";
    float volume = 0;

    if (name && *name && mi.FS_ReadFile("UI\\SoundInfo\\AmbienceSounds.slk", &buffer) > 0 && buffer)
        count = Stb_SlkLoadBuffer(buffer, ambience_schema, (void **)&rows, sizeof(*rows));
    if (buffer) mi.FS_FreeFile(buffer);
    FOR_LOOP(i, count) {
        menuAmbience_t const *row = rows + i;
        cstring_t dir = row->DirectoryBase ? row->DirectoryBase : "";
        size_t const len = strlen(dir);
        if (!row->name || strcasecmp(row->name, name) || !row->FileNames || !*row->FileNames) continue;
        snprintf(path, sizeof(path), "%s%s%.*s", dir, len && dir[len - 1] != '\\' ? "\\" : "",
                 (int)strcspn(row->FileNames, ","), row->FileNames);
        volume = MAX(0.0f, MIN(1.0f, row->Volume / 127.0f));
        break;
    }
    FS_SLKFreeRows(ambience_schema, rows, count, sizeof(*rows));
    if (name && *name && !path[0]) fprintf(stderr, "UI: ambient sound '%s' is not in UI\\SoundInfo\\AmbienceSounds.slk\n", name);
    mi.PlayAmbient(path[0] ? path : NULL, volume);
}
