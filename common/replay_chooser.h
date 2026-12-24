/* The window author supplies the icons, translated parent label and callback. Only the machine that owns
 * the catalog fills the rows. No file name is an argument to a client-side file operation on the wire. */
#ifndef replay_chooser_h
#define replay_chooser_h
#include "common.h"

#define UI_REPLAY_LOCAL "local_replays "
#define UI_REPLAY_SAVE "local_replay_save"
#define UI_REPLAY_DELETE "local_replay_delete"
#define UI_REPLAY_CONFIRM "local_replay_confirm"
#define UI_REPLAY_NAME "{local_replay_name}"

/* A chooser's current listing. The same hidden values drive local and server-owned file panels. */
typedef struct {
    char text[MAX_LIST_FETCH_TEXT];
    uint32_t used;
    uint32_t file, folder, up;
    UINAME parent;
} replayRows_t;

/* One filename component representable by a UI command on every platform. */
static inline bool UI_ChooserName(cstring_t name) {
    size_t n = name ? strlen(name) : 0;
    if (!n || n >= CMDARG_LEN || name[n - 1] == '.' || name[n - 1] == ' ') return false;
    for (size_t i = 0; i < n; i++)
        if ((unsigned char)name[i] < 0x20 || strchr("\\/:*?\"<>|", name[i])) return false;
    return true;
}

/* Keep the slash on the hidden value only. The client never edits a folder or sends it to Delete. */
static inline void ReplayAddRow(cstring_t name, void *context) {
    replayRows_t *rows = context;
    bool const folder = name[strlen(name) - 1] == '/', up = !strcmp(name, "../");
    char label[CMDARG_LEN];
    uint32_t icon = up ? rows->up : folder ? rows->folder : rows->file;
    uint32_t const room = sizeof(rows->text) - rows->used;
    int written;
    size_t n = strlcpy(label, name, sizeof(label));
    if (folder && n < sizeof(label)) label[n - 1] = '\0';
    if (n >= sizeof(label) || (!up && !UI_ChooserName(label))) {
        fprintf(stderr, "ReplayAddRow: invalid replay name \"%s\"\n", name);
        return;
    }
    cstring_t text = up ? rows->parent : label;
    written = snprintf(rows->text + rows->used, room, "%s<Icon,%u> %s\t%s", rows->used ? "\n" : "", icon, text, name);
    if (written < 0 || (uint32_t)written >= room) {
        rows->text[rows->used] = '\0';
        fprintf(stderr, "ReplayAddRow: list full, omitted \"%s\"\n", name);
        return;
    }
    rows->used += (uint32_t)written;
}
#endif
