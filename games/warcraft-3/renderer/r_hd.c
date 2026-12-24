/* r_hd.c - what the Reforged and Definitive graphics add to a picture and to a map (docs/nx/hd-graphics.md): the normal
 * and ORM maps that belong to a classic texture's name, and the reflection maps of the map's tileset. */
#include "r_hd.h"
#include "renderer/r_shader.h"
#include "renderer/r_game.h"
#include "renderer/r_post.h"
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#define HD_SETS 1024 // hd_slots; open-addressed by texture, more than a map's trees, cliffs and ground together
#define HD_DAWN 0.25f // of the day; 6:00
#define HD_DUSK 0.75f // of the day; 18:00
#define HD_TWILIGHT 0.04f // of the day; about an hour in which one map turns into the other

typedef struct { texture_t const *classic; hdTextures_t set; bool known, found; } hdSlot_t;
static hdSlot_t hd_slots[HD_SETS];
static uint32_t num_slots;

static struct { texture_t const *day, *night, *portrait, *water_day, *water_night, *waves; bool loaded; } around;

bool R_HdView(void) { return tr.scene.mode == LIGHTING_HD; }
static bool R_HdStorage(void) { return atoi(ri.CvarString("fs_graphics", "0")) != 0; }

void R_ForgetTextureSets(void) {
    memset(hd_slots, 0, sizeof(hd_slots));
    num_slots = 0;
}

/* "<stem><ending>.dds" beside a picture's own file, or NULL without a word when there is none. */
static texture_t const *R_HdPicture(cstring_t name, cstring_t ending) {
    cstring_t const dot = strrchr(name, '.'), dir = strrchr(name, '\\');
    int const stem = (int)(dot && (!dir || dot > dir) ? (size_t)(dot - name) : strlen(name));
    PATHSTR path;
    snprintf(path, sizeof(path), "%.*s%s.dds", stem, name, ending);
    bool const streamed = R_StreamLoads(true);
    texture_t const *texture = R_LoadTextureIfAny(path);
    R_StreamLoads(streamed);
    return texture;
}

bool R_HdTextures(texture_t const *classic, hdTextures_t *out) {
    if (!classic || (!R_HdView() && !R_HdStorage())) return false; /* a map is baked before its first view */
    uint32_t at = classic->texid * 2654435761u >> 22;
    while (hd_slots[at].known && hd_slots[at].classic != classic) at = (at + 1) & (HD_SETS - 1);
    hdSlot_t *slot = hd_slots + at;
    if (!slot->known) {
        cstring_t const name = R_TextureName(classic);
        if (num_slots >= HD_SETS * 3 / 4) return false;
        *slot = (hdSlot_t){ .classic = classic, .known = true };
        num_slots++;
        if (name) {
            slot->set.color = R_HdPicture(name, "_diffuse");
            slot->found = slot->set.color != NULL;
        }
        if (slot->found) slot->set.normal = R_HdPicture(name, "_normal"), slot->set.orm = R_HdPicture(name, "_orm");
    }
    if (slot->found) *out = slot->set;
    return slot->found;
}

/* The value of a tileset's letter in a section of UI\WorldEditData.txt, else that of "Default". */
static bool R_HdSetting(char const *text, cstring_t section, uint8_t tileset, string_t out, size_t size) {
    bool inside = false, found = false;
    for (char const *line = text; line; line = strchr(line, '\n') ? strchr(line, '\n') + 1 : NULL) {
        size_t const name = strlen(section);
        if (*line == '[') { inside = !strncasecmp(line + 1, section, name) && line[1 + name] == ']'; continue; }
        if (!inside) continue;
        bool const own = toupper((unsigned char)line[0]) == toupper(tileset) && line[1] == '=';
        if (!own && (found || strncasecmp(line, "Default=", 8))) continue;
        char const *value = strchr(line, '=') + 1;
        snprintf(out, size, "%.*s", (int)strcspn(value, "\r\n"), value);
        found = true;
        if (own) break;
    }
    return found;
}

