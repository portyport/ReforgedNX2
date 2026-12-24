/*
 * cl_editor_bridge.c - live atomic request/reply bridge for the map editor (docs/editor/ai-bridge.md): lets an AI
 * assistant or external tool inspect and co-build the map inside a running editor window alongside the user, with
 * every edit flowing through the real frame loop and undo history. Game-neutral engine code: knows only console
 * commands, reply lines and JSON files.
 *
 * Activated by the `ed_bridge` cvar: a directory path, "auto" (<user_dir>/editor-bridge), or "off"/"0" to disable.
 * Interactive desktop runs (visible window, no com_frame_limit, no com_cmdfile) default to "auto"; headless runs and
 * tests stay off unless they name a directory. Protocol: session.json announces the live editor; the client writes
 * request.cmd (optional first line "// id:<token>") via temp+rename; once the command buffer, scripted input queue
 * and any pending screenshot finish, the host writes response.json atomically with {"id":...,"ok":...,"lines":[...]}.
 * While the module holds a request for the user's review (BridgeHold), an interim response.json says
 * "pending":"review" with the lines so far, and the final one replaces it once the user decided.
 */
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <direct.h>
#include <process.h>
#define CL_BRIDGE_PID() ((int)_getpid())
#define CL_BRIDGE_GETCWD _getcwd
#else
#include <unistd.h>
#define CL_BRIDGE_PID() ((int)getpid())
#define CL_BRIDGE_GETCWD getcwd
#endif

#include "client.h"
#include "client/cl_editor.h"

#define CL_BRIDGE_MAX_REQ (128 * 1024) // bytes; matches common/cmd.c's 128 KB command buffer
#define CL_BRIDGE_MAX_LINES 4096       // lines; cap on one response's lines so a noisy query cannot exhaust memory
#define CL_BRIDGE_ID 64                // bytes; request id token length from "// id:<token>"

/* State of the active bridge mailbox; zero when disabled. */
typedef struct {
    bool active;      /* mailbox directory is live and session.json was written */
    bool busy;        /* a request.cmd was loaded and its commands are draining */
    bool failed;      /* at least one reply line began with "error:" */
    bool overflow;    /* response exceeded CL_BRIDGE_MAX_LINES (logged once per request) */
    bool held;        /* the module holds the answer (editorExport_t.BridgeHold); the pending one was written */
    PATHSTR dir;      /* mailbox directory, slashes normalized to '/' */
    char id[CL_BRIDGE_ID];
    char **lines;     /* captured reply lines for the in-flight request */
    uint32_t count, cap;
} clEdBridge_t;

static clEdBridge_t cl_bridge;

/* Write a JSON-escaped string (with quotes) to f. */
static void CL_BridgeJsonStr(FILE *f, cstring_t s) {
    fputc('"', f);
    for (unsigned char const *p = (unsigned char const *)(s ? s : ""); *p; p++) {
        if (*p == '"' || *p == '\\') fprintf(f, "\\%c", *p);
        else if (*p == '\n') fputs("\\n", f);
        else if (*p == '\r') fputs("\\r", f);
        else if (*p == '\t') fputs("\\t", f);
        else if (*p < 0x20) fprintf(f, "\\u%04x", *p);
        else fputc(*p, f);
    }
    fputc('"', f);
}

static void CL_BridgeClearLines(void) {
    FOR_LOOP(i, cl_bridge.count) free(cl_bridge.lines[i]);
    cl_bridge.count = 0, cl_bridge.failed = cl_bridge.overflow = false;
}

/* Write session.json so an external client can discover this live editor process and bridge directory, and the
 * working folder the renderer's `screenshot` writes screenshots/shotNNNN.jpg under (a relative path): the client
 * cannot find a picture without it, as the process was started from wherever its launcher stood. */
static bool CL_BridgeWriteSession(void) {
    PATHSTR dst, tmp, cwd;
    if (snprintf(dst, sizeof(dst), "%s/session.json", cl_bridge.dir) >= (int)sizeof(dst) ||
        snprintf(tmp, sizeof(tmp), "%s/session.json.tmp", cl_bridge.dir) >= (int)sizeof(tmp))
        return false;
    FILE *f = fopen(tmp, "wb");
    if (!f) return false;
    fprintf(f, "{\"pid\":%d,\"api\":%u,\"dir\":", CL_BRIDGE_PID(), EDITOR_API_VERSION);
    CL_BridgeJsonStr(f, cl_bridge.dir);
    if (CL_BRIDGE_GETCWD(cwd, sizeof(cwd))) {
        for (string_t p = cwd; *p; p++) if (*p == '\\') *p = '/';
        fputs(",\"cwd\":", f), CL_BridgeJsonStr(f, cwd);
    } else fprintf(stderr, "editor: ai bridge cannot name its working folder; --shot will not find screenshots\n");
    fputs("}\n", f);
    if (fclose(f)) return remove(tmp), false;
    remove(dst);
    if (rename(tmp, dst)) return remove(tmp), false;
    return true;
}

