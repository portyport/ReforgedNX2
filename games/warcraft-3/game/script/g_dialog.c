/* Generic Warcraft III JASS choice dialogs.  The universal client only renders
 * svc_window frames and returns an opaque choice; ownership remains in game.dll. */
#include "g_local.h"
#include "script/handle_ids.h"
#include "hud/hud_local.h"
#include "session/g_player_quit.h"
#include "generated/script_dialog.h"
#include "generated/script_dialog_button.h"

/* A script dialog's layout in 1.29.2 (#537, tools/parity/probes/dialog-heights.j at 1024x576, 960 px per UI unit). */
#define DIALOG_TILE 0.048f // UI units; ScriptDialog.fdf's BackdropCornerSize, the box grows by whole tiles (46 px steps)
#define DIALOG_MARGIN 0.03f // UI units; space the height keeps above and below the content (fits all 17 probes)
#define DIALOG_ROW_GAP 0.003f // UI units; between rows, measured as a 36.5 px pitch of 0.035 buttons
#define DIALOG_TITLE_GAP 0.010f // UI units; from a title line's box to the first row (block less rows: 0.025)
#define DIALOG_UNTITLED_TOP 0.025f // UI units; box top to the first row without a title (14 px between gold borders)

/* Common initial sequence of jassDialog_t and jassDialogButton_t, so one allocator serves both pools. */
typedef struct {
    bool inuse;
    uint32_t id;
} dialogSlot_t;

_Static_assert(offsetof(jassDialog_t, id) == offsetof(dialogSlot_t, id), "dialog slot layout");
_Static_assert(offsetof(jassDialogButton_t, id) == offsetof(dialogSlot_t, id), "button slot layout");
_Static_assert(MAX_JASS_DIALOG_BUTTONS < 1u << JASS_DIALOG_SLOT_BITS, "slot index must fit below the generation");

static bool dialog_fdf_warning_printed, button_fdf_warning_printed;

static bool DialogDebugEnabled(void) {
    return gi.CvarString && atoi(gi.CvarString("wc3_dialog_debug", "0")) != 0;
}

static void DialogDebug(cstring_t format, ...) {
    va_list args;
    if (!DialogDebugEnabled()) return;
    fprintf(stderr, "WC3_DIALOG ");
    va_start(args, format);
    vfprintf(stderr, format, args);
    va_end(args);
    fputc('\n', stderr);
}

static bool DialogIsPlayer(player_t const *player, uint32_t *number) {
    if (!player || !number || !game.clients) return false;
    FOR_LOOP(i, game.max_clients) if (player == &game.clients[i].ps && i < 32) {
        if (player->number >= 32) return false;
        *number = player->number;
        return true;
    }
    return false;
}

/* Slot 0 in the low bits wraps to UINT32_MAX and fails the bound; the full id must match the live generation. */
static uint32_t DialogSlot(uint32_t id) { return (id & ((1u << JASS_DIALOG_SLOT_BITS) - 1)) - 1; }

jassDialog_t *G_JassDialogById(uint32_t id) {
    uint32_t slot = DialogSlot(id);
    if (slot >= level.dialog_count || slot >= MAX_JASS_DIALOGS) return NULL;
    jassDialog_t *dialog = &level.dialogs[slot];
    return dialog->inuse && dialog->id == id ? dialog : NULL;
}

jassDialogButton_t *G_JassDialogButtonById(uint32_t id) {
    uint32_t slot = DialogSlot(id);
    if (slot >= level.dialog_button_count || slot >= MAX_JASS_DIALOG_BUTTONS) return NULL;
    jassDialogButton_t *button = &level.dialog_buttons[slot];
    return button->inuse && button->id == id ? button : NULL;
}

/* Reuse the first free slot (append otherwise) and advance its generation, so ids of a released occupant held by
 * registrations, events, saves or a late client click never match the new one. Previously Clear/Destroy only
 * cleared inuse and the pools were append-only, so Clear+AddButton loops silently ran out of handles. */
