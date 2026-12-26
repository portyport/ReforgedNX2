/*
 * hud_cinematic.c — Cinematic layer, gameplay transmissions, interface toggle,
 * and timed message overlay.
 *
 * SetCinematicScene is presentation state, not the UI-mode switch.  When the
 * normal interface is active a transmission temporarily owns the ordinary
 * portrait layer and its line is one more game text; when cinematic mode is
 * active the same state is rendered through CinematicPanel.
 */

#include "hud_local.h"
#include "hud_portrait.h"
#include "script_console.h"
#include "cinematic_layers.h"
#include "cinematic_look.h"
#include "hud_parts.h"
#include "hud_utils.h"
#include "chat_lines.h"
#include "transmission_lifetime.h"
#include "player/cinematic_skip.h"
#include "audio/spoken_face.h"

/* DisplayTextToPlayer is DisplayTimedTextToPlayer for StringLength(message) * 0.1 + 3.0 seconds
 * (lep.duckdns.org/jassbot/doc/DisplayTextToPlayer). It was length / 6 + 5 here, so short notices stayed longer
 * than on retail and long ones shorter. */
#define WC3_MESSAGE_SECONDS_PER_CHAR 0.1f // seconds per character of the resolved text; retail's automatic duration
#define WC3_MESSAGE_BASE_DURATION 3.0f // seconds; retail's automatic duration for an empty message

/* The length of a quotation mark at `text`, straight or curly, or 0. */
static size_t UI_QuoteLength(cstring_t text) {
    if (*text == '"') return 1;
    return strncmp(text, "\xe2\x80\x9c", 3) && strncmp(text, "\xe2\x80\x9d", 3) ? 0 : 3;
}

/* The length of an acting note at `text`, or 0. Reforged's campaigns mark a line's mood for the speaker's face:
 * "[Angry type=tt v1=4.0]...[/Angry]", in two maps of 3.0.1 with straight or curly quotes around the mood, once with
 * only the first, and "[Ogre2 type=quad]". Other brackets are the map's own words. */
static size_t UI_ActingNote(cstring_t text) {
    size_t const word = text[0] == '[' ? 1 + (text[1] == '/') : 0;
    size_t const mood = word ? word + UI_QuoteLength(text + word) : 0;
    if (!word || !isalpha((unsigned char)text[mood])) return 0;
    size_t end = mood;
    while (isalnum((unsigned char)text[end])) end++;
    end += UI_QuoteLength(text + end);
    if (word == 2) return text[end] == ']' ? end + 1 : 0;
    if (strncmp(text + end, " type=", 6)) return 0;
    size_t const close = end + strcspn(text + end, "]");
    return text[close] ? close + 1 : 0;
}

void UI_SetSpokenText(gameClient_t *client, cstring_t text) {
    char said[sizeof(client->playerTextStorage[0][0])];
    size_t length = 0;
    while (text && *text && length + 1 < sizeof(said)) {
        size_t const note = UI_ActingNote(text);
        if (note) text += note;
        else said[length++] = *text++;
    }
    said[length] = '\0';
    G_SetPlayerText(client, PLAYERTEXT_DIALOGUE, said);
}

void UI_LoadHudCinematic(void) {
    if (hud.cinematic.CinematicPanel) return;
    UI_ResetCinematicLook();
    CinematicPanel_Load(&hud.cinematic);
    frameDef_t *const right = hud.cinematic.CinematicPanel ? UI_FindChildFrame(hud.cinematic.CinematicPanel, "CinematicPortraitRHSEquivalent") : NULL;
    frameDef_t *const shade = hud.cinematic.CinematicPanel ? UI_FindChildFrame(hud.cinematic.CinematicPanel, "HDCinematicBackground") : NULL;
    if (right) UI_SetHidden(right, true); /* has no art */
    /* Cinematic letterbox chrome is presentation, not 4:3 gameplay HUD content.
     * Keep portrait/text authored in the centered safe area, but let the top
     * and bottom backdrops reach the physical widescreen edges. */
    if (hud.cinematic.CinematicBottomBorder)
        hud.cinematic.CinematicBottomBorder->ui_flags |= UIFLAG_EXTEND_WIDESCREEN_X;
    if (hud.cinematic.CinematicTopBorder)
        hud.cinematic.CinematicTopBorder->ui_flags |= UIFLAG_EXTEND_WIDESCREEN_X;
    if (shade) shade->ui_flags |= UIFLAG_EXTEND_WIDESCREEN_X;
}

