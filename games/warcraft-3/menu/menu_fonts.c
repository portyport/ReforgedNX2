/*
 * menu_fonts.c - the fonts that draw what the skin's fonts have no glyph for, from UI\MiscUI.txt [ChatFonts].
 *
 * 1.29.2 lists its East Asian faces there (ChatFont1 to ChatFontCount-1; ChatFont0 is the game's normal font) for
 * the Options screen's Chat Support menu, where the player picks one face for all text. This engine gives every one
 * of them to the renderer as a per-glyph fallback instead, so a Korean or Chinese map reads without a setting
 * (docs/font-fallback.md). It also hands the renderer the character pairs 1.29.2's text engine sets apart by whole
 * pixels in every font, and the size a text tag scales its steps from (docs/text-glyph-spacing.md).
 */

#include "menu_local.h"

#define MAX_CHAT_FONTS 8 // fonts; the renderer's fallback limit; 1.29.2 lists four besides the default
#define CHAT_FONT_SECTION "[ChatFonts]" // MiscUI.txt section that names the faces
#define UI_TEXTTAG_STEP_HEIGHT 0.05f // tag height; 1.29.2 scales every tag's whole-pixel steps from this tag's, 36 px
                                     // high at 720 lines; its kerns at 600 to 1080 lines fit this at each (#1403)

/* The pairs 1.29.2 moves past their truncated font kern, by code point. Its "11" covers a pixel more than "17" or
 * "00" with every pair kerned alike, and with no kerns and the cmap entries of 1 and B swapped, so the pixel follows
 * the characters, not the font (#1016, kern-pairs.j at 1024x768, 1280x720 and 1920x1080). */
static kernPair_t const ui_kern_pairs[] = {
    { '1', '1', 1 },
};

/* Hand MiscUI.txt's ChatFont1.. files to the renderer, in the file's order; say so when there are none. */
void UI_LoadFontFallbacks(void) {
    refExport_t *renderer = mi.GetRenderer ? mi.GetRenderer() : NULL;
    PATHSTR files[MAX_CHAT_FONTS];
    cstring_t names[MAX_CHAT_FONTS];
    uint32_t count = 0;
    bool section = false;
    void *buffer = NULL;
    int size;
    if (!renderer) return;
    size = mi.FS_ReadFile("UI\\MiscUI.txt", &buffer);
    string_t text = size >= 0 && buffer ? mi.MemAlloc((uint32_t)size + 1) : NULL;
    if (text) memcpy(text, buffer, (size_t)size), text[size] = '\0';
    if (buffer) mi.FS_FreeFile(buffer);
    for (char *line = text ? strtok(text, "\r\n") : NULL; line; line = strtok(NULL, "\r\n")) {
        unsigned index;
        PATHSTR value;
        line += strspn(line, " \t");
        if (*line == '[') {
            section = !strncmp(line, CHAT_FONT_SECTION, strlen(CHAT_FONT_SECTION));
            continue;
        }
        /* "ChatFontCount=5" and "ChatFontDisplayName1=..." fail at %u, so only the ChatFont<X> keys match. */
        if (!section || sscanf(line, "ChatFont%u = %255[^\r\n]", &index, value) != 2 || index == 0) continue;
        char *file = value + strspn(value, "\" \t");
        file[strcspn(file, "\"")] = '\0';
        if (count == MAX_CHAT_FONTS) {
            fprintf(stderr, "UI_LoadFontFallbacks: more than %d [ChatFonts], %s is not used\n", MAX_CHAT_FONTS, file);
        } else if (*file) {
            snprintf(files[count], sizeof(files[count]), "%s", file);
            names[count] = files[count];
            count++;
        }
    }
    if (text) mi.MemFree(text);
    if (!count) fprintf(stderr, "UI_LoadFontFallbacks: UI\\MiscUI.txt names no [ChatFonts]; text the skin fonts "
                        "have no glyph for draws as boxes\n");
    renderer->SetFontFallbacks(names, count);
}

/* Hand the renderer ui_kern_pairs, for every font it draws, and the font size of a UI_TEXTTAG_STEP_HEIGHT tag, the
 * font a text tag of that height draws with (g_multiboard.c), whose steps every tag scales. */
void UI_SetKernPairs(void) {
    refExport_t *renderer = mi.GetRenderer ? mi.GetRenderer() : NULL;
    if (!renderer) return;
    renderer->SetKernPairs(ui_kern_pairs, sizeof(ui_kern_pairs) / sizeof(*ui_kern_pairs));
    renderer->SetTextStepReference((uint32_t)(UI_TEXTTAG_STEP_HEIGHT * UI_BASE_HEIGHT * UI_FONT_COORD_SCALE + 0.5f));
}
