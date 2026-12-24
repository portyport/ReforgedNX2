/* Active controller bindings on the authored icons. Keep the lower right clear for stock and charge counts. */
static cstring_t const pad_labels[][PAD_LABELS_COUNT] = {
    { "A", "X", "A" }, { "B", "O", "B" }, { "X", "Sq", "X" }, { "Y", "Tri", "Y" },
    { "LB", "L1", "L" }, { "RB", "R1", "R" }, { "Menu", "Opt", "+" }, { "View", "Share", "-" },
    { "LS", "L3", "LS" }, { "RS", "R3", "RS" }, { "" }, { "" }, { "" }, { "" }, /* the D-pad is drawn */
    { "LT", "L2", "ZL" }, { "RT", "R2", "ZR" },
};
static color32_t const pad_face_colors[] = {
    { 151, 244, 98, 255 }, { 255, 104, 84, 255 }, { 108, 186, 255, 255 }, { 255, 220, 82, 255 },
};

/* Use one continuous cross with a longer, bright arm so direction survives small screens and missing arrow glyphs. */
static void SCR_GamepadDpadBadge(rect_t box, int direction) {
    static int const arms[][2] = { {0,-1}, {0,1}, {-1,0}, {1,0} };
    float const step = box.h * 0.25f;
    float const x = box.x + box.w * 0.5f, y = box.y + box.h * 0.5f;
    color32_t const dim = MAKE(color32_t, 115, 104, 85, 255);
    rect_t cross = { x - 1.5f * step, y - 0.5f * step, 3 * step, step };
    re.DrawFill(&cross, dim);
    cross = (rect_t){ x - 0.5f * step, y - 1.5f * step, step, 3 * step };
    re.DrawFill(&cross, dim);
    float const dx = arms[direction][0] * step, dy = arms[direction][1] * step;
    rect_t cap = { x + dx - step * 0.75f, y + dy - step * 0.75f, step * 1.5f, step * 1.5f };
    re.DrawFill(&cap, COLOR32_WHITE);
}

static cstring_t SCR_GamepadKeyLabel(keyCode_t key, int labels) {
    static cstring_t const paddles[] = { "P1", "P2", "P3", "P4" };
    return Key_IsPaddle(key) ? paddles[key - K_JOY_PADDLE1] : pad_labels[key - K_JOY_A][labels];
}

static float SCR_GamepadKeyWidth(keyCode_t key, int labels, float h) {
    cstring_t const label = SCR_GamepadKeyLabel(key, labels);
    return label ? h * MAX(1.0f, 0.52f * strlen(label) + 0.32f) : h; /* the D-pad is drawn, not written */
}

/* A button of the controller as the player sees it on the pad. */
static void SCR_GamepadKeyBadge(rect_t box, keyCode_t key, int labels) {
    re.DrawFill(&box, MAKE(color32_t, 178, 149, 91, 255));
    box = Rect_inset(&box, box.h * 0.06f);
    re.DrawFill(&box, MAKE(color32_t, 13, 13, 16, 255));
    if (key >= K_JOY_DPUP && key <= K_JOY_DPRIGHT) {
        SCR_GamepadDpadBadge(box, key - K_JOY_DPUP);
        return;
    }
    font_t const *font = SCR_LocalNotificationFont();
    if (!font || !SCR_GamepadKeyLabel(key, labels)) return;
    bool const face = labels == PAD_LABELS_XBOX && key >= K_JOY_A && key <= K_JOY_Y;
    color32_t const ink = face ? pad_face_colors[key - K_JOY_A] : COLOR32_WHITE;
    drawText_t text = { .font = font, .text = SCR_GamepadKeyLabel(key, labels), .rect = box, .textWidth = box.w, .color = ink,
        .halign = FONT_JUSTIFYCENTER, .valign = FONT_JUSTIFYMIDDLE };
    re.DrawText(&text);
}

/* A held layer (+padlayer) frames each button it presses in gold. */
static void SCR_GamepadSlotFrame(rect_t const *r) {
    color32_t const gold = { 255, 210, 74, 235 };
    float const t = r->h * 0.055f;
    re.DrawFill(&MAKE(rect_t, r->x - t, r->y - t, r->w + 2 * t, t), gold);
    re.DrawFill(&MAKE(rect_t, r->x - t, r->y + r->h, r->w + 2 * t, t), gold);
    re.DrawFill(&MAKE(rect_t, r->x - t, r->y, t, r->h), gold);
    re.DrawFill(&MAKE(rect_t, r->x + r->w, r->y, t, r->h), gold);
}

/* Use the active device and live key table. The badge has no hitbox and never issues a command. */
static void SCR_GamepadBadge(uiFrame_t const *frame, rect_t const *screen) {
    int labels;
    bool const item = layout_current_layer == LAYER_INVENTORY;
    char command[40];
    if (layout_current_window || (!item && layout_current_layer != LAYER_COMMANDBAR) || !SCR_LayoutFrameHasClickCommand(frame)) return;
    if (item) snprintf(command, sizeof(command), "cmd %s", frame->onclick);
    int const slot = item ? 0 : UI_CommandSlot(frame);
    keyCode_t const key = item ? CL_GamepadCommandKey(command, &labels) : slot ? CL_GamepadSlotKey(slot, &labels) : 0;
    if (!key) return;
    float const h = screen->h * 0.41f;
    if (CL_GamepadHeldLayer() && Cvar_Integer("cl_gamepad_hints", 1)) SCR_GamepadSlotFrame(screen);
    SCR_GamepadKeyBadge(MAKE(rect_t, screen->x, screen->y + screen->h - h, SCR_GamepadKeyWidth(key, labels, h), h), key, labels);
}