static void *DialogAllocSlot(void *base, size_t size, uint32_t *count, uint32_t max, cstring_t kind) {
    uint32_t i = 0;
    while (i < *count && ((dialogSlot_t *)((uint8_t *)base + i * size))->inuse) ++i;
    if (i >= max) {
        fprintf(stderr, "WC3 JASS dialog: all %u %s slots are in use\n", max, kind);
        return NULL;
    }
    dialogSlot_t *slot = (dialogSlot_t *)((uint8_t *)base + i * size);
    uint32_t gen = (slot->id >> JASS_DIALOG_SLOT_BITS) + 1;
    memset(slot, 0, size);
    slot->inuse = true;
    slot->id = (gen << JASS_DIALOG_SLOT_BITS) | (i + 1);
    *count = MAX(*count, i + 1);
    return slot;
}

jassDialog_t *G_JassDialog(handle_t value) {
    uintptr_t address = (uintptr_t)value, base = (uintptr_t)level.dialogs;
    if (!value || address < base || address >= base + sizeof(level.dialogs) ||
        (address - base) % sizeof(level.dialogs[0])) return NULL;
    jassDialog_t *dialog = value;
    return G_JassDialogById(dialog->id) == dialog ? dialog : NULL;
}

jassDialogButton_t *G_JassDialogButton(handle_t value) {
    uintptr_t address = (uintptr_t)value, base = (uintptr_t)level.dialog_buttons;
    if (!value || address < base || address >= base + sizeof(level.dialog_buttons) ||
        (address - base) % sizeof(level.dialog_buttons[0])) return NULL;
    jassDialogButton_t *button = value;
    return G_JassDialogButtonById(button->id) == button ? button : NULL;
}

jassDialog_t *G_JassDialogCreate(void) {
    jassDialog_t *dialog = DialogAllocSlot(level.dialogs, sizeof(*level.dialogs), &level.dialog_count, MAX_JASS_DIALOGS, "dialog");
    if (dialog) dialog->script_id = G_AllocJassObjectId(NULL);
    DialogDebug("create dialog=%u success=%u", dialog ? dialog->id : 0, dialog != NULL);
    return dialog;
}

void G_JassDialogSetMessage(jassDialog_t *dialog, cstring_t message) {
    if (!G_JassDialog(dialog)) {
        DialogDebug("set_message rejected reason=invalid_dialog");
        return;
    }
    snprintf(dialog->message, sizeof(dialog->message), "%s", message ? G_LevelString(message) : "");
    DialogDebug("set_message dialog=%u message=\"%s\"", dialog->id, dialog->message);
}

/* Store optional presentation metadata without growing this native's argument list. */
jassDialogButton_t *G_JassDialogAddButton(jassDialog_t *dialog, cstring_t label,
        jassDialogButtonOptions_t const *options) {
    if (!G_JassDialog(dialog)) return NULL;
    jassDialogButton_t *button = DialogAllocSlot(level.dialog_buttons, sizeof(*level.dialog_buttons), &level.dialog_button_count, MAX_JASS_DIALOG_BUTTONS, "button");
    if (!button) return NULL;
    button->script_id = G_AllocJassObjectId(NULL);
    button->dialog_id = dialog->id;
    if (options) {
        button->hotkey = options->hotkey;
        button->quit = options->quit;
        button->score_screen = options->score_screen;
    }
    snprintf(button->text, sizeof(button->text), "%s", label ? G_LevelString(label) : "");
    DialogDebug("add_button dialog=%u button=%u label=\"%s\" hotkey=%d quit=%u score_screen=%u",
        dialog->id, button->id, button->text, button->hotkey, button->quit, button->score_screen);
    return button;
}

void G_JassDialogClear(jassDialog_t *dialog) {
    if (!G_JassDialog(dialog)) return;
    DialogDebug("clear dialog=%u visible_players=0x%08x", dialog->id, dialog->visible_players);
    FOR_LOOP(i, game.max_clients) {
        uint32_t number = game.clients[i].ps.number;
        if (number < 32 && (dialog->visible_players & (1u << number))) {
            edict_t *ent = G_GetPlayerEntityByNumber(number);
            if (ent && ent->client) UI_JassDialogHide(ent);
            G_SetClientModal(ent, WC3_MODAL_DIALOG, false);
        }
    }
    dialog->visible_players = 0;
    FOR_LOOP(i, level.dialog_button_count) {
        jassDialogButton_t *button = &level.dialog_buttons[i];
        if (!button->inuse || button->dialog_id != dialog->id) continue;
        G_EndJassNumber(button->script_id);
        button->inuse = false;
    }
    dialog->message[0] = '\0';
    /* A displayed dialog is rebuilt only on a subsequent DialogDisplay call. */
}