static texture_t const *R_HdSurroundings(char const *text, cstring_t section, uint8_t tileset) {
    PATHSTR path;
    if (!R_HdSetting(text, section, tileset, path, sizeof(path))) {
        fprintf(stderr, "UI\\WorldEditData.txt: no [%s]\n", section);
        return NULL;
    }
    char *dot = strrchr(path, '.');
    if (dot && !strcasecmp(dot, ".tif")) strcpy(dot, ".dds");
    for (char *c = path; *c; c++) if (*c == '/') *c = '\\';
    texture_t const *texture = R_LoadTexture(path);
    if (!texture->cube) fprintf(stderr, "[%s]: %s is not a cube map\n", section, path);
    return texture->cube ? texture : NULL;
}

void R_HdRegisterMap(uint8_t tileset) {
    char *text = NULL;
    R_ForgetTextureSets();
    memset(&around, 0, sizeof(around));
    if (!R_HdStorage()) return;
    int const size = ri.FS_ReadFile("UI\\WorldEditData.txt", (void **)&text);
    around.loaded = true;
    if (size < 0 || !text) { fprintf(stderr, "UI\\WorldEditData.txt is missing: no reflections\n"); return; }
    around.day = R_HdSurroundings(text, "DayEnvironmentMap", tileset);
    around.night = R_HdSurroundings(text, "NightEnvironmentMap", tileset);
    around.portrait = R_HdSurroundings(text, "PortraitEnvironmentMap", tileset);
    around.water_day = R_HdSurroundings(text, "DayWaterEnvironmentMap", tileset);
    around.water_night = R_HdSurroundings(text, "NightWaterEnvironmentMap", tileset);
    around.waves = R_LoadTexture("ReplaceableTextures\\Water\\Water_normal.dds");
    ri.FS_FreeFile(text);
}

void R_HdBindEnvironment(bool water, float *levels, float *night) {
    bool const world = !(tr.viewDef.rdflags & RDF_NOWORLDMODEL);
    if (!around.loaded) R_HdRegisterMap('L'); /* the main menu's scenes: no map has been loaded yet */
    texture_t const *day = water ? around.water_day : world ? around.day : around.portrait;
    texture_t const *dark = water ? around.water_night : world ? around.night : NULL;
    float const phase = tr.viewDef.environmentPhase;
    float const from_day = MIN(phase - HD_DAWN, HD_DUSK - phase) / HD_TWILIGHT; /* 0 at dawn and dusk, 1 in the day */
    *night = dark ? MIN(MAX(0.5f - 0.5f * from_day, 0.0f), 1.0f) : 0.0f;
    *levels = day ? (float)day->levels : 1.0f;
    R_BindCube(day, false, HD_UNIT_ENVIRONMENT), R_BindCube(dark ? dark : day, false, HD_UNIT_ENVIRONMENT_NIGHT);
    R_BindCube(day, true, HD_UNIT_AROUND), R_BindCube(dark ? dark : day, true, HD_UNIT_AROUND_NIGHT);
}

void R_HdBindGround(texture_t const *classic) {
    defaultState_t *state = &tr.shader_default.state;
    hdTextures_t set = { .color = classic };
    state->material = 0;
    if (R_HdView() && R_HdTextures(classic, &set)) {
        state->material = (set.normal ? BZ_HD_HAS_NORMAL : 0) | (set.orm ? BZ_HD_HAS_ORM : 0);
        if (set.normal) R_BindTexture(set.normal, HD_UNIT_NORMAL);
        if (set.orm) R_BindTexture(set.orm, HD_UNIT_ORM);
    }
    R_BindTexture(set.color, 0);
}

void R_HdBeginGround(bool water) {
    defaultState_t *state = &tr.shader_default.state;
    state->material = 0;
    if (!R_HdView()) return;
    R_HdBindEnvironment(water, &state->environmentLevels, &state->night);
    if (water) R_BindTexture(around.waves, HD_UNIT_NORMAL);
}

/* Before the water of a view, whose drawing state the caller sets after it. */
void R_HdBeginWater(void) {
    if (!R_HdView()) return;
    bool const copied = R_CopyScene();
    tr.shader_default.state.scene.waterLook.x = copied ? tr.scene.waterLook.x : (float)HD_WATER_LIT;
}