/*
 * Game messages (DisplayText*) follow retail 1.29.2's UnitMessage frame, read from Warcraft III.exe:
 * - The frame is built in code at 0x5e85ad ("WorldFrameUnitMessage"), not FDF: 0.5 x 0.25, its BOTTOM on the TOP of
 *   the error line "WorldFrameMessage" (0.38 x 0.05, BOTTOM 0.18 above the UI root's BOTTOM) moved by
 *   (-0.098125, +0.0005), so it spans x 0.052..0.552 and 0.2305..0.4805 above the screen bottom, clear of the console
 *   and the portrait. The font is MessageFont at MiscUI.txt's WorldFrameUnitMessage height (stock 0.015), with a black
 *   shadow at (0.001, -0.001) (0x5e8650).
 * - Its lines advance one font height; it holds trunc(0.25 / 0.015) = 16 of them (0x88b9be). A message scrolls the
 *   stack up by its own (wrapped) line count; an older message is gone whole, not cut, once the stack pushes any of
 *   its lines past the top (0x88b570; measured: 12 + 4 lines show both, 13 + 4 only the 4). An expired line leaves its
 *   slot empty: nothing moves down until the next message.
 * - A line stays opaque for its duration, then fades linearly to nothing over 3.0 s (constructor 0x88b3ce, update
 *   0x88bc30); duration 0 is never removed (0x88b5f9).
 * - JASS x,y move the BOTTOM of the whole box: from its default toward (0.8, 0.452) by max(x, 0) and max(y, 0)
 *   (0x5f4860).
 * Here each message is an FT_TEXT sized to its wrapped text, hung under the next newer one, in a box of 16 whole lines
 * that draws only the messages that fit in it whole (UIFLAG_CLIP_CHILDREN); a faded message stays as an invisible
 * spacer until it scrolls out.
 */
#define WC3_MESSAGE_FADE_MS 3000 // ms; retail's message fade after a line's duration (CMessageFrame default 3.0 s)

/* Construct the message overlay frame tree inline; no FDF needed. */
void UI_LoadHudMessage(void) {
    cstring_t height = Stb_IniCacheFind(&game.config.misc, "Misc", "WorldFrameUnitMessage"), font;
    float line;

    if (hud.msg_text.Name[0]) return;
    UI_InitFrame(&hud.msg_root, FT_FRAME);
    snprintf(hud.msg_root.Name, sizeof(hud.msg_root.Name), "OpenWarcraftMessageOverlay");
    UI_SetAllPoints(&hud.msg_root);
    /* HACK: a data set without MiscUI.txt's key keeps the stock 0.015, said once, since the frame is built once. */
    if (!height || !*height) fprintf(stderr, "UI_LoadHudMessage: MiscUI.txt has no WorldFrameUnitMessage, using 0.015\n");
    line = height && *height ? (float)atof(height) : 0.015f;
    /* The box is as high as the whole lines retail fits in 0.25, so the clip never shows part of a line. */
    UI_InitFrame(&hud.msg_box, FT_FRAME);
    snprintf(hud.msg_box.Name, sizeof(hud.msg_box.Name), "OpenWarcraftMessageBox");
    UI_SetParent(&hud.msg_box, &hud.msg_root);
    UI_SetSize(&hud.msg_box, 0.5f, (float)(uint32_t)(0.25f / line) * line);
    UI_SetPoint(&hud.msg_box, FRAMEPOINT_BOTTOM, &hud.msg_root, FRAMEPOINT_BOTTOM, -0.098125f, 0.18f + 0.05f + 0.0005f);
    hud.msg_box.ui_flags |= UIFLAG_CLIP_CHILDREN;
    /* One message: one line high, grown by the client to its wrapped lines (UIFLAG_SIZE_TO_CONTENT). */
    UI_InitFrame(&hud.msg_text, FT_TEXT);
    snprintf(hud.msg_text.Name, sizeof(hud.msg_text.Name), "OpenWarcraftMessageText");
    UI_SetParent(&hud.msg_text, &hud.msg_box);
    UI_SetSize(&hud.msg_text, 0.5f, line);
    UI_SetPoint(&hud.msg_text, FRAMEPOINT_BOTTOM, &hud.msg_box, FRAMEPOINT_BOTTOM, 0.0f, 0.0f);
    hud.msg_text.ui_flags |= UIFLAG_SIZE_TO_CONTENT;
    hud.msg_text.Font.Size = line;
    hud.msg_text.Font.LineHeight = line;
    /* FDF font sizes become font indices at size * 1000 (stb_fdf.h), so 0.015 is size 15. */
    font = Theme_String("MessageFont", "Fonts\\FRIZQT__.TTF");
    hud.msg_text.Font.Index = GI_FontIndex(&gi, font, (uint32_t)(line * 1000.0f + 0.5f));
    hud.msg_text.Font.Justification.Horizontal = FONT_JUSTIFYLEFT;
    hud.msg_text.Font.Justification.Vertical = FONT_JUSTIFYTOP;
    hud.msg_text.Font.Color = COLOR32_WHITE;
    hud.msg_text.Font.ShadowColor = MAKE(color32_t, 0, 0, 0, 255);
    hud.msg_text.Font.ShadowOffset = MAKE(vec2_t, 0.001f, -0.001f);
}