/* Resolve the bridge directory from ed_bridge (or default to "auto" for interactive desktop editor sessions). */
static bool CL_BridgeResolveDir(string_t out, size_t size) {
    cstring_t const cfg = Cvar_String("ed_bridge", "");
    if (!strcasecmp(cfg, "off") || !strcmp(cfg, "0")) return false;
    bool const interactive = !Cvar_Integer("vid_hidden", 0) && !Cvar_Integer("com_frame_limit", 0) &&
                             !*Cvar_String("com_cmdfile", "");
    if (!*cfg && !interactive) return false;
    if (!*cfg || !strcasecmp(cfg, "auto")) FS_UserPath("editor-bridge", out, (uint32_t)size);
    else snprintf(out, size, "%s", cfg);
    for (string_t p = out; *p; p++) if (*p == '\\') *p = '/';
    size_t len = strlen(out);
    while (len > 1 && out[len - 1] == '/') out[--len] = '\0';
    return len > 0;
}

/* The pid of another editor that runs and serves dir, else 0: a session.json it wrote that names a running process.
 * Two editors on one folder both took requests from its one request.cmd, a client's commands ran in whichever read it
 * first, and the first to quit removed the session the other still served. A session of an ended process is a
 * leftover of a crash and is taken. */
static int CL_BridgeOwner(cstring_t dir) {
    PATHSTR path;
    char text[256] = "";
    int pid = 0;
    if (snprintf(path, sizeof(path), "%s/session.json", dir) >= (int)sizeof(path)) return 0;
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    text[fread(text, 1, sizeof(text) - 1, f)] = '\0', fclose(f);
    if (sscanf(text, " {\"pid\":%d", &pid) != 1) return 0;
    return pid != CL_BRIDGE_PID() && Sys_ProcessAlive(pid) ? pid : 0;
}

void CL_EditorBridgeInit(void) {
    int owner;
    memset(&cl_bridge, 0, sizeof(cl_bridge));
    if (!CL_BridgeResolveDir(cl_bridge.dir, sizeof(cl_bridge.dir))) return;
    if ((owner = CL_BridgeOwner(cl_bridge.dir))) {
        fprintf(stderr, "editor: ai bridge at %s is served by editor pid %d; this one takes no requests (set ed_bridge "
                "to another folder to drive both)\n", cl_bridge.dir, owner);
        return;
    }
    if (!FS_CreateDirectoryPath(cl_bridge.dir) || !CL_BridgeWriteSession()) {
        fprintf(stderr, "editor: ai bridge could not open %s\n", cl_bridge.dir);
        return;
    }
    cl_bridge.active = true;
    fprintf(stderr, "editor: ai bridge ready at %s\n", cl_bridge.dir);
}

/* From the request's read until its response is written: what changes the map meanwhile is the request's doing. */
bool CL_EditorBridgeBusy(void) { return cl_bridge.active && cl_bridge.busy; }

void CL_EditorBridgeReply(cstring_t line) {
    if (!cl_bridge.busy || !line) return;
    if (!strncmp(line, "error:", 6)) cl_bridge.failed = true;
    if (cl_bridge.count >= CL_BRIDGE_MAX_LINES) {
        if (!cl_bridge.overflow)
            fprintf(stderr, "editor: ai bridge response past %u lines truncated\n", CL_BRIDGE_MAX_LINES);
        cl_bridge.overflow = true;
        return;
    }
    if (cl_bridge.count == cl_bridge.cap) {
        uint32_t const next = cl_bridge.cap ? cl_bridge.cap * 2 : 32;
        char **grown = realloc(cl_bridge.lines, next * sizeof(*grown));
        if (!grown) return;
        cl_bridge.lines = grown, cl_bridge.cap = next;
    }
    char *copy = strdup(line);
    if (copy) cl_bridge.lines[cl_bridge.count++] = copy;
}

/* Read request.cmd if present, delete it immediately, extract optional "// id:<token>" header and feed Cbuf. The
 * module learns of the request before its first command runs (ex->BridgeBegin), so what the commands change is
 * known to be the request's. */
