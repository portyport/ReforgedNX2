/* A guest's replay chooser. The game owns the layout and translated questions. A live local input is the
 * only source of a filename. Only the action (overwrite, delete, saved) travels back to the game. */
typedef struct localReplay_s {
    replayRows_t rows;
    PATHSTR dir;
    UINAME command;
    uint32_t list, edit;
    char pending[CMDARG_LEN], question[512];
    bool deleting;
    uint32_t dialog, label;
} localReplay_t;

/* No disk reads during layout or drawing. A refresh happens on open, navigation and successful deletion. */
static void CL_LocalReplayRefresh(clientWindow_t *window) {
    localReplay_t *files = window->files;
    char names[16384];
    PATHSTR rel;
    files->rows.used = 0;
    files->rows.text[0] = files->pending[0] = '\0';
    if (*files->dir) ReplayAddRow("../", &files->rows);
    if (FS_ReplayDirectory(files->dir, rel, sizeof(rel))) {
        FS_ListUserFiles(rel, BZ_REPLAY_EXTENSION, names, sizeof(names));
        for (cstring_t name = names; *name; name += strlen(name) + 1) ReplayAddRow(name, &files->rows);
    } else fprintf(stderr, "CL_LocalReplayRefresh: inaccessible replay folder %s\n", files->dir);
    window->num_scroll_values = 0;
    FOR_LOOP(i, window->num_list_values) {
        clientWindowList_t *pick = &window->list_values[i];
        if (pick->frame != files->list) continue;
        pick->selected = *files->dir ? 0 : -1;
        pick->clicked = false;
    }
    FOR_LOOP(i, window->num_edit_values) {
        clientWindowEdit_t *edit = &window->edit_values[i];
        if (edit->frame != files->edit) continue;
        edit->text[0] = '\0';
        edit->cursor = edit->anchor = 0;
    }
}

/* Only locally enumerated directory rows reach this function. Never pass the parent marker to the filesystem. */
static void CL_LocalReplayBrowse(clientWindow_t *window, cstring_t child) {
    localReplay_t *files = window->files;
    if (!strcmp(child, "../")) {
        if (!*files->dir) return;
        files->dir[strlen(files->dir) - 1] = '\0';
        char *end = strrchr(files->dir, '/');
        *(end ? end + 1 : files->dir) = '\0';
    } else {
        if (strlen(files->dir) + strlen(child) >= sizeof(files->dir)) return;
        strcat(files->dir, child);
    }
    CL_LocalReplayRefresh(window);
}

/* Bind a question to the pending choice in the panel directly below it. A raw Yes action owns no file. */
static void CL_LocalReplayOpen(clientWindow_t *window) {
    localReplay_t *parent = window->prev ? window->prev->files : NULL;
    if (!CL_ReceivedReplay() || CL_ReplayActive()) return;
    FOR_LOOP(i, SCR_NumFrames()) {
        uiFrame_t *frame = SCR_Frame(i);
        cstring_t at;
        if (parent && *parent->pending && frame->flags.type == FT_TEXT && frame->text &&
            (at = strstr(frame->text, UI_REPLAY_NAME))) {
            int n = (int)(at - frame->text);
            int len = snprintf(parent->question, sizeof(parent->question), "%.*s%s%s", n, frame->text, parent->pending,
                               at + strlen(UI_REPLAY_NAME));
            if (len < 0 || len >= (int)sizeof(parent->question)) return;
            parent->dialog = window->id;
            parent->label = i;
            return;
        }
        if (frame->flags.type != FT_LISTBOX || !frame->buffer.data || frame->buffer.size < sizeof(uiListBox_t)) continue;
        uiListBox_t const *list = frame->buffer.data;
        if (strncmp(list->fetchCommand, UI_REPLAY_LOCAL, strlen(UI_REPLAY_LOCAL))) continue;
        uiFrame_t *edit = SCR_Frame(list->editTarget);
        if (!frame->text || !CL_WindowIsEditBox(edit) || !CL_WindowEditValue(window, edit, true) ||
            !CL_WindowListValue(window, frame, true)) return;
        localReplay_t *files = MemAlloc(sizeof(*files));
        memset(files, 0, sizeof(*files));
        replayRows_t *r = &files->rows;
        if (sscanf(frame->text, "%u %u %u %79[^\r\n]", &r->file, &r->folder, &r->up, r->parent) != 4) {
            fprintf(stderr, "CL_LocalReplayOpen: malformed chooser\n");
            MemFree(files);
            return;
        }
        strlcpy(files->command, list->fetchCommand + strlen(UI_REPLAY_LOCAL), sizeof(files->command));
        files->list = i;
        files->edit = list->editTarget;
        window->files = files;
        CL_LocalReplayRefresh(window);
        return;
    }
}

