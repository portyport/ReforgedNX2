#include "r_local.h"
#include "common/ui_constants.h"
#ifndef _WIN32
#include <strings.h>
#endif
/* Vendored stb_truetype: GCC 13 at -O2 reports a maybe-uninitialized false positive inside it. */
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmaybe-uninitialized"
#endif
#define STB_TRUETYPE_IMPLEMENTATION
#include "stb/stb_truetype.h"
#undef STB_TRUETYPE_IMPLEMENTATION
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif

#define MAX_GLYPHSET 256 // glyphs; one baked page, the code points that share all but the low byte
#define GLYPH_PLANES 17 // Unicode planes, U+0000..U+10FFFF; a font's page slots are held one plane at a time
#define PLANE_GLYPHSETS 256 // pages; 65536 code points of one plane over MAX_GLYPHSET per page
#define MAX_CODEPOINT 0x10FFFF // code point; Unicode's last, so every decoded code point has a page slot
#define REPLACEMENT_CODE 0xFFFD // code point; U+FFFD, what a malformed UTF-8 sequence decodes as
#define MAX_CACHED_FONTS 64
#define FONT_SCALE 2
#define FONT_SUBPIXELS 64.0f // units per pixel in 26.6 glyph coordinates, before rounding bitmap edges out
#define FONT_DARKEN_GAMMA 1.6f // coverage exponent 1/x at FONT_DARKEN_FULL_EM and below; chosen by eye on dfst-m3u's
                               // Chinese and FRIZQT at 720 lines: thin strokes keep their weight, stems do not blur
#define FONT_DARKEN_FULL_EM 12.0f // pixels; em at which the full darkening applies, a size 10 tooltip at 720 lines
#define FONT_DARKEN_NONE_EM 36.0f // pixels; em from which coverage is kept as rasterized, strokes 2+ pixels wide
#define OWN_TEXELS 4 // texels per screen pixel across in an own-spacing page: a pen between pixels lands on one of them,
                     // an eighth of a pixel off at most, too little to see in the spacing
#define INV_SCALE_X(x) ((x) / (FONT_SCALE * UI_FONT_COORD_SCALE))
#define INV_SCALE_Y(y) (INV_SCALE_X(y) * UI_PIXEL_ASPECT)
#define TEXT_BATCH_VERTICES 1020
#define MAX_FONT_FALLBACKS 8 // fonts; a game names one per script family it draws (Hangul, Han, kana), well under 8
#define MAX_KERN_PAIRS 32 // pairs; the game's character pairs (re.SetKernPairs), a handful at most
#define FIRST_FALLBACK_CODE 0x80 // code point; ASCII always draws from the text's own font, even where it lacks one

/* One baked page of 256 code points. ink holds each glyph's glyf box, xMin and xMax, in the page's baked pixels (both 0
 * for a glyph without an outline), which R_RunAdvance rounds out to whole screen pixels; xadvance is in baked pixels
 * too. The bitmaps are rasterized for pixels, the textRun_t.pixels of the screen they draw on, at its whole-pixel em,
 * so a texel is a screen pixel; their xoff, yoff and atlas boxes are in those texels. pixels 0: baked at the font's
 * own size, one texel a baked pixel (no screen yet, the font tests).
 * own: the page of a DRAW_OWN_SPACING text. Its ink is all 0, so every glyph steps by its advance, and its atlas boxes
 * are OWN_TEXELS texels a pixel across; xoff, the side bearing, stays in pixels. */
typedef struct glyphSet_s {
    texture_t *image;
    stbtt_bakedchar glyphs[MAX_GLYPHSET];
    float ink[MAX_GLYPHSET][2];
    float pixels;
    bool own;
    struct glyphSet_s *other; // the same page for the other screen size drawn lately (R_GetGlyphSet)
} glyphSet_t;

/* One font file at one size. Every size of a file shares the first size's file data (borrowed), so a 6 MB CJK
 * fallback is read once however many text sizes draw from it; all fonts are released together at shutdown.
 * ascent is in baked pixels, what lifts a glyph onto the baseline. */
typedef struct  font {
    struct font *next;
    char filename[MAX_PATHLEN];
    uint32_t requested_size;
    void *data;
    bool borrowed;
    stbtt_fontinfo stbfont;
    glyphSet_t **planes[GLYPH_PLANES]; // PLANE_GLYPHSETS page slots each, allocated by R_GetGlyphSet on first use
    glyphSet_t **own_planes[GLYPH_PLANES]; // the same for DRAW_OWN_SPACING texts, whose pages are baked their own way
    float size;
    int height;
    int ascent;
} font_t;

/* The fonts one text run draws with: its own, the fallbacks at its size, and pick, the fallback that has most of
 * the glyphs the run's font lacks, so a word in one script keeps one face instead of mixing two. Built per draw or
 * measure by R_TextRun; the fallbacks are R_LoadFont's cached fonts, so it owns nothing. */
typedef struct {
    font_t *font;
    font_t *fb[MAX_FONT_FALLBACKS];
    uint32_t count;
    font_t *pick;
    float pixels; // screen pixels per baked glyph pixel, 0 with no screen yet (the font tests): what steps round to
    float subpixels; // 26.6 units per baked pixel at the nearest whole-pixel em, shared by every face in this run
    font_t *ref; // DRAW_REFERENCE_STEPS: font's file at the game's reference size, whose steps scale to this one's
    float refsub, ratio; // the reference's subpixels, and this em over the reference em, both in whole screen pixels
    bool own; // DRAW_OWN_SPACING: steps by the fonts' advances and kerns, unrounded
} textRun_t;

static font_t *r_fonts;
static uint32_t r_num_fonts;
/* The fallback font files the game named (re.SetFontFallbacks), in its order; failed: reported once, skipped. */
static struct { PATHSTR file; bool failed; } r_fallbacks[MAX_FONT_FALLBACKS];
static uint32_t r_num_fallbacks;
/* The character pairs the game sets apart by whole pixels beyond the font's kern (re.SetKernPairs), in any font. */
static kernPair_t r_kern_pairs[MAX_KERN_PAIRS];
static uint32_t r_num_kern_pairs;
static uint32_t r_step_reference; /* font size whose steps a DRAW_REFERENCE_STEPS text scales (re.SetTextStepReference) */
/* The code points Unicode makes wide (East Asian Width W and F): Hangul, CJK punctuation, kana, ideographs, Yi and the
 * full-width forms. Their fonts set them on a whole em, ink and gap, so R_LoadGlyphSet steps them by their advance. */
