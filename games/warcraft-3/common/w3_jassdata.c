/*
 * w3_jassdata.c - what the map script generator asks of the game's data (w3_jassdata.h): a placed id's kind, a
 * unit's abilities, an ability's autocast orders from the Units\*AbilityFunc.txt profiles, and a sound file's label
 * from the UI\SoundInfo tables with its length from the file itself, as World Editor 1.29.2 writes them into
 * InitSounds (docs/editor/map-script.md).
 */
#include "games/warcraft-3/common/w3_jassdata.h"
#include "games/warcraft-3/common/w3_objects.h"
#include <ctype.h>

#define ID_RIFF MAKEFOURCC('R', 'I', 'F', 'F') // a WAV file's first four bytes
#define ID_WAVE MAKEFOURCC('W', 'A', 'V', 'E') // its form type, at byte 8
#define ID_FMT MAKEFOURCC('f', 'm', 't', ' ')  // the chunk with the byte rate
#define ID_DATA MAKEFOURCC('d', 'a', 't', 'a') // the chunk with the samples
#define ID_UTCO MAKEFOURCC('u', 't', 'c', 'o') // war3map.w3u's field: a unit type's team colour
#define W3_WAV_HEAD 12       // bytes; RIFF, the size and WAVE before the first chunk
#define W3_WAV_RATE 8        // bytes into the fmt chunk; where its bytes per second stand
#define W3_WAV_FMT 16        // bytes; a PCM fmt chunk: format, channels, samples and bytes per second, align, bits
#define W3_ID3_HEAD 10       // bytes; an ID3v2 tag's header, its size in the last four as 7-bit bytes
#define W3_MS 1000u          // milliseconds per second

static cstring_t const w3_sound_tables[W3_SOUND_TABLES] = {
    "UI\\SoundInfo\\AbilitySounds.slk", "UI\\SoundInfo\\AmbienceSounds.slk", "UI\\SoundInfo\\AnimSounds.slk",
    "UI\\SoundInfo\\DialogSounds.slk", "UI\\SoundInfo\\UISounds.slk", "UI\\SoundInfo\\UnitAckSounds.slk",
    "UI\\SoundInfo\\UnitCombatSounds.slk",
};

static cstring_t const w3_order_profiles[W3_ORDER_PROFILES] = {
    "Units\\CampaignAbilityFunc.txt", "Units\\CommonAbilityFunc.txt", "Units\\HumanAbilityFunc.txt",
    "Units\\ItemAbilityFunc.txt", "Units\\NeutralAbilityFunc.txt", "Units\\NightElfAbilityFunc.txt",
    "Units\\OrcAbilityFunc.txt", "Units\\UndeadAbilityFunc.txt",
};

static slkField_t const w3_sound_schema[] = {
    { "", offsetof(w3SoundRow_t, label), STB_SLK_STR }, /* the key column, SoundName */
    { "FileNames", offsetof(w3SoundRow_t, files), STB_SLK_STR },
    { "DirectoryBase", offsetof(w3SoundRow_t, dir), STB_SLK_STR },
    { "Flags", offsetof(w3SoundRow_t, flags), STB_SLK_STR },
    { "EAXFlags", offsetof(w3SoundRow_t, eax), STB_SLK_STR },
    { NULL, 0, 0 },
};

/* MPEG audio frame tables: kilobits per second by version (1, 2 and 2.5) for layer III, and samples per second. */
static uint16_t const w3_mp3_kbps[2][16] = {
    { 0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0 },
    { 0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0 },
};

/* MPEG 1's samples per second by the header's rate index; MPEG 2 has half of each, MPEG 2.5 a quarter. */
static uint32_t const w3_mp3_rate[3] = { 44100, 48000, 32000 };

/* A file's bytes with a 0 after them, for the text parsers; NULL without the file. */
static char *W3J_Text(w3JassData_t const *d, cstring_t name) {
    void *buf = NULL;
    int const size = d->read(name, &buf);
    char *text = size < 0 ? NULL : malloc((size_t)size + 1);
    if (text) memcpy(text, buf, (size_t)size), text[size] = '\0';
    if (size >= 0) d->release(buf);
    return text;
}

void W3_LoadJassData(w3JassData_t *d) {
    if (d->loaded) return;
    d->loaded = true;
    FOR_LOOP(i, W3_SOUND_TABLES) {
        char *text = W3J_Text(d, w3_sound_tables[i]);
        d->counts[i] = text ? Stb_SlkLoadBuffer(text, w3_sound_schema, (void **)&d->rows[i], sizeof(w3SoundRow_t)) : 0;
        if (!d->counts[i]) fprintf(stderr, "w3_jassdata: %s is missing or empty; its sounds get no label\n", w3_sound_tables[i]);
        free(text);
    }
    FOR_LOOP(i, W3_ORDER_PROFILES) {
        d->texts[i] = W3J_Text(d, w3_order_profiles[i]);
        if (!d->texts[i] || !Stb_IniCacheLoadBuffer(&d->orders[i], d->texts[i]))
            fprintf(stderr, "w3_jassdata: %s is missing; its abilities get no autocast order\n", w3_order_profiles[i]);
    }
}