void G_JassDialogDestroy(jassDialog_t *dialog) {
    if (!G_JassDialog(dialog)) return;
    DialogDebug("destroy dialog=%u", dialog->id);
    G_JassDialogClear(dialog);
    G_EndJassNumber(dialog->script_id);
    dialog->inuse = false;
    dialog->visible_players = 0;
}

void G_JassDialogDisplay(player_t *player, jassDialog_t *dialog, bool visible) {
    uint32_t index;
    if (!G_JassDialog(dialog) || !DialogIsPlayer(player, &index)) {
        DialogDebug("display rejected dialog=%u visible=%u reason=invalid_dialog_or_player",
            dialog ? dialog->id : 0, visible);
        return;
    }
    edict_t *ent = G_GetPlayerEntityByNumber(index);
    bool was_visible = dialog->visible_players & (1u << index);
    DialogDebug("display dialog=%u player=%u visible=%u was_visible=%u entity=%u",
        dialog->id, index, visible, was_visible, ent && ent->client);
    if (visible) {
        /* A script-authored choice dialog is the result presentation for this
         * player. Do not also flush the temporary native result fallback. */
        if (ent && ent->client && ent->client->jass.pending_game_result) {
            BZ_WC3_SCORE_LOG("fallback suppressed player=%u result=%u reason=jass_choice_dialog dialog=%u",
                index, (unsigned)ent->client->jass.pending_game_result - 1, dialog->id);
            ent->client->jass.pending_game_result = 0;
            ent->client->jass.pending_game_result_event = 0;
        }
        /* The client has a single authoritative choice window per player. */
        FOR_LOOP(i, level.dialog_count) if (level.dialogs[i].id != dialog->id)
            level.dialogs[i].visible_players &= ~(1u << index);
        dialog->visible_players |= 1u << index;
        if (ent && ent->client) UI_JassDialogShow(ent, dialog);
        /* 1.29.2 pauses a single-player game while its player has a script dialog (probe dp.w3m: the clock and a
         * timer dialog stopped the moment it showed). Ours ran on, so Gem TD sent its first wave under the mode
         * dialog. The modal path gives the pause only to a game with one connected client. */
        G_SetClientModal(ent, WC3_MODAL_DIALOG, true);
    } else if (was_visible) {
        dialog->visible_players &= ~(1u << index);
        if (ent && ent->client) UI_JassDialogHide(ent);
        G_SetClientModal(ent, WC3_MODAL_DIALOG, false);
    }
}