static struct { unsigned first, last; } const r_wide_codes[] = {
    { 0x1100, 0x115F },
    { 0x2E80, 0x303E },
    { 0x3041, 0x33FF },
    { 0x3400, 0x4DBF },
    { 0x4E00, 0x9FFF },
    { 0xA000, 0xA4CF },
    { 0xAC00, 0xD7A3 },
    { 0xF900, 0xFAFF },
    { 0xFE30, 0xFE4F },
    { 0xFF00, 0xFF60 },
    { 0xFFE0, 0xFFE6 },
    { 0x20000, 0x3FFFD },
};

/* Decode the character at p and return what follows it. A stray continuation byte, a sequence cut short or one past
 * MAX_CODEPOINT decodes as REPLACEMENT_CODE (issue #425: they decoded as sign-extended or out-of-range code points
 * that indexed past the page table, and a sequence cut short by the terminator read past it); a cut-short sequence
 * stops before the byte that cut it, so that byte decodes next and the terminator ends the text. */
static char const *utf8_to_codepoint(char const *p, unsigned *dst) {
    unsigned const lead = (unsigned char)*p;
    unsigned res, n;
    switch (lead & 0xf0) {
        case 0xf0 :  res = lead & 0x07;  n = 3;  break;
        case 0xe0 :  res = lead & 0x0f;  n = 2;  break;
        case 0xd0 :
        case 0xc0 :  res = lead & 0x1f;  n = 1;  break;
        default   :  res = lead < 0x80 ? lead : REPLACEMENT_CODE;  n = 0;  break;
    }
    while (n--) {
        if ((p[1] & 0xc0) != 0x80) { res = REPLACEMENT_CODE; break; }
        res = (res << 6) | (*(++p) & 0x3f);
    }
    *dst = res <= MAX_CODEPOINT ? res : REPLACEMENT_CODE;
    return p + 1;
}

/* Estimate the smallest power-of-two square atlas that holds 256 baked glyphs at px_height, avoiding wasted
 * 128 -> 256 -> 512 -> 1024 -> 2048 retry passes in stbtt_BakeFontBitmap; the retry loop still catches wide faces. */
static int R_GlyphAtlasSide(float px_height) {
    float const area = px_height * px_height * 165.0f;
    int side = 128;
    while (side < 4096 && (float)side * side < area) side *= 2;
    return side;
}

static bool R_WideCode(unsigned cp) {
    FOR_LOOP(i, sizeof(r_wide_codes) / sizeof(*r_wide_codes))
        if (cp >= r_wide_codes[i].first && cp <= r_wide_codes[i].last) return true;
    return false;
}

/* Rasterize page idx of an own-spacing text into a side x side image; false when it does not fit. Each glyph is
 * OWN_TEXELS as wide as it draws, each texel the coverage of the whole pixel around it, so sampling every fourth one
 * from any quarter of a pixel draws the glyph as if it had been rasterized there (get_screenrect). */
static bool R_BakeOwnGlyphs(font_t const *font, int idx, float px_height, uint8_t *image, int side, glyphSet_t *set) {
    stbtt_pack_context pack;
    stbtt_packedchar chars[MAX_GLYPHSET];
    if (!stbtt_PackBegin(&pack, image, side, side, 0, 1, NULL)) return false;
    stbtt_PackSetOversampling(&pack, OWN_TEXELS, 1);
    bool const fits = stbtt_PackFontRange(&pack, font->data, 0, px_height, idx * MAX_GLYPHSET, MAX_GLYPHSET, chars);
    stbtt_PackEnd(&pack);
    FOR_LOOP(i, MAX_GLYPHSET)
        set->glyphs[i] = (stbtt_bakedchar){ .x0 = chars[i].x0, .y0 = chars[i].y0, .x1 = chars[i].x1, .y1 = chars[i].y1,
                                            .xoff = chars[i].xoff, .yoff = chars[i].yoff,
                                            .xadvance = chars[i].xadvance };
    return fits;
}

/* Bake page idx of font for a screen of pixels per baked pixel (0: none). The bitmaps are rasterized at the screen's
 * em rounded to whole pixels, as 1.29.2 rasterizes, and drawn texel for pixel (process_text). They were baked at
 * twice the font size on every screen and scaled by the GPU: a size 10 tooltip, 20 px, drew 12 px tall at 720 lines,
 * so bilinear sampling skipped texels and thin strokes, a Song face's most of all, broke up (#1429). */
