/* The game's texts name keys of a keyboard: "Menu (|Cfffed312F10|R)", "Idle Workers (|Cfffed312F8|R)". Whoever plays with
 * a controller reads the button that does the same instead, from the live bindings, or no key where none does. */
#define PAD_WORDS_SIZE 1024 // characters; a tooltip with its description

static cstring_t SCR_PadButtonWord(keyCode_t key, int labels) {
    static cstring_t const dpad[] = { "D-pad up", "D-pad down", "D-pad left", "D-pad right" };
    return key >= K_JOY_DPUP && key <= K_JOY_DPRIGHT ? dpad[key - K_JOY_DPUP] : SCR_GamepadKeyLabel(key, labels);
}

/* The button, or the two, that run `command`. */
static bool SCR_PadWayTo(cstring_t command, string_t out, size_t size) {
    static struct { keyCode_t key; cstring_t cvar; } const with_start[] = { /* the first: + alone */
        { K_JOY_START, "cl_gamepad_start_tap_action" }, { K_JOY_LB, "cl_gamepad_start_left_shoulder_action" },
        { K_JOY_RB, "cl_gamepad_start_right_shoulder_action" }, { K_JOY_LT, "cl_gamepad_start_left_trigger_action" },
        { K_JOY_RT, "cl_gamepad_start_right_trigger_action" }, { K_JOY_DPUP, "cl_gamepad_start_dpad_up_action" },
        { K_JOY_DPDOWN, "cl_gamepad_start_dpad_down_action" }, { K_JOY_DPLEFT, "cl_gamepad_start_dpad_left_action" },
        { K_JOY_DPRIGHT, "cl_gamepad_start_dpad_right_action" },
    };
    static struct { keyCode_t key; cstring_t verb, cvar; } const dpad[] = {
        { K_JOY_DPUP, "+dpadup", "cl_gamepad_dpad_up_action" }, { K_JOY_DPDOWN, "+dpaddown", "cl_gamepad_dpad_down_action" },
        { K_JOY_DPLEFT, "+dpadleft", "cl_gamepad_dpad_left_action" }, { K_JOY_DPRIGHT, "+dpadright", "cl_gamepad_dpad_right_action" },
    };
    int const labels = CL_GamepadLabelStyle();
    if (!*command) return false;
    for (keyCode_t key = K_JOY_A; key <= K_JOY_RT; key++)
        if (!strcasecmp(Key_GetBinding(key, 0), command)) return snprintf(out, size, "%s", SCR_PadButtonWord(key, labels)) > 0;
    FOR_LOOP(i, sizeof(dpad) / sizeof(*dpad))
        if (!strcmp(Key_GetBinding(dpad[i].key, 0), dpad[i].verb) && !strcasecmp(Cvar_String(dpad[i].cvar, ""), command))
            return snprintf(out, size, "%s", SCR_PadButtonWord(dpad[i].key, labels)) > 0;
    if (strcmp(Key_GetBinding(K_JOY_START, 0), "+system")) return false;
    FOR_LOOP(i, sizeof(with_start) / sizeof(*with_start)) {
        if (strcasecmp(Cvar_String(with_start[i].cvar, ""), command)) continue;
        if (!i) return snprintf(out, size, "%s", SCR_PadButtonWord(K_JOY_START, labels)) > 0;
        /* As it is pressed: "L & +", but "+ & D-pad up". */
        bool const first = with_start[i].key < K_JOY_DPUP || with_start[i].key > K_JOY_DPRIGHT;
        return snprintf(out, size, "%s & %s", SCR_PadButtonWord(first ? with_start[i].key : K_JOY_START, labels),
                        SCR_PadButtonWord(first ? K_JOY_START : with_start[i].key, labels)) > 0;
    }
    return false;
}

/* `text` with the first "(F1)" to "(F12)" in it, colour codes and all, written for the controller. */
static cstring_t SCR_WordsForPad(cstring_t text) {
    static char words[PAD_WORDS_SIZE];
    for (cstring_t open = strchr(text, '('); open; open = strchr(open + 1, '(')) {
        cstring_t at = open + 1;
        if (at[0] == '|' && (at[1] == 'c' || at[1] == 'C') && strspn(at + 2, "0123456789abcdefABCDEF") >= 8) at += 10;
        size_t const digits = at[0] == 'F' ? strspn(at + 1, "0123456789") : 0;
        cstring_t rest = at + 1 + digits;
        if (digits < 1 || digits > 2) continue;
        if (rest[0] == '|' && (rest[1] == 'r' || rest[1] == 'R')) rest += 2;
        if (*rest != ')') continue;
        char name[4], way[48];
        snprintf(name, sizeof(name), "%.*s", (int)digits + 1, at);
        keyCode_t const key = Key_Named(name);
        if (key && SCR_PadWayTo(Key_GetBinding(key, 0), way, sizeof(way)))
            snprintf(words, sizeof(words), "%.*s%s%s", (int)(at - text), text, way, at + 1 + digits);
        else
            snprintf(words, sizeof(words), "%.*s%s", (int)(open - text) - (open > text && open[-1] == ' '), text, rest + 1);
        return words;
    }
    return text;
}

static cstring_t SCR_PadWords(cstring_t text) { return text && CL_PadSpeaks() ? SCR_WordsForPad(text) : text; }

/* The tooltip is drawn after other texts of the same picture: a copy of its own. */
static cstring_t SCR_PadTooltip(cstring_t text) {
    static char tooltip[PAD_WORDS_SIZE];
    cstring_t const words = SCR_PadWords(text);
    if (words == text) return text;
    strlcpy(tooltip, words, sizeof(tooltip));
    return tooltip;
}
