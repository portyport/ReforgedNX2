#include <string.h>
#include <ctype.h>

#include "common.h"

#define MAX_CMD_TOKENS 64
#define MAX_CMD_TOKEN_CHARS 1024
#define MAX_CMD_BUFFER 0x20000 // bytes; the command buffer: a com_cmdfile or exec script waits here whole between its
                               // waits. ioquake3's MAX_CMD_BUFFER (128 KB); Quake 2's 8 KB held a few hundred editor
                               // steps (docs/editor/scripted-control.md) and dropped a longer script whole
#define MAX_CMD_LINE 1024      // bytes; one command line Cbuf_Execute runs, Quake 2's; a longer one is logged, not run

typedef struct cmd_function_s {
    struct cmd_function_s *next;
    cstring_t name;
    xcommand_t function;
} cmd_function_t;

static sizeBuf_t cmd_text;
static uint8_t cmd_text_buf[MAX_CMD_BUFFER];
static uint8_t cmd_defer_buf[sizeof(cmd_text_buf)];
static uint32_t cmd_defer_size;
static uint32_t cmd_wait; /* Cbuf_Execute calls (frames) the rest of the buffer still waits: wait [N] */
static cstring_t cmd_buffered; /* the line on Cbuf_Execute's stack, only during its dispatch */
static cmd_function_t *cmd_functions; // possible commands to execute
static int cmd_argc;
static char cmd_argv[MAX_CMD_TOKENS][MAX_CMD_TOKEN_CHARS];
static char cmd_args[MAX_CMD_TOKEN_CHARS];

static bool Cmd_NameMatches(cstring_t name, cstring_t partial) {
    size_t len;

    if (!name || !partial) {
        return false;
    }
    len = strlen(partial);
    return !strncasecmp(name, partial, len);
}

static void Cmd_CommonPrefix(string_t out, uint32_t out_size, cstring_t name) {
    uint32_t i;

    if (!out || out_size == 0 || !name) {
        return;
    }
    if (!out[0]) {
        snprintf(out, out_size, "%s", name);
        return;
    }
    for (i = 0; out[i] && name[i] && i + 1 < out_size; i++) {
        if (tolower((unsigned char)out[i]) != tolower((unsigned char)name[i])) {
            break;
        }
    }
    out[i] = '\0';
}

static void Cmd_List_f(void) {
    uint32_t count = 0;

    FOR_EACH_LIST(cmd_function_t, cmd, cmd_functions) {
        fprintf(stderr, "%s\n", cmd->name);
        count++;
    }
    fprintf(stderr, "%u commands\n", count);
}

char *va(char *format, ...) {
    va_list argptr;
    static char string[1024];
    va_start (argptr, format);
    vsnprintf (string, sizeof(string), format,argptr);
    va_end (argptr);
    return string;
}

/* wait [N]: the rest of the buffer runs N frames later (N Cbuf_Execute calls), 1 without N; ioquake3's form. */
void Cmd_Wait_f (void) {
    int const n = Cmd_Argc() > 1 ? atoi(Cmd_Argv(1)) : 1;
    if (n < 1) fprintf(stderr, "wait: %s is no number of frames; waiting one\n", Cmd_Argv(1));
    cmd_wait = n < 1 ? 1 : (uint32_t)n;
}

/* echo text: Quake 2's; a script learns how far the game ran it from the line (tools/oww_input.py's markers). */
static void Cmd_Echo_f(void) { fprintf(stderr, "%s\n", Cmd_ArgsFrom(1)); }

void Cbuf_Init(void) {
    cmd_wait = 0;
    cmd_defer_size = 0;
    SZ_Init (&cmd_text, cmd_text_buf, sizeof(cmd_text_buf));
    Cmd_AddCommand("wait", Cmd_Wait_f);
    Cmd_AddCommand("echo", Cmd_Echo_f);
    Cmd_AddCommand("cmdlist", Cmd_List_f);
}

void Cbuf_AddText(cstring_t text) {
    uint32_t l = (uint32_t)strlen(text);
    if (cmd_text.cursize + l >= cmd_text.maxsize) {
        fprintf(stderr, "Cbuf_AddText: overflow: %u bytes, %u free\n", l, cmd_text.maxsize - cmd_text.cursize);
        return;
    }
    SZ_Write(&cmd_text, text, l);
}