/* The box for this player's messages: retail's stock point, its BOTTOM moved toward (0.8, 0.452) by the newest
 * message's JASS x,y (clamped at 0 only, as retail does). */
FRAMEDEF UI_MessageBox(vec2_t const *pos) {
    FRAMEDEF box = hud.msg_box;
    float const x = UI_BASE_WIDTH / 2 + hud.msg_box.Points.x[FPP_MID].offset, y = hud.msg_box.Points.y[FPP_MAX].offset;
    vec2_t const v = pos ? MAKE(vec2_t, MAX(pos->x, 0.0f), MAX(pos->y, 0.0f)) : MAKE(vec2_t, 0.0f, 0.0f);
    float const dx = x + (UI_BASE_WIDTH - x) * v.x - UI_BASE_WIDTH / 2, dy = y + (0.452f - y) * v.y;

    UI_SetPoint(&box, FRAMEPOINT_BOTTOM, &hud.msg_root, FRAMEPOINT_BOTTOM, dx, dy);
    return box;
}

/* Opacity of a message line now: opaque until its end, then a linear fade over retail's 3 s; 0 once faded. */
static uint8_t MessageAlpha(messageLine_t const *line) {
    int32_t const past = (int32_t)(G_Time() - line->end_time); /* signed: a pause can move an end before time 0 */

    if (line->end_time == WC3_MESSAGE_PERMANENT || past < 0) return 255;
    if (past >= WC3_MESSAGE_FADE_MS) return 0;
    return (uint8_t)((WC3_MESSAGE_FADE_MS - past) * 255 / WC3_MESSAGE_FADE_MS);
}

static bool HasTransmission(gameClient_t *client) {
    player_t *ps;

    if (!client) return false;
    ps = &client->ps;
    return ps->cinematic_portrait ||
           (ps->texts[PLAYERTEXT_SPEAKER] && ps->texts[PLAYERTEXT_SPEAKER][0]) ||
           (ps->texts[PLAYERTEXT_DIALOGUE] && ps->texts[PLAYERTEXT_DIALOGUE][0]);
}

/* Take the running scene away: its speaker, line, portrait and both deadlines. A gameplay scene's subtitle is a game
 * text and stays. The scene's own end, EndCinematicScene and a change of the interface come through here. */
