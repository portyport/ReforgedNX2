/* The command card under the D-pad: a focus of its own that steps over the 4x3 grid, so the pointer keeps its place
 * in the world for the order that follows (docs/games/warcraft-3/gamepad-controls.md#the-command-card-on-the-d-pad).
 * A menu of the card (Build, a hero's skills) takes the D-pad by itself; `padcard` hands it any other card. */
enum { PAD_CARD_SLOTS = COMMAND_CARD_COLUMNS * COMMAND_CARD_ROWS };

static struct {
    rect_t rects[PAD_CARD_SLOTS];
    uint32_t seen, mask; /* the slots with a button, a bit each: found so far in this draw, and in the last whole one */
    bool seen_menu, menu;
    uint32_t shown;   /* the slots of the card the focus was last set on, a bit each, and whether it was a menu */
    int slot;         /* the focus, 0-based */
    bool wanted;      /* the player asked for this card */
    bool by_pointer;  /* because the pointer rested on it: it ends when the pointer moves */
    bool steered;     /* the D-pad spoke last, not the pointer */
    bool pressed;
} pad_card;

/* One button is a card with nothing to choose: Cancel, while the player picks a target. */
bool SCR_PadCardActive(void) {
    uint32_t const mask = pad_card.mask;
    int const mode = Cvar_Integer("cl_gamepad_card", 1);
    return (mask & (mask - 1)) && !gamepad_radial_open && Cvar_Integer("r_hud", 1) &&
           (pad_card.wanted || mode > 1 || (mode && pad_card.menu));
}

bool SCR_PadCardMenu(void) { return pad_card.menu; }
bool SCR_PadCardSteered(void) { return pad_card.steered && SCR_PadCardActive(); }
void SCR_PadCardPointerMoved(void) {
    if (pad_card.by_pointer) pad_card.by_pointer = pad_card.wanted = false;
    pad_card.steered = false;
}
void SCR_PadCardHold(bool down) { pad_card.pressed = down; }

/* Takes the card or lets it go. False: there was none to take or to let go. */
bool SCR_PadCardWant(bool want) {
    uint32_t const mask = pad_card.mask;
    if (want ? !(mask & (mask - 1)) : !pad_card.wanted) return false;
    pad_card.wanted = want;
    pad_card.steered = want;
    pad_card.by_pointer = false;
    return true;
}

/* A menu and the card it came from each start on their first button. While a target is picked the focus waits, so the
 * Build menu that comes back still points at the same building. A button that went away leaves it on the nearest. */
static void SCR_PadCardSettle(void) {
    uint32_t const mask = pad_card.mask, shown = mask | (pad_card.menu ? 1u << PAD_CARD_SLOTS : 0);
    bool const other = (shown ^ pad_card.shown) >> PAD_CARD_SLOTS;
    if (!mask) { pad_card.shown = 0; pad_card.wanted = false; return; }
    if (!(mask & (mask - 1))) return;
    if (!pad_card.shown || other) pad_card.slot = 0;
    pad_card.shown = shown;
    if (mask >> pad_card.slot & 1) return;
    int best = 0, distance = PAD_CARD_SLOTS;
    FOR_LOOP(i, PAD_CARD_SLOTS) {
        if (!(mask >> i & 1) || abs((int)i - pad_card.slot) >= distance) continue;
        distance = abs((int)i - pad_card.slot);
        best = (int)i;
    }
    pad_card.slot = best;
}

/* A click on the card leaves the pointer there; the D-pad then goes on from that button, as with a keyboard's arrows. */
bool SCR_PadCardTakePointer(vec2_t pixels) {
    if (pad_card.steered || !(pad_card.mask & (pad_card.mask - 1))) return false;
    vec2_t const at = SCR_ScreenToUI((int)pixels.x, (int)pixels.y);
    FOR_LOOP(i, PAD_CARD_SLOTS) {
        if (!(pad_card.mask >> i & 1) || !Rect_contains(&pad_card.rects[i], &at)) continue;
        if (!pad_card.wanted) pad_card.wanted = pad_card.by_pointer = true;
        SCR_PadCardSettle();
        pad_card.slot = (int)i;
        return pad_card.steered = true;
    }
    return false;
}

