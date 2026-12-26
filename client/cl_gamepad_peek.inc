/* Look before you press: with ZL, ZR or another layer held, a button of the command card or the inventory acts when it is
 * let go. Until then its skill has the gold frame and shows its tooltip, as under the mouse. Letting go of the layer first
 * and keeping the button backs out. Quick taps in a row each count, also when they overlap. */
#define PAD_PEEK_GRACE_MS 150 // the thumb may let go this much later than the trigger and still mean it
enum { PAD_PEEKS = 4 };

typedef struct {
    int key; /* 0: free */
    uint32_t layer, left_ms; /* the layer it was pressed in; when that was let go, 0 while it is held */
    char click[64]; /* what the card's button did then: another one that took its place is not pressed */
} padPeek_t;
static padPeek_t pad_peeks[PAD_PEEKS]; /* the oldest first */

static bool CL_PadPeekable(cstring_t binding) {
    return !strncmp(binding, "padslot ", 8) || !strncmp(binding, "cmd inventory ", 14);
}

/* What the button would press: the card's own command, which may be another by the time it is let go. */
static void CL_PadPeekClick(int key, char *out, size_t size) {
    cstring_t const held = gamepad_bind_held[key];
    strlcpy(out, strncmp(held, "padslot ", 8) ? held : SCR_GamepadSlotClick(atoi(held + 8)), size);
}

/* The last one pressed is the one shown. */
static void CL_PadPeekShow(void) {
    cstring_t shown = NULL;
    FOR_LOOP(i, PAD_PEEKS) if (pad_peeks[i].key) shown = gamepad_bind_held[pad_peeks[i].key];
    SCR_PadPeek(shown);
}

static void CL_PadPeekDrop(int index) {
    memmove(pad_peeks + index, pad_peeks + index + 1, (PAD_PEEKS - 1 - index) * sizeof(*pad_peeks));
    pad_peeks[PAD_PEEKS - 1].key = 0;
    CL_PadPeekShow();
}

/* False: the button acts at once. */
static bool CL_PadPeekBegin(int key) {
    uint32_t const layer = CL_GamepadLayer();
    if (!layer || !CL_PadPeekable(gamepad_bind_held[key]) || !Cvar_Integer("cl_gamepad_peek", 1)) return false;
    FOR_LOOP(i, PAD_PEEKS) if (!pad_peeks[i].key) {
        pad_peeks[i] = (padPeek_t){ .key = key, .layer = layer };
        CL_PadPeekClick(key, pad_peeks[i].click, sizeof(pad_peeks[i].click));
        CL_PadPeekShow();
        return true;
    }
    return false;
}

/* The button was let go: true when it is to act now. */
static bool CL_PadPeekEnd(int key) {
    FOR_LOOP(i, PAD_PEEKS) if (pad_peeks[i].key == key) {
        char now[sizeof(pad_peeks[i].click)];
        CL_PadPeekClick(key, now, sizeof(now));
        bool const same = !*pad_peeks[i].click || !strcmp(now, pad_peeks[i].click);
        CL_PadPeekDrop((int)i);
        return same && !gamepad.releasing && CL_GameplayInputReady() && !CL_GamepadModal();
    }
    return false;
}

/* Once a frame: whoever let go of the layer and still holds the button has thought better of it. */
static void CL_PadPeekFrame(uint32_t now) {
    uint32_t const layer = CL_GamepadLayer();
    for (int i = PAD_PEEKS - 1; i >= 0; i--) {
        padPeek_t *peek = &pad_peeks[i];
        if (!peek->key) continue;
        if ((layer & peek->layer) == peek->layer) peek->left_ms = 0;
        else if (!peek->left_ms) peek->left_ms = MAX(now, 1u);
        else if (now - peek->left_ms >= PAD_PEEK_GRACE_MS) CL_PadPeekDrop(i);
    }
}