/* Text before the rest of the buffer, then a line break, as Quake 2's: what a command runs next, ahead of the script's
 * next line (scripted control's steps, docs/editor/scripted-control.md). Dropped whole, logged, when it does not
 * fit. */
void Cbuf_InsertText(cstring_t text) {
    uint32_t const l = (uint32_t)strlen(text);
    if (cmd_text.cursize + l + 1 >= cmd_text.maxsize) {
        fprintf(stderr, "Cbuf_InsertText: overflow: %u bytes, %u free\n", l, cmd_text.maxsize - cmd_text.cursize);
        return;
    }
    memmove(cmd_text.data + l + 1, cmd_text.data, cmd_text.cursize);
    memcpy(cmd_text.data, text, l), cmd_text.data[l] = '\n';
    cmd_text.cursize += l + 1;
}

/* Scripted control for agents and LAN tests (tools/lan_pair.py, docs/editor/scripted-control.md): when com_cmdfile
 * names a file, it joins the command buffer whole, runs up to its first wait, and is deleted; true when there was one.
 * Writers create it under another name and rename it into place, so a half-written file is never read. A file larger
 * than the buffer's room is not run (logged) but deleted all the same. Works the same for native builds and Windows
 * builds under Wine. */
bool Com_RunCommandFile(void) {
    cstring_t path = Cvar_String("com_cmdfile", "");
    FILE *file = path && *path ? fopen(path, "rb") : NULL;
    if (!file) return false;
    long const size = fseek(file, 0, SEEK_END) ? -1 : ftell(file);
    uint32_t const room = cmd_text.maxsize - cmd_text.cursize - 1; /* and the line break after it */
    bool const fits = size >= 0 && (unsigned long)size <= room;
    bool const read = fits && !fseek(file, 0, SEEK_SET) &&
                      fread(cmd_text.data + cmd_text.cursize, 1, (size_t)size, file) == (size_t)size;
    fclose(file);
    remove(path);
    if (!read) {
        if (fits) fprintf(stderr, "com_cmdfile: %s does not read\n", path);
        else fprintf(stderr, "com_cmdfile: %s not run: %ld bytes, the command buffer has %u free\n", path, size, room);
        return true;
    }
    cmd_text.cursize += (uint32_t)size, cmd_text.data[cmd_text.cursize++] = '\n';
    fprintf(stderr, "com_cmdfile: running %ld bytes from %s\n", size, path);
    Cbuf_Execute();
    return true;
}

/* A replacement map or disconnect must not carry the previous world's command tail forward. */
void Cbuf_ClearDefer(void) {
    if (cmd_defer_size) fprintf(stderr, "Cbuf_ClearDefer: discarded %u bytes for canceled loading\n", cmd_defer_size);
    cmd_defer_size = 0;
}

/* Q2 saves the whole command tail, preserving order, arguments and commands unknown to the engine. */
void Cbuf_CopyToDefer(void) {
    Cbuf_ClearDefer();
    cmd_defer_size = cmd_text.cursize;
    memcpy(cmd_defer_buf, cmd_text.data, cmd_defer_size);
    SZ_Clear(&cmd_text);
}

/* Resume before commands queued during loading; report overflow instead of truncating commands. */
void Cbuf_InsertFromDefer(void) {
    if (!cmd_defer_size) return;
    if (cmd_text.cursize + cmd_defer_size + 1 >= cmd_text.maxsize) {
        fprintf(stderr, "Cbuf_InsertFromDefer: overflow\n");
        Cbuf_ClearDefer();
        return;
    }
    memmove(cmd_text.data + cmd_defer_size + 1, cmd_text.data, cmd_text.cursize);
    memcpy(cmd_text.data, cmd_defer_buf, cmd_defer_size);
    cmd_text.data[cmd_defer_size] = '\n';
    cmd_text.cursize += cmd_defer_size + 1;
    cmd_defer_size = 0;
}

static bool Cbuf_IsCommandLineSwitch(cstring_t arg) {
    return arg && (arg[0] == '+' || arg[0] == '-') && arg[1] != '\0';
}