void UI_EndTransmission(gameClient_t *client) {
    G_SetPlayerText(client, PLAYERTEXT_SPEAKER, "");
    G_SetPlayerText(client, PLAYERTEXT_DIALOGUE, "");
    client->ps.cinematic_portrait = 0;
    client->ps.stats[UI_PLAYERSTAT_CINEMATIC_PORTRAIT_MODEL] = 0;
    client->ps.stats[UI_PLAYERSTAT_CINEMATIC_PORTRAIT_COLOR] = 0;
    client->cinematic_end_time = client->cinematic_voice_end_time = 0;
}

static bool TransmissionTalking(gameClient_t *client) {
    return client && client->cinematic_voice_end_time &&
           G_Time() < client->cinematic_voice_end_time;
}

static cstring_t TransmissionAnimation(gameClient_t *client) {
    return TransmissionTalking(client) ? G_SpokenAnimation("Portrait Talk", G_SpokenScriptSound()) : "Portrait";
}

/* One message frame of the box: text and fade alpha, its BOTTOM on the box's bottom (the newest) or on the TOP of
 * the next newer message, so the client stacks them by their wrapped heights. */
static FRAMEDEF MessageFrame(FRAMEDEF const *box, FRAMEDEF const *newer, cstring_t text, uint8_t alpha) {
    FRAMEDEF frame = hud.msg_text;

    frame.Parent = (FRAMEDEF *)box;
    frame.Text = (string_t)text;
    frame.TextLength = strlen(text);
    frame.Font.Color.a = alpha;
    UI_SetPoint(&frame, FRAMEPOINT_BOTTOM, newer ? newer : box, newer ? FRAMEPOINT_TOP : FRAMEPOINT_BOTTOM, 0, 0);
    return frame;
}

void WriteStoredMessageLayer(edict_t *ent) {
    FRAMEDEF box, frames[WC3_MESSAGE_LINES];

    if (!ent || !ent->client || !hud.msg_text.Name[0]) return;
    playerMessage_t const *msg = &ent->client->message;
    UI_WriteStart(LAYER_MESSAGE);
    if (msg->lines[0].inuse) {
        box = UI_MessageBox(&msg->position);
        UI_WriteFrame(&hud.msg_root);
        UI_WriteFrame(&box);
        /* Newest first: each older message anchors to a frame already written. */
        for (uint32_t i = 0; i < WC3_MESSAGE_LINES && msg->lines[i].inuse; i++) {
            frames[i] = MessageFrame(&box, i ? frames + i - 1 : NULL, msg->lines[i].text, msg->lines[i].alpha);
            UI_WriteFrame(frames + i);
        }
    }
    /* Typed chat waits for the interface in 1.29.2; we drew it over the letterbox (#2108). */
    if (ent->client->ps.client_ui_state != CLIENT_UI_CINEMATIC) UI_WriteChatLines(ent->client);
    UI_WriteEnd(ent);
}

static void WriteGameplayTransmissionPortrait(edict_t *ent) {
    gameClient_t *client;
    uiFrame_t frame;

    if (!ent || !ent->client) return;
    client = ent->client;

    UI_WriteStart(LAYER_PORTRAIT);
    UI_WriteModernPortraitBacking(client);
    if (client->ps.cinematic_portrait) {
        memset(&frame, 0, sizeof(frame));
        frame.flags.type = FT_PORTRAIT;
        frame.color = COLOR32_WHITE;
        frame.tex.index = client->ps.stats[UI_PLAYERSTAT_CINEMATIC_PORTRAIT_MODEL];
        frame.stat = client->ps.stats[UI_PLAYERSTAT_CINEMATIC_PORTRAIT_COLOR];
        frame.text = TransmissionAnimation(client);
        UI_SetFrameRect(&frame, WC3_HUD_PORTRAIT_X, WC3_HUD_PORTRAIT_Y,
                        WC3_HUD_PORTRAIT_WIDTH, WC3_HUD_PORTRAIT_HEIGHT);
        UI_WriteProxyFrame(&frame, NULL, 0);
    }
    UI_WriteEnd(ent);
}

