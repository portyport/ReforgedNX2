/* How wide and high a script's text frames are. Maps leave a text's size at 0 and build boxes around what
 * BlzFrameGetWidth and BlzFrameGetHeight answer, at once and in the game, so the client cannot be asked. The letters'
 * widths come from the font file: retail steps a glyph by its ink and rounds that out to a pixel (r_font.c). */
#include "frame_text.h"
#include "hud/hud_local.h"

#define FRAME_FONTS 6               // font files kept; a map's own and the game's few
#define FRAME_FONT_CODES 0x10000u   // code points with a width of their own, the first plane
#define FRAME_FONT_UNKNOWN 0.5f     // em; a letter of a font that cannot be read
#define FRAME_TEXT_EM 0.010f        // UI units; a text frame without a font, by what Blizzard's two scenario maps divide its size by
#define FRAME_TEXT_ROUNDING 0.0001f // UI units; a text as wide as its own frame must not break for a float's last bits
#define FRAME_TEXT_PIXEL (0.6f / 900.0f) // UI units; a pixel between the Switch's 720 lines and a desktop's 1080

typedef struct {
    PATHSTR name;
    uint16_t *step; /* 1/1024 em by code point, 0xffff for one that steps by its advance alone and is not rounded */
} frameFont_t;

typedef struct {
    uint8_t const *data;
    uint32_t size;
} fontBytes_t;

typedef struct { UINAME name; PATHSTR file; } skinFont_t;

#define SKIN_FONTS 4 // names; the templates of the game use MasterFont and few others

static skinFont_t skin_fonts[SKIN_FONTS];
static frameFont_t fonts[FRAME_FONTS];
static uint32_t next_font;

static uint32_t Font_U16(fontBytes_t const *f, uint32_t at) {
    return at < f->size && f->size - at >= 2 ? (uint32_t)f->data[at] << 8 | f->data[at + 1] : 0;
}
static int32_t Font_S16(fontBytes_t const *f, uint32_t at) { return (int16_t)Font_U16(f, at); }
static uint32_t Font_U32(fontBytes_t const *f, uint32_t at) { return Font_U16(f, at) << 16 | Font_U16(f, at + 2); }

static uint32_t Font_Table(fontBytes_t const *f, cstring_t tag) {
    uint32_t const count = Font_U16(f, 4);
    FOR_LOOP(i, count) {
        uint32_t const row = 12 + i * 16;
        if (row >= f->size || f->size - row < 16) return 0;
        if (!memcmp(f->data + row, tag, 4)) return Font_U32(f, row + 8);
    }
    return 0;
}

/* The Unicode cmap of the first plane, format 4: every font of the game and of Windows has one. */
static uint32_t Font_CharMap(fontBytes_t const *f) {
    uint32_t const cmap = Font_Table(f, "cmap"), count = cmap ? Font_U16(f, cmap + 2) : 0;
    FOR_LOOP(i, count) {
        uint32_t const row = cmap + 4 + i * 8, platform = Font_U16(f, row), encoding = Font_U16(f, row + 2);
        uint32_t const map = cmap + Font_U32(f, row + 4);
        if ((platform == 0 || (platform == 3 && encoding == 1)) && Font_U16(f, map) == 4) return map;
    }
    return 0;
}

typedef struct {
    fontBytes_t file;
    uint32_t em, long_loca, glyf, loca, hmtx, metrics; /* units to the em, table places, count of hmtx's full rows */
} fontTables_t;

/* A glyph's step as retail makes it: the width of its ink, or the advance of one without any, a space. */
static uint32_t Font_GlyphStep(fontTables_t const *t, uint32_t glyph, bool *ink) {
    fontBytes_t const *const f = &t->file;
    if (t->glyf && t->loca) {
        uint32_t const at = t->long_loca ? Font_U32(f, t->loca + glyph * 4) : Font_U16(f, t->loca + glyph * 2) * 2;
        uint32_t const end = t->long_loca ? Font_U32(f, t->loca + glyph * 4 + 4) : Font_U16(f, t->loca + glyph * 2 + 2) * 2;
        int32_t const width = Font_S16(f, t->glyf + at + 6) - Font_S16(f, t->glyf + at + 2);
        if (end > at && width > 0) {
            *ink = true;
            return (uint32_t)width;
        }
    }
    *ink = false;
    return t->metrics ? Font_U16(f, t->hmtx + MIN(glyph, t->metrics - 1) * 4) : 0;
}