static void Cbuf_AddQuotedArg(cstring_t arg) {
    bool quote = false;

    if (!arg) {
        return;
    }
    for (cstring_t p = arg; *p; p++) {
        if (isspace((unsigned char)*p) || *p == '"' || *p == ';') {
            quote = true;
            break;
        }
    }
    if (!quote) {
        Cbuf_AddText(arg);
        return;
    }
    Cbuf_AddText("\"");
    for (cstring_t p = arg; *p; p++) {
        if (*p == '"' || *p == '\\') {
            Cbuf_AddText("\\");
        }
        char ch[2] = { *p, '\0' };
        Cbuf_AddText(ch);
    }
    Cbuf_AddText("\"");
}

/*
===============
Cbuf_AddEarlyCommands

Quake-style command-line processing for startup cvars.  +set commands and
+<known cvar> value forms are applied before the client/server modules start.
Other +commands stay in argv for Cbuf_AddLateCommands().
===============
*/
void Cbuf_AddEarlyCommands(bool clear) {
    int argc = COM_Argc();

    for (int i = 1; i < argc; i++) {
        cstring_t arg = COM_Argv(i);

        if (!strcmp(arg, "+set") && i + 2 < argc) {
            Cvar_SetCommandLine(COM_Argv(i + 1), COM_Argv(i + 2));
            if (clear) {
                COM_ClearArgv(i);
                COM_ClearArgv(i + 1);
                COM_ClearArgv(i + 2);
            }
            i += 2;
            continue;
        }
        /* Single-token startup flags have the same early semantics with a
         * '+' prefix as their '-' form. Consume recognized compatibility flags
         * before module initialization instead of queuing them as late commands. */
        if (arg[0] == '+' && Cvar_ApplyBooleanCommandLineFlag(arg + 1)) {
            if (clear) {
                COM_ClearArgv(i);
            }
            continue;
        }
        if (arg[0] == '+' && Cvar_String(arg + 1, NULL) != NULL) {
            cstring_t value = "1";
            int cmd_index = i;

            if (i + 1 < argc && !Cbuf_IsCommandLineSwitch(COM_Argv(i + 1))) {
                value = COM_Argv(i + 1);
                if (clear) {
                    COM_ClearArgv(i + 1);
                }
                i++;
            }
            Cvar_SetCommandLine(arg + 1, value);
            if (clear) {
                COM_ClearArgv(cmd_index);
            }
        }
    }
}

/*
=================
Cbuf_AddLateCommands

Adds remaining + command-line chunks to the command buffer, stopping each
chunk at the next + or - switch.
=================
*/
bool Cbuf_AddLateCommands(void) {
    int argc = COM_Argc();
    bool added = false;

    for (int i = 1; i < argc; i++) {
        cstring_t arg = COM_Argv(i);

        if (!arg[0] || arg[0] != '+') {
            continue;
        }
        Cbuf_AddText(arg + 1);
        while (i + 1 < argc && !Cbuf_IsCommandLineSwitch(COM_Argv(i + 1))) {
            i++;
            Cbuf_AddText(" ");
            Cbuf_AddQuotedArg(COM_Argv(i));
        }
        Cbuf_AddText("\n");
        added = true;
    }
    return added;
}

cstring_t current_command = NULL;

static void Cmd_TokenizeString(cstring_t text) {
    cstring_t p = text;

    cmd_argc = 0;
    cmd_args[0] = '\0';
    memset(cmd_argv, 0, sizeof(cmd_argv));
    while (p && *p && cmd_argc < MAX_CMD_TOKENS) {
        string_t out;
        size_t len = 0;

        while (*p && isspace((unsigned char)*p)) {
            p++;
        }
        if (p[0] == '/' && p[1] == '/') {
            break;
        }
        if (!*p) {
            break;
        }
        out = cmd_argv[cmd_argc++];
        if (*p == '"') {
            p++;
            while (*p && *p != '"' && len + 1 < MAX_CMD_TOKEN_CHARS) {
                if (*p == '\\' && (p[1] == '"' || p[1] == '\\')) {
                    p++;
                }
                out[len++] = *p++;
            }
            if (*p == '"') {
                p++;
            }
        } else {
            while (*p
                   && !isspace((unsigned char)*p)
                   && !(p[0] == '/' && p[1] == '/')
                   && len + 1 < MAX_CMD_TOKEN_CHARS) {
                out[len++] = *p++;
            }
        }
        out[len] = '\0';
    }
}

