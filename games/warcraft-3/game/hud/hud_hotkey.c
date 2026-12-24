/*
 * hud_hotkey.c — Command-card hotkey normalization and TRIGSTR_ resolution (issue #2761).
 *
 * World Editor exports stringExt=1 hotkey fields (uhot, ahky, auhk, arhk, ghk1) into war3map.wts
 * as TRIGSTR_NNN references, and CommandStrings.txt / CustomKeys.txt encode Cancel as "27" / "512".
 * Taking *hotkey raw turned every TRIGSTR_ hotkey into 'T' and every Cancel hotkey into '2'.
 */
#include <ctype.h>
#include <string.h>

#include "hud/hud_hotkey.h"

#define HUD_HOTKEY_ASCII_ESC 27 // ASCII ESC (K_ESCAPE); retail CommandStrings.txt Hotkey=27 and CustomKeys.txt 512

bool G_CommandIsCancel(cstring_t code) {
    return code && (!strcmp(code, STR_CmdCancel) || !strcmp(code, STR_CmdCancelBuild) ||
                    !strcmp(code, "CmdCancelTrain") || !strcmp(code, "CmdCancelRevive"));
}

/* Trim quotes, whitespace, and inline // comments from one level's resolved hotkey text. */
static size_t G_TrimHotkeyToken(cstring_t text, char *out, size_t size) {
    cstring_t start = text, end, comment;
    size_t len;

    while (*start && isspace((unsigned char)*start)) start++;
    end = start + strlen(start);
    while (end > start && isspace((unsigned char)end[-1])) end--;
    if (end - start >= 2 && start[0] == '"' && end[-1] == '"') {
        start++, end--;
        while (*start && start < end && isspace((unsigned char)*start)) start++;
        while (end > start && isspace((unsigned char)end[-1])) end--;
    }
    if ((comment = strstr(start, "//")) && comment < end) {
        end = comment;
        while (end > start && isspace((unsigned char)end[-1])) end--;
    }
    len = MIN((size_t)(end - start), size - 1);
    memcpy(out, start, len);
    out[len] = '\0';
    return len;
}

/* Fix (#2761): G_BuildCommandButtonState previously took *hotkey directly without G_LevelString
 * or numeric keycode handling, breaking custom TRIGSTR_ hotkeys ('T') and Cancel Hotkey=27 ('2'). */
char G_ResolveCommandHotkey(cstring_t raw, uint32_t level, bool is_cancel) {
    char token[64];
    cstring_t value;
    size_t len;

    if (raw && *raw) {
        value = G_LevelString(G_StringForLevel(raw, level ? level : 1));
        len = value ? G_TrimHotkeyToken(value, token, sizeof(token)) : 0;
        if (len == 1 && (unsigned char)token[0] >= 32 && (unsigned char)token[0] < 127)
            return token[0];
        if (!strcmp(token, "27") || !strcmp(token, "512"))
            return (char)HUD_HOTKEY_ASCII_ESC;
    }
    return is_cancel ? (char)HUD_HOTKEY_ASCII_ESC : '\0';
}
