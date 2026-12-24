#include "games/warcraft-3/common/w3_campaign.h"

#include <errno.h>
#include <stdlib.h>
#include <ctype.h>
#ifndef _WIN32
#include <strings.h>
#endif

/* war3campaign.w3f, version 1, field by field as World Editor 1.29.2 writes it (wc3libs' W3F reader agrees). */
static mcField_t const w3n_button[] = {
    MC_ROW(w3nButton_t, visible, MC_U32),
    MC_ROW(w3nButton_t, chapter, MC_STR),
    MC_ROW(w3nButton_t, title, MC_STR),
    MC_ROW(w3nButton_t, path, MC_STR),
    MC_ENDROW,
};

static mcField_t const w3n_map[] = {
    MC_ROW(w3nMap_t, unknown, MC_STR),
    MC_ROW(w3nMap_t, path, MC_STR),
    MC_ENDROW,
};

static mcField_t const w3n_info[] = {
    MC_ROW(w3nInfo_t, version, MC_U32),
    MC_ROW(w3nInfo_t, version, MC_CHECK, MC_IF(MC_ROOT, w3nInfo_t, version, MC_EQ, W3N_INFO_VERSION)),
    MC_ROW(w3nInfo_t, saves, MC_U32),
    MC_ROW(w3nInfo_t, editor, MC_U32),
    MC_ROW(w3nInfo_t, name, MC_STR),
    MC_ROW(w3nInfo_t, difficulty, MC_STR),
    MC_ROW(w3nInfo_t, author, MC_STR),
    MC_ROW(w3nInfo_t, description, MC_STR),
    MC_ROW(w3nInfo_t, flags, MC_U32),
    MC_ROW(w3nInfo_t, background, MC_U32),
    MC_ROW(w3nInfo_t, bgpath, MC_STR),
    MC_ROW(w3nInfo_t, minimap, MC_STR),
    MC_ROW(w3nInfo_t, ambient, MC_U32),
    MC_ROW(w3nInfo_t, sound, MC_STR),
    MC_ROW(w3nInfo_t, fog, MC_U32),
    MC_ROW(w3nInfo_t, fogz, MC_F32, .count = 2),
    MC_ROW(w3nInfo_t, density, MC_F32),
    MC_ROW(w3nInfo_t, fogcolor, MC_U8, .count = 4),
    MC_ROW(w3nInfo_t, race, MC_U32),
    MC_ARR(w3nInfo_t, buttons, MC_LIST, MC_N_U32, sizeof(w3nButton_t), .sub = w3n_button),
    MC_ARR(w3nInfo_t, maps, MC_LIST, MC_N_U32, sizeof(w3nMap_t), .sub = w3n_map),
    MC_ENDROW,
};

w3nInfo_t *W3N_DecodeInfo(uint8_t const *data, uint32_t size, char *err, size_t errsz) {
    mcIO_t io = { .ok = true, .src = data, .size = size };
    w3nInfo_t *file = calloc(1, sizeof(*file));
    if (!file) return snprintf(err, errsz, "out of memory"), NULL;
    if (MC_Walk(&io, w3n_info, file) && MC_Remaining(&io)) {
        uint32_t const n = MC_Remaining(&io);
        if ((file->tail = malloc(n))) memcpy(file->tail, data + io.pos, n), ARRAY_COUNT(file->tail) = n;
        else MC_Fail(&io, "out of memory for a %u-byte tail", n);
    }
    if (io.ok) return file;
    snprintf(err, errsz, "%s", io.err);
    W3N_FreeInfo(file);
    return NULL;
}

bool W3N_EncodeInfo(w3nInfo_t const *file, uint8_t **out, uint32_t *size, char *err, size_t errsz) {
    mcIO_t io = { .write = true, .ok = true };
    *out = NULL, *size = 0;
    if (MC_Walk(&io, w3n_info, (void *)file)) MC_Bytes(&io, file->tail, ARRAY_COUNT(file->tail));
    if (!io.ok) return snprintf(err, errsz, "%s", io.err), free(io.dst), false;
    *out = io.dst, *size = io.pos;
    return true;
}