/* Up 0, right 1, down 2, left 3. The nearest button that way, one on the same line before any other; past the last
 * one of a line, its first. */
static int SCR_PadCardStep(uint32_t mask, int from, int direction) {
    int const sign = direction == 1 || direction == 2 ? 1 : -1;
    int best = from, best_score = 1000, wrap = from, wrap_back = 0;
    FOR_LOOP(i, PAD_CARD_SLOTS) {
        int const dx = (int)i % COMMAND_CARD_COLUMNS - from % COMMAND_CARD_COLUMNS;
        int const dy = (int)i / COMMAND_CARD_COLUMNS - from / COMMAND_CARD_COLUMNS;
        int const ahead = sign * (direction & 1 ? dx : dy), across = abs(direction & 1 ? dy : dx);
        if (!(mask >> i & 1) || !ahead) continue;
        if (ahead > 0 && ahead + 10 * across < best_score) { best_score = ahead + 10 * across; best = (int)i; }
        if (ahead < 0 && !across && -ahead > wrap_back) { wrap_back = -ahead; wrap = (int)i; }
    }
    /* The end of a line goes round before it goes to another line. */
    return best_score < 10 || wrap == from ? best : wrap;
}

void SCR_PadCardMove(int direction) {
    SCR_PadCardSettle();
    pad_card.slot = SCR_PadCardStep(pad_card.mask, pad_card.slot, direction);
    pad_card.steered = true;
}

void SCR_PadCardPress(void) { SCR_GamepadPressSlot(pad_card.slot + 1); }

static uiFrame_t const *SCR_PadCardFrame(void) {
    if (!SCR_LayoutLayerVisible(LAYER_COMMANDBAR)) return NULL;
    SCR_ClearLayer(layout_layers[LAYER_COMMANDBAR], LAYER_COMMANDBAR);
    for (uint32_t i = SCR_NumFrames(); i > 0; i--) {
        uiFrame_t const *frame = SCR_Frame(i - 1);
        if (frame && frame->flags.type == FT_COMMANDBUTTON && UI_CommandSlot(frame) == pad_card.slot + 1) return frame;
    }
    return NULL;
}

/* What the right button does on the focused one: autocast on or off. False: it has nothing of the kind. */
bool SCR_PadCardSecondary(void) {
    uiFrame_t const *frame = SCR_PadCardFrame();
    if (!frame || (frame->flagsvalue & UIFRAME_DISABLED) || !frame->text || !*frame->text) return false;
    MSG_WriteByte(&cls.netchan.message, clc_stringcmd);
    SZ_Printf(&cls.netchan.message, "%s", frame->text);
    return true;
}

/* The skill or item whose button is held (cl_gamepad_peek.inc): it has the frame and the tooltip until that is let go. */
static struct {
    int slot;       /* of the command card, from 1 */
    char click[16]; /* or an item's command */
    bool seen;      /* it was in this draw, at: */
    rect_t rect;
} pad_peek;

void SCR_PadPeek(cstring_t binding) {
    memset(&pad_peek, 0, sizeof(pad_peek));
    if (!binding) return;
    if (sscanf(binding, "padslot %d", &pad_peek.slot) != 1 && !strncmp(binding, "cmd ", 4))
        strlcpy(pad_peek.click, binding + 4, sizeof(pad_peek.click));
}

static bool SCR_PadPeeking(void) { return pad_peek.slot || *pad_peek.click; }
static uint32_t SCR_PadFocusLayer(void) { return *pad_peek.click ? LAYER_INVENTORY : LAYER_COMMANDBAR; }

static bool SCR_PadPeekFrame(uiFrame_t const *frame) {
    if (!SCR_PadPeeking() || layout_current_window || layout_current_layer != SCR_PadFocusLayer() ||
        frame->flags.type != FT_COMMANDBUTTON) return false;
    return pad_peek.slot ? UI_CommandSlot(frame) == pad_peek.slot : frame->onclick && !strcmp(frame->onclick, pad_peek.click);
}