/* The active transmission's speaker and line as one game text. */
static void format_gameplay_transmission_message(gameClient_t *client, string_t message, size_t size) {
    cstring_t speaker, dialogue;

    if (!message || !size) return;
    message[0] = '\0';
    if (!client) return;
    speaker = client->ps.texts[PLAYERTEXT_SPEAKER];
    dialogue = client->ps.texts[PLAYERTEXT_DIALOGUE];

    if (speaker && *speaker && dialogue && *dialogue) {
        snprintf(message, size, "|cffffcc00%s:|r %s", speaker, dialogue);
    } else if (speaker && *speaker) {
        snprintf(message, size, "|cffffcc00%s|r", speaker);
    } else if (dialogue && *dialogue) {
        snprintf(message, size, "%s", dialogue);
    }
}

void UI_ForceSubtitles(uint32_t player, bool force) {
    if (player < MAX_CLIENTS) hud.subtitles[player].forced = force;
}

void UI_ClearLayer(edict_t *ent, uint32_t layer) {
    if (!ent) return;
    UI_WriteStart(layer);
    UI_WriteEnd(ent);
}

void UI_InvalidateDialoguePresentation(edict_t *ent) {
    if (ent && ent->client) ent->client->presentation_dirty = true;
}

void UI_WriteDialoguePresentation(edict_t *ent) {
    gameClient_t *client;

    if (!ent || !ent->client) return;
    client = ent->client;

    /* G_LoadMap normally binds both roots. Keep presentation APIs usable before
     * map load, matching the former per-panel lazy loaders. */
    if (!hud.cinematic.CinematicPanel) UI_LoadHudCinematic();
    if (!hud.msg_text.Name[0]) UI_LoadHudMessage();

    /* svc_layout is a server->client write and is not valid until ClientBegin
     * has completed.  JASS-facing state mutations retain presentation_dirty,
     * so skipping this transport write does not discard presentation state. */
    if (!client->connected) return;

    if (client->ps.client_ui_state == CLIENT_UI_CINEMATIC) {
        UI_WriteCinematicLayer(ent);
        /* 1.29.2 keeps DisplayText* / DisplayTimedText* visible during ShowInterface(false)
         * alongside CinematicPanel (#2771); returning early left LAYER_MESSAGE stale and hidden. */
        WriteStoredMessageLayer(ent);
        return;
    }
    if (client->ps.client_ui_state != CLIENT_UI_GAME) return;

    if (HasTransmission(client)) {
        WriteGameplayTransmissionPortrait(ent);
    } else {
        UI_WriteSelectedPortraitLayer(ent);
    }
    WriteStoredMessageLayer(ent);
}

static uint32_t UI_GameHiddenLayers(gameClient_t const *client) {
    return (1u << LAYER_CINEMATIC) | (client->console_hidden ? WC3_CONSOLE_UIFLAGS : 0) | UI_ScriptConsole(client)->layers;
}

void UI_RefreshHiddenLayers(gameClient_t *client) {
    if (client->ps.client_ui_state != CLIENT_UI_CINEMATIC) client->ps.uiflags = UI_GameHiddenLayers(client);
}

void UI_HideConsole(gameClient_t *client, bool hide) {
    if (client->console_hidden == hide) return;
    client->console_hidden = hide;
    UI_RefreshHiddenLayers(client);
}

void UI_ShowInterface(edict_t *ent, bool flag, float duration) {
    uint32_t slot, player_num;
    (void)duration;
    if (!ent || !ent->client) return;
    /* 1.29.2 ends the running scene when the interface goes or comes, and leaves it when it already was so (#2108).
     * Ours went on in the other presentation, so a portrait outlived the cinematic it belonged to. */
    if ((ent->client->ps.client_ui_state == CLIENT_UI_CINEMATIC) == flag) UI_EndTransmission(ent->client);
    ent->client->ps.client_ui_state = flag ? CLIENT_UI_GAME : CLIENT_UI_CINEMATIC;
    /* Previously hid every layer except LAYER_CINEMATIC; 1.29.2 keeps messages and timer dialogs visible under
     * ShowInterface(false) while hiding gameplay HUD chrome and the boards (#2771). A repeated call hides a
     * leaderboard the script has displayed since. */
    ent->client->ps.uiflags = flag ? UI_GameHiddenLayers(ent->client) : WC3_CINEMATIC_HIDDEN_UIFLAGS;
    slot = (uint32_t)(ent->client - game.clients);
    player_num = ent->client->ps.number;
    if (slot < MAX_CLIENTS) {
        level.multiboard_dirty_clients |= 1u << slot;
        level.leaderboard_dirty_clients |= 1u << slot;
    }
    if (player_num < MAX_CLIENTS) level.timer_dialog_dirty_clients |= 1u << player_num;
    UI_InvalidateDialoguePresentation(ent);
}