static glyphSet_t* R_LoadGlyphSet(font_t *font, int idx, float pixels, bool own) {
    glyphSet_t *set = ri.MemAlloc(sizeof(glyphSet_t));
    float const s = stbtt_ScaleForMappingEmToPixels(&font->stbfont, 1) /
                    stbtt_ScaleForPixelHeight(&font->stbfont, 1);
    float const k = pixels > 0.0f ? MAX(1.0f, roundf(font->size * pixels)) / font->size : 1.0f;
    float const px_height = font->size * s * k;
    int width = R_GlyphAtlasSide(own ? px_height * sqrtf(OWN_TEXELS) : px_height);
    int height = width;
    uint8_t *fontimage;
    bool fits;

retry:
    fontimage = ri.MemAlloc(width * height);
    fits = own ? R_BakeOwnGlyphs(font, idx, px_height, fontimage, width, set) :
                 stbtt_BakeFontBitmap(font->data, 0, px_height, fontimage, width, height, idx * 256, 256, set->glyphs) >= 0;
    if (!fits) {
        width *= 2;
        height *= 2;
        ri.MemFree(fontimage);
        goto retry;
    }

    /* Step each glyph by its ink box. 1.29.2 sets a glyph by its glyf box, xMin to xMax, drawn from the pen, not by
     * its advance; only a glyph without an outline, a space, steps by its advance; both in whole screen pixels
     * (R_RunAdvance; #905, #953; docs/text-glyph-spacing.md). Every glyph stepped by its advance here, so FRIZQT text
     * ran 5-10 % wider than 1.29.2's and each digit took a 640-unit cell where '1' has 282 units of ink. On a screen
     * the bitmap is the box rounded out to whole pixels, so it starts at the pen; with none it starts on the baked
     * pixel at or left of the box's xMin. A wide glyph (r_wide_codes) steps by its advance, as a space does, and
     * draws at its side bearing: stepped by its ink, Chinese ran together and '，' and '。' took 2 or 3 pixels
     * (#1429). That is for reading, not measured in 1.29.2 (docs/text-glyph-spacing.md#wide-glyphs).
     * A text with its font's own spacing is no game text: every glyph steps by its advance and draws at its bearing. */
    float const scale = stbtt_ScaleForPixelHeight(&font->stbfont, font->size * s);
    set->pixels = pixels, set->own = own;
    for (int i = 0; i < 256; i++) {
        stbtt_bakedchar *g = &set->glyphs[i];
        int x0 = 0, x1 = 0;
        stbtt_GetGlyphBox(&font->stbfont, stbtt_FindGlyphIndex(&font->stbfont, idx * 256 + i), &x0, NULL, &x1, NULL);
        if (x1 > x0 && !own && !R_WideCode((unsigned)(idx * 256 + i)))
            g->xoff = pixels > 0.0f ? 0.0f : g->xoff - x0 * scale, g->xadvance = (x1 - x0) * scale,
            set->ink[i][0] = x0 * scale, set->ink[i][1] = x1 * scale;
        else
            g->xadvance /= k;
    }
    /* 1.29.2 draws a tab, a backspace or a form feed not at all and leaves it no room (input-escape-texts.j, #3364): a
     * tab took a blank's room here and the others drew the font's box for a missing glyph. */
    for (int i = 0; idx == 0 && i < ' '; i++) {
        set->glyphs[i].x1 = set->glyphs[i].x0, set->glyphs[i].xadvance = 0.0f;
        set->ink[i][0] = set->ink[i][1] = 0.0f;
    }

    /* Stem darkening, as FreeType, Skia and DirectWrite do for small text: an anti-aliased stem under a pixel wide
     * covers no pixel fully, so it drew grey and thin, the Song face's Chinese strokes at a 12-18 px em most of all
     * (#1429). Raising partial coverage by a power that fades out with the em gives it back its weight; full and
     * empty pixels keep theirs, so the glyph's box and steps do not change. r_font_darken 0 draws coverage as is. */
    float const em = font->size * k;
    float const fade = MIN(1.0f, MAX(0.0f, (FONT_DARKEN_NONE_EM - em) / (FONT_DARKEN_NONE_EM - FONT_DARKEN_FULL_EM)));
    float const gamma = R_CvarEnabled("r_font_darken", "1") ? 1.0f + (FONT_DARKEN_GAMMA - 1.0f) * fade : 1.0f;
    uint8_t ramp[256];
    FOR_LOOP(i, 256) ramp[i] = (uint8_t)roundf(255.0f * powf(i / 255.0f, 1.0f / gamma));
    color32_t *texels = ri.MemAlloc(sizeof(color32_t) * width * height);
    for (int i = 0; i < width * height; i++)
        texels[i] = (color32_t) { .r = 255, .g = 255, .b = 255, .a = ramp[fontimage[i]] };
    set->image = R_AllocateTexture(width, height);
    
    R_LoadTextureMipLevel(set->image, &(texMip_t){ texels, width, height, 0, PIXEL_RGBA });
    ri.MemFree(texels);
    ri.MemFree(fontimage);
    
    return set;
}


static void R_ReleaseGlyphSet(glyphSet_t *set) {
    if (set->other) R_ReleaseGlyphSet(set->other);
    R_ReleaseTexture(set->image);
    ri.MemFree(set);
}

/* The baked page of codepoint, at most MAX_CODEPOINT (utf8_to_codepoint's contract). Pages are keyed by the whole
 * codepoint >> 8 (issue #425: keying by its low byte, % MAX_GLYPHSET, drew U+1F600 from U+F600's page); a plane's
 * slots are allocated on its first glyph, so a font that draws only the Basic Multilingual Plane holds one plane.
 * A page baked for another screen (pixels, R_LoadGlyphSet) bakes again: the window was resized or the mode changed. The
 * last two sizes are kept: under HUD Scale the console's texts have one and all others another, in every frame. */
static glyphSet_t* R_GetGlyphSet(font_t *font, unsigned codepoint, float pixels, bool own) {
    glyphSet_t ***plane = &(own ? font->own_planes : font->planes)[codepoint >> 16];
    if (!*plane) *plane = ri.MemAlloc(sizeof(glyphSet_t *) * PLANE_GLYPHSETS);
    glyphSet_t **set = &(*plane)[(codepoint >> 8) % PLANE_GLYPHSETS];
    if (*set && (*set)->pixels == pixels) return *set;
    glyphSet_t *last = *set, *wanted = last ? last->other : NULL;
    if (last) last->other = NULL;
    if (wanted && wanted->pixels != pixels) R_ReleaseGlyphSet(wanted), wanted = NULL;
    if (!wanted) wanted = R_LoadGlyphSet(font, (int)(codepoint >> 8), pixels, own);
    wanted->other = last;
    return *set = wanted;
}


font_t *R_LoadFont(cstring_t filename, uint32_t size) {
    if (!filename || !*filename) {
        return NULL;
    }

    /* A small label's glyphs must fit its authored steps. R_LoadGlyphSet already rounds
     * the screen em to at least one pixel. Keep a nonzero scale for an empty size. */
    size = MAX(1, size);
    font_t const *same = NULL;
    for (font_t *cached = r_fonts; cached; cached = cached->next) {
        if (strcasecmp(cached->filename, filename)) continue;
        if (cached->requested_size == size) return cached;
        same = cached;
    }

    if (r_num_fonts >= MAX_CACHED_FONTS) {
        return NULL;
    }

    font_t *font = ri.MemAlloc(sizeof(font_t));
    memset(font, 0, sizeof(*font));
    snprintf(font->filename, sizeof(font->filename), "%s", filename);
    font->requested_size = size;
    font->size = size * FONT_SCALE;
    
    /* load font into buffer, or share the one another size of this file already read */
    if (same) {
        font->data = same->data, font->borrowed = true;
    } else {
        void *buffer = NULL;
        int buf_size = ri.FS_ReadFile(filename, &buffer);
        if (buf_size < 0 || !buffer) { goto fail; }
        font->data = buffer;
    }

    /* init stbfont */
    int ok = stbtt_InitFont(&font->stbfont, font->data, 0);
    if (!ok) { goto fail; }

    /* get height and scale */
    int ascent, descent, linegap;
    stbtt_GetFontVMetrics(&font->stbfont, &ascent, &descent, &linegap);
    float scale = stbtt_ScaleForMappingEmToPixels(&font->stbfont, size);
    font->height = (ascent - descent + linegap) * scale + 0.5;
    font->ascent = ascent * stbtt_ScaleForMappingEmToPixels(&font->stbfont, font->size) + 0.5;

    /* Glyph pages bake lazily in R_GetGlyphSet on first measure/draw, so unused fonts cost zero rasterization. */
    font->next = r_fonts;
    r_fonts = font;
    r_num_fonts++;
    return font;
    
fail:
    if (!font->borrowed) ri.MemFree(font->data);
    ri.MemFree(font);
    return NULL;
}