void W3_FreeJassData(w3JassData_t *d) {
    FOR_LOOP(i, W3_SOUND_TABLES) FS_SLKFreeRows(w3_sound_schema, d->rows[i], d->counts[i], sizeof(w3SoundRow_t));
    FOR_LOOP(i, W3_ORDER_PROFILES) Stb_IniCacheFree(&d->orders[i]), free(d->texts[i]);
    memset(d->rows, 0, sizeof(d->rows)), memset(d->counts, 0, sizeof(d->counts)), memset(d->texts, 0, sizeof(d->texts));
    d->loaded = false;
}

/* The standard object an id of the map's own was made from; the id itself when it is none. */
static uint32_t W3J_Base(objFile_t const *f, uint32_t id) {
    for (uint32_t i = 0; f && i < ARRAY_COUNT(f->custom); i++) if (f->custom[i].id == id) return f->custom[i].base;
    return id;
}

bool W3_JassKind(w3JassData_t const *d, uint32_t id, w3UnitKind_t *kind) {
    uint32_t const item = W3J_Base(d->w3t, id);
    return W3_UnitKind(d->units, item != id ? item : W3J_Base(d->w3u, id), kind);
}

bool W3_JassUnitHas(w3JassData_t const *d, uint32_t unit, uint32_t ability) {
    w3UnitRow_t const *row = W3_UnitRow(d->units, W3J_Base(d->w3u, unit));
    return row && W3_UnitHas(row, ability);
}

/* A unit type's team colour: the map's own change of it (war3map.w3u's utco, on a standard unit or one of the
 * map's), else its table's. */
int32_t W3_JassTeamColor(w3JassData_t const *d, uint32_t unit) {
    w3UnitRow_t const *row = W3_UnitRow(d->units, W3J_Base(d->w3u, unit));
    int32_t color = row ? row->color : W3_NO_INDEX;
    FOR_LOOP(i, d->w3u ? ARRAY_COUNT(d->w3u->original) + ARRAY_COUNT(d->w3u->custom) : 0) {
        uint32_t const n = ARRAY_COUNT(d->w3u->original);
        objRecord_t const *r = i < n ? &d->w3u->original[i] : &d->w3u->custom[i - n];
        if ((i < n ? r->base : r->id) != unit) continue;
        FOR_EACH_ARRAY(objSet_t, set, r->sets) FOR_EACH_ARRAY(objMod_t, m, set->mods) if (m->id == ID_UTCO && m->type == OBJ_INT) color = m->value.i;
    }
    return color;
}

cstring_t W3_JassOrder(w3JassData_t *d, uint32_t ability, bool on) {
    uint32_t const base = W3J_Base(d->w3a, ability);
    char const section[5] = { (char)base, (char)(base >> 8), (char)(base >> 16), (char)(base >> 24), 0 };
    W3_LoadJassData(d);
    FOR_LOOP(i, W3_ORDER_PROFILES) {
        cstring_t const order = d->orders[i].source ? Stb_IniCacheFind(&d->orders[i], section, on ? "Orderon" : "Orderoff") : NULL;
        if (order) return order;
    }
    return "";
}