static void Font_ReadSteps(fontTables_t const *t, uint32_t map, uint16_t *step) {
    fontBytes_t const *const f = &t->file;
    uint32_t const segments = Font_U16(f, map + 6) / 2;
    FOR_LOOP(i, segments) {
        uint32_t const end = Font_U16(f, map + 14 + i * 2), start = Font_U16(f, map + 16 + (segments + i) * 2);
        uint32_t const delta = Font_U16(f, map + 16 + (segments * 2 + i) * 2), range = map + 16 + (segments * 3 + i) * 2;
        uint32_t const offset = Font_U16(f, range);
        for (uint32_t code = start; code <= end && code < 0xffff; code++) {
            uint32_t glyph = offset ? Font_U16(f, range + offset + (code - start) * 2) : code;
            bool ink = false;
            if (!glyph && offset) continue;
            glyph = (glyph + delta) & 0xffff;
            uint32_t const units = glyph ? Font_GlyphStep(t, glyph, &ink) : 0;
            if (units) step[code] = (uint16_t)(MIN(units * 1024 / t->em, 0x3fff) << 1 | ink);
        }
    }
}

static uint16_t const *G_FrameFontSteps(cstring_t name) {
    FOR_LOOP(i, FRAME_FONTS) if (fonts[i].name[0] && !strcasecmp(fonts[i].name, name)) return fonts[i].step;
    frameFont_t *const font = fonts + next_font++ % FRAME_FONTS;
    if (font->step) gi.MemFree(font->step);
    font->step = NULL;
    strlcpy(font->name, name, sizeof(font->name));
    uint32_t size = 0;
    uint8_t *const data = Game_ReadFile(name, &size);
    fontTables_t t = { .file = { data, data ? size : 0 } };
    uint32_t const head = Font_Table(&t.file, "head"), hhea = Font_Table(&t.file, "hhea"), map = Font_CharMap(&t.file);
    t.em = head ? Font_U16(&t.file, head + 18) : 0;
    t.long_loca = Font_U16(&t.file, head + 50);
    t.glyf = Font_Table(&t.file, "glyf"), t.loca = Font_Table(&t.file, "loca"), t.hmtx = Font_Table(&t.file, "hmtx");
    t.metrics = hhea && t.hmtx ? Font_U16(&t.file, hhea + 34) : 0;
    if (t.em && map && (font->step = gi.MemAlloc(FRAME_FONT_CODES * sizeof(*font->step)))) {
        memset(font->step, 0, FRAME_FONT_CODES * sizeof(*font->step));
        Font_ReadSteps(&t, map, font->step);
    }
    if (data) gi.MemFree(data);
    return font->step;
}

/* The font file of a name in the game's skins, which has to be read as a whole for it. A map has one or two. */
static cstring_t G_SkinFont(cstring_t name) {
    static uint32_t next;
    FOR_LOOP(i, SKIN_FONTS) if (skin_fonts[i].name[0] && !strcmp(skin_fonts[i].name, name)) return skin_fonts[i].file;
    skinFont_t *const font = skin_fonts + next++ % SKIN_FONTS;
    cstring_t const standard = Theme_String("MasterFont", "Fonts\\FRIZQT__.TTF");
    strlcpy(font->file, Theme_String(name, standard), sizeof(font->file));
    strlcpy(font->name, name, sizeof(font->name));
    return font->file;
}

void G_ForgetFrameFonts(void) {
    FOR_LOOP(i, FRAME_FONTS) if (fonts[i].step) gi.MemFree(fonts[i].step);
    memset(fonts, 0, sizeof(fonts));
    memset(skin_fonts, 0, sizeof(skin_fonts));
}

