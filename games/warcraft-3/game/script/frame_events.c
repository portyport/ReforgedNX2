/* What a player does on the frames of a map's script, and the triggers that wait for it. */
#include "frame_events.h"
#include "core/map_control.h"
#include "frame_popup.h"
#include "hud/script_frames.h"
#include "jass/jass.h"

event_t *G_JassFrameListen(jassFrame_t *frame, uint32_t kind) {
    event_t *const event = frame && kind ? G_MakeEvent(EVENT_FRAME) : NULL;
    if (!event) return NULL;
    event->dialog_id = frame->key, event->button_id = kind;
    bool const pointer = kind == FRAME_EVENT_ENTER || kind == FRAME_EVENT_LEAVE || kind == FRAME_EVENT_DOWN ||
                         kind == FRAME_EVENT_WHEEL || kind == FRAME_EVENT_DOUBLE_CLICK;
    if (pointer && !frame->listens) {
        frame->listens = true;
        for (jassFrameCopy_t *copy = frame->copies; copy; copy = copy->next) copy->frame.listens = true;
        G_JassFrameMoved(); /* the client has to report the pointer on it from now on */
    }
    return event;
}

void G_DropLoadedFrames(void) {
    FOR_LOOP(i, MAX_EVENTS) if (level.events.handlers[i].type == EVENT_FRAME) G_RetireEvent(level.events.handlers + i);
    G_ClearJassFrames();
}

static bool G_RaiseFrameEvent(jassFrame_t const *frame, uint32_t kind, uint32_t player, float value) {
    bool raised = false;
    FOR_EACH_EVENT(registration) {
        if (!registration->trigger || registration->type != EVENT_FRAME) continue;
        if (registration->dialog_id != frame->key || registration->button_id != kind) continue;
        gameEvent_t *const event = G_PublishEvent(NULL, EVENT_FRAME);
        if (!event) break;
        event->responseTo = registration;
        event->dialog_id = frame->key, event->button_id = kind;
        event->player = player + 1;
        event->amount = value;
        raised = true;
    }
    return raised;
}

/* A game that the script paused runs no frames, so what the player did is answered now, as a dialog's click is. */
static void G_AnswerWhilePaused(bool raised) {
    if (!level.script_paused) return;
    if (raised && level.vm) {
        G_RunEvents();
        jass_runevents(level.vm);
    }
    G_SendScriptFrames();
}

static bool G_JassFrameIsCheckBox(jassFrame_t const *f) {
    return f->type == FT_CHECKBOX || f->type == FT_GLUECHECKBOX || f->type == FT_SIMPLECHECKBOX;
}

/* What a player does to a frame changes it for him, whatever the others have. */
static void G_SetFrameValueFor(jassFrame_t *frame, uint32_t player, float value) {
    player_t *const context = currentplayer;
    currentplayer = G_GetPlayerByNumber(player);
    G_JassFrameSetValue(frame, value);
    currentplayer = context;
}

/* A click for one player. */
static bool G_ClickFrame(jassFrame_t *frame, uint32_t player) {
    jassFrame_t const *f = G_JassFrameFor(frame, player);
    bool raised = false;
    if (!f->enabled) return false;
    if (f->popup_id) { /* its parts are the popup to the script */
        bool const chosen = G_ClickPopup(frame, player);
        f = G_JassFrameFor(G_JassFrameById(f->popup_id), player);
        return f && chosen && G_RaiseFrameEvent(f, FRAME_EVENT_ITEM, player, f->value);
    }
    if (G_JassFrameIsCheckBox(f)) {
        bool const checked = f->value < 0.5f;
        G_SetFrameValueFor(frame, player, checked ? 1.0f : 0.0f);
        f = G_JassFrameFor(frame, player);
        raised |= G_RaiseFrameEvent(f, checked ? FRAME_EVENT_CHECKED : FRAME_EVENT_UNCHECKED, player, f->value);
    }
    raised |= G_RaiseFrameEvent(f, FRAME_EVENT_CLICK, player, f->value);
    return G_RaiseFrameEvent(f, FRAME_EVENT_UP, player, f->value) || raised;
}

void G_JassFrameScriptClick(jassFrame_t *frame, player_t const *player) {
    if (!frame || !G_JassFrameIsButton(frame)) return;
    FOR_LOOP(i, game.max_clients) {
        gameClient_t const *const client = game.clients + i;
        if (player ? &client->ps == player : G_JassFrameHasMachine(client)) G_ClickFrame(frame, client->ps.number);
    }
}

void CMD_FrameClick(edict_t *ent, uint32_t argc, cstring_t argv[]) {
    if (!ent || !ent->client || argc < 2) return;
    jassFrame_t *const frame = G_JassFrameByKey((uint32_t)strtoul(argv[1], NULL, 10));
    if (!frame || !G_JassFrameIsButton(frame) || !G_ShownScriptFrame(ent->client, frame->id)) return;
    G_AnswerWhilePaused(G_ClickFrame(frame, ent->client->ps.number));
}

void CMD_FrameHover(edict_t *ent, uint32_t argc, cstring_t argv[]) {
    if (!ent || !ent->client || argc < 2) return;
    gameClient_t const *const client = ent->client;
    uint32_t const player = client->ps.number, before = G_HoveredScriptFrame(client);
    jassFrame_t const *const left = G_JassFrameById(before);
    jassFrame_t const *const entered = G_ShownScriptFrame(client, (uint32_t)strtoul(argv[1], NULL, 10));
    if (before == (entered ? entered->id : 0)) return;
    bool raised = left && G_RaiseFrameEvent(left, FRAME_EVENT_LEAVE, player, 0.0f);
    G_HoverScriptFrame(client, entered ? entered->id : 0);
    if (entered) raised |= G_RaiseFrameEvent(entered, FRAME_EVENT_ENTER, player, 0.0f);
    G_AnswerWhilePaused(raised);
}

