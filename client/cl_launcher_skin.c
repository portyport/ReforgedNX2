/*
 * cl_launcher_skin.c - the launcher's look and sound, taken from the install in use (docs/first-run-setup.md, "The
 * look"): its archives are opened for the launcher only, and the game says in its config.cfg what to take from them
 * (the cl_launcher_skin_* cvars, games/warcraft-3/share/config.cfg): the main-menu scene, logo, music and font, the
 * painting over the news, the accent colour, the click and the sound the launcher starts with. A value "@Key" is a key
 * of the game's theme file (cl_launcher_theme, section cl_launcher_theme_section), looked up as Key_V0 for the first
 * edition and Key_V1 for the second, then as Key; a cvar named with _v0 or _v1 holds one edition's value. Engine code:
 * it names no game file of its own.
 */
#include "client.h"
#include "client/cl_launcher.h"
#include "common/stb_slk.h"
#include "sound/s_local.h"

#define SKIN_PATH_MAX 1024 // bytes; one asset value: a path, or a playlist of paths the theme lists with ';'
#define SKIN_START_GAP 400 // milliseconds; the start sound waits this long, so it does not clip on the device's opening
#define SKIN_MUSIC_FADE_MS 1200 // milliseconds; gentle fade-in when launcher music starts, resumes or switches edition
#define SKIN_MUSIC_VOLUME_DEFAULT 0.14f // linear gain (~-17 dB); fallback ambient music share when cvar is unset
#define SKIN_START_VOLUME_DEFAULT 0.2f  // linear gain (~-14 dB); fallback startup greeting share when cvar is unset
#define SKIN_CLICK_VOLUME_DEFAULT 0.35f // linear gain; fallback subtle click share when cvar is unset
#define SKIN_SWITCH_MS 260 // milliseconds; edition switch accent blend and scene veil fade duration
#define SKIN_CURSOR_REF_H 720u   // pixels; minimum reference window height for cursor capture at 1.0 UI scale
#define SKIN_CURSOR_MAX_H 2880u  // pixels; upper clamp on cursor capture reference height (4x HiDPI)
#define SKIN_CURSOR_RATIO 0.12f  // fraction of reference height; offscreen capture canvas headroom
#define SKIN_CURSOR_MIN_DIM 96u  // pixels; minimum offscreen cursor capture side (room for margins and hotspot)
#define SKIN_CURSOR_MAX_DIM 256u // pixels; maximum offscreen cursor capture side (covers up to 4x HiDPI)

/* Where each of the painting's four tiles lies in the whole picture, in the order the skin lists them: top left, top
 * right, bottom left, bottom right, as the game cuts its loading screens. */
static struct { float x, y; } const skin_tiles[] = {
    { 0, 0 },
    { 1, 0 },
    { 0, 1 },
    { 1, 1 },
};
#define SKIN_TILES (sizeof(skin_tiles) / sizeof(*skin_tiles))

static struct {
    bool wc3;                          /* an install lent its archives */
    bool tft;                          /* that install has The Frozen Throne */
    bool shown_tft;                    /* the edition the skin shows */
    PATHSTR path;                      /* install folder whose archives are currently mounted */
    handle_t archives[3];              /* War3.mpq, War3x.mpq, War3Patch.mpq mounted for the launcher */
    stbIniCache_t theme;               /* the game's theme file, for the "@Key" values */
    model_t *menu, *logo;              /* the edition's main-menu scene and logo */
    uint32_t menu_time, logo_time;
    texture_t *art[SKIN_TILES];        /* the painting over the news; NULL tiles when the skin names none */
    texture_t *edition_icon[2];        /* optional per-edition crest icons (cl_launcher_skin_icon_v0/_v1) */
    texture_t *app_icon;               /* optional title-bar emblem (cl_launcher_skin_app_icon) */
    color32_t accent, prev_accent;     /* current target accent and previous edition's accent for smooth transition */
    uint32_t switch_at;                /* SDL_GetTicks when the current edition switch began */
    bool switching;                    /* true while an edition switch transition is in flight */
    bool edition_ready;                /* CL_SkinEdition has run once: later calls animate the transition */
    char font[MAX_PATHLEN];            /* the game's display font; empty: Noto Sans */
    char expansion[8];                 /* fs_expansion before the launcher: The Frozen Throne art needs it on */
    bool sound;                        /* the sound device opened */
    bool sound_pending;                /* defer S_Init/CL_MusicInit until after frame 1 presents */
    uint32_t start_at;                 /* SDL_GetTicks when the start sound is due; 0: played or none */
    bool music;                        /* the edition's music is playing */
    SDL_Cursor *cursor;                /* hardware OS cursor captured from re.CaptureCursor for native-Hz motion */
    uint32_t cursor_ref_h;             /* scaled reference height (SKIN_CURSOR_REF_H * scale) cursor was captured for */
    bool cursor_tried;                 /* re.CaptureCursor was attempted for the current install and scale */
    bool cursor_hidden;                /* true while the software-cursor fallback hid the OS pointer */
} skin;