void G_JassDialogClick(edict_t *ent, uint32_t dialog_id, uint32_t button_id) {
    jassDialog_t *dialog = G_JassDialogById(dialog_id);
    jassDialogButton_t *button = G_JassDialogButtonById(button_id);
    uint32_t player;
    if (!ent || !ent->client || !dialog || !button || button->dialog_id != dialog_id ||
        !DialogIsPlayer(&ent->client->ps, &player) ||
        !(dialog->visible_players & (1u << player))) {
        DialogDebug("click rejected dialog=%u button=%u entity=%u reason=stale_or_not_visible",
            dialog_id, button_id, ent && ent->client);
        return;
    }
    DialogDebug("click dialog=%u button=%u player=%u label=\"%s\"", dialog_id, button_id, player, button->text);
    /* A paused callback can clear the dialog and reuse the button slot before we return. */
    bool const quit = button->quit, scores = button->score_screen;
    dialog->visible_players &= ~(1u << player); /* reject duplicate commands */
    G_SetClientModal(ent, WC3_MODAL_DIALOG, false);
    uint32_t published = 0;
    FOR_EACH_EVENT(registration) {
        if (!registration->trigger || registration->dialog_id != dialog_id) continue;
        if (registration->type != EVENT_DIALOG_CLICK &&
            registration->type != EVENT_DIALOG_BUTTON_CLICK) continue;
        if (registration->button_id && registration->button_id != button_id) continue;
        gameEvent_t *event = G_PublishEvent(NULL, registration->type);
        if (!event) break;
        event->responseTo = registration;
        event->dialog_id = dialog_id;
        event->button_id = button_id;
        event->player = player + 1;
        ++published;
    }
    DialogDebug("click dispatched dialog=%u button=%u player=%u events=%u", dialog_id, button_id, player, published);
    /* Blizzard's single-player result dialogs pause simulation before the
     * player chooses. Their button callbacks therefore cannot wait for the
     * ordinary next-frame event pass. Drain the published choice now, just as
     * the result handoff drains result events while paused. */
    if (published && level.script_paused && level.vm) {
        DialogDebug("click drain paused events dialog=%u button=%u", dialog_id, button_id);
        G_RunEvents();
        jass_runevents(level.vm);
    }
    /* MeleeDefeatDialogBJ, MeleeVictoryDialogBJ and GameOverDialogBJ register empty triggers on their quit buttons;
     * single-player and last-client exits end the session, while an active multiplayer player exits only itself (#1049). */
    if (quit) G_RequestPlayerQuit(ent, scores);
}

static void DialogStyleText(frameDef_t *frame) {
    if (!frame) return;
    if (!frame->Font.Index)
        frame->Font.Index = GI_FontIndex(&gi, "Fonts\\FRIZQT__.TTF", HUD_FONT_SIZE);
    if (!frame->Font.Color.a) frame->Font.Color = COLOR32_WHITE;
}

/* Only the client has font metrics, so the title's lines are measured there (UIFLAG_SIZE_TO_CONTENT): the game
 * authors the title's one-line box and wrap width, and the dialog's height for a one-line title as the minimum the
 * client grows from. Previously the game guessed the line count from '\n' and a character count, which missed |n
 * breaks and drew the second line over the first button. */
static void DialogTitleBox(frameDef_t *root, frameDef_t *message) {
    float const inset = -message->Points.y[FPP_MIN].offset;
    float const size = message->Font.Size > 0.0f ? message->Font.Size : HUD_FONT_SIZE / UI_FONT_COORD_SCALE;
    /* TODO: retail 1.29.2's wrap rule for a long title is unverified (no retail capture yet). It wraps at the
     * dialog width less the title's top inset on each side, with each line centered in the title box. */
    UI_SetSize(message, root->Width - 2.0f * inset, size);
    message->Font.Justification.Horizontal = FONT_JUSTIFYCENTER;
    message->ui_flags |= UIFLAG_SIZE_TO_CONTENT;
}

/* Supply race-skinned chrome and bounds for the dialog's backdrop. */
static bool DialogApplyBackdrop(frameDef_t *root, frameDef_t *backdrop) {
    if (!root) return false;

    if (!backdrop) {
        backdrop = UI_Spawn(FT_BACKDROP, root);
        if (!backdrop) return false;
        snprintf(backdrop->Name, sizeof(backdrop->Name), "JassChoiceDialogBackdrop");
    }

    /* ScriptDialog is not present in every Warcraft data set. Always author
     * the same race-skinned chrome used by the in-game menu, including when
     * its FDF template exists but leaves the backdrop unskinned. */
    backdrop->Type = FT_BACKDROP;
    backdrop->Backdrop.Background = UI_LoadTexture("EscMenuBackground", true);
    backdrop->Backdrop.EdgeFile = UI_LoadTexture("EscMenuBorder", true);
    backdrop->DecorateFileNames = true;
    /* HACK: retail ScriptDialog FDF omits backdrop anchors; the client requires explicit bounds to fill the dialog. */
    UI_SetPoint(backdrop, FRAMEPOINT_TOPLEFT, root, FRAMEPOINT_TOPLEFT, 0, 0);
    UI_SetPoint(backdrop, FRAMEPOINT_BOTTOMRIGHT, root, FRAMEPOINT_BOTTOMRIGHT, 0, 0);
    root->DialogBackdrop = backdrop;
    snprintf(root->DialogBackdropName, sizeof(root->DialogBackdropName), "%s", backdrop->Name);
    return true;
}

