#ifndef sound_labels_h
#define sound_labels_h
/* 3.0's UnitAckSounds.slk and AnimSounds.slk name lines of dialogue (ThrallYes1) where 1.29's name files beside a
 * DirectoryBase. A line's file stands in the Dialogue<race>Base tables. The game and the renderer each load the sound
 * tables for themselves, so both put the files in here. */
#include "common/stb_slk.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* `set` and `face` are where its speaker's lips are, and by what name: docs/nx/faces.md. */
typedef struct { cstring_t label, path, set, face; } w3SoundLine_t;
typedef struct { w3SoundLine_t *rows; uint32_t count; size_t longest; bool loaded; } w3SoundLines_t;
typedef uint32_t (*w3SlkLoad_t)(cstring_t filename, slkField_t const *schema, void **dest, uint32_t row_stride);
/* A decoded sound table, with where its rows keep FileNames and DirectoryBase, both STB_SLK_STR. */
typedef struct { void *rows; uint32_t count; size_t stride, files, directory; } w3SoundTable_t;

static slkField_t const w3_sound_line_schema[] = {
    { "",         offsetof(w3SoundLine_t, label), STB_SLK_STR }, /* DialogueLabel */
    { "Filepath", offsetof(w3SoundLine_t, path),  STB_SLK_STR },
    { "FacialAnimationSetFilepath", offsetof(w3SoundLine_t, set), STB_SLK_STR },
    { "FacialAnimationLabel", offsetof(w3SoundLine_t, face), STB_SLK_STR },
    { NULL, 0, 0 }
};

static inline int W3_SoundLineOrder(void const *a, void const *b) {
    return strcasecmp(((w3SoundLine_t const *)a)->label, ((w3SoundLine_t const *)b)->label);
}

/* The FileNames cell of row i if it names lines: no directory to look in, and an entry that is not a path itself. */
static inline cstring_t *W3_SoundLabelCell(w3SoundTable_t const *t, uint32_t i) {
    uint8_t *row = (uint8_t *)t->rows + i * t->stride;
    cstring_t const directory = *(cstring_t *)(row + t->directory);
    cstring_t *files = (cstring_t *)(row + t->files);
    if ((directory && *directory) || !*files) return NULL;
    for (cstring_t p = *files; *p; p += *p == ',') {
        size_t const length = strcspn(p, ",");
        if (length && strcspn(p, ",/\\.") == length) return files;
        p += length;
    }
    return NULL;
}

/* The same list with each known line's file in its place, or NULL without memory. `longest` is that of all files. */
static inline char *W3_SoundLabelFiles(cstring_t files, w3SoundLine_t const *lines, uint32_t count, size_t longest) {
    size_t entries = 1, at = 0;
    for (cstring_t p = files; (p = strchr(p, ',')); p++) entries++;
    char *out = (char *)malloc(strlen(files) + entries * longest + 1);
    if (!out) return NULL;
    for (cstring_t p = files;;) {
        int const length = (int)strcspn(p, ",");
        char label[128];
        snprintf(label, sizeof(label), "%.*s", length, p);
        w3SoundLine_t const key = { label, NULL };
        w3SoundLine_t const *line = (w3SoundLine_t const *)bsearch(&key, lines, count, sizeof(key), W3_SoundLineOrder);
        at += line && line->path && *line->path ? sprintf(out + at, "%s", line->path) : sprintf(out + at, "%.*s", length, p);
        p += length;
        if (!*p++) return out;
        out[at++] = ',';
    }
}

static inline void W3_FreeSoundLines(w3SoundLines_t *lines) {
    FS_SLKFreeRows(w3_sound_line_schema, lines->rows, lines->count, sizeof(*lines->rows));
    memset(lines, 0, sizeof(*lines));
}

/* All races' lines, by label. */
static inline void W3_LoadSoundLines(w3SoundLines_t *lines, w3SlkLoad_t load) {
    static cstring_t const races[] = { "Creeps", "Demon", "Human", "Naga", "NightElf", "Orc", "Undead" };
    lines->loaded = true;
    FOR_LOOP(r, sizeof(races) / sizeof(*races)) {
        w3SoundLine_t *rows = NULL, *all;
        char name[64];
        snprintf(name, sizeof(name), "UI\\SoundInfo\\Dialogue%sBase.slk", races[r]);
        uint32_t const added = load(name, w3_sound_line_schema, (void **)&rows, sizeof(*rows));
        if (added && (all = (w3SoundLine_t *)realloc(lines->rows, (lines->count + added) * sizeof(*all)))) {
            lines->rows = all;
            FOR_LOOP(i, added) {
                if (!rows[i].label) {
                    free((void *)rows[i].path); free((void *)rows[i].set); free((void *)rows[i].face);
                    continue;
                }
                if (rows[i].path) lines->longest = MAX(lines->longest, strlen(rows[i].path));
                lines->rows[lines->count++] = rows[i]; /* its text goes along */
            }
            free(rows);
        } else FS_SLKFreeRows(w3_sound_line_schema, rows, added, sizeof(*rows));
    }
    if (lines->count) qsort(lines->rows, lines->count, sizeof(*lines->rows), W3_SoundLineOrder);
}

/* Put the files into every row that names lines. A name no table has stays, and the sound loader reports it. `lines`
 * is loaded when the first row needs it, which none of 1.29's tables does, and is the caller's to free. */
static inline void W3_ResolveSoundLabels(w3SoundTable_t const *t, w3SoundLines_t *lines, w3SlkLoad_t load) {
    FOR_LOOP(i, t->count) {
        cstring_t *cell = W3_SoundLabelCell(t, i);
        if (cell && !lines->loaded) W3_LoadSoundLines(lines, load);
        char *files = cell && lines->count ? W3_SoundLabelFiles(*cell, lines->rows, lines->count, lines->longest) : NULL;
        if (files) free((void *)*cell), *cell = files;
    }
}

#endif