void CL_EditorBridgePoll(editorExport_t const *ex) {
    PATHSTR req;
    if (!cl_bridge.active || cl_bridge.busy) return;
    if (snprintf(req, sizeof(req), "%s/request.cmd", cl_bridge.dir) >= (int)sizeof(req)) return;
    FILE *f = fopen(req, "rb");
    if (!f) return;
    long const sz = !fseek(f, 0, SEEK_END) ? ftell(f) : -1;
    bool const fit = sz >= 0 && sz <= CL_BRIDGE_MAX_REQ;
    char *buf = fit ? malloc((size_t)sz + 1) : NULL;
    bool const ok = buf && !fseek(f, 0, SEEK_SET) && fread(buf, 1, (size_t)sz, f) == (size_t)sz;
    fclose(f);
    remove(req);
    CL_BridgeClearLines();
    cl_bridge.id[0] = '\0', cl_bridge.busy = true;
    if (!ok) {
        free(buf);
        ex->BridgeBegin("", "");
        CL_EditorBridgeReply(fit ? "error: bridge request could not be read" : "error: bridge request exceeds 128 KB");
        return;
    }
    buf[sz] = '\0';
    cstring_t body = buf;
    if (!strncmp(body, "// id:", 6)) {
        cstring_t const nl = strchr(body, '\n');
        size_t len = nl ? (size_t)(nl - (body + 6)) : strlen(body + 6);
        while (len && (body[6 + len - 1] == '\r' || isspace((unsigned char)body[6 + len - 1]))) len--;
        snprintf(cl_bridge.id, sizeof(cl_bridge.id), "%.*s", (int)MIN(len, sizeof(cl_bridge.id) - 1), body + 6);
        body = nl ? nl + 1 : "";
    }
    ex->BridgeBegin(cl_bridge.id, body);
    if (*body) {
        Cbuf_AddText(body);
        Cbuf_AddText("\n");
    }
    free(buf);
}

/* response.json written atomically (temp + rename): the request's id, ok, its lines so far; pending marks the interim
 * answer of a request the module holds for the user's review, so a client waits on instead of timing out. */
static void CL_BridgeWrite(bool pending) {
    PATHSTR dst, tmp;
    if (snprintf(dst, sizeof(dst), "%s/response.json", cl_bridge.dir) >= (int)sizeof(dst) ||
        snprintf(tmp, sizeof(tmp), "%s/response.json.tmp", cl_bridge.dir) >= (int)sizeof(tmp))
        return;
    FILE *f = fopen(tmp, "wb");
    if (!f) return (void)fprintf(stderr, "editor: ai bridge cannot write %s\n", tmp);
    fputs("{\"id\":", f), CL_BridgeJsonStr(f, cl_bridge.id);
    fprintf(f, ",\"ok\":%s%s,\"lines\":[", cl_bridge.failed ? "false" : "true", pending ? ",\"pending\":\"review\"" : "");
    FOR_LOOP(i, cl_bridge.count) {
        if (i) fputc(',', f);
        CL_BridgeJsonStr(f, cl_bridge.lines[i]);
    }
    fputs("]}\n", f);
    if (fclose(f)) return (void)remove(tmp);
    remove(dst);
    if (rename(tmp, dst)) remove(tmp);
}

/* Flush response.json once all commands, queued input events and pending screenshots of the request have completed
 * and the module holds it no longer (the user's review, ex->BridgeHold); then the module learns the request ended
 * (ex->BridgeEnd). */
void CL_EditorBridgeFrame(editorExport_t const *ex) {
    if (!cl_bridge.active || !cl_bridge.busy) return;
    if (!Cbuf_IsEmpty() || !CL_EditorInputIdle() || CL_ScreenshotPending()) return;
    if (ex->BridgeHold()) {
        if (!cl_bridge.held) cl_bridge.held = true, CL_BridgeWrite(true);
        return;
    }
    CL_BridgeWrite(false);
    bool const ok = !cl_bridge.failed;
    CL_BridgeClearLines();
    cl_bridge.busy = cl_bridge.held = false;
    ex->BridgeEnd(ok);
}

void CL_EditorBridgeShutdown(void) {
    PATHSTR sess;
    if (cl_bridge.active && snprintf(sess, sizeof(sess), "%s/session.json", cl_bridge.dir) < (int)sizeof(sess))
        remove(sess);
    CL_BridgeClearLines();
    free(cl_bridge.lines);
    memset(&cl_bridge, 0, sizeof(cl_bridge));
}