int Cmd_Argc(void) {
    return cmd_argc;
}

cstring_t Cmd_Argv(int arg) {
    if (arg < 0 || arg >= cmd_argc) {
        return "";
    }
    return cmd_argv[arg];
}

cstring_t Cmd_ArgsFrom(int arg) {
    cmd_args[0] = '\0';
    for (int i = arg; i < cmd_argc; i++) {
        if (i > arg) {
            strncat(cmd_args, " ", sizeof(cmd_args) - strlen(cmd_args) - 1);
        }
        strncat(cmd_args, cmd_argv[i], sizeof(cmd_args) - strlen(cmd_args) - 1);
    }
    return cmd_args;
}

/* The player's input: what a button, a key or a click runs. Like the events it stands for (CL_Input) it changes the
 * client's state and sends the server commands in packets, so it runs beside a server frame. Waiting for one froze the
 * picture for the rest of the tick at every press, up to 80 ms on a console. What such a command runs in turn (a menu's
 * `disconnect`) comes through Cmd_ExecuteString again and waits if it has to. */
static bool Cmd_IsInput(cstring_t name) {
    static cstring_t const names[] = { "cmd", "group", "padcommand", "padslot", "padcard", "padcursor", "camera", "zoom", "zoomkey",
                                       "zoomdefault", "messagemode", "messagemode2" };
    if ((*name == '+' || *name == '-') && name[1]) return true;
    FOR_LOOP(i, sizeof(names) / sizeof(*names)) if (!strcmp(name, names[i])) return true;
    return false;
}

/* A command may touch server state (map, save, pause, kick, cheats), so it runs between server frames like it did
 * when the server ran on this thread: Com_ServerWorkerJoin waits for a running one. */
void Cmd_ExecuteString(cstring_t text) {
    cstring_t token;

    Cmd_TokenizeString(text);
    if (!cmd_argc)
        return;
    token = Cmd_Argv(0);
    if (!Cmd_IsInput(token)) Com_ServerWorkerJoin();
    
    current_command = text;

    // check functions
    FOR_EACH_LIST(cmd_function_t, cmd, cmd_functions) {
        if (!strcmp(token, cmd->name)) {
            if (!cmd->function) {    // forward to server command
                Cmd_ExecuteString(va("cmd %s", text));
            } else {
                cmd->function ();
            }
            return;
        }
    }
    if (Cvar_Command()) {
        return;
    }
    
    // send it as a server command if we are connected
    Cmd_ForwardToServer(text);
}

/* The end of the command line text starts with: a \n, or a ; outside quotes and before a // comment. */
static uint32_t Cbuf_LineEnd(cstring_t text, uint32_t size) {
    uint32_t i, quotes = 0;
    bool comment = false;
    for (i = 0; i < size; i++) {
        if (!comment && i + 1 < size && text[i] == '/' && text[i + 1] == '/') comment = true;
        if (!comment && text[i] == '"') quotes++;
        if ((!comment && !(quotes & 1) && text[i] == ';') || text[i] == '\n') break;
    }
    return i;
}

/* Text's commands run now, ahead of the buffer and whatever wait holds it: a key's binding is the player's input
 * (keys.c), and a script waiting in the buffer (tools/oww_input.py, docs/editor/scripted-control.md) held a click's
 * +select behind its own later lines until it ended. Quake 2 queued bindings; its scripts never waited on input. */
void Cbuf_ExecuteNow(cstring_t text) {
    char line[MAX_CMD_LINE];
    for (uint32_t len = (uint32_t)strlen(text), i; len; ) {
        i = Cbuf_LineEnd(text, len);
        if (i < sizeof(line)) memcpy(line, text, i), line[i] = 0, Cmd_ExecuteString(line);
        else fprintf(stderr, "Cbuf_ExecuteNow: a line of %u bytes, more than %u, not run: %.48s\n", i,
                     (unsigned)sizeof(line) - 1, text);
        i += i < len, text += i, len -= i;
    }
}

/* A buffered command can yield before doing any work. Preserve its exact quoting and its place ahead of
 * the rest of the script. A nested call or an immediate key binding cannot defer the enclosing command. */