static void R_ReleasePlanes(glyphSet_t **planes[GLYPH_PLANES]) {
    FOR_LOOP(p, GLYPH_PLANES) {
        if (!planes[p]) continue;
        FOR_LOOP(i, PLANE_GLYPHSETS) {
            glyphSet_t *set = planes[p][i];
            if (set) R_ReleaseGlyphSet(set);
        }
        ri.MemFree(planes[p]);
    }
}

/* Static: fonts of one file share its data (font_t.borrowed), so only R_ShutdownFonts may release them, all at once. */
static void R_ReleaseFont(font_t *font) {
    font_t **link = &r_fonts;
    while (*link) {
        if (*link == font) {
            *link = font->next;
            r_num_fonts--;
            break;
        }
        link = &(*link)->next;
    }
    R_ReleasePlanes(font->planes);
    R_ReleasePlanes(font->own_planes);
    if (!font->borrowed) ri.MemFree(font->data);
    ri.MemFree(font);
}

/* The game names the fonts that draw what a text's own font has no glyph for, such as Hangul or Han in a Latin face
 * (docs/font-fallback.md); NULL, 0 clears them. Each loads per size on first need, so a game that
 * never shows such text reads none of them; a file that does not load is reported then, once, and skipped. */
void R_SetFontFallbacks(cstring_t const *files, uint32_t count) {
    if (count > MAX_FONT_FALLBACKS)
        fprintf(stderr, "R_SetFontFallbacks: %u fonts named, only the first %d are used\n", count, MAX_FONT_FALLBACKS);
    r_num_fallbacks = MIN(count, MAX_FONT_FALLBACKS);
    memset(r_fallbacks, 0, sizeof(r_fallbacks));
    FOR_LOOP(i, r_num_fallbacks) snprintf(r_fallbacks[i].file, sizeof(r_fallbacks[i].file), "%s", files[i]);
}

/* The game names the character pairs its text engine moves by whole pixels, by code point and in every font
 * (docs/text-glyph-spacing.md); NULL, 0 clears them. */
void R_SetKernPairs(kernPair_t const *pairs, uint32_t count) {
    if (count > MAX_KERN_PAIRS)
        fprintf(stderr, "R_SetKernPairs: %u pairs named, only the first %d are used\n", count, MAX_KERN_PAIRS);
    r_num_kern_pairs = MIN(count, MAX_KERN_PAIRS);
    if (r_num_kern_pairs) memcpy(r_kern_pairs, pairs, sizeof(*pairs) * r_num_kern_pairs);
}

/* The game names the size whose whole-pixel steps a DRAW_REFERENCE_STEPS text scales to its own em, as 1.29.2 sets a
 * text tag from the 0.05 tag (docs/text-glyph-spacing.md, #1403); 0 clears it. */
void R_SetTextStepReference(uint32_t size) { r_step_reference = size; }

/* The game's extra screen pixels between cp and nc, 0 for a pair it does not name. */
static int R_KernPairPixels(unsigned cp, unsigned nc) {
    FOR_LOOP(i, r_num_kern_pairs)
        if (r_kern_pairs[i].first == cp && r_kern_pairs[i].second == nc) return r_kern_pairs[i].pixels;
    return 0;
}

void R_ShutdownFonts(void) {
    while (r_fonts) {
        R_ReleaseFont(r_fonts);
    }
}

static bool R_FontHasGlyph(font_t *font, unsigned cp) {
    return cp < FIRST_FALLBACK_CODE || stbtt_FindGlyphIndex(&font->stbfont, (int)cp);
}

/* The fallbacks at the run's size, in the game's order; each file that does not load is said once. */
static void R_LoadRunFallbacks(textRun_t *run) {
    FOR_LOOP(i, r_num_fallbacks) {
        font_t *fb = R_LoadFont(r_fallbacks[i].file, run->font->requested_size);
        if (fb) {
            run->fb[run->count++] = fb;
        } else if (!r_fallbacks[i].failed) {
            r_fallbacks[i].failed = true;
            fprintf(stderr, "R_LoadFont: fallback font %s did not load; text it would draw shows boxes\n",
                    r_fallbacks[i].file);
        }
    }
}

/* text's fonts: font, and only when text has a glyph font lacks, the fallbacks and the one that has most of them. */
static textRun_t R_TextRun(font_t *font, cstring_t text, uint32_t flags, float step_em) {
    rect_t const scene = R_UISceneRect();
    textRun_t run = { .font = font, .own = flags & DRAW_OWN_SPACING };
    if (scene.w > 0.0f) run.pixels = tr.drawableSize.width / scene.w / (FONT_SCALE * UI_FONT_COORD_SCALE);
    if (run.pixels > 0.0f && font->size > 0.0f)
        run.subpixels = FONT_SUBPIXELS * MAX(1.0f, roundf(font->size * run.pixels)) / font->size;
    if (run.subpixels > 0.0f && (flags & DRAW_REFERENCE_STEPS) && r_step_reference &&
        (run.ref = R_LoadFont(font->filename, r_step_reference))) {
        float const em = MAX(1.0f, roundf(run.ref->size * run.pixels));
        run.refsub = FONT_SUBPIXELS * em / run.ref->size;
        /* The text's own em in whole screen pixels: the exact one the caller names, or its font's. */
        float const own = step_em > 0.0f ? step_em * FONT_SCALE * UI_FONT_COORD_SCALE : font->size;
        run.ratio = MAX(1.0f, roundf(own * run.pixels)) / em;
    }
    uint32_t hits[MAX_FONT_FALLBACKS] = { 0 }, best = 0;
    bool loaded = false;
    for (cstring_t p = text; p && *p;) {
        unsigned cp;
        p = utf8_to_codepoint(p, &cp);
        if (R_FontHasGlyph(font, cp)) continue;
        if (!loaded) loaded = true, R_LoadRunFallbacks(&run);
        FOR_LOOP(i, run.count) hits[i] += stbtt_FindGlyphIndex(&run.fb[i]->stbfont, (int)cp) != 0;
    }
    /* A tie goes to the face with more glyphs: "中国" is in every Han face, and the broadest one is the face the
     * longer texts of that script pick too, so short and long texts of one map share a face. */
    FOR_LOOP(i, run.count) {
        font_t *fb = run.fb[i];
        if (hits[i] > best || (hits[i] && hits[i] == best && fb->stbfont.numGlyphs > run.pick->stbfont.numGlyphs))
            best = hits[i], run.pick = fb;
    }
    return run;
}

/* The font that draws cp in run: its own when it has the glyph, else the run's pick, else the first fallback that
 * has it, else its own again, whose .notdef box at least shows that something is there. */