void UI_ShowGameInterface(edict_t *ent) {
    UI_WriteDialoguePresentation(ent);
    if (ent && ent->client && ent->client->connected)
        ent->client->presentation_dirty = false;
}

static void UI_ShowTextInternal(edict_t *ent, vec2_t const *pos, cstring_t text, float duration,
                                bool record_in_log) {
    gameClient_t *client;
    cstring_t resolved, message;

    if (!ent || !ent->client) return;
    /* G_LoadMap eagerly binds the HUD, but JASS tests and startup callbacks can
     * reach this API before a map exists; preserve the old lazy-init contract. */
    if (!hud.msg_text.Name[0]) UI_LoadHudMessage();
    if (!hud.msg_text.Name[0]) return;
    client = ent->client;
    resolved = UI_LevelStringSafe(text);
    message = UI_FormatMessageText(resolved);

    /* The new message joins the stack at the bottom and pushes the older ones up; it used to replace them, so
     * "X has been defeated!" vanished as soon as the next line ("Game Victory in 60 seconds!") arrived. Duration 0
     * stays until cleared and a negative one fades at once, as on retail; 0 used to clear every message. */
    memmove(&client->message.lines[1], &client->message.lines[0], sizeof(messageLine_t) * (WC3_MESSAGE_LINES - 1));
    client->message.position = pos ? *pos : MAKE(vec2_t, 0.0f, 0.0f);
    client->message.lines[0] = MAKE(messageLine_t, .inuse = true, .end_time = G_Time());
    if (duration == 0.0f)
        client->message.lines[0].end_time = WC3_MESSAGE_PERMANENT;
    else if (duration > 0.0f)
        client->message.lines[0].end_time += (uint32_t)(duration * 1000.0f);
    client->message.lines[0].alpha = MessageAlpha(&client->message.lines[0]);
    snprintf(client->message.lines[0].text, sizeof(client->message.lines[0].text), "%s", message);
    if (record_in_log) UI_MessageLogAppend(ent, client->message.lines[0].text);

    UI_InvalidateDialoguePresentation(ent);
}

void UI_ShowText(edict_t *ent, vec2_t const *pos, cstring_t text, float duration) {
    /* 1.29.2 shows map initialization text on screen but leaves it out of the single-player Log. */
    bool const transient = G_RunningMapMain() && G_IsSinglePlayer();
    UI_ShowTextInternal(ent, pos, text, duration, !transient);
}

void UI_ShowTransientText(edict_t *ent, vec2_t const *pos, cstring_t text, float duration) {
    UI_ShowTextInternal(ent, pos, text, duration, false);
}

/* 1.29.2 gives a gameplay scene's subtitle to the game texts when the scene starts: under a blank line, for the
 * scene's duration and their fade. From there later texts push it up, ClearTextMessages takes it and the scene's end
 * leaves it (#2108). It used to be drawn from the running scene, always lowest, so it went at once with the scene and
 * the older texts dropped a line. The viewer's choice counts at the start only; a hidden line still enters the Log. */
void UI_ShowTransmissionText(edict_t *ent, float duration) {
    char message[1200] = "\n";

    if (!ent || !ent->client) return;
    uint32_t const player = ent->client->ps.number;
    format_gameplay_transmission_message(ent->client, message + 1, sizeof(message) - 1);
    if (!message[1]) return;
    UI_MessageLogAppend(ent, UI_FormatMessageText(message + 1));
    if (player < MAX_CLIENTS && hud.subtitles[player].hidden && !hud.subtitles[player].forced) return;
    UI_ShowTextInternal(ent, NULL, message, duration, false);
}