/* An asset of the launcher for a specific edition (0 or 1), into out ("" when the skin names none). */
static string_t CL_SkinAssetFor(cstring_t name, int edition, string_t out, size_t size) {
    char var[64], key[96];
    snprintf(var, sizeof(var), "cl_launcher_skin_%s_v%d", name, edition);
    cstring_t value = Cvar_String(var, "");
    if (!*value) snprintf(var, sizeof(var), "cl_launcher_skin_%s", name), value = Cvar_String(var, "");
    if (*value != '@') return snprintf(out, size, "%s", value), out;
    cstring_t const section = Cvar_String("cl_launcher_theme_section", "");
    snprintf(key, sizeof(key), "%s_V%d", value + 1, edition);
    cstring_t found = Stb_IniCacheFind(&skin.theme, section, key);
    if (!found) found = Stb_IniCacheFind(&skin.theme, section, value + 1);
    if (!found) fprintf(stderr, "launcher: the theme names no %s for %s\n", value + 1, name);
    snprintf(out, size, "%s", found ? found : "");
    return out;
}

static string_t CL_SkinAsset(cstring_t name, string_t out, size_t size) {
    return CL_SkinAssetFor(name, skin.shown_tft, out, size);
}

cstring_t CL_SkinFont(void) { return skin.font[0] ? skin.font : NULL; }
color32_t CL_SkinAccent(void) { return skin.accent.a ? skin.accent : (color32_t){ 22, 102, 216, 255 }; }
bool CL_SkinHasScene(void) { return skin.wc3 && skin.menu != NULL; }
texture_t const *CL_SkinEditionIcon(bool tft) { return skin.wc3 ? skin.edition_icon[tft ? 1 : 0] : NULL; }
texture_t const *CL_SkinAppIcon(void) { return skin.wc3 ? skin.app_icon : NULL; }

/* Progress of the edition switch animation (0..1): 1 once finished or before any switch. */
static float CL_SkinSwitchT(void) {
    if (!skin.switching) return 1.0f;
    uint32_t const elapsed = SDL_GetTicks() - skin.switch_at;
    if (elapsed >= SKIN_SWITCH_MS) return skin.switching = false, 1.0f;
    float const t = (float)elapsed / SKIN_SWITCH_MS;
    return 1.0f - (1.0f - t) * (1.0f - t); /* ease-out quadratic */
}

/* Smoothly blended display accent across edition switches; matches CL_SkinAccent once settled. */
color32_t CL_SkinLiveAccent(void) {
    color32_t const target = CL_SkinAccent();
    float const t = CL_SkinSwitchT();
    return t >= 1.0f || !skin.prev_accent.a ? target : CL_SetupMix(skin.prev_accent, target, t);
}

/* Fading veil strength (1 -> 0) right after an edition switch so the 3D scene crossfades softly. */
float CL_SkinTransition(void) { return 1.0f - CL_SkinSwitchT(); }

/* A clamped linear gain (0..1) from cl_launcher_skin_<name>; fallback when unset. */
static float CL_SkinVolume(cstring_t name, float fallback) {
    char value[64];
    float const raw = *CL_SkinAsset(name, value, sizeof(value)) ? (float)atof(value) : fallback;
    return MAX(0.0f, MIN(1.0f, raw));
}

/* Mirror the player's saved Sound options into the launcher's mixer so master, effects/interface volume, dynamics and
 * mono carry over from config.cfg instead of leaving the mixer at S_MIX_DEFAULT (full scale). */
