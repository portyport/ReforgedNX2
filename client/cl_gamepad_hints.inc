/* What the buttons do while a layer button (+padlayer) is held: a gold frame on each command and item they press, and a
 * panel at the top that lists the rest, the control groups most of all. Read from the live bindings. */
#define PAD_HINT_ROW 0.036f  // of the scene's height
#define PAD_HINT_TOP 0.135f  // below the resource bar and the game clock
enum { PAD_HINT_KEYS = K_JOY_RT - K_JOY_A + 1 };
static color32_t const pad_hint_gold = { 255, 210, 74, 240 };

typedef struct { keyCode_t key; int order; char text[40]; } padHint_t;

/* The words of a binding, and its place in the list. False: nothing to say, or the button it presses shows it. */
static bool SCR_GamepadHintWords(cstring_t binding, padHint_t *hint) {
    static struct { cstring_t binding, words; } const names[] = {
        { "cmd idleworker", "Idle worker" }, { "cmd quickcamera", "Last alert" }, { "cmd gamepadbase", "Town hall" },
        { "cmd cyclesubgroup", "Next unit type" }, { "zoomdefault", "Default zoom" }, { "messagemode", "Chat" },
        { "+cancel", "Cancel" }, { "padcommand CmdAttack", "Attack" }, { "padcommand CmdSelectSkill", "Hero skills" },
        { "+padmouse 1", "Left click" }, { "+padmouse 2", "Right click" }, { "cmd menu", "Game menu" },
    };
    int number;
    if (!*binding || !strncmp(binding, "padslot", 7) || !strncmp(binding, "cmd inventory", 13) ||
        !strncmp(binding, "+padlayer", 9) || !strcmp(binding, "+padshift") || !strcmp(binding, "+entityoverlayall")) return false;
    hint->order = 100 + hint->key;
    if (sscanf(binding, "+padgroup %d", &number) == 1) {
        hint->order = number ? number : 10;
        snprintf(hint->text, sizeof(hint->text), "Group %d", number);
        return true;
    }
    if (sscanf(binding, "cmd herokey %d", &number) == 1) {
        hint->order = 20 + number;
        snprintf(hint->text, sizeof(hint->text), "Hero %d", number + 1);
        return true;
    }
    if (!strncmp(binding, "+padkey ", 8)) {
        snprintf(hint->text, sizeof(hint->text), "Key %s", binding + 8);
        return true;
    }
    FOR_LOOP(i, sizeof(names) / sizeof(*names)) if (!strcmp(binding, names[i].binding)) {
        strlcpy(hint->text, names[i].words, sizeof(hint->text));
        return true;
    }
    strlcpy(hint->text, strncmp(binding, "cmd ", 4) ? binding : binding + 4, sizeof(hint->text));
    return true;
}

static uint32_t SCR_GamepadHints(uint32_t layer, padHint_t hints[PAD_HINT_KEYS]) {
    uint32_t count = 0;
    FOR_LOOP(i, PAD_HINT_KEYS) {
        padHint_t hint = { .key = K_JOY_A + i };
        if (!strncmp(Key_GetBinding(hint.key, 0), "+padlayer", 9) || !SCR_GamepadHintWords(Key_GetBinding(hint.key, layer), &hint))
            continue;
        uint32_t at = count++;
        for (; at && hints[at - 1].order > hint.order; at--) hints[at] = hints[at - 1];
        hints[at] = hint;
    }
    return count;
}

static float SCR_GamepadHintText(cstring_t text, font_t const *font, rect_t rect, color32_t color, bool draw) {
    drawText_t line = { .font = font, .text = text, .rect = rect, .textWidth = rect.w, .color = color,
                        .halign = FONT_JUSTIFYLEFT, .valign = FONT_JUSTIFYMIDDLE };
    if (draw) re.DrawText(&line);
    return re.GetTextSize ? re.GetTextSize(&line).x : 0;
}