static uint32_t W3J_U32(uint8_t const *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

/* A WAV's length: its data chunk's bytes over the fmt chunk's bytes per second. */
static uint32_t W3J_WavLength(uint8_t const *data, uint32_t size) {
    uint32_t rate = 0;
    for (uint32_t p = W3_WAV_HEAD; p + 8 <= size;) {
        uint32_t const id = W3J_U32(data + p), len = W3J_U32(data + p + 4);
        if (id == ID_FMT && p + 8 + W3_WAV_RATE + 4 <= size) rate = W3J_U32(data + p + 8 + W3_WAV_RATE);
        /* rounded to the nearest millisecond, as World Editor's lengths are ((10)ExtremeCandyWar2004's 1532) */
        if (id == ID_DATA) return rate ? (uint32_t)(((uint64_t)MIN(len, size - p - 8) * W3_MS + rate / 2) / rate) : 0;
        p += 8 + len + (len & 1);
    }
    return 0;
}

/* Where an MP3's first layer III frame begins, past an ID3v2 tag, and what its header says; size without one. */
static uint32_t W3J_Mp3Frame(uint8_t const *data, uint32_t size, w3SoundFormat_t *out) {
    uint32_t p = 0;
    if (size > W3_ID3_HEAD && !memcmp(data, "ID3", 3))
        p = W3_ID3_HEAD + ((data[6] & 0x7Fu) << 21 | (data[7] & 0x7Fu) << 14 | (data[8] & 0x7Fu) << 7 | (data[9] & 0x7Fu));
    for (; p + 4 <= size; p++) {
        uint8_t const *h = data + p;
        uint32_t const ver = (h[1] >> 3) & 3, kbps = w3_mp3_kbps[ver == 3 ? 0 : 1][h[2] >> 4], rate = (h[2] >> 2) & 3;
        if (h[0] != 0xFF || (h[1] & 0xE0) != 0xE0 || ((h[1] >> 1) & 3) != 1 || !kbps || rate == 3) continue;
        *out = (w3SoundFormat_t){ .mp3 = true, .rate = w3_mp3_rate[rate] >> (ver == 3 ? 0 : ver == 2 ? 1 : 2), .bits = kbps,
                                  .channels = h[3] >> 6 == 3 ? 1 : 2, .version = ver == 3 ? 1 : 2, .layer = 3 };
        return p;
    }
    return size;
}

/* An MP3's length as World Editor takes it: the file's bits from its first frame on over that frame's bit rate, to
 * the nearest millisecond, an ID3v1 tag at the end counted in (Sound/Music/mp3Music/Comradeship.mp3: 1,748,973 bytes
 * at 112 kbit/s are the 124927 its maps' scripts hold, where its 4,782 frames play 124917). Layer III only, as the
 * game's files; 0 without a frame. TODO: a file of changing bit rate is not measured as World Editor does (Tension.mp3
 * is 19487 here and 19540 there). */
static uint32_t W3J_Mp3Length(uint8_t const *data, uint32_t size) {
    w3SoundFormat_t f;
    uint32_t const p = W3J_Mp3Frame(data, size, &f);
    return p < size ? (uint32_t)(((uint64_t)(size - p) * 8 + f.bits / 2) / f.bits) : 0;
}

static bool W3J_IsWav(uint8_t const *data, uint32_t size) {
    return size > W3_WAV_HEAD && W3J_U32(data) == ID_RIFF && W3J_U32(data + 8) == ID_WAVE;
}

uint32_t W3_SoundLength(uint8_t const *data, uint32_t size) {
    return W3J_IsWav(data, size) ? W3J_WavLength(data, size) : W3J_Mp3Length(data, size);
}

bool W3_SoundFormat(uint8_t const *data, uint32_t size, w3SoundFormat_t *out) {
    *out = (w3SoundFormat_t){ 0 };
    if (!W3J_IsWav(data, size)) return W3J_Mp3Frame(data, size, out) < size;
    for (uint32_t p = W3_WAV_HEAD; p + 8 <= size; p += 8 + W3J_U32(data + p + 4) + (W3J_U32(data + p + 4) & 1)) {
        uint8_t const *fmt = data + p + 8;
        if (W3J_U32(data + p) != ID_FMT || p + 8 + W3_WAV_FMT > size) continue;
        *out = (w3SoundFormat_t){ .rate = W3J_U32(fmt + 4), .bits = fmt[14] | fmt[15] << 8, .channels = fmt[2] | fmt[3] << 8 };
        return true;
    }
    return false;
}

/* Whether a table's row lists a path: its folder (the tables end it with a backslash; one is put between when
 * not) and one of its comma separated files. */
static bool W3J_Lists(w3SoundRow_t const *r, cstring_t path) {
    size_t dir = r->dir ? strlen(r->dir) : 0;
    if (!r->files || strncasecmp(path, r->dir ? r->dir : "", dir)) return false;
    if (dir && r->dir[dir - 1] != '\\' && path[dir++] != '\\') return false;
    cstring_t const file = path + dir;
    size_t const len = strlen(file);
    for (cstring_t f = r->files; *f; f += strcspn(f, ","), f += *f == ',') {
        while (*f == ' ') f++;
        if (strcspn(f, ",") == len && !strncasecmp(f, file, len)) return true;
    }
    return false;
}

w3SoundRow_t const *W3_SoundRow(w3JassData_t *d, cstring_t path) {
    W3_LoadJassData(d);
    FOR_LOOP(i, W3_SOUND_TABLES) FOR_LOOP(k, d->counts[i])
        if (d->rows[i][k].label && W3J_Lists(&d->rows[i][k], path)) return &d->rows[i][k];
    return NULL;
}

bool W3_JassSound(w3JassData_t *d, cstring_t path, w3JassSound_t *out) {
    void *buf = NULL;
    w3SoundRow_t const *row = W3_SoundRow(d, path);
    *out = (w3JassSound_t){ 0 };
    if (row) snprintf(d->label, sizeof(d->label), "%s", row->label), out->label = d->label;
    int const size = d->read(path, &buf);
    if (size < 0) return false;
    out->duration = W3_SoundLength(buf, (uint32_t)size);
    return d->release(buf), true;
}
