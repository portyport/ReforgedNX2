/*
 * w3_jassgen_places.c - the parts of war3map.j World Editor 1.29.2 writes from war3map.w3r, war3map.w3c and
 * war3map.w3s (w3_jassgen.h, docs/editor/map-script.md): the globals it declares for regions, cameras and sounds, and
 * the Regions, Cameras and Sounds sections. The forms were read off the 1.29.2 maps' scripts; maptool -jassgen
 * measures them against every one.
 */
#include "games/warcraft-3/common/w3_jassgen_local.h"
#include "games/warcraft-3/common/w3_sounds.h"
#include <ctype.h>

/* A camera's fields in the order World Editor sets them, each a float of w3cCamera_t. */
static struct {
    cstring_t name;
    size_t at;
} const w3_cam_fields[] = {
    { "ZOFFSET", offsetof(w3cCamera_t, zoffset) },
    { "ROTATION", offsetof(w3cCamera_t, rotation) },
    { "ANGLE_OF_ATTACK", offsetof(w3cCamera_t, aoa) },
    { "TARGET_DISTANCE", offsetof(w3cCamera_t, distance) },
    { "ROLL", offsetof(w3cCamera_t, roll) },
    { "FIELD_OF_VIEW", offsetof(w3cCamera_t, fov) },
    { "FARZ", offsetof(w3cCamera_t, farz) },
};

void W3_VarName(cstring_t prefix, cstring_t name, char *out, size_t size) {
    size_t n = (size_t)snprintf(out, size, "%s", prefix);
    size_t len = name ? strlen(name) : 0;
    while (len && name[len - 1] == ' ') len--; /* a name's trailing spaces are not the variable's ((6)BlizzardTD) */
    for (size_t i = 0; i < len && n + 1 < size; i++) out[n++] = isalnum((unsigned char)name[i]) ? name[i] : '_';
    out[MIN(n, size - 1)] = '\0';
}

/* A global's line: the type and name in World Editor's columns, a string without a value. */
static void W3_Global(cstring_t type, cstring_t name, bool null, cstring_t eol, w3Text_t *t) {
    if (null) W3_Line(t, eol, 1, "%-23s %-26s = null", type, name);
    else W3_Line(t, eol, 1, "%-23s %s", type, name);
}

void W3_JassGlobals(w3JassIn_t const *in, cstring_t eol, w3Text_t *t) {
    char name[W3_JASS_NAME];
    W3_Line(t, eol, 1, "// Generated");
    for (uint32_t i = 0; in->w3r && i < ARRAY_COUNT(in->w3r->regions); i++)
        W3_VarName("gg_rct_", in->w3r->regions[i].name, name, sizeof(name)), W3_Global("rect", name, true, eol, t);
    for (uint32_t i = 0; in->w3c && i < ARRAY_COUNT(in->w3c->cameras); i++)
        W3_VarName("gg_cam_", in->w3c->cameras[i].name, name, sizeof(name)), W3_Global("camerasetup", name, true, eol, t);
    for (uint32_t i = 0; in->w3s && i < ARRAY_COUNT(in->w3s->sounds); i++) {
        w3sSound_t const *s = &in->w3s->sounds[i];
        W3_Global(s->flags & W3S_MUSIC ? "string" : "sound", s->name, !(s->flags & W3S_MUSIC), eol, t);
    }
    if (in->refs.len) W3_Append(t, in->refs.globals, in->refs.len);
    if (!ARRAY_COUNT(in->w3i->unitTables)) return;
    W3_Line(t, eol, 0, "");
    W3_Line(t, eol, 1, "// Random Groups");
    FOR_LOOP(n, ARRAY_COUNT(in->w3i->unitTables)) W3_Line(t, eol, 1, "integer array gg_rg_%03u", n);
}

static cstring_t W3_Bool(uint32_t v) { return v ? "true" : "false"; }

/* A sound's lines: music is its path; any other is created, takes its label's parameters when its file has one, its
 * length, and each parameter the map sets itself. */
static void W3_Sound(w3JassIn_t const *in, w3sSound_t const *s, cstring_t eol, w3Text_t *t) {
    char path[MAX_PATHLEN];
    w3JassSound_t info = { 0 };
    W3_Quote(s->path, path, sizeof(path));
    if (s->flags & W3S_MUSIC) return W3_Line(t, eol, 1, "set %s = \"%s\"", s->name, path);
    bool const found = in->data && W3_JassSound(in->data, s->path, &info);
    if (!found) fprintf(stderr, "w3_jassgen: sound %s's file %s is not found; no length is written\n", s->name, s->path);
    W3_Line(t, eol, 1, "set %s = CreateSound( \"%s\", %s, %s, %s, %u, %u, \"%s\" )", s->name, path,
            W3_Bool(s->flags & W3S_LOOPING), W3_Bool(s->flags & W3S_3D), W3_Bool(s->flags & W3S_STOP), s->fadeIn,
            s->fadeOut, s->eax ? s->eax : "");
    if (info.label) W3_Line(t, eol, 1, "call SetSoundParamsFromLabel( %s, \"%s\" )", s->name, info.label);
    if (found) W3_Line(t, eol, 1, "call SetSoundDuration( %s, %u )", s->name, info.duration);
    /* a sound without a label gets all three, unset ones as they are stored ((10)DustwallowKeys' N03Tyrande03) */
    if (!info.label || s->channel != W3S_UNSET) W3_Line(t, eol, 1, "call SetSoundChannel( %s, %d )", s->name, s->channel);
    if (!info.label || s->volume != W3S_UNSET) W3_Line(t, eol, 1, "call SetSoundVolume( %s, %d )", s->name, s->volume);
    if (!info.label || s->pitch != W3S_UNSET_F) W3_Line(t, eol, 1, "call SetSoundPitch( %s, %.1f )", s->name, s->pitch);
    if (!(s->flags & W3S_3D)) return;
    if (s->minDist != W3S_UNSET_F)
        W3_Line(t, eol, 1, "call SetSoundDistances( %s, %.1f, %.1f )", s->name, s->minDist, s->maxDist);
    if (s->cutoff != W3S_UNSET_F) W3_Line(t, eol, 1, "call SetSoundDistanceCutoff( %s, %.1f )", s->name, s->cutoff);
    if (s->coneIn != W3S_UNSET_F)
        W3_Line(t, eol, 1, "call SetSoundConeAngles( %s, %.1f, %.1f, %d )", s->name, s->coneIn, s->coneOut, s->coneVol);
    if (s->coneDir[0] != W3S_UNSET_F)
        W3_Line(t, eol, 1, "call SetSoundConeOrientation( %s, %.1f, %.1f, %.1f )", s->name, s->coneDir[0],
                s->coneDir[1], s->coneDir[2]);
}