static void CL_SkinApplyMix(void) {
    float const sfx_vol = Cvar_Value("s_volume", 1.0f);
    float const ui_vol = Cvar_Value("s_uivolume", 1.0f);
    soundMix_t const mix = {
        .master = Cvar_Value("s_mastervolume", 1.0f),
        .bus = {
            [S_BUS_EFFECTS] = sfx_vol,
            [S_BUS_VOICE] = Cvar_Value("s_voicevolume", 1.0f),
            [S_BUS_AMBIENT] = Cvar_Value("s_ambientvolume", 1.0f),
            [S_BUS_INTERFACE] = ui_vol * sfx_vol,
        },
        .range = (soundRange_t)Cvar_Integer("s_dynamics", S_RANGE_WIDE),
        .mono = Cvar_Integer("s_mono", 0) != 0,
    };
    S_SetMix(&mix);
}

/* The edition's music when the window has the focus and the player wants it (Settings, cl_launcher_music); behind the
 * game it started, or turned off, none. Starts and resumes with a smooth fade-in instead of jumping abruptly. */
static void CL_SkinMusicFollow(bool focused) {
    char list[SKIN_PATH_MAX];
    bool const want = skin.sound && focused && Cvar_Integer("cl_launcher_music", 1);
    if (want == skin.music) return;
    skin.music = want;
    if (!want) {
        CL_MusicStopMenu();
        return;
    }
    if (!*CL_SkinAsset("music", list, sizeof(list))) {
        skin.music = false;
        return;
    }
    /* behind the launcher, not at full blast: the skin's quiet ambient share of the player's own music volume */
    float const share = CL_SkinVolume("music_volume", SKIN_MUSIC_VOLUME_DEFAULT);
    CL_MusicSetVolume((int32_t)(127 * share));
    CL_MusicPlayMenuFade(CL_SkinAsset("music", list, sizeof(list)), SKIN_MUSIC_FADE_MS);
}

/* The menu art of an install: its archives are opened for the launcher only, with the sound device for its music,
 * click and start sound. Switching to another folder unloads the old archives and mounts the new install so moving
 * from a RoC-only folder to RoC+TFT immediately unlocks expansion art, logo, music and icons. Loading the caller's
 * edition directly avoids mounting and discarding the other edition's 3D scene and art at startup. */
void CL_SkinLoadEdition(wc3Data_t const *source, bool tft) {
    static cstring_t const names[3] = { "War3.mpq", "War3x.mpq", "War3Patch.mpq" };
    char path[SKIN_PATH_MAX];

    if (!source || !source->roc) return;
    if (skin.wc3 && !strcmp(skin.path, source->path) && skin.tft == source->tft) {
        CL_SkinEdition(tft);
        return;
    }
    bool const reload = skin.wc3;
    if (reload) CL_SkinUnload();
    for (int i = 0; i < 3; i++) {
        PATHSTR file;
        if ((i == 1 && !source->tft) || (i == 2 && !source->old_patch)) continue;
        if (FS_IsArchiveMounted(names[i])) continue; /* already the game's; not ours to close */
        if (WC3Data_ArchivePath(source->path, names[i], file, sizeof(file))) skin.archives[i] = FS_AddArchive(file);
    }
    if (!skin.archives[0] && !FS_IsArchiveMounted("War3.mpq")) return;
    /* The file system hides War3x.mpq content unless The Frozen Throne is the active edition. */
    snprintf(skin.expansion, sizeof(skin.expansion), "%s", Cvar_String("fs_expansion", "0"));
    snprintf(skin.path, sizeof(skin.path), "%s", source->path);
    skin.tft = source->tft;
    if (source->tft) Cvar_Set("fs_expansion", "1");
    skin.wc3 = true;
    cstring_t const theme = Cvar_String("cl_launcher_theme", "");
    /* Skip empty theme paths: FS_ReadLooseFile("") opens the directory itself and overflows MemAlloc. */
    if (*theme && !Stb_IniCacheLoad(&skin.theme, theme))
        fprintf(stderr, "launcher: no theme file %s; its keys stay empty\n", theme);
    for (int e = 0; e < 2; e++)
        if (*CL_SkinAssetFor("icon", e, path, sizeof(path))) skin.edition_icon[e] = re.LoadTexture(path);
    if (*CL_SkinAssetFor("app_icon", 0, path, sizeof(path))) skin.app_icon = re.LoadTexture(path);
    /* Defer audio device opening until after the first frame presents so PipeWire/ALSA init never delays frame 1. */
    skin.sound_pending = true;
    /* Only play the start greeting on first load, not again when the player switches folders mid-session. */
    skin.start_at = !reload && *CL_SkinAsset("start_sound", path, sizeof(path)) ? SDL_GetTicks() + SKIN_START_GAP : 0;
    CL_SkinEdition(tft);
}

