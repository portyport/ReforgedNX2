#ifndef W3_JASSDATA_H
#define W3_JASSDATA_H

#include "games/warcraft-3/common/w3_units.h"
#include "common/stb_slk.h"

/* What the map script generator asks of the game's data and the map's own objects (w3_jassgen.h's w3JassIn_t.data):
 * what a placed id is, whether a unit holds gold or is a way gate, the order string of an ability's autocast, and a
 * sound file's label and length. Read through the caller's reader, which finds a file in the map first and then in
 * the data archives, as the game does. Owned by the editor (ed_mapscript.c) and maptool -jassgen. */

#define W3_SOUND_TABLES 7     // UI\SoundInfo tables that list sound files by label (w3_sound_tables)
#define W3_ORDER_PROFILES 8   // Units\*AbilityFunc.txt profiles that hold the abilities' order strings

/* A row of a UI\SoundInfo table: the label, its files (comma separated) and the folder they lie in; its flags (comma
 * separated, WANT3D among them) and its EAX setting, which a new sound of one of its files takes (w3_sounds.c). */
typedef struct {
    char *label, *files, *dir, *flags, *eax;
} w3SoundRow_t;

typedef struct {
    int (*read)(cstring_t name, void **buf); /* a file's bytes and their count, below 0 without it */
    void (*release)(void *buf);
    w3UnitTables_t const *units;             /* the unit and item tables */
    objFile_t const *w3u, *w3t, *w3a;        /* the map's own units, items and abilities; NULL: none */
    w3SoundRow_t *rows[W3_SOUND_TABLES];
    uint32_t counts[W3_SOUND_TABLES];
    char *texts[W3_ORDER_PROFILES];
    stbIniCache_t orders[W3_ORDER_PROFILES];
    char label[64];                          /* the label W3_JassSound found last */
    bool loaded;
} w3JassData_t;

/* What World Editor reads of a sound's file for InitSounds: the label of the UI\SoundInfo row listing the file (NULL:
 * none, as for an imported file) and how long it plays, in milliseconds. */
typedef struct {
    cstring_t label;
    uint32_t duration;
} w3JassSound_t;

/* The sound and order tables, read once; a missing one is logged and its answers are none. */
void W3_LoadJassData(w3JassData_t *d);
void W3_FreeJassData(w3JassData_t *d);
/* What a placed id is, a unit of the map's own by the unit it was made from; false when no table lists it. */
bool W3_JassKind(w3JassData_t const *d, uint32_t id, w3UnitKind_t *kind);
/* Whether a unit (or the one a unit of the map's own was made from) has an ability in UnitAbilities.slk. */
bool W3_JassUnitHas(w3JassData_t const *d, uint32_t unit, uint32_t ability);
/* The player colour a unit's type wears whoever owns it (UnitUI.slk teamColor, as a mercenary camp's); W3_NO_INDEX:
 * its owner's. */
int32_t W3_JassTeamColor(w3JassData_t const *d, uint32_t unit);
/* The order that turns an ability's autocast on or off (its profile's Orderon, Orderoff); "" when it has none. */
cstring_t W3_JassOrder(w3JassData_t *d, uint32_t ability, bool on);
/* The UI\SoundInfo row that lists a sound file; NULL when none does (an imported file). */
w3SoundRow_t const *W3_SoundRow(w3JassData_t *d, cstring_t path);
/* A sound file's label and length; false when the reader does not find the file or it is no WAV or MP3. */
bool W3_JassSound(w3JassData_t *d, cstring_t path, w3JassSound_t *out);
/* A WAV's or MP3's length in milliseconds; 0 when the bytes are neither. */
uint32_t W3_SoundLength(uint8_t const *data, uint32_t size);

/* What a sound file holds, as World Editor's Sound Editor words it (WESTRING_SNE_FORMAT_WAV and _MP3): samples per
 * second, a WAV's bits per sample or an MP3's kilobits per second, channels, and an MP3's MPEG version (1 or 2; 2.5
 * counts as 2) and layer. */
typedef struct {
    bool mp3;
    uint32_t rate, bits, channels, version, layer;
} w3SoundFormat_t;

/* False when the bytes are no WAV with a fmt chunk and no MP3 with a layer III frame. */
bool W3_SoundFormat(uint8_t const *data, uint32_t size, w3SoundFormat_t *out);

#endif