/* The window parser rebuilds the frame tree each pass. Substitute the current local strings before gating. */
static void CL_LocalReplayDisplay(clientWindow_t *window) {
    localReplay_t *files = window->files, *parent = window->prev ? window->prev->files : NULL;
    uiFrame_t *frame;
    if (files) {
        frame = SCR_Frame(files->list);
        frame->text = files->rows.text;
        frame->textLength = files->rows.used;
    } else if (parent && parent->dialog == window->id && parent->label) {
        frame = SCR_Frame(parent->label);
        frame->text = parent->question;
        frame->textLength = (uint32_t)strlen(frame->text);
    }
}

static void CL_LocalReplayRelease(clientWindow_t *window) {
    localReplay_t *parent = window->prev ? window->prev->files : NULL;
    if (parent && parent->dialog == window->id) {
        parent->pending[0] = '\0';
        parent->label = parent->dialog = 0;
    }
    SAFE_DELETE(window->files, MemFree);
}

static void CL_LocalReplayNotify(localReplay_t *files, cstring_t action) {
    char command[sizeof(UINAME) + 16];
    snprintf(command, sizeof(command), "%s %s", files->command, action);
    Cmd_ForwardToServer(command);
}

/* Match the local spelling, including on case-sensitive disks. A typed extension must not bypass overwrite. */
static bool CL_LocalReplayMatch(localReplay_t *files) {
    char names[16384];
    PATHSTR rel;
    if (!FS_ReplayDirectory(files->dir, rel, sizeof(rel))) return false;
    FS_ListUserFiles(rel, BZ_REPLAY_EXTENSION, names, sizeof(names));
    for (cstring_t name = names; *name; name += strlen(name) + 1)
        if (!strcasecmp(name, files->pending)) {
            strlcpy(files->pending, name, sizeof(files->pending));
            return true;
        }
    return false;
}

/* Confirm never takes a path or operation from the server. Resolve the validated local choice again at use. */
static void CL_LocalReplayCommit(clientWindow_t *window, bool confirmed) {
    localReplay_t *files = window->files;
    PATHSTR path, from, to;
    if (!UI_ChooserName(files->pending)) return;
    if (snprintf(path, sizeof(path), "%s%s", files->dir, files->pending) >= (int)sizeof(path)) return;
    FS_ReplayPath(path, false, to, sizeof(to));
    if (!*to) return;
    if (files->deleting) {
        if (!confirmed) return;
        if (remove(to)) fprintf(stderr, "CL_LocalReplayCommit: cannot remove %s\n", to);
        else CL_LocalReplayRefresh(window);
        return;
    }
    if (!confirmed) {
        FILE *existing = fopen(to, "rb");
        if (existing || errno != ENOENT) {
            if (existing) fclose(existing);
            CL_LocalReplayNotify(files, "overwrite");
            return;
        }
    }
    FS_ReplayPath("LastReplay", false, from, sizeof(from));
    if (*from && Replay_Copy(from, to)) CL_LocalReplayNotify(files, "saved");
    files->pending[0] = '\0';
}

/* Called only from input activation. Save takes the cleared-on-open edit, Delete the actual selected local row. */
static bool CL_LocalReplayAction(clientWindow_t *window, cstring_t action) {
    if (!action) return false;
    bool const confirm = !strcmp(action, UI_REPLAY_CONFIRM), del = !strcmp(action, UI_REPLAY_DELETE);
    if (!confirm && !del && strcmp(action, UI_REPLAY_SAVE)) return false;
    clientWindow_t *panel = confirm ? window->prev : window;
    localReplay_t *files = panel ? panel->files : NULL;
    if (!files || !CL_ReceivedReplay() || CL_ReplayActive()) return true;
    if (confirm) {
        if (files->label && files->dialog == window->id) CL_LocalReplayCommit(panel, true);
        CL_WindowClose(window->id);
        return true;
    }
    files->pending[0] = '\0';
    files->deleting = del;
    if (del) {
        uiFrame_t *list = SCR_Frame(files->list);
        clientWindowList_t *pick = CL_WindowListValue(panel, list, false);
        if (!pick || pick->selected < 0) return true;
        CL_WindowListSelectedText(list, pick->selected, &MAKE(windowTextOut_t, .data = files->pending, .size = CMDARG_LEN));
        /* Row values already omit one suffix. Never let a double extension resolve to a different file. */
        cstring_t dot = strrchr(files->pending, '.');
        if (dot && !strcasecmp(dot, BZ_REPLAY_EXTENSION)) {
            fprintf(stderr, "CL_LocalReplayAction: ambiguous replay name %s\n", files->pending);
            files->pending[0] = '\0';
            return true;
        }
    } else {
        clientWindowEdit_t *edit = CL_WindowEditValue(panel, SCR_Frame(files->edit), false);
        if (!edit || strlen(edit->text) >= sizeof(files->pending)) return true;
        strlcpy(files->pending, edit->text, sizeof(files->pending));
        char *dot = strrchr(files->pending, '.');
        if (dot && !strcasecmp(dot, BZ_REPLAY_EXTENSION)) *dot = '\0';
    }
    if (!UI_ChooserName(files->pending)) return true;
    if (CL_LocalReplayMatch(files)) CL_LocalReplayNotify(files, del ? "delete" : "overwrite");
    else if (!del) CL_LocalReplayCommit(panel, false);
    return true;
}