/* "Hold ZR + ZL": the buttons themselves. Returns the width; draws when told to. */
static float SCR_GamepadHintTitle(font_t const *font, uint32_t layer, float x, float y, float h, bool draw) {
    float const from = x;
    int const labels = CL_GamepadLabelStyle();
    bool first = true;
    x += SCR_GamepadHintText("Hold", font, MAKE(rect_t, x, y, 1, h), pad_hint_gold, draw) + h * 0.4f;
    for (uint32_t bit = 1; bit <= KEY_MOD_MASK; bit <<= 1) {
        char command[16];
        if (!(layer & bit)) continue;
        snprintf(command, sizeof(command), "+padlayer %u", bit);
        FOR_LOOP(i, PAD_HINT_KEYS) {
            if (strcmp(Key_GetBinding(K_JOY_A + i, 0), command)) continue;
            if (!first) x += SCR_GamepadHintText("+", font, MAKE(rect_t, x, y, 1, h), COLOR32_WHITE, draw) + h * 0.3f;
            rect_t const box = { x, y + h * 0.1f, SCR_GamepadKeyWidth(K_JOY_A + i, labels, h * 0.8f), h * 0.8f };
            if (draw) SCR_GamepadKeyBadge(box, K_JOY_A + i, labels);
            x += box.w + h * 0.3f;
            first = false;
            break;
        }
    }
    return x - from;
}

static void SCR_GamepadHintsDraw(void) {
    padHint_t hints[PAD_HINT_KEYS];
    uint32_t const layer = Cvar_Integer("cl_gamepad_hints", 1) ? CL_GamepadHeldLayer() : 0;
    rect_t const scene = CL_Canvas()->scene;
    font_t const *font = layer ? SCR_LocalNotificationFont() : NULL;
    if (!font || !re.DrawText || scene.h <= 0) return;
    uint32_t const count = SCR_GamepadHints(layer, hints);
    if (!count) return;
    int const labels = CL_GamepadLabelStyle();
    bool const groups = hints[0].order <= 10;
    float const h = scene.h * PAD_HINT_ROW, pad = h * 0.6f, badge = h * 0.8f, gap = h * 0.35f;
    uint32_t const columns = count > 4 ? 2 : 1, rows = (count + columns - 1) / columns;
    float key_w = 0, text_w = 0;
    FOR_LOOP(i, count) {
        key_w = MAX(key_w, SCR_GamepadKeyWidth(hints[i].key, labels, badge));
        text_w = MAX(text_w, SCR_GamepadHintText(hints[i].text, font, MAKE(rect_t, 0, 0, 1, h), COLOR32_WHITE, false));
    }
    static cstring_t const foot = "Tap: select   Hold: save";
    float const column = key_w + gap + text_w, title = SCR_GamepadHintTitle(font, layer, 0, 0, h, false);
    float width = columns * column + (columns - 1) * h;
    width = MAX(width, title);
    if (groups) width = MAX(width, SCR_GamepadHintText(foot, font, MAKE(rect_t, 0, 0, 1, h), COLOR32_WHITE, false));
    rect_t box = { 0, scene.y + scene.h * PAD_HINT_TOP, width + 2 * pad, (rows + 1 + groups) * h + pad };
    box.x = scene.x + (scene.w - box.w) * 0.5f;
    re.DrawFill(&box, MAKE(color32_t, 178, 149, 91, 200));
    box = Rect_inset(&box, h * 0.05f);
    re.DrawFill(&box, MAKE(color32_t, 10, 11, 16, 225));
    float y = box.y + pad * 0.5f;
    SCR_GamepadHintTitle(font, layer, box.x + (box.w - title) * 0.5f, y, h, true);
    y += h;
    FOR_LOOP(i, count) {
        float const x = box.x + (box.w - columns * column - (columns - 1) * h) * 0.5f + i / rows * (column + h), top = y + i % rows * h;
        SCR_GamepadKeyBadge(MAKE(rect_t, x, top + h * 0.1f, SCR_GamepadKeyWidth(hints[i].key, labels, badge), badge), hints[i].key, labels);
        SCR_GamepadHintText(hints[i].text, font, MAKE(rect_t, x + key_w + gap, top, text_w + h, h), COLOR32_WHITE, true);
    }
    if (!groups) return;
    float const foot_w = SCR_GamepadHintText(foot, font, MAKE(rect_t, 0, 0, 1, h), COLOR32_WHITE, false);
    SCR_GamepadHintText(foot, font, MAKE(rect_t, box.x + (box.w - foot_w) * 0.5f, y + rows * h, foot_w + h, h), pad_hint_gold, true);
}