static font_t *R_GlyphFont(textRun_t const *run, unsigned cp) {
    if (R_FontHasGlyph(run->font, cp)) return run->font;
    if (run->pick && stbtt_FindGlyphIndex(&run->pick->stbfont, (int)cp)) return run->pick;
    FOR_LOOP(i, run->count) if (stbtt_FindGlyphIndex(&run->fb[i]->stbfont, (int)cp)) return run->fb[i];
    return run->font;
}

static stbtt_bakedchar *R_RunGlyph(textRun_t const *run, unsigned cp, glyphSet_t **set, font_t **from) {
    *from = R_GlyphFont(run, cp);
    *set = R_GetGlyphSet(*from, cp, run->pixels, run->own);
    return &(*set)->glyphs[cp & 0xff];
}

/* The pen's step past cp when next follows it: cp's ink box (R_LoadGlyphSet) rounded out to whole screen pixels,
 * ceil(xMax) - floor(xMin), the width of its bitmap on screen, as 1.29.2 steps a glyph, or the advance of a glyph
 * without an outline floored to them (a size 20 space: 8.57 px, 8 there); moved by the font's kern for the pair where
 * both glyphs come from it, as 1.29.2 kerns FRIZQT's "11" and "AV", in whole screen pixels plus the game's pixels for
 * the pair (re.SetKernPairs). A colour code or line break between two glyphs ends the pair. With no screen yet the ink
 * box is not rounded, an advance floors to whole baked pixels and the kern stays fractional. A DRAW_OWN_SPACING text
 * takes the advance and the font's kern as they are, as its glyphs can draw between pixels. */
static float R_RunAdvance(textRun_t const *run, unsigned cp, cstring_t next) {
    glyphSet_t *set;
    font_t *from;
    unsigned nc;
    int units;
    float kern = 0.0f, step = R_RunGlyph(run, cp, &set, &from)->xadvance;
    float const px = run->pixels > 0.0f ? run->pixels : 1.0f, *ink = set->ink[cp & 0xff];
    if (ink[1] <= ink[0])
        step = run->own ? step : floorf(step * px) / px;
    else if (run->subpixels > 0.0f) {
        /* Taking the box at fractional em size added a pixel on each side of near-integer edges (#1083).
         * At 14 px the left edge 0.994 becomes 1 in 26.6 before we take the bitmap's floor. */
        float const left = roundf(ink[0] * run->subpixels) / FONT_SUBPIXELS;
        float const right = roundf(ink[1] * run->subpixels) / FONT_SUBPIXELS;
        step = (ceilf(right) - floorf(left)) / px;
    }
    if (!*next || *next == '|' || (utf8_to_codepoint(next, &nc), R_GlyphFont(run, nc) != from))
        return INV_SCALE_X(step);
    /* Only a kerned pair reads the scale: a font without kerns needs no head table (the font tests' fonts). */
    if ((units = stbtt_GetCodepointKernAdvance(&from->stbfont, (int)cp, (int)nc)))
        kern = units * stbtt_ScaleForMappingEmToPixels(&from->stbfont, from->size);
    /* On a screen the kern at the whole-pixel em truncates toward zero, then the game's pixels for the pair add:
     * 1.29.2's title kerns FRIZQT's 17 (-128) by -1, -1, -2 pixels at a 13, 14, 20 px em and its 11 (-162) by -1,
     * -1, -2, a pixel past the truncation even in a font without kerns (#1016). The fractional kern used to add
     * unrounded. */
    if (run->subpixels > 0.0f && !run->own)
        kern = (truncf(kern * run->subpixels / FONT_SUBPIXELS) + R_KernPairPixels(cp, nc)) / px;
    return INV_SCALE_X(step + kern);
}

/* R_RunAdvance under DRAW_REFERENCE_STEPS: the combined step at the reference size in whole screen pixels, kern and
 * pair included, scaled to this em and rounded, as 1.29.2 steps a size 20 tag's "17" 6 + 15 from the 0.05 tag's
 * 7 + 19 (#1403); it stepped by the label rule at its own em. A glyph from a fallback keeps the label rule. */
static float R_RunStep(textRun_t const *run, unsigned cp, cstring_t next) {
    unsigned nc;
    textRun_t const ref = { .font = run->ref, .pixels = run->pixels, .subpixels = run->refsub };
    if (!run->ref || R_GlyphFont(run, cp) != run->font) return R_RunAdvance(run, cp, next);
    /* A pair across faces is no pair: the reference font alone would kern it with its .notdef. */
    if (*next && *next != '|' && (utf8_to_codepoint(next, &nc), R_GlyphFont(run, nc) != run->font)) next = "";
    float const pixels = R_RunAdvance(&ref, cp, next) * FONT_SCALE * UI_FONT_COORD_SCALE * run->pixels;
    return INV_SCALE_X(roundf(pixels * run->ratio) / run->pixels);
}

float R_GetFontWidth(font_t *font, cstring_t text) {
    textRun_t const run = R_TextRun(font, text, 0, 0.0f);
    float x = 0;
    cstring_t p = text;
    unsigned codepoint;
    while (*p) {
        p = utf8_to_codepoint(p, &codepoint);
        x += R_RunStep(&run, codepoint, p);
    }
    return x;
}


float R_GetFontHeight(font_t *font) {
    return FONT_SCALE * INV_SCALE_Y(font->height);
}

/* Bytes of the line break starting at p, 0 when there is none. Retail 1.29.2's text tokenizer (Warcraft III.exe at
 * 0x7ea100) breaks the line at '\n', at '\r', and at "\r\n" as one break; the |n and |N escapes break it too. Only
 * '\n' used to break here, so the CR of a map's CRLF strings (World Editor writes them) drew as a .notdef box at
 * each line end and a lone CR never broke its line (issue #427). */
static int line_break_len(cstring_t p) {
    if (*p == '\r') return p[1] == '\n' ? 2 : 1;
    return *p == '\n' ? 1 : *p == '|' && (p[1] == 'n' || p[1] == 'N') ? 2 : 0;
}

static bool will_word_fit(cstring_t text, float width, textRun_t const *run) {
    cstring_t p = text;
    for (; *p && !isspace(*p) && *p != '|';) {
        unsigned codepoint;
        p = utf8_to_codepoint(p, &codepoint);
        width -= R_RunStep(run, codepoint, p);
    }
    for (; *p && isspace(*p) && !line_break_len(p);) {
        unsigned codepoint;
        p = utf8_to_codepoint(p, &codepoint);
        width -= R_RunStep(run, codepoint, p);
    }
    /* Measurement and drawing subtract the same advances in different orders; tolerate sub-pixel residue. */
    return R_TextFitsWidth(width);
}

