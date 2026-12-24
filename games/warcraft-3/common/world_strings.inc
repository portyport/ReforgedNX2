/* Trigger strings, map previews and script selection. Included by world_w3.c. */
string_t FS_ReadArchiveFileIntoString(handle_t archive, cstring_t filename) {
    handle_t file;
    if (!SFileOpenFileEx(archive, filename, SFILE_OPEN_FROM_MPQ, &file)) {
        return NULL;
    }
    uint32_t fileSize = SFileGetFileSize(file, NULL);
    string_t buffer = MemAlloc(fileSize + 1);
    SFileReadFile(file, buffer, fileSize, NULL, NULL);
    SFileCloseFile(file);
    buffer[fileSize] = '\0';
    return buffer;
}

void removeTrailingWhitespace(char *s) {
    size_t len;

    if (!s) {
        return;
    }
    len = strlen(s);
    while (len > 0 && isspace((unsigned char)s[len - 1])) {
        s[--len] = '\0';
    }
}

static cstring_t CM_SkipSpace(cstring_t text) {
    while (text && (*text == ' ' || *text == '\t' || *text == '\r')) {
        text++;
    }
    return text;
}

static void CM_ReadLine(cstring_t *cursor, string_t out, uint32_t out_size) {
    uint32_t len = 0;
    cstring_t p;

    if (!cursor || !*cursor || !out || out_size == 0) {
        return;
    }
    p = *cursor;
    while (*p && *p != '\n' && *p != '\r') {
        if (len + 1 < out_size) {
            out[len++] = *p;
        }
        p++;
    }
    out[len] = '\0';
    while (*p == '\n' || *p == '\r') {
        p++;
    }
    *cursor = p;
}

/* The start of the line after p's, past one "\r\n", "\n" or "\r". */
static cstring_t CM_NextLine(cstring_t p) {
    while (*p && *p != '\n' && *p != '\r') p++;
    if (*p == '\r') p++;
    if (*p == '\n') p++;
    return p;
}

/* A string's text as the file holds it: every byte from body (the line after "{") to the line break before the first
 * line that starts with "}", so its line breaks and blank lines stay; 1.29.2 draws Sheep Tag 8.0's credits as eight
 * lines. The lines used to be appended with nothing between them and blank lines skipped, which ran a map's lines and
 * paragraphs together. Returns where reading goes on: past the "}", or the end of a file that never closes it. */
static cstring_t CM_ReadTrigStringText(cstring_t body, mapTrigStr_t *entry) {
    cstring_t p = body, stop, t = body;
    uint32_t len;

    while (*p) {
        for (t = p; *t == ' ' || *t == '\t'; t++);
        if (*t == '}') break;
        p = CM_NextLine(p);
    }
    stop = p;
    if (stop > body && stop[-1] == '\n') stop--;
    if (stop > body && stop[-1] == '\r') stop--;
    len = MIN((uint32_t)(stop - body), (uint32_t)sizeof(entry->text) - 1);
    memcpy(entry->text, body, len);
    entry->text[len] = '\0';
    return *p ? t + 1 : p;
}

/* An entry is read as World Editor writes it and WTS_Read in w3_mapfiles.c reads it: a line starting with STRING, any
 * comment lines, a line starting with "{", the text, and the first line starting with "}". */
void CM_ParseStrings(cstring_t text, mapInfo_t *info) {
    cstring_t cursor = text;
    mapTrigStr_t *entry = NULL;
    char line[MAX_TRIGSTR_LENGTH];

    while (*cursor) {
        cstring_t const start = cursor, trimmed = (CM_ReadLine(&cursor, line, sizeof(line)), CM_SkipSpace(line));
        if (!strncmp(trimmed, "STRING ", strlen("STRING "))) {
            SAFE_DELETE(entry, MemFree);
            entry = MemAlloc(sizeof(*entry));
            memset(entry, 0, sizeof(*entry));
            sscanf(trimmed, "STRING %d", &entry->id);
        } else if (entry && *trimmed == '{') {
            cursor = CM_ReadTrigStringText(CM_NextLine(start), entry);
            ADD_TO_LIST(entry, info->strings);
            entry = NULL;
        }
    }
    SAFE_DELETE(entry, MemFree);
}

static void CM_ReadStringsInto(handle_t archive, mapInfo_t *info) {
    string_t buffer = FS_ReadArchiveFileIntoString(archive, "war3map.wts");

    if (info && buffer) {
        PF_TextRemoveBom(buffer);
        CM_ParseStrings(buffer, info);
    }
    SAFE_DELETE(buffer, MemFree);
}

/* Loading presentation needs only map metadata and trigger strings, before terrain or entity parsing. */
bool CM_ReadMapInfo(cstring_t filename, mapInfo_t *info) {
    handle_t archive, data;
    uint32_t size = 0;
    bool valid;

    memset(info, 0, sizeof(*info));
    data = FS_ReadFile(filename, &size);
    if (!data || !SFileOpenArchiveFromMemory(data, size, 0, &archive)) {
        fprintf(stderr, "CM_ReadMapInfo: cannot open %s\n", filename);
        if (data) FS_FreeFile(data);
        return false;
    }
    valid = CM_ReadInfoInto(archive, info, true);
    info->strongSigned = SFileVerifyStrongSignature(archive, filename);
    if (valid) CM_ReadStringsInto(archive, info);
    else fprintf(stderr, "CM_ReadMapInfo: missing map info in %s\n", filename);
    SFileCloseArchive(archive);
    FS_FreeFile(data);
    if (!valid) CM_FreeMapInfo(info);
    return valid;
}

void CM_ReadStrings(handle_t archive) {
    CM_ReadStringsInto(archive, &world.info);
}

void CM_ReadMapScript(handle_t archive) {
    /* DotA and some protected maps store only scripts\war3map.j. Prefer the
     * root name when both exist; never invent an empty buffer on a miss. */
    static struct { cstring_t name; bool lua; } const names[] = {
        { "war3map.j", false }, { "scripts\\war3map.j", false }, { "war3map.lua", true }, { "scripts\\war3map.lua", true },
    };
    /* war3map.w3i says which language counts when a map has both; one with a single script runs that. */
    bool const prefer = world.info.scriptType == W3I_SCRIPT_LUA;
    world.info.mapscript = NULL, world.info.luaScript = false;
    FOR_LOOP(pass, 2) FOR_LOOP(i, sizeof(names) / sizeof(*names)) {
        if (world.info.mapscript || names[i].lua != (pass ? !prefer : prefer)) continue;
        world.info.mapscript = FS_ReadArchiveFileIntoString(archive, names[i].name);
        world.info.luaScript = world.info.mapscript && names[i].lua;
    }
    if (!world.info.mapscript)
        fprintf(stderr, "CM_ReadMapScript: missing war3map.j / war3map.lua (also in scripts\\) in %s\n",
                cm_loaded_map[0] ? cm_loaded_map : "(unknown)");
}