/* DisplayTextToPlayer's duration: StringLength(message) * 0.1 + 3.0 seconds of the resolved text. */
float UI_MessageDuration(cstring_t text) {
    return (float)strlen(UI_LevelStringSafe(text)) * WC3_MESSAGE_SECONDS_PER_CHAR + WC3_MESSAGE_BASE_DURATION;
}

/* Fade the messages past their duration; true when an alpha changed, so the layer is written again. A faded
 * message keeps its place as an invisible spacer, as retail's empty slot does, until newer ones push it out. */
static bool FadeGameMessages(gameClient_t *client) {
    bool changed = false;

    FOR_LOOP(i, WC3_MESSAGE_LINES) {
        messageLine_t *line = &client->message.lines[i];
        uint8_t const alpha = line->inuse ? MessageAlpha(line) : 0;

        changed |= alpha != line->alpha;
        line->alpha = alpha;
    }
    return changed;
}

bool UI_FadeTextMessages(gameClient_t *client) {
    bool const changed = FadeGameMessages(client);
    return UI_UpdateChatLines(client, 0) || changed;
}

static bool TransmissionDeadlineExpired(uint32_t *deadline, uint32_t now, uint32_t paused_ms) {
    if (!*deadline) return false;
    /* Check how much is left before subtracting: a pause can expire a scene while game time is still near zero. */
    if (*deadline <= now || *deadline - now <= paused_ms) {
        *deadline = 0;
        return true;
    }
    *deadline -= paused_ms;
    return false;
}

bool UI_UpdateTransmissionLifetime(gameClient_t *client, uint32_t paused_ms) {
    uint32_t const now = G_Time();
    if (!TransmissionDeadlineExpired(&client->cinematic_end_time, now, paused_ms))
        return TransmissionDeadlineExpired(&client->cinematic_voice_end_time, now, paused_ms);

    UI_EndTransmission(client);
    return true;
}

/* `msec` of a pause off every showing message's remaining time, then the fade: the game clock stands still while
 * paused, so a message's end moves back instead (G_PausedFrame). Early in a game the end may go before time 0,
 * which MessageAlpha reads by wrap-around; a faded line stops moving, so its end never wraps far. True when an alpha
 * changed. */
bool UI_AgeTextMessages(gameClient_t *client, uint32_t msec) {
    FOR_LOOP(i, WC3_MESSAGE_LINES) {
        messageLine_t *line = &client->message.lines[i];

        if (!line->inuse || !line->alpha || line->end_time == WC3_MESSAGE_PERMANENT) continue;
        line->end_time -= msec;
        if (line->end_time == WC3_MESSAGE_PERMANENT) line->end_time--; /* one ms early, never read as permanent */
    }
    bool const changed = FadeGameMessages(client);
    bool const chat_changed = UI_UpdateChatLines(client, msec);
    bool const dialog_pause = level.modal_paused && (client->modal_flags & WC3_MODAL_DIALOG);
    bool const transmission_changed = client->ps.client_ui_state == CLIENT_UI_GAME &&
        (dialog_pause || level.script_paused) && UI_UpdateTransmissionLifetime(client, msec);
    return changed || chat_changed || transmission_changed;
}

void UI_ClearTextMessages(edict_t *ent) {
    gameClient_t *client;

    if (!ent || !ent->client) return;
    client = ent->client;
    memset(&client->message, 0, sizeof(client->message));
    UI_InvalidateDialoguePresentation(ent);
}

/* A co-op guest's refused skip (player/g_cinematic_skip.c, #2137): one centred line in the message font just above
 * the bottom letterbox (CinematicPanel.fdf's 0.14-high CinematicBottomBorder). Retail has no co-op campaign, so no
 * FDF frame for it. Cinematic mode hides every layer but this one, so the hint is written here, to the guest's view. */