/* 1.29.2 sizes a script dialog in whole tiles of ScriptDialog.fdf's BackdropCornerSize, the least that hold its
 * content (title and rows) with DIALOG_MARGIN above and below; the FDF's 0.112 is no minimum (one untitled row: 0.096).
 * Measured with tools/parity/probes/dialog-heights.j, 1-8 rows with a title and without (#537). We kept 0.112 as the
 * minimum and added the content and 0.016. */
float G_DialogBoxHeight(float block) {
    return DIALOG_TILE * ceilf((block + 2.0f * DIALOG_MARGIN) / DIALOG_TILE - 0.001f);
}

/* The title's lines the game can count, each |n or newline; a line the client wraps it adds itself. */
static uint32_t DialogTitleLines(cstring_t text) {
    uint32_t lines = 1;
    for (; *text; text++) lines += *text == '\n' || (*text == '|' && (text[1] == 'n' || text[1] == 'N'));
    return lines;
}

/* ScriptDialog.fdf has no row anchors. 1.29.2 hangs rows DIALOG_ROW_GAP apart, the first DIALOG_TITLE_GAP below a
 * title, or DIALOG_UNTITLED_TOP below the box's top without one (#537; it was 0.004, 0.016 and 0.0375). Returns what
 * the row adds to the dialog's content. */
static float DialogPlaceRow(frameDef_t *button, frameDef_t const *previous, frameDef_t const *message) {
    float const gap = previous ? DIALOG_ROW_GAP : message->hidden ? 0.0f : DIALOG_TITLE_GAP;
    if (!previous && message->hidden)
        UI_SetPoint(button, FRAMEPOINT_TOP, button->Parent, FRAMEPOINT_TOP, 0, -DIALOG_UNTITLED_TOP);
    else UI_SetPoint(button, FRAMEPOINT_TOP, previous ? previous : message, FRAMEPOINT_BOTTOM, 0, -gap);
    return gap + button->Height;
}

/* 1.29.2 centres a title and its rows in the box (top and bottom gaps grow together); untitled rows stay at the top.
 * The title box is one line: the client adds its |n lines, which the height already counts, and grows the dialog
 * only past DIALOG_MARGIN of bottom space, for lines it wraps. */
static void DialogFitBox(frameDef_t *root, frameDef_t *message, float block) {
    float const height = G_DialogBoxHeight(block);
    if (!message->hidden) UI_SetPoint(message, FRAMEPOINT_TOP, root, FRAMEPOINT_TOP, 0, -(height - block) / 2.0f);
    root->Value = DIALOG_MARGIN;
    root->ui_flags |= UIFLAG_SIZE_TO_CONTENT;
    UI_SetSize(root, root->Width, height);
}

/* Client windows accept a server-authored FDF frame tree. The ScriptDialog
 * template provides Warcraft styling when it is present in the game archives. */