/* Whether word wrap starts a new line before the glyph at p, with room left on the line. 1.29.2 breaks a line only at
 * a space: a word that does not fit the rest of the line moves to the next one, measured whole where it starts, and
 * a word wider than a whole line breaks after its glyph that crosses the line's end: a glyph that begins inside the
 * line stays on it, as 1.29.2's game messages and text tags keep it (#906). Chinese and Japanese have no spaces, so
 * that last rule is what wraps them (docs/text-line-breaking.md). A cut line (DRAW_CUT_AT_WRAP) ends before its first
 * glyph that does not fit whole, as 1.29.2's leaderboard cuts a label. This used to measure the rest of the word at
 * every glyph, which put an over-long word on one line per glyph, and then moved the crossing glyph on too. */
static bool R_WrapBefore(cstring_t p, float room, bool word_start, bool cut, textRun_t const *run) {
    unsigned codepoint;
    if (word_start) return !will_word_fit(p, room, run);
    if (!cut) return room <= 0.0f;
    cstring_t const next = utf8_to_codepoint(p, &codepoint);
    return !R_TextFitsWidth(room - R_RunStep(run, codepoint, next));
}

/* Whether a cut line ends before its first glyph that does not fit whole. Under a clip it keeps the glyph across its
 * end and the clip draws the part inside, as 1.29.2 cuts a multiboard cell's text pixel by pixel (#1345): "Inactive"
 * drew as "Inactiv" where retail showed the "v"'s left stroke. */
static bool R_CutsWholeGlyphs(uint32_t flags) { return (flags & DRAW_CUT_AT_WRAP) && !(flags & DRAW_CLIP); }

/* Whether a line `used` wide breaks before p, or ends there with DRAW_CUT_AT_WRAP. A line keeps its first glyph
 * whatever the room, so plain wrapping always advances; a cut line keeps it only where it fits, as 1.29.2's squeezed
 * leaderboard shows no letter of a label (#521): its first glyph drew whatever the room before. */
static bool R_LineEndsBefore(drawText_t const *arg, cstring_t p, float used, bool word_start, textRun_t const *run) {
    bool const cut = R_CutsWholeGlyphs(arg->flags);
    if (used <= 0.0f) return cut && R_WrapBefore(p, arg->textWidth, false, true, run);
    return R_WrapBefore(p, arg->textWidth - used, word_start, cut, run);
}

static vec2_t get_position(drawText_t const *arg) {
    vec2_t pos = { 0 };
    vec2_t size = R_GetTextSize(arg);
    /* Middle alignment centers the painted glyph span (last line is a full font height even when lineAdvance is
     * tighter) and lets overflowing multi-line button labels spill symmetrically instead of pinning to rect.y. */
    float const painted_h = arg->lineAdvance > 0
        ? size.y - arg->lineAdvance + R_GetFontHeight((font_t *)arg->font)
        : size.y;
    switch (arg->halign) {
        case FONT_JUSTIFYRIGHT: pos.x = arg->rect.x + arg->rect.w - size.x; break;
        case FONT_JUSTIFYCENTER: pos.x = arg->rect.x + (arg->rect.w - size.x) / 2; break;
        case FONT_JUSTIFYLEFT: pos.x = arg->rect.x; break;
    }
    switch (arg->valign) {
        case FONT_JUSTIFYBOTTOM: pos.y = arg->rect.y + arg->rect.h - size.y; break;
        case FONT_JUSTIFYMIDDLE: pos.y = arg->rect.y + (arg->rect.h - painted_h) / 2; break;
        case FONT_JUSTIFYTOP: pos.y = arg->rect.y; break;
    }
    if (arg->valign == FONT_JUSTIFYBOTTOM && pos.y < arg->rect.y) pos.y = arg->rect.y;
    return pos;
}

static rect_t get_uvrect(stbtt_bakedchar *g, float h, float w) {
    rect_t const uv_rect = {
        .x = g->x0 / w,
        .y = g->y0 / h,
        .w = (g->x1 - g->x0) / w,
        .h = (g->y1 - g->y0) / h,
    };
    return uv_rect;
}

/* At low physical resolutions, align the origin of the whole text run to
 * a drawable pixel. Keep every glyph's relative offset and advance intact:
 * snapping individual glyphs produces visibly uneven spacing at 640x480.
 * The UI layout and font metrics remain unchanged. */
static bool R_LowResSharpFonts(void) {
    return tr.drawableSize.width > 0 && tr.drawableSize.height > 0 &&
           tr.drawableSize.width <= 960 && tr.drawableSize.height <= 600 &&
           R_CvarEnabled("r_font_lowres_sharp", "1");
}

/* pos moved to the nearest whole screen pixel vertically, and horizontally to the nearest 1/across of one. */
static vec2_t R_SnapTextPoint(vec2_t pos, float across) {
    rect_t const scene = R_UISceneRect();
    if (scene.w > 0.0f && scene.h > 0.0f) {
        float const pixels_x = (float)tr.drawableSize.width / scene.w * across;
        float const pixels_y = (float)tr.drawableSize.height / scene.h;
        pos.x = scene.x + roundf((pos.x - scene.x) * pixels_x) / pixels_x;
        pos.y = scene.y + roundf((pos.y - scene.y) * pixels_y) / pixels_y;
    }
    return pos;
}

static vec2_t R_SnapTextAnchor(vec2_t pos) { return R_SnapTextPoint(pos, 1.0f); }

/* Where glyph g of set draws with its baseline's left at pen: its bitmap, texel for screen pixel and on whole pixels
 * when set was baked for the screen (R_LoadGlyphSet), so the GPU samples each texel once instead of blending
 * neighbours; offset first, so a shadow lands on whole pixels too. Every step is whole pixels there (R_RunAdvance),
 * so rounding each glyph keeps the spacing even. An own-spacing text's steps are not whole: its pen goes to the nearest
 * of a pixel's OWN_TEXELS places, and the bitmap, as many texels a pixel wide, samples one texel there too. Its xoff
 * adds after that: stb_truetype's moves the bitmap by a part of a texel so that the samples meet texel centres. */
