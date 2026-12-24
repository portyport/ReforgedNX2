/*
 * spoken_face.c -- The face that goes with a voice line (docs/nx/faces.md#which-line).
 *
 * A campaign's script names it on the sound; the replies of units have it in the Dialogue<race>Base tables, beside the
 * file. The client gets it in the text of the portrait's frame, behind the animation: "Portrait Talk\t<sound>\t<set>\t
 * <line>". It asks its own mixer how far the sound is, so neither a pause nor a late packet parts lips and voice.
 * CS_SPEAKER says the same of the unit in the world that the sound is attached to.
 */
#include "g_local.h"
#include "audio/script_playback.h"
#include "audio/spoken_face.h"

static w3SoundLines_t spoken_lines; /* by file */
static struct { int sound; PATHSTR set, line; } scripted; /* the last that a script started; no save has it */

/* A file name's order, by which one written with / is the same as with \ . */
static int G_FileOrder(cstring_t a, cstring_t b) {
    for (;; a++, b++) {
        int const ca = *a == '/' ? '\\' : tolower((unsigned char)*a);
        int const cb = *b == '/' ? '\\' : tolower((unsigned char)*b);
        if (ca != cb || !ca) return ca - cb;
    }
}

static int G_LineFileOrder(void const *a, void const *b) {
    cstring_t const x = ((w3SoundLine_t const *)a)->path, y = ((w3SoundLine_t const *)b)->path;
    return G_FileOrder(x ? x : "", y ? y : "");
}

void G_SetSpokenLines(w3SoundLines_t *lines) {
    W3_FreeSoundLines(&spoken_lines);
    if (!lines) return;
    spoken_lines = *lines;
    memset(lines, 0, sizeof(*lines));
    if (spoken_lines.count) qsort(spoken_lines.rows, spoken_lines.count, sizeof(*spoken_lines.rows), G_LineFileOrder);
}

void G_ResetSpokenFace(void) { memset(&scripted, 0, sizeof(scripted)); }

void G_SpeakScriptSound(gsound_t const *sound, edict_t const *speaker) {
    if (!sound->faceLine[0] || !sound->faceSet[0]) return;
    scripted.sound = sound->soundIndex;
    strlcpy(scripted.set, sound->faceSet, sizeof(scripted.set));
    strlcpy(scripted.line, sound->faceLine, sizeof(scripted.line));
    if (speaker && gi.configstring) {
        char text[sizeof(PATHSTR) * 3];
        snprintf(text, sizeof(text), "%u\t%d\t%s\t%s", (unsigned)speaker->s.number, sound->soundIndex, scripted.set, scripted.line);
        gi.configstring(CS_SPEAKER, text);
    }
    /* A scene's portrait may have been sent before its voice began. */
    FOR_LOOP(i, game.max_clients) if (game.clients[i].ps.cinematic_portrait) game.clients[i].presentation_dirty = true;
}

int G_SpokenScriptSound(void) { return scripted.sound; }

cstring_t G_SpokenAnimation(cstring_t animation, int sound) {
    static char text[sizeof(PATHSTR) * 3];
    cstring_t set = scripted.set, line = scripted.line;
    if (sound <= 0 || sound >= MAX_SOUNDS) return animation;
    if (sound != scripted.sound) {
        cstring_t const file = G_SoundIndexFile(sound);
        w3SoundLine_t const key = { .path = file };
        w3SoundLine_t const *row = file && spoken_lines.count
            ? bsearch(&key, spoken_lines.rows, spoken_lines.count, sizeof(key), G_LineFileOrder) : NULL;
        if (!row || !row->face || !row->set) return animation;
        set = row->set; line = row->face;
    }
    if (!*set || !*line) return animation;
    snprintf(text, sizeof(text), "%s\t%d\t%s\t%s", animation, sound, set, line);
    return text;
}
