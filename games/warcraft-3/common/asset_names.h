#ifndef WC3_ASSET_NAMES_H
#define WC3_ASSET_NAMES_H

#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

/* How Warcraft III data writes "no asset" in a model, art, shadow, texture or pathing texture field. The game module
 * applies it where it reads those fields (G_* callers of W3_AssetPath); the WC3 renderer applies it to model names
 * the server registered (R_GameNamesNoAsset), so a unit whose model is "none.mdl" stays a unit and draws nothing.
 *
 * The spellings are retail's own: an empty cell, "_" (UnitData pathTex, UnitUI shadows, DestructableData texFile),
 * "-" (ability art) and "none" (Doodads.slk pathTex, DestructableData.slk shadow). Custom maps reuse them with an
 * extension or a space: unit models ".mdl", " .mdl" and "none.mdl", missile art "_.mdl", AddSpecialEffect("", ...).
 * Retail loads nothing for any of them, as for any missing file; they are no files, so nothing reports them missing.
 *
 * The name before its extension decides, spaces trimmed. A directory makes it a path to a real, possibly missing, file.
 * Returns the value, or NULL when it names no asset. */
static inline char const *W3_AssetPath(char const *value) {
    static char const *const none[] = { "", "_", "-", "none" };
    char const *start = value, *end;

    if (!value || strpbrk(value, "\\/")) return value;
    end = strrchr(value, '.') ? strrchr(value, '.') : value + strlen(value);
    while (start < end && *start == ' ') start++;
    while (end > start && end[-1] == ' ') end--;
    for (size_t i = 0; i < sizeof(none) / sizeof(*none); i++)
        if (strlen(none[i]) == (size_t)(end - start) && !strncasecmp(start, none[i], (size_t)(end - start))) return NULL;
    return value;
}

/* Retail reads a pathing texture named .blp from the .tga of the same name when the .blp is missing: its own
 * UI/WorldEditData.txt names PathTextures\16x16Simple.blp and 12x12Simple.blp, which War3.mpq and War3x.mpq hold only
 * as .tga, and maps saved by the editor author pathTex "PathTextures\4x4SimpleSolid.blp" the same way. Writes the
 * .tga name for a .blp name and returns true; false for any other name. */
static inline bool W3_PathTextureTga(char const *name, char *out, size_t size) {
    char const *ext = name ? strrchr(name, '.') : NULL;
    int n;
    if (!ext || strcasecmp(ext, ".blp")) return false;
    n = snprintf(out, size, "%.*s.tga", (int)(ext - name), name);
    return n > 0 && (size_t)n < size;
}

#endif