/* Open the audio device and music player after frame 1 presents (or immediately on the first click). */
void CL_SkinInitAudio(void) {
    if (!skin.wc3 || !skin.sound_pending) return;
    skin.sound_pending = false;
    skin.sound = S_Init(); /* after the archives: the game's sound tables are in them */
    if (!skin.sound) fprintf(stderr, "launcher: no sound device; the launcher stays silent\n");
    else CL_SkinApplyMix();
    CL_MusicInit();
}

void CL_SkinLoad(wc3Data_t const *source) { CL_SkinLoadEdition(source, source && source->tft); }

/* The edition's own look: its main-menu scene and logo, the painting over the news, the accent, the display font and
 * its music. fs_expansion follows, since War3x.mpq hides the Reign of Chaos scene's files. */
void CL_SkinEdition(bool tft) {
    char path[SKIN_PATH_MAX];
    unsigned r, g, b;
    if (!skin.wc3) return;
    bool const next_tft = tft && skin.tft;
    if (skin.edition_ready && next_tft == skin.shown_tft) return;
    if (skin.edition_ready)
        skin.prev_accent = CL_SkinLiveAccent(), skin.switch_at = SDL_GetTicks(), skin.switching = true;
    skin.shown_tft = next_tft;
    skin.edition_ready = true;
    Cvar_Set("fs_expansion", skin.shown_tft ? "1" : "0");
    skin.menu = *CL_SkinAsset("scene", path, sizeof(path)) ? re.LoadModel(path) : NULL;
    skin.logo = *CL_SkinAsset("logo", path, sizeof(path)) ? re.LoadModel(path) : NULL;
    skin.menu_time = 0, skin.logo_time = SDL_GetTicks();
    memset(skin.art, 0, sizeof(skin.art));
    char *next = CL_SkinAsset("art", path, sizeof(path)), *tile;
    for (uint32_t i = 0; i < SKIN_TILES && (tile = strtok_r(next, ";", &next)); i++) skin.art[i] = re.LoadTexture(tile);
    if (path[0] && !skin.art[SKIN_TILES - 1])
        fprintf(stderr, "launcher: the painting needs %u tiles separated by ';'\n", (unsigned)SKIN_TILES);
    skin.accent = sscanf(CL_SkinAsset("accent", path, sizeof(path)), "%u %u %u", &r, &g, &b) == 3
                      ? (color32_t){ (uint8_t)r, (uint8_t)g, (uint8_t)b, 255 } : (color32_t){ 0 };
    CL_SkinAsset("font", skin.font, sizeof(skin.font));
    look.font_height = 0; /* the fonts again, in the game's face */
    if (skin.music) skin.music = false, CL_SkinMusicFollow(true); /* the other edition's music */
}

static void CL_SkinCursorShow(bool show) {
    if (skin.cursor_hidden == !show) return;
    skin.cursor_hidden = !show;
    SDL_ShowCursor(show ? SDL_ENABLE : SDL_DISABLE);
}

static void CL_SkinCursorRelease(void) {
    if (skin.cursor) {
        if (SDL_GetCursor() == skin.cursor) SDL_SetCursor(SDL_GetDefaultCursor());
        SDL_FreeCursor(skin.cursor);
        skin.cursor = NULL;
    }
    skin.cursor_ref_h = 0, skin.cursor_tried = false;
    CL_SkinCursorShow(true);
}

void CL_SkinUnload(void) {
    CL_SkinCursorRelease();
    if (skin.music) CL_MusicStopMenu();
    if (skin.sound) CL_MusicShutdown(), S_Shutdown();
    Stb_IniCacheFree(&skin.theme);
    for (int i = 0; i < 3; i++) FS_RemoveArchive(skin.archives[i]);
    if (skin.wc3) Cvar_Set("fs_expansion", skin.expansion);
    memset(&skin, 0, sizeof(skin));
}