static rect_t get_screenrect(vec2_t pen, glyphSet_t const *set, stbtt_bakedchar const *g, vec2_t const *offset) {
    float const t = set->pixels > 0.0f ? 1.0f / set->pixels : 1.0f; /* baked pixels per texel */
    float const across = set->own ? OWN_TEXELS : 1.0f, bearing = INV_SCALE_X(g->xoff * t);
    vec2_t at = { pen.x + offset->x + (set->own ? 0.0f : bearing), pen.y + INV_SCALE_Y(g->yoff * t) + offset->y };
    if (set->pixels > 0.0f) at = R_SnapTextPoint(at, across);
    if (set->own) at.x += bearing;
    return MAKE(rect_t, at.x, at.y, INV_SCALE_X((g->x1 - g->x0) * t / across), INV_SCALE_Y((g->y1 - g->y0) * t));
}

typedef struct {
    vertex_t vertices[TEXT_BATCH_VERTICES];
    uint32_t count;
    texture_t const *texture;
} textBatch_t;

static void flush_text_batch(textBatch_t *batch, drawText_t const *arg) {
    if (!batch->count) {
        return;
    }
    R_DrawImageBatch(batch->texture,
                     SHADER_UI,
                     BLEND_MODE_BLEND,
                     0.0f,
                     arg->flags & DRAW_CLIP,
                     &arg->clip,
                     batch->vertices,
                     batch->count,
                     false);
    batch->count = 0;
    batch->texture = NULL;
}

static void add_text_glyph(textBatch_t *batch,
                           drawText_t const *arg,
                           texture_t const *texture,
                           rect_t const *screen,
                           rect_t const *uv,
                           color32_t color)
{
    if (batch->texture != texture || batch->count + 6 > TEXT_BATCH_VERTICES) {
        flush_text_batch(batch, arg);
        batch->texture = texture;
    }
    R_AddQuad(batch->vertices + batch->count, screen, uv, color, 0);
    batch->count += 6;
}

/* Static scratch batch: avoids a ~40 KB malloc/memset/free per text draw while keeping measurement
 * re-entrancy safe (get_position -> R_GetTextSize passes draw=false and never touches this buffer). */
static textBatch_t text_batch;

/* Bytes of the icon tag "<Icon,N>" at p, 0 when there is none, with N in *icon. It is the renderer's one tag: the
 * game writes it into text it draws with an icon table (a tooltip's costs). 1.29.2 has no tags in its text and draws
 * any other '<' as a glyph ("-givegold <amount> (-gg)", "<>", an unclosed '<', issue #522); this skipped everything
 * from a '<' to the next '>' and ended the text at a '<' with no '>' after it. */
static int icon_tag_len(drawText_t const *arg, cstring_t p, uint32_t *icon) {
    int n = 0;
    return arg->icons && *p == '<' && sscanf(p, "<Icon,%u>%n", icon, &n) == 1 ? n : 0;
}

/* Bytes of the colour code "|cAARRGGBB" at p, 0 when there is none, with its colour in *c. Only a "|c" with eight hex
 * digits after it is a code; a shorter one draws as text (what 1.29.2 draws there is unmeasured, issue #1070). The
 * layout used to step ten bytes past any "|c", so text ending in one ("Text|c", "|cffff") ran past its NUL. */
static int colour_code_len(cstring_t p, color32_t *c) {
    bool const code = *p == '|' && (p[1] == 'c' || p[1] == 'C') && strspn(p + 2, "0123456789abcdefABCDEF") >= 8;
    return code && sscanf(p + 2, "%8x", (uint32_t *)c) == 1 ? 10 : 0;
}

/* Paint the icon of the tag at the cursor, one line-size square, and step past it. */
static void draw_icon(drawText_t const *arg, textBatch_t *batch, vec2_t *cursor, vec2_t linesize, uint32_t icon) {
    if (batch && icon < MAX_IMAGES && arg->icons[icon]) {
        flush_text_batch(batch, arg);
        R_DrawImageEx(&MAKE(drawImage_t,
                            .texture = arg->icons[icon],
                            .shader = SHADER_UI,
                            .alphamode = BLEND_MODE_BLEND,
                            .screen = MAKE(rect_t, cursor->x, cursor->y + linesize.y * 0.1f, linesize.x, linesize.y),
                            .uv = MAKE(rect_t, 0, 0, 1, 1),
                            .color = COLOR32_WHITE,
                            .flags = (arg->flags & DRAW_CLIP),
                            .clip = arg->clip));
    }
    cursor->x += linesize.x;
}

/* Measure one line starting at p using the same tag, escape, and wrap rules as process_text, so centered and
 * right-aligned multi-line text aligns each line individually instead of left-aligning to the widest line. */
static float measure_line_width(drawText_t const *arg, cstring_t p, vec2_t linesize) {
    /* the whole text's, as process_text's */
    textRun_t const run = R_TextRun((font_t *)arg->font, arg->text, arg->flags, arg->stepEm);
    bool const word_wrap = (arg->flags & DRAW_WORD_WRAP) != 0;
    bool word_start = true; /* a tag or colour code starts a word too, as in process_text */
    float w = 0.0f;
    uint32_t icon;
    color32_t c;
    while (*p && !line_break_len(p)) {
        int const tag = icon_tag_len(arg, p, &icon);
        if (tag) {
            w += linesize.x;
            word_start = true;
            p += tag;
            continue;
        }
        if (!strncmp(p, "|r", 2) || !strncmp(p, "|R", 2)) { word_start = true; p += 2; continue; }
        int const code = colour_code_len(p, &c);
        if (code) {
            word_start = true;
            p += code;
            continue;
        }
        if (word_wrap) {
            bool const sep = isspace((unsigned char)*p) || *p == '|';
            if (w > 0.0f && R_WrapBefore(p, arg->textWidth - w, sep || word_start, R_CutsWholeGlyphs(arg->flags), &run))
                break;
            word_start = sep;
        }
        unsigned codepoint;
        p = utf8_to_codepoint(p, &codepoint);
        w += R_RunStep(&run, codepoint, p);
    }
    return w;
}

static float line_start_x(drawText_t const *arg, cstring_t p, vec2_t linesize, bool snap) {
    float const w = measure_line_width(arg, p, linesize);
    float const x = arg->halign == FONT_JUSTIFYRIGHT
        ? arg->rect.x + arg->rect.w - w
        : arg->rect.x + (arg->rect.w - w) * 0.5f;
    return snap ? R_SnapTextAnchor(MAKE(vec2_t, x, 0.0f)).x : x;
}