void W3N_FreeInfo(w3nInfo_t *file) {
    if (!file) return;
    MC_Release(w3n_info, file);
    free(file->tail);
    free(file);
}

bool W3N_CampaignOfMap(cstring_t map, string_t out, uint32_t size) {
    for (cstring_t p = map; p && *p; p++) {
        if (strncasecmp(p, ".w3n", 4) || (p[4] != '\\' && p[4] != '/') || !p[5]) continue;
        return snprintf(out, size, "%.*s", (int)(p + 4 - map), map) < (int)size;
    }
    return false;
}

bool W3N_UserFile(cstring_t campaign, cstring_t suffix, string_t out, uint32_t size) {
    cstring_t base = campaign;
    char safe[MAX_PATHLEN];
    uint32_t len = 0;
    for (cstring_t p = campaign; p && *p; p++) if (*p == '\\' || *p == '/') base = p + 1;
    if (!base || !*base) return false;
    for (; base[len] && len < sizeof(safe) - 1; len++) {
        unsigned char const c = (unsigned char)base[len];
        safe[len] = (isalnum(c) || c == '.' || c == '_' || c == '-') ? (char)c : '_';
    }
    safe[len] = '\0';
    return !base[len] && snprintf(out, size, "campaign-%s%s", safe, suffix) < (int)size;
}

bool W3N_ButtonsFile(cstring_t campaign, string_t out, uint32_t size) { return W3N_UserFile(campaign, ".txt", out, size); }

bool W3N_LoadButtons(cstring_t path, w3nButtons_t *buttons) {
    char line[128];
    FILE *file = fopen(path, "r");
    bool ok = true;
    memset(buttons, 0, sizeof(*buttons));
    if (!file) return true;
    if (!fgets(line, sizeof(line), file) || strncmp(line, W3N_BUTTONS_HEADER, strlen(W3N_BUTTONS_HEADER))) ok = false;
    while (ok && fgets(line, sizeof(line), file)) {
        unsigned button, shown;
        if (sscanf(line, "%u %u", &button, &shown) != 2 || button >= W3N_MAX_BUTTONS || shown > 1) ok = false;
        else buttons->state[button] = shown ? W3N_BUTTON_SHOWN : W3N_BUTTON_HIDDEN;
    }
    fclose(file);
    if (!ok) fprintf(stderr, "Custom campaign: %s is not a button file; every button shows as authored\n", path);
    if (!ok) memset(buttons, 0, sizeof(*buttons));
    return ok;
}

/* Written whole to a temporary file first, so a failed write leaves the old file as it was. */
bool W3N_SaveButtons(cstring_t path, w3nButtons_t const *buttons) {
    PATHSTR tmp;
    FILE *file;
    bool ok;
    if (snprintf(tmp, sizeof(tmp), "%s.tmp", path) >= (int)sizeof(tmp)) return false;
    if (!(file = fopen(tmp, "w")))
        return fprintf(stderr, "Custom campaign: cannot write %s: %s\n", tmp, strerror(errno)), false;
    ok = fprintf(file, "%s\n", W3N_BUTTONS_HEADER) > 0;
    FOR_LOOP(i, W3N_MAX_BUTTONS) {
        if (ok && buttons->state[i])
            ok = fprintf(file, "%u %u\n", (unsigned)i, buttons->state[i] == W3N_BUTTON_SHOWN) > 0;
    }
    ok = fclose(file) == 0 && ok;
    remove(path); /* rename does not replace a file on Windows */
    if (ok && rename(tmp, path) == 0) return true;
    fprintf(stderr, "Custom campaign: cannot save %s: %s\n", path, strerror(errno));
    remove(tmp);
    return false;
}

bool W3N_ButtonShown(w3nButtons_t const *buttons, w3nInfo_t const *info, uint32_t button) {
    if (button < W3N_MAX_BUTTONS && buttons->state[button]) return buttons->state[button] == W3N_BUTTON_SHOWN;
    return info && button < ARRAY_COUNT(info->buttons) && info->buttons[button].visible;
}