void UI_JassDialogShow(edict_t *ent, jassDialog_t const *dialog) {
    frameDef_t *root = NULL, *message, *source, *previous = NULL;
    ScriptDialog_t dialog_frames, clone_frames;
    ScriptDialogButton_t button_template = { 0 }, button_frames = { 0 };
    bool stock_dialog, stock_button;
    float block;
    uint32_t n = 0, omitted = 0;
    if (!ent || !ent->client || !dialog) return;
    DialogDebug("ui_show dialog=%u player=%u message=\"%s\"", dialog->id,
        ent->client->ps.number, dialog->message);
    stock_dialog = UI_EnsureFDF("UI\\FrameDef\\UI\\ScriptDialog.fdf") && ScriptDialog_Load(&dialog_frames);
    stock_button = stock_dialog && ScriptDialogButton_Load(&button_template);
    if (!stock_dialog && !dialog_fdf_warning_printed) {
        fprintf(stderr, "WC3 JASS dialog: ScriptDialog FDF unavailable; using native frame types\n");
        dialog_fdf_warning_printed = true;
    }
    if (stock_dialog && !stock_button && !button_fdf_warning_printed) {
        fprintf(stderr, "WC3 JASS dialog: ScriptDialogButton FDF unavailable; using native button frames\n");
        button_fdf_warning_printed = true;
    }
    source = stock_dialog ? dialog_frames.ScriptDialog : NULL;
    root = source ? UI_CloneFrameTree(source, NULL) : UI_Spawn(FT_DIALOG, NULL);
    if (!root) {
        fprintf(stderr, "WC3 JASS dialog %u: failed to allocate a dialog frame\n", dialog->id);
        return;
    }
    snprintf(root->Name, sizeof(root->Name), "JassChoiceDialog");
    if (source && !ScriptDialog_Bind(&clone_frames, root)) {
        fprintf(stderr, "WC3 JASS dialog %u: cloned ScriptDialog binding is incomplete\n", dialog->id);
        goto cleanup;
    }
    if (!root->Width || !root->Height) {
        /* TODO: retail ScriptDialog dimensions are absent in some data sets; retain a stock-shaped native fallback. */
        UI_SetSize(root, 0.288f, 0.17f);
    }
    if (!DialogApplyBackdrop(root, source ? clone_frames.ScriptDialogBackdrop : NULL)) {
        fprintf(stderr, "WC3 JASS dialog %u: failed to allocate backdrop\n", dialog->id);
        goto cleanup;
    }
    /* 1.29.2 centres a script dialog 0.055 above the screen's middle whatever its title and rows (probe maps: box
     * centre at 235.5 of 576 rows); it was centred on the middle. The client grows it about this centre. */
    UI_CenterFrame(root);
    UI_SetPoint(root, FRAMEPOINT_CENTER, NULL, FRAMEPOINT_CENTER, 0.0f, 0.055f);
    message = source ? clone_frames.ScriptDialogText : NULL;
    if (!message) message = UI_Spawn(FT_TEXT, root);
    if (!message) {
        fprintf(stderr, "WC3 JASS dialog %u: failed to allocate message text\n", dialog->id);
        goto cleanup;
    }
    snprintf(message->Name, sizeof(message->Name), "JassChoiceMessage");
    DialogStyleText(message);
    /* A script's text shows as written: 1.29.2 draws DialogSetMessage "NORMAL" so though GlobalStrings has NORMAL
     * "Normal". UI_SetText looked it up as a string key. The dialog outlives this write, so its text can be pointed at. */
    UI_SetTextPointer(message, dialog->message);
    /* The native fallback text has no authored anchor; give it the stock title position so rows can hang from it. */
    if (!message->AnyPointsSet || !message->Points.y[FPP_MIN].used)
        UI_SetPoint(message, FRAMEPOINT_TOP, root, FRAMEPOINT_TOP, 0, -0.03f);
    DialogTitleBox(root, message);
    UI_SetHidden(message, !dialog->message[0]);
    block = message->hidden ? 0.0f : DialogTitleLines(dialog->message) * message->Height;
    FOR_LOOP(i, level.dialog_button_count) {
        jassDialogButton_t const *entry = &level.dialog_buttons[i];
        frameDef_t *button, *text;
        if (!entry->inuse || entry->dialog_id != dialog->id) continue;
        if (n >= MAX_JASS_DIALOG_UI_BUTTONS) { ++omitted; continue; }
        if (stock_button) button = UI_CloneFrameTree(button_template.ScriptDialogButton, root);
        else button = UI_Spawn(FT_GLUETEXTBUTTON, root);
        if (!button) {
            fprintf(stderr, "WC3 JASS dialog %u: failed to allocate button %u\n", dialog->id, entry->id);
            goto cleanup;
        }
        if (stock_button && !ScriptDialogButton_Bind(&button_frames, button)) {
            fprintf(stderr, "WC3 JASS dialog %u: cloned button %u binding is incomplete\n", dialog->id, entry->id);
            goto cleanup;
        }
        /* The stock ScriptDialogButton template starts disabled in some data
         * sets; each generated choice must be explicitly interactive. */
        UI_SetEnabled(button, true);
        snprintf(button->Name, sizeof(button->Name), "JassChoiceButton%u", n);
        if (!button->Width || !button->Height) {
            /* TODO: this fallback applies only when no button dimensions exist in the loaded stock FDF. */
            UI_SetSize(button, 0.159f, 0.031f);
        }
        block += DialogPlaceRow(button, previous, message);
        previous = button;
        text = stock_button ? button_frames.ScriptDialogButtonText : NULL;
        if (!text) text = UI_Spawn(FT_TEXT, button);
        if (!text) {
            fprintf(stderr, "WC3 JASS dialog %u: failed to allocate label for button %u\n", dialog->id, entry->id);
            goto cleanup;
        }
        snprintf(text->Name, sizeof(text->Name), "JassChoiceButtonText%u", n);
        UI_SetPoint(text, FRAMEPOINT_CENTER, button, FRAMEPOINT_CENTER, 0, 0);
        DialogStyleText(text);
        /* Retail opens with the first choice highlighted even with the mouse outside the window. */
        if (!n && text->Font.HighlightColor.a) text->Font.Color = text->Font.HighlightColor;
        UI_SetTextPointer(text, entry->text); /* as written, like the title: Hero Line Wars' "EASY" stays in capitals */
        snprintf(button->Button.NormalText.frame, sizeof(button->Button.NormalText.frame), "%s", text->Name);
        if (entry->hotkey >= 32 && entry->hotkey <= 126)
            snprintf(button->Control.ShortcutKey, sizeof(button->Control.ShortcutKey), "%c", (char)entry->hotkey);
        else button->Control.ShortcutKey[0] = '\0';
        UI_SetOnClick(button, UI_WINDOW_CLOSE_COMMAND_PREFIX "jassdialog %u %u", dialog->id, entry->id);
        DialogDebug("ui_button dialog=%u player=%u button=%u label=\"%s\" disabled=%u ui_flags=0x%08x onclick=\"%s\"",
            dialog->id, ent->client->ps.number, entry->id, entry->text, button->disabled,
            button->ui_flags, button->OnClick);
        ++n;
    }
    if (omitted) fprintf(stderr, "WC3 JASS dialog %u: omitted %u button(s); UI capacity is %d\n", dialog->id, omitted, MAX_JASS_DIALOG_UI_BUTTONS);
    DialogFitBox(root, message, block);
    DialogDebug("ui_build dialog=%u player=%u stock_dialog=%u stock_button=%u buttons=%u omitted=%u size=%.3fx%.3f",
        dialog->id, ent->client->ps.number, stock_dialog, stock_button, n, omitted, root->Width, root->Height);
    UI_SetCurrentClient(ent->client);
    UI_WriteWindow(ent, root, &MAKE(uiWindowDef_t, .id = WC3_JASS_DIALOG_WINDOW,
        .class_id = WC3_JASS_DIALOG_WINDOW,
        .flags = UI_WINDOW_MODAL | UI_WINDOW_UNIQUE | UI_WINDOW_NO_PAUSE | UI_WINDOW_NO_ESCAPE));
    UI_SetCurrentClient(NULL);
cleanup:
    UI_FreeFrameTree(root);
}

void UI_JassDialogHide(edict_t *ent) {
    if (!ent || !ent->client) return;
    DialogDebug("ui_hide player=%u", ent->client->ps.number);
    gi.Write(PF_BYTE, &(int32_t){svc_window});
    gi.Write(PF_BYTE, &(int32_t){UI_WINDOW_CLOSE});
    gi.Write(PF_LONG, &(uint32_t){WC3_JASS_DIALOG_WINDOW});
    gi.unicast(ent);
}

void UI_JassDialogRestore(edict_t *ent) {
    uint32_t player;
    if (!ent || !ent->client || !DialogIsPlayer(&ent->client->ps, &player)) return;
    FOR_LOOP(i, level.dialog_count) {
        jassDialog_t *dialog = &level.dialogs[i];
        if (dialog->inuse && (dialog->visible_players & (1u << player))) {
            UI_JassDialogShow(ent, dialog);
            G_SetClientModal(ent, WC3_MODAL_DIALOG, true); /* modal flags are not saved: a load pauses again */
            return;
        }
    }
}