/* The frame a command names, when it is one the player sees and may use. */
static jassFrame_t *G_UsedFrame(edict_t const *ent, uint32_t argc, cstring_t argv[], bool (*kind)(jassFrame_t const *)) {
    if (!ent || !ent->client || argc < 2) return NULL;
    jassFrame_t *const frame = G_JassFrameByKey((uint32_t)strtoul(argv[1], NULL, 10));
    if (!frame || !kind(frame) || !G_ShownScriptFrame(ent->client, frame->id)) return NULL;
    return G_JassFrameFor(frame, ent->client->ps.number)->enabled ? frame : NULL;
}

void CMD_FrameValue(edict_t *ent, uint32_t argc, cstring_t argv[]) {
    jassFrame_t *const frame = argc > 2 ? G_UsedFrame(ent, argc, argv, G_JassFrameIsSlider) : NULL;
    if (!frame) return;
    uint32_t const player = ent->client->ps.number;
    jassFrame_t const *f = G_JassFrameFor(frame, player);
    float const low = f->has_min_max ? f->min_value : 0.0f, high = f->has_min_max ? f->max_value : 1.0f;
    float fraction = (float)atof(argv[2]), before = f->value;
    if (!(fraction >= 0.0f && fraction <= 1.0f)) return; /* nor what is no number */
    if (f->type == FT_SCROLLBAR) fraction = 1.0f - fraction; /* upright: the most is at the top */
    float value = (high - low) * fraction;
    if (f->step_size > 0.0f) value = roundf(value / f->step_size) * f->step_size;
    G_SetFrameValueFor(frame, player, low + value);
    f = G_JassFrameFor(frame, player);
    G_AnswerWhilePaused(f->value != before && G_RaiseFrameEvent(f, FRAME_EVENT_VALUE, player, f->value));
}

static uint32_t G_HexDigit(char c) {
    return c >= '0' && c <= '9' ? (uint32_t)(c - '0') : c >= 'a' && c <= 'f' ? (uint32_t)(c - 'a') + 10 : 16;
}

void CMD_FrameText(edict_t *ent, uint32_t argc, cstring_t argv[]) {
    char text[256];
    uint32_t n = 0;
    jassFrame_t *const frame = G_UsedFrame(ent, argc, argv, G_JassFrameIsEdit);
    if (!frame) return;
    for (uint32_t i = 2; i < argc; i++) {
        for (cstring_t p = argv[i]; *p; p += 2) {
            uint32_t const high = G_HexDigit(p[0]), low = high < 16 ? G_HexDigit(p[1]) : 16, c = high * 16 + low;
            if (low > 15 || c < 32 || n + 1 >= sizeof(text)) return;
            text[n++] = (char)c;
        }
    }
    text[n] = '\0';
    uint32_t const player = ent->client->ps.number;
    player_t *const context = currentplayer;
    currentplayer = G_GetPlayerByNumber(player);
    bool const same = !strcmp(G_JassFrameRead(frame)->text, text);
    G_JassFrameSetText(frame, text);
    currentplayer = context;
    G_AnswerWhilePaused(!same && G_RaiseFrameEvent(G_JassFrameFor(frame, player), FRAME_EVENT_TEXT, player, 0.0f));
}

void CMD_FrameEnter(edict_t *ent, uint32_t argc, cstring_t argv[]) {
    jassFrame_t *const frame = G_UsedFrame(ent, argc, argv, G_JassFrameIsEdit);
    if (!frame) return;
    uint32_t const player = ent->client->ps.number;
    G_AnswerWhilePaused(G_RaiseFrameEvent(G_JassFrameFor(frame, player), FRAME_EVENT_EDIT_ENTER, player, 0.0f));
}

/* The player went into the box or left it, so that a script that takes the focus away finds it there. */
void CMD_FrameFocus(edict_t *ent, uint32_t argc, cstring_t argv[]) {
    jassFrame_t *const frame = argc > 2 ? G_UsedFrame(ent, argc, argv, G_JassFrameIsEdit) : NULL;
    if (!frame) return;
    player_t *const context = currentplayer;
    currentplayer = G_GetPlayerByNumber(ent->client->ps.number);
    JASS_FRAME_SET(frame, focused, atoi(argv[2]) != 0);
    currentplayer = context;
}

void CMD_FrameMouse(edict_t *ent, uint32_t argc, cstring_t argv[]) {
    if (!ent || !ent->client || argc < 3) return;
    jassFrame_t const *const frame = G_ShownScriptFrame(ent->client, (uint32_t)strtoul(argv[1], NULL, 10));
    uint32_t const kind = !strcmp(argv[2], "down") ? FRAME_EVENT_DOWN : !strcmp(argv[2], "double") ?
        FRAME_EVENT_DOUBLE_CLICK : !strcmp(argv[2], "wheel") ? FRAME_EVENT_WHEEL : 0;
    if (!frame || !kind || !G_JassFrameFor((jassFrame_t *)frame, ent->client->ps.number)->enabled) return;
    /* A tick is worth 120, as Windows counts it. */
    float const value = kind == FRAME_EVENT_WHEEL && argc > 3 ? (float)MAX(-10, MIN(atoi(argv[3]), 10)) * 120.0f : 0.0f;
    G_AnswerWhilePaused(G_RaiseFrameEvent(frame, kind, ent->client->ps.number, value));
}