/* Once a frame: sync the player's mix, play the attenuated start greeting when due (skipped if unfocused or muted),
 * and keep music following focus and cl_launcher_music. */
void CL_SkinFrame(bool focused) {
    char path[SKIN_PATH_MAX];
    if (skin.sound) CL_SkinApplyMix();
    if (skin.start_at && SDL_GetTicks() >= skin.start_at) {
        skin.start_at = 0;
        if (focused && skin.sound && Cvar_Integer("cl_launcher_music", 1)) {
            float const vol = CL_SkinVolume("start_volume", SKIN_START_VOLUME_DEFAULT);
            if (vol > 0.0f && *CL_SkinAsset("start_sound", path, sizeof(path))) S_PlaySoundFileVolume(path, vol);
        }
    }
    CL_SkinMusicFollow(focused);
    if (skin.sound) CL_MusicUpdate();
}

/* A press of a control: the game's own click, attenuated to subtle ambient gain and silenced when launcher audio is
 * muted (cl_launcher_music 0). */
void CL_SkinClick(void) {
    char name[96];
    if (!Cvar_Integer("cl_launcher_music", 1)) return;
    if (skin.sound_pending) CL_SkinInitAudio();
    float const vol = CL_SkinVolume("click_volume", SKIN_CLICK_VOLUME_DEFAULT);
    if (skin.sound && vol > 0.0f && *CL_SkinAsset("click", name, sizeof(name))) S_PlaySoundByNameVolume(name, vol);
}

/* The page's colour, and over it the edition's animated main-menu scene, as menu_glue_scene.c draws it, when an
 * install lends it. The launcher covers all but its art column. */
void CL_SetupBackground(float W, float H) {
    uint32_t const now = SDL_GetTicks();
    renderEntity_t entity = { .model = skin.menu, .scale = 1.0f, .number = MAX_GAME_ENTITIES - 2,
                              .instance_id = (uintptr_t)&skin,
                              .flags = RF_NO_SHADOW | RF_NO_FOGOFWAR | RF_PORTRAIT_LIGHTING };
    CL_SetupFill(0, 0, W, H, SETUP_BAR);
    if (!skin.wc3 || !skin.menu || !re.SetEntityAnimFrame(skin.menu, "Stand", &entity)) return;
    re.RenderFrame(&(viewDef_t){ .viewport = { 0, 0, 1, 1 }, .num_entities = 1, .entities = &entity, .time = now,
                                 .deltaTime = skin.menu_time && now >= skin.menu_time ? now - skin.menu_time : 0,
                                 .rdflags = RDF_NOWORLDMODEL | RDF_NOFRUSTUMCULL | RDF_USE_ENTITY_CAMERA |
                                            RDF_ISOLATED_PARTICLES });
    skin.menu_time = now;
    CL_SceneFDF();
}

/* The edition's main-menu logo at x, y (its model's own origin, as the main menu's logo frame places it); false
 * without one, so the caller writes the name instead. */
bool CL_SkinLogo(float x, float y) {
    if (!skin.logo) return false;
    re.DrawSprite(&(drawSprite_t){ .model = skin.logo, .anim = "Stand", .x = x, .y = y, .start_time = skin.logo_time,
                                   .id = &skin.logo });
    CL_SceneFDF();
    return true;
}

bool CL_SkinHasArt(void) {
    for (uint32_t i = 0; i < SKIN_TILES; i++)
        if (!skin.art[i]) return false;
    return true;
}

/* The painting in r: the part the skin's view names (cl_launcher_skin_art_view "left top width", fractions of the
 * picture its four tiles make; "0 0.3 1" when it names none) at r's width, as tall as r is. Each tile is drawn where
 * that part crosses it, with the matching part of its texture; false without a painting. */