static void SCR_PadCardBegin(void) {
    pad_peek.seen = false;
    pad_card.seen = 0;
    pad_card.seen_menu = false;
}

/* Disabled buttons count: their tooltips say what is missing. */
static void SCR_PadCardCapture(uiFrame_t const *frame) {
    if (SCR_PadPeekFrame(frame) && SCR_LayoutRect(frame) && SCR_LayoutContextFrameVisible(frame) && SCR_LayoutFrameRowsVisible(frame)) {
        pad_peek.rect = SCR_HudRect(layout_current_layer, SCR_LayoutRect(frame));
        pad_peek.seen = true;
    }
    if (layout_current_window || layout_current_layer != LAYER_COMMANDBAR || frame->flags.type != FT_COMMANDBUTTON) return;
    int const slot = UI_CommandSlot(frame) - 1;
    rect_t const *rect = SCR_LayoutRect(frame);
    if (slot < 0 || !rect || rect->w <= 0.001f || rect->h <= 0.001f) return;
    if (!SCR_LayoutContextFrameVisible(frame) || !SCR_LayoutFrameRowsVisible(frame)) return;
    pad_card.rects[slot] = SCR_HudRect(LAYER_COMMANDBAR, rect);
    pad_card.seen |= 1u << slot;
    if (frame->flagsvalue & UIFLAG_GAMEPAD_RADIAL_ORDERED) pad_card.seen_menu = true;
}

/* The tooltip follows the focus unless the pointer moved last and rests on a frame of its own. */
static bool SCR_PadCardOwnsTooltip(void) {
    if (SCR_PadPeeking()) return true;
    return SCR_PadCardActive() && CL_PadCardReady() && (pad_card.steered || !layout_hovered_number);
}

static bool SCR_PadCardFocused(uiFrame_t const *frame) {
    if (SCR_PadPeeking()) return SCR_PadPeekFrame(frame);
    return !layout_current_window && layout_current_layer == LAYER_COMMANDBAR &&
           frame->flags.type == FT_COMMANDBUTTON && UI_CommandSlot(frame) == pad_card.slot + 1;
}

static void SCR_PadCardBorder(rect_t const *box, float width, color32_t color) {
    rect_t const sides[] = {
        { box->x, box->y, box->w, width }, { box->x, box->y + box->h - width, box->w, width },
        { box->x, box->y, width, box->h }, { box->x + box->w - width, box->y, width, box->h },
    };
    FOR_LOOP(i, sizeof(sides) / sizeof(*sides)) re.DrawFill(&sides[i], color);
}

/* A dark line, a bright one and a dark one again: it stands out on any icon, on a handheld's screen too. */
static void SCR_PadCardDraw(void) {
    pad_card.mask = pad_card.seen;
    pad_card.menu = pad_card.seen_menu;
    SCR_PadCardSettle();
    if (SCR_PadPeeking() ? !pad_peek.seen : !SCR_PadCardActive() || !CL_PadCardReady()) return;
    if (!re.DrawFill) return;
    rect_t box = SCR_PadPeeking() ? pad_peek.rect : pad_card.rects[pad_card.slot];
    float const line = box.h * 0.045f;
    /* A slow pulse finds the eye; a pressed button is steady and smaller, as under the mouse. */
    float const pulse = pad_card.pressed ? 0.0f : 0.5f + 0.5f * sinf(SDL_GetTicks() * 0.006f);
    if (pad_card.pressed) box = Rect_inset(&box, line);
    else { box.x -= line; box.y -= line; box.w += 2 * line; box.h += 2 * line; }
    color32_t const dark = MAKE(color32_t, 10, 8, 4, 255);
    color32_t const gold = MAKE(color32_t, 255, (uint8_t)(196 + 50 * pulse), (uint8_t)(40 + 150 * pulse), 255);
    SCR_PadCardBorder(&box, line, dark);
    box = Rect_inset(&box, line);
    SCR_PadCardBorder(&box, line * 1.6f, gold);
    box = Rect_inset(&box, line * 1.6f);
    SCR_PadCardBorder(&box, line * 0.7f, dark);
}