static void WriteCinematicSkipHint(cstring_t hint) {
    FRAMEDEF frame;

    if (!hint) return;
    if (!hud.msg_text.Name[0]) UI_LoadHudMessage();
    frame = hud.msg_text;
    snprintf(frame.Name, sizeof(frame.Name), "OpenWarcraftCinematicSkipHint");
    frame.Parent = hud.cinematic.CinematicPanel;
    frame.Text = (string_t)hint;
    frame.TextLength = strlen(hint);
    frame.Font.Justification.Horizontal = FONT_JUSTIFYCENTER;
    UI_SetPoint(&frame, FRAMEPOINT_BOTTOM, hud.cinematic.CinematicPanel, FRAMEPOINT_BOTTOM, 0.0f, 0.145f);
    UI_WriteFrame(&frame);
}

void UI_WriteCinematicLayer(edict_t *ent) {
    gameClient_t *client;
    gameClient_t *previous_client;
    player_t *ps;

    if (!ent || !ent->client) return;
    client = ent->client;
    ps = &client->ps;

    if (!hud.cinematic.CinematicPanel) {
        /* A pre-map presentation has no authored cinematic root; clear the
         * client layer so the state transition still reaches the network. */
        UI_ClearLayer(ent, LAYER_CINEMATIC);
        return;
    }

    bool has_portrait = ps->cinematic_portrait != 0 && G_PlayerPortraits(client); /* Options */
    bool has_speaker = ps->texts[PLAYERTEXT_SPEAKER] && ps->texts[PLAYERTEXT_SPEAKER][0];
    bool has_dialogue = ps->texts[PLAYERTEXT_DIALOGUE] && ps->texts[PLAYERTEXT_DIALOGUE][0];
    bool has_scene = has_portrait || has_speaker || has_dialogue;

    /* Hide the whole scene panel only when there's nothing to show. */
    UI_SetHidden(hud.cinematic.CinematicScenePanel, !has_scene);
    /* Hide portrait and text sub-frames before UI_SetCinematicLook so it can re-anchor
     * dialogue text when the speaker frame is hidden. */
    UI_SetHidden(hud.cinematic.CinematicPortraitBackground, !has_portrait);
    UI_SetHidden(hud.cinematic.CinematicPortrait, !has_portrait);
    UI_SetHidden(hud.cinematic.CinematicSpeakerText, !has_speaker);
    UI_SetHidden(hud.cinematic.CinematicDialogueText, !has_dialogue);
    UI_SetCinematicLook(&hud.cinematic, UI_ModernArt(), has_scene, has_portrait);

    if (has_portrait) {
        /* FT_PORTRAIT serialization reads Portrait.model; Texture.Image left the transmitted model at zero. */
        UI_SetPortraitFrameModel(hud.cinematic.CinematicPortrait,
                                 ps->stats[UI_PLAYERSTAT_CINEMATIC_PORTRAIT_MODEL]);
        hud.cinematic.CinematicPortrait->Stat = ps->stats[UI_PLAYERSTAT_CINEMATIC_PORTRAIT_COLOR];
        hud.cinematic.CinematicPortrait->Text = (string_t)TransmissionAnimation(client);
    }

    if (has_speaker) {
        UI_SetText(hud.cinematic.CinematicSpeakerText, "%s", ps->texts[PLAYERTEXT_SPEAKER]);
        hud.cinematic.CinematicSpeakerText->Font.Color = MAKE(color32_t, 252, 211, 18, 255);
    }

    if (has_dialogue) {
        hud.cinematic.CinematicDialogueText->Stat = MAX_STATS + PLAYERTEXT_DIALOGUE;
        hud.cinematic.CinematicDialogueText->Font.Color = COLOR32_WHITE;
    }

    previous_client = ui_current_client;
    UI_SetCurrentClient(client);
    UI_WriteStart(LAYER_CINEMATIC);
    UI_WriteFrameWithChildren(hud.cinematic.CinematicPanel, NULL);
    WriteCinematicSkipHint(G_CinematicSkipHint(client));
    UI_WriteEnd(ent);
    UI_SetCurrentClient(previous_client);
}