cstring_t G_JassFrameFont(jassFrame_t const *f, float *em) {
    *em = f->font_height > 0.0f ? f->font_height : f->def && f->def->Font.Size > 0.0f ? f->def->Font.Size : FRAME_TEXT_EM;
    if (f->font[0]) return f->font;
    if (!f->def || !f->def->Font.Name[0]) return G_SkinFont("MasterFont");
    return strchr(f->def->Font.Name, '\\') ? f->def->Font.Name : G_SkinFont(f->def->Font.Name);
}

static float G_LetterStep(uint16_t const *steps, uint32_t code, float em) {
    uint32_t const step = steps && code < FRAME_FONT_CODES ? steps[code] : 0;
    if (!step) return (code >= 0x2e80 ? 1.0f : FRAME_FONT_UNKNOWN) * em; /* from there on CJK, a whole em */
    return (step >> 1) / 1024.0f * em + (step & 1 ? FRAME_TEXT_PIXEL : 0.0f);
}

/* The code point at p, which moves on behind it. A broken sequence counts byte by byte. */
static uint32_t G_NextLetter(cstring_t *p) {
    uint8_t const *const s = (uint8_t const *)*p;
    uint32_t const more = s[0] >= 0xf0 ? 3 : s[0] >= 0xe0 ? 2 : s[0] >= 0xc0 ? 1 : 0;
    uint32_t code = more ? s[0] & (0x3f >> more) : s[0];
    FOR_LOOP(i, more) {
        if ((s[i + 1] & 0xc0) != 0x80) {
            (*p)++;
            return s[0];
        }
        code = code << 6 | (s[i + 1] & 0x3f);
    }
    *p += more + 1;
    return code;
}

/* |cAARRGGBB and |r take no space. */
static cstring_t G_SkipColorCode(cstring_t p) {
    if (p[0] != '|') return p;
    if (p[1] == 'r' || p[1] == 'R') return p + 2;
    if (p[1] != 'c' && p[1] != 'C') return p;
    FOR_LOOP(i, 8) if (!isxdigit((unsigned char)p[2 + i])) return p;
    return p + 10;
}

vec2_t G_JassFrameTextSize(jassFrame_t const *frame, float width) {
    float em, line = 0.0f, word = 0.0f, widest = 0.0f;
    jassFrameMeasure_t *const kept = &((jassFrame_t *)frame)->measured[width > 0.0f];
    if (kept->style == frame->style && kept->width == width) return kept->size;
    uint16_t const *const steps = G_FrameFontSteps(G_JassFrameFont(frame, &em));
    uint32_t lines = frame->text[0] ? 1 : 0;
    for (cstring_t p = frame->text; *p;) {
        cstring_t const after = G_SkipColorCode(p);
        if (after != p) {
            p = after;
            continue;
        }
        bool const escape = p[0] == '|' && (p[1] == 'n' || p[1] == 'N');
        if (escape || *p == '\n') {
            widest = MAX(widest, line), line = word = 0.0f, lines++;
            p += escape ? 2 : 1;
            continue;
        }
        uint32_t const code = G_NextLetter(&p);
        if (code == '\r') continue;
        float const step = G_LetterStep(steps, code, em);
        if (width > 0.0f && line + step > width + FRAME_TEXT_ROUNDING && line > 0.0f && code != ' ') { /* the word goes to the next line */
            bool const whole = word < line;
            widest = MAX(widest, whole ? line - word : line);
            line = whole ? word : 0.0f, word = line, lines++;
        }
        line += step;
        word = code == ' ' || code >= 0x2e80 ? 0.0f : word + step;
    }
    vec2_t const size = { MAX(widest, line), (float)lines * em };
    kept->style = frame->style, kept->width = width, kept->size = size;
    return size;
}

vec2_t G_JassFrameSize(jassFrame_t const *frame) {
    vec2_t size = { frame->width, frame->height };
    if (frame->type != FT_TEXT || (size.x > 0.0f && size.y > 0.0f)) return size;
    vec2_t const text = G_JassFrameTextSize(frame, size.x);
    if (size.x <= 0.0f) size.x = text.x * frame->scale;
    if (size.y <= 0.0f) size.y = text.y * frame->scale;
    return size;
}
