/*
 * w3_sounds.c - a map's sounds as World Editor 1.29.2's Sound Editor makes them (w3_sounds.h,
 * docs/editor/sound-editor.md): the variable a file's sound gets, what a new sound or a new piece of music holds, and
 * the regions that name a sound as their ambient sound. Read off the war3map.w3s of the 1.29.2 install's maps.
 */
#include "games/warcraft-3/common/w3_sounds.h"
#include "games/warcraft-3/common/w3_jassgen_local.h"
#include "games/warcraft-3/common/w3_regions.h"

/* The flag of a UI\SoundInfo row's Flags (comma separated) that makes its sounds 3D sounds, which stop out of range:
 * 78 of the install's sounds have both flags and each one's file is listed by such a row. */
static char const w3s_want3d[] = "WANT3D";

bool W3_SoundNameFree(w3sFile_t const *w3s, cstring_t name, int32_t except) {
    FOR_LOOP(i, w3s ? ARRAY_COUNT(w3s->sounds) : 0)
        if ((int32_t)i != except && w3s->sounds[i].name && !strcmp(w3s->sounds[i].name, name)) return false;
    return true;
}

void W3_SoundName(w3sFile_t const *w3s, cstring_t path, char *out, size_t size) {
    char base[W3S_NAME], stem[W3S_NAME];
    cstring_t const slash = strrchr(path, '\\'), file = slash ? slash + 1 : path, dot = strrchr(file, '.');
    snprintf(base, sizeof(base), "%.*s", (int)(dot ? dot - file : (ptrdiff_t)strlen(file)), file);
    W3_VarName(W3S_PREFIX, base, stem, sizeof(stem));
    snprintf(out, size, "%s", stem);
    for (uint32_t n = 1; n <= W3S_SUFFIX && !W3_SoundNameFree(w3s, out, -1); n++) snprintf(out, size, "%s%02u", stem, n);
    if (!W3_SoundNameFree(w3s, out, -1)) fprintf(stderr, "w3_sounds: every name from %s01 to %s%u is in use\n", stem, stem, W3S_SUFFIX);
}

void W3_ReleaseSound(w3sSound_t *s) {
    free(s->name), free(s->path), free(s->eax);
    *s = (w3sSound_t){ 0 };
}

bool W3_CopySound(w3sSound_t const *from, w3sSound_t *out) {
    *out = *from;
    out->name = W3_StrDup(from->name), out->path = W3_StrDup(from->path), out->eax = W3_StrDup(from->eax);
    if (out->name && out->path && out->eax) return true;
    return W3_ReleaseSound(out), false;
}

/* Whether a comma separated list holds a word. */
static bool W3S_Has(cstring_t list, cstring_t word) {
    size_t const n = strlen(word);
    for (cstring_t v = list ? list : ""; *v; v += strcspn(v, ","), v += *v == ',')
        if (strcspn(v, ",") == n && !strncasecmp(v, word, n)) return true;
    return false;
}

bool W3_NewSound(w3sFile_t const *w3s, cstring_t path, bool music, w3SoundRow_t const *row, w3sSound_t *out) {
    char name[W3S_NAME];
    W3_SoundName(w3s, path, name, sizeof(name));
    /* a label's sound and music leave every parameter unset; the label's, or none, apply in the game */
    w3sSound_t s = {
        .fadeIn = W3S_FADE, .fadeOut = W3S_FADE, .volume = W3S_UNSET, .pitch = W3S_UNSET_F, .pitchVar = W3S_UNSET_F,
        .priority = W3S_UNSET, .channel = W3S_UNSET, .minDist = W3S_UNSET_F, .maxDist = W3S_UNSET_F,
        .cutoff = W3S_UNSET_F, .coneIn = W3S_UNSET_F, .coneOut = W3S_UNSET_F, .coneVol = W3S_UNSET,
        .coneDir = { W3S_UNSET_F, W3S_UNSET_F, W3S_UNSET_F },
    };
    if (music) s.flags = W3S_MUSIC;
    else if (row) s.flags = W3S_Has(row->flags, w3s_want3d) ? W3S_3D | W3S_STOP : 0;
    else
        s = (w3sSound_t){ .flags = W3S_CUSTOM, .fadeIn = W3S_FADE, .fadeOut = W3S_FADE, .volume = W3S_VOLUME, .pitch = 1.0f,
                          .priority = W3S_PRIORITY, .maxDist = W3S_MAX_DIST, .cutoff = W3S_CUTOFF, .coneVol = W3S_VOLUME };
    s.name = W3_StrDup(name), s.path = W3_StrDup(path), s.eax = W3_StrDup(!music && row && row->eax ? row->eax : "");
    *out = s;
    if (s.name && s.path && s.eax) return true;
    return W3_ReleaseSound(out), false;
}

uint32_t W3_SoundRegions(w3rFile_t *w3r, cstring_t old, cstring_t now) {
    uint32_t count = 0;
    FOR_LOOP(i, w3r ? ARRAY_COUNT(w3r->regions) : 0) {
        w3rRegion_t *r = &w3r->regions[i];
        char *put = r->sound && !strcmp(r->sound, old) && ++count && now ? W3_StrDup(now) : NULL;
        if (put) free(r->sound), r->sound = put;
    }
    return count;
}