/* Lay out (and with draw, paint) arg's text; shadow paints its shadow copy instead, as a pass under the text. */
static vec2_t process_text(drawText_t const *arg, bool draw, bool shadow, vec2_t const *fixed_pos) {
    if (!arg->font) {
        return MAKE(vec2_t, 0, 0);
    }
    bool const snap = draw && R_LowResSharpFonts();
    bool const align_lines = draw && arg->halign != FONT_JUSTIFYLEFT;
    vec2_t pos = draw ? (fixed_pos ? *fixed_pos : get_position(arg)) : MAKE(vec2_t, 0, 0);
    if (snap && !fixed_pos) pos = R_SnapTextAnchor(pos);
    color32_t color = arg->color;
    vec2_t linesize = MAKE(vec2_t, 0.5f * arg->font->size / UI_FONT_COORD_SCALE, 0.5f * arg->font->size / UI_FONT_COORD_SCALE * UI_PIXEL_ASPECT);
    float line_x = align_lines ? line_start_x(arg, arg->text, linesize, snap) : pos.x;
    vec2_t cursor = MAKE(vec2_t, line_x, pos.y);
    float line_height = R_GetFontHeight((font_t *)arg->font);
    /* An authored advance (retail's message frames step one font height per line) replaces the font's own. */
    float line_advance = arg->lineAdvance > 0 ? arg->lineAdvance
                                              : line_height * (arg->lineHeight > 0 ? arg->lineHeight : 1.0f);
    float max_cursor_x = pos.x;
    float min_cursor_y = pos.y;
    float max_cursor_y = pos.y;
    textBatch_t *batch = NULL;
    if (draw) {
        batch = &text_batch;
        batch->count = 0;
        batch->texture = NULL;
    }
    textRun_t const run = R_TextRun((font_t *)arg->font, arg->text, arg->flags, arg->stepEm);
    bool const word_wrap = (arg->flags & DRAW_WORD_WRAP) != 0;
    /* A word is measured whole only where it starts, so each glyph is measured once or twice; a line break, a tag
     * and a colour code start a word, which the next glyph measures to its end (will_word_fit stops at a '|'). */
    bool word_start = true;
    /* DRAW_CUT_AT_WRAP: past the point where this line would wrap, nothing is laid out up to its line break, as
     * 1.29.2's leaderboard shows a long label's first wrapped line (#496). Colour codes still take effect there. */
    bool cut = false;
    /* maxLines: the text ends where its next line would start, as 1.29.2's loading text stops at twelve (#516). */
    uint32_t line = 1;
    for (cstring_t p = arg->text; *p;) {
        int const brk = line_break_len(p);
        if (brk) {
            if (arg->maxLines && line++ >= arg->maxLines) break;
            p += brk;
            cursor.y += line_advance;
            max_cursor_y = MAX(max_cursor_y, cursor.y);
            line_x = align_lines ? line_start_x(arg, p, linesize, snap) : pos.x;
            cursor.x = line_x;
            word_start = true;
            cut = false;
            continue;
        }
        uint32_t icon;
        int const tag = icon_tag_len(arg, p, &icon);
        if (tag) {
            if (!cut) {
                draw_icon(arg, shadow ? NULL : batch, &cursor, linesize, icon);
                max_cursor_x = MAX(max_cursor_x, cursor.x); /* an icon ending the text counts in its width */
            }
            word_start = true;
            p += tag;
            continue;
        }
        if (!strncmp(p, "|r", 2) || !strncmp(p, "|R", 2)) {
            color = arg->color;
            word_start = true;
            p += 2;
            continue;
        }
        color32_t c;
        int const code = colour_code_len(p, &c);
        if (code) {
            /* Maps write |c00rrggbb everywhere; the game ignores this alpha, so it must not hide the text. The
             * text's own alpha scales a code's alpha: a fading game message fades its coloured words too (a
             * |cffrrggbb word used to stay opaque while the rest of the line faded). */
            color.a = (uint8_t)((c.a ? c.a : 255) * arg->color.a / 255);
            color.b = c.r;
            color.g = c.g;
            color.r = c.b;
            word_start = true;
            p += code;
            continue;
        }
        if (word_wrap && !cut) {
            bool const sep = isspace((unsigned char)*p) || *p == '|';
            if (R_LineEndsBefore(arg, p, cursor.x - line_x, sep || word_start, &run)) {
                cut = arg->flags & DRAW_CUT_AT_WRAP;
                if (!cut && arg->maxLines && line++ >= arg->maxLines) break;
                if (!cut) {
                    cursor.y += line_advance;
                    max_cursor_y = MAX(max_cursor_y, cursor.y);
                    line_x = align_lines ? line_start_x(arg, p, linesize, snap) : pos.x;
                    cursor.x = line_x;
                }
            }
            word_start = sep;
        }
        unsigned codepoint;
        p = utf8_to_codepoint(p, &codepoint);
        if (cut) continue;
        glyphSet_t *set;
        font_t *from;
        stbtt_bakedchar *g = R_RunGlyph(&run, codepoint, &set, &from);
        if (draw) {
            rect_t const uv_rect = get_uvrect(g, set->image->height, set->image->width);
            /* Every glyph, a fallback's too, sits on the run font's baseline. */
            vec2_t const pen = { cursor.x, cursor.y + INV_SCALE_Y(run.font->ascent) };
            rect_t const screen = get_screenrect(pen, set, g, shadow ? &arg->shadowOffset : &MAKE(vec2_t, 0, 0));
            /* The shadow pass paints every glyph in the shadow colour, as faded as the glyph it lies under. */
            color32_t const shade = { .r = arg->shadowColor.r, .g = arg->shadowColor.g, .b = arg->shadowColor.b,
                                      .a = (uint8_t)(arg->shadowColor.a * color.a / 255) };
            add_text_glyph(batch, arg, set->image, &screen, &uv_rect, shadow ? shade : color);
        }
        cursor.x += R_RunStep(&run, codepoint, p);
        max_cursor_x = MAX(max_cursor_x, cursor.x);
        max_cursor_y = MAX(max_cursor_y, cursor.y);
    }
    if (batch) {
        flush_text_batch(batch, arg);
    }
    /* With an authored advance every line, the last one too, is one advance high: n lines measure n advances. */
    return MAKE(vec2_t,
                max_cursor_x - pos.x,
                (max_cursor_y - min_cursor_y) + (arg->lineAdvance > 0 ? arg->lineAdvance : line_height));
}


void R_DrawText(drawText_t const *arg) {
    if (!arg || !arg->font) return;
    if (arg->shadowColor.a) {
        /* Measure alignment anchor once for both shadow and foreground passes. */
        vec2_t pos = get_position(arg);
        if (R_LowResSharpFonts()) pos = R_SnapTextAnchor(pos);
        process_text(arg, true, true, &pos);
        process_text(arg, true, false, &pos);
        return;
    }
    process_text(arg, true, false, NULL);
}

vec2_t R_GetTextSize(drawText_t const *arg) {
    return process_text(arg, false, false, NULL);
}