bool Cbuf_DeferCurrent(void) {
    if (!cmd_buffered || current_command != cmd_buffered || cmd_wait) return false;
    if (cmd_text.cursize + strlen(cmd_buffered) + 1 >= cmd_text.maxsize) return false;
    Cbuf_InsertText(cmd_buffered);
    cmd_wait = 1;
    return true;
}

void Cbuf_Execute(void) {
    uint32_t i;
    string_t text;
    char line[MAX_CMD_LINE];

    while (cmd_text.cursize) {
        if (cmd_wait) { /* wait N: this frame is one of the N */
            cmd_wait--;
            break;
        }
        text = (string_t)cmd_text.data;
        i = Cbuf_LineEnd(text, cmd_text.cursize);

        /* Quake 2 copied any line into its 1024 bytes; a longer one (a script's ed_type) overran the stack */
        bool const fits = i < sizeof(line);
        if (fits) memcpy(line, text, i), line[i] = 0;
        else fprintf(stderr, "Cbuf_Execute: a line of %u bytes, more than %u, not run: %.48s\n", i,
                     (unsigned)sizeof(line) - 1, text);

        /* Out of the buffer with its line break before it runs: a command may put lines of its own in front (exec). */
        uint32_t const taken = MIN(i + 1, cmd_text.cursize);
        cmd_text.cursize -= taken;
        memmove(text, text + taken, cmd_text.cursize);

        if (fits) {
            cmd_buffered = line;
            Cmd_ExecuteString(line);
            cmd_buffered = NULL;
        }

        if (cmd_wait) {
            cmd_wait--; /* the rest is for later frames */
            break;
        }
    }
    if (!cmd_text.cursize) cmd_wait = 0; /* a wait at the end holds back nothing added later */
}

bool Cbuf_IsEmpty(void) { return !cmd_text.cursize && !cmd_wait; }

/* Everything still in the buffer dropped, a pending wait too: a command that refuses the lines after it (the editor's
 * ed_expect). Cbuf_Execute's loop reads cursize again after every command, so it stops at once. */
void Cbuf_Clear(void) { SZ_Clear(&cmd_text), cmd_wait = 0; }

bool Cmd_Exists(cstring_t cmd_name) {
    FOR_EACH_LIST(cmd_function_t, cmd, cmd_functions) {
        if (!strcmp(cmd_name, cmd->name)) {
            return true;
        }
    }
    return false;
}

void Cmd_ForEachCommand(cmdListFunc_t func, void *userData) {
    if (!func) {
        return;
    }
    FOR_EACH_LIST(cmd_function_t, cmd, cmd_functions) {
        func(cmd->name, userData);
    }
}

int Cmd_CompleteCommand(cstring_t partial, string_t out, uint32_t out_size, bool print) {
    int matches = 0;
    char common[MAX_CMD_TOKEN_CHARS];

    if (out && out_size > 0) {
        out[0] = '\0';
    }
    common[0] = '\0';
    partial = partial ? partial : "";
    FOR_EACH_LIST(cmd_function_t, cmd, cmd_functions) {
        if (!Cmd_NameMatches(cmd->name, partial)) {
            continue;
        }
        if (print) {
            fprintf(stderr, "%s\n", cmd->name);
        }
        Cmd_CommonPrefix(common, sizeof(common), cmd->name);
        matches++;
    }
    if (out && out_size > 0 && matches > 0) {
        snprintf(out, out_size, "%s", common);
    }
    return matches;
}

void Cmd_AddCommand(cstring_t cmd_name, xcommand_t function) {
    if (Cmd_Exists(cmd_name)) {
        fprintf(stderr, "Cmd_AddCommand: %s already defined\n", cmd_name);
        return;
    }
    cmd_function_t *cmd = MemAlloc(sizeof(cmd_function_t));
    cmd->name = cmd_name;
    cmd->function = function;
    ADD_TO_LIST(cmd, cmd_functions);
}

void Cmd_RemoveCommand(cstring_t cmd_name) {
    cmd_function_t **prev = &cmd_functions;

    FOR_EACH_LIST(cmd_function_t, cmd, cmd_functions) {
        if (!strcmp(cmd_name, cmd->name)) {
            *prev = cmd->next;
            MemFree(cmd);
            return;
        }
        prev = &cmd->next;
    }
}