void W3_JassSounds(w3JassIn_t const *in, cstring_t eol, w3Text_t *t) {
    if (!in->w3s || !ARRAY_COUNT(in->w3s->sounds)) return;
    W3_Header("Sounds", eol, t);
    W3_Line(t, eol, 0, "function InitSounds takes nothing returns nothing");
    FOR_EACH_ARRAY(w3sSound_t, s, in->w3s->sounds) W3_Sound(in, s, eol, t);
    W3_Line(t, eol, 0, "endfunction");
    W3_Line(t, eol, 0, "");
}

/* Each region's rectangle, then its weather and its ambient sound: at the rectangle's middle on the ground, heard
 * over its width and height. */
void W3_JassRegions(w3JassIn_t const *in, cstring_t eol, w3Text_t *t) {
    char name[W3_JASS_NAME];
    if (!in->w3r || !ARRAY_COUNT(in->w3r->regions)) return;
    W3_Header("Regions", eol, t);
    W3_Line(t, eol, 0, "function CreateRegions takes nothing returns nothing");
    W3_Line(t, eol, 1, "local weathereffect we");
    W3_Line(t, eol, 0, "");
    FOR_EACH_ARRAY(w3rRegion_t, r, in->w3r->regions) {
        float const mid[2] = { (r->rect[0] + r->rect[2]) / 2, (r->rect[1] + r->rect[3]) / 2 };
        W3_VarName("gg_rct_", r->name, name, sizeof(name));
        W3_Line(t, eol, 1, "set %s = Rect( %.1f, %.1f, %.1f, %.1f )", name, W3_R1(r->rect[0]), W3_R1(r->rect[1]), W3_R1(r->rect[2]), W3_R1(r->rect[3]));
        if (r->weather) {
            W3_Line(t, eol, 1, "set we = AddWeatherEffect( %s, '%.4s' )", name, (char const *)&r->weather);
            W3_Line(t, eol, 1, "call EnableWeatherEffect( we, true )");
        }
        if (!r->sound || !*r->sound) continue;
        W3_Line(t, eol, 1, "call SetSoundPosition( %s, %.1f, %.1f, %.1f )", r->sound, W3_R1(mid[0]), W3_R1(mid[1]),
                W3_R1(in->w3e ? W3_GroundZ(in->w3e, NULL, mid) : 0.0f));
        W3_Line(t, eol, 1, "call RegisterStackedSound( %s, true, %.1f, %.1f )", r->sound, W3_R1(r->rect[2] - r->rect[0]),
                W3_R1(r->rect[3] - r->rect[1]));
    }
    W3_Line(t, eol, 0, "endfunction");
    W3_Line(t, eol, 0, "");
}

void W3_JassCameras(w3JassIn_t const *in, cstring_t eol, w3Text_t *t) {
    char name[W3_JASS_NAME];
    if (!in->w3c || !ARRAY_COUNT(in->w3c->cameras)) return;
    W3_Header("Cameras", eol, t);
    W3_Line(t, eol, 0, "function CreateCameras takes nothing returns nothing");
    W3_Line(t, eol, 0, "");
    FOR_EACH_ARRAY(w3cCamera_t, c, in->w3c->cameras) {
        W3_VarName("gg_cam_", c->name, name, sizeof(name));
        W3_Line(t, eol, 1, "set %s = CreateCameraSetup(  )", name);
        FOR_LOOP(k, sizeof(w3_cam_fields) / sizeof(*w3_cam_fields))
            W3_Line(t, eol, 1, "call CameraSetupSetField( %s, CAMERA_FIELD_%s, %.1f, 0.0 )", name, w3_cam_fields[k].name,
                    W3_R1(*(float const *)((char const *)c + w3_cam_fields[k].at)));
        W3_Line(t, eol, 1, "call CameraSetupSetDestPosition( %s, %.1f, %.1f, 0.0 )", name, W3_R1(c->target[0]), W3_R1(c->target[1]));
        W3_Line(t, eol, 0, "");
    }
    W3_Line(t, eol, 0, "endfunction");
    W3_Line(t, eol, 0, "");
}