bool CL_SkinArt(rect_t const *r) {
    char view[64];
    size2_t size[SKIN_TILES];
    float vx = 0, vy = 0.3f, vw = 1;
    for (uint32_t i = 0; i < SKIN_TILES; i++) {
        if (!skin.art[i]) return false;
        size[i] = re.GetTextureSize(skin.art[i]);
    }
    float const pw = (float)(size[0].width + size[1].width), ph = (float)(size[0].height + size[2].height);
    if (pw <= 0 || ph <= 0) return false;
    if (*CL_SkinAsset("art_view", view, sizeof(view)) && sscanf(view, "%f %f %f", &vx, &vy, &vw) != 3)
        fprintf(stderr, "launcher: art_view \"%s\" is not \"left top width\"\n", view), vx = 0, vy = 0.3f, vw = 1;
    float const k = r->w / (vw * pw), sw = vw * pw, sh = MIN(ph, r->h / k);  /* screen per picture pixel; the part */
    float const sx = vx * pw, sy = MIN(vy * ph, ph - sh);
    for (uint32_t i = 0; i < SKIN_TILES; i++) {
        float const tx = skin_tiles[i].x * size[0].width, ty = skin_tiles[i].y * size[0].height;
        float const x0 = MAX(sx, tx), x1 = MIN(sx + sw, tx + size[i].width);
        float const y0 = MAX(sy, ty), y1 = MIN(sy + sh, ty + size[i].height);
        if (x1 <= x0 || y1 <= y0) continue;
        re.DrawImageEx(&(drawImage_t){ .texture = skin.art[i], .shader = SHADER_UI,
                                       .screen = { r->x + (x0 - sx) * k, r->y + (y0 - sy) * k, (x1 - x0) * k,
                                                   (y1 - y0) * k },
                                       .uv = { (x0 - tx) / size[i].width, (y0 - ty) / size[i].height,
                                               (x1 - x0) / size[i].width, (y1 - y0) / size[i].height },
                                       .color = { 255, 255, 255, 255 } });
    }
    return true;
}

/* Hardware OS cursor baked once from re.CaptureCursor so the pointer moves on the display hardware plane at native
 * high refresh rates with zero frame latency, instead of redrawing through OpenGL every frame. Returns NULL when no
 * install is mounted, r_cursor is 0, or the renderer/platform cannot create a color cursor. */
SDL_Cursor *CL_SkinHardwareCursor(uint32_t ref_height) {
    if (!skin.wc3 || !Cvar_Integer("r_cursor", 1)) {
        CL_SkinCursorRelease();
        return NULL;
    }
    uint32_t const ref_h = MAX(SKIN_CURSOR_REF_H, MIN(SKIN_CURSOR_MAX_H, ref_height));
    if (skin.cursor_tried && skin.cursor_ref_h == ref_h) return skin.cursor;
    CL_SkinCursorRelease();
    skin.cursor_tried = true, skin.cursor_ref_h = ref_h;

    uint32_t const raw = (uint32_t)roundf((float)ref_h * SKIN_CURSOR_RATIO);
    uint32_t const dim = MIN(SKIN_CURSOR_MAX_DIM, MAX(SKIN_CURSOR_MIN_DIM, (raw + 15u) & ~15u));
    uint8_t *const pixels = MemAlloc((long)((size_t)dim * dim * 4u));
    if (!pixels) return NULL;
    cursorImage_t img = { .ref_height = ref_h, .max_size = dim, .pixels = pixels };
    if (re.CaptureCursor(&img) && img.width > 0 && img.height > 0) {
        SDL_Surface *const surf = SDL_CreateRGBSurfaceWithFormatFrom(img.pixels, (int)img.width, (int)img.height, 32, (int)(img.width * 4u), SDL_PIXELFORMAT_RGBA32);
        if (surf) {
            skin.cursor = SDL_CreateColorCursor(surf, img.hot_x, img.hot_y);
            SDL_FreeSurface(surf);
        }
    }
    MemFree(pixels);
    if (skin.cursor) CL_SkinCursorShow(true);
    return skin.cursor;
}

/* Fallback software menu cursor when hardware cursor capture is unavailable; skipped when the hardware OS cursor is
 * active, when r_cursor is 0, or while unfocused (idle 10 FPS) so the OS pointer never degrades to 10 FPS. */
void CL_SkinCursor(float x, float y, bool inside, bool idle) {
    if (skin.cursor || !skin.wc3 || !Cvar_Integer("r_cursor", 1)) {
        CL_SkinCursorShow(true);
        return;
    }
    bool const drawn = !idle && inside &&
                       re.DrawCursor(&(drawCursor_t){ .origin = { x, y }, .tint = { 255, 255, 255, 255 },
                                                      .time = SDL_GetTicks() });
    CL_SkinCursorShow(!drawn);
}
