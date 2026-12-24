#include "hud_local.h"
#include "chat_lines.h"

#define WC3_CHAT_LINES 32
#define WC3_CHAT_HOLD_MS 10000
#define WC3_CHAT_FADE_MS 3000
#define WC3_CHAT_LEFT 0.00625f
#define WC3_CHAT_BOTTOM 0.21f

typedef struct {
    uint32_t fade_start;
    uint8_t alpha;
    char text[1024];
} chatLine_t;

typedef struct {
    uint32_t count;
    chatLine_t lines[WC3_CHAT_LINES];
} chatLines_t;

/* Chat is live HUD state. The saved chat target, history and script messages have their own records. */
static chatLines_t chat_lines[MAX_CLIENTS];

void UI_ClearChatLines(gameClient_t const *client) {
    if (client->ps.number < MAX_CLIENTS) chat_lines[client->ps.number].count = 0;
}

void UI_ResetChatLines(void) {
    memset(chat_lines, 0, sizeof(chat_lines));
}

void UI_ShowChatLine(edict_t *ent, cstring_t text, bool record_in_log) {
    if (!ent || !ent->client || ent->client->ps.number >= MAX_CLIENTS) return;
    chatLines_t *stack = chat_lines + ent->client->ps.number;
    uint32_t const moved = MIN(stack->count, WC3_CHAT_LINES - 1);
    memmove(stack->lines + 1, stack->lines, moved * sizeof(*stack->lines));
    stack->count = moved + 1;

    chatLine_t *line = stack->lines;
    line->fade_start = G_Time() + WC3_CHAT_HOLD_MS;
    line->alpha = UINT8_MAX;
    snprintf(line->text, sizeof(line->text), "%s", UI_FormatMessageText(UI_LevelStringSafe(text)));
    if (record_in_log) UI_MessageLogAppend(ent, line->text);
    UI_InvalidateDialoguePresentation(ent);
}

bool UI_UpdateChatLines(gameClient_t const *client, uint32_t paused_ms) {
    if (client->ps.number >= MAX_CLIENTS) return false;
    chatLines_t *stack = chat_lines + client->ps.number;
    bool changed = false;

    FOR_LOOP(i, stack->count) {
        chatLine_t *line = stack->lines + i;
        line->fade_start -= paused_ms;
        int32_t const past = (int32_t)(G_Time() - line->fade_start);
        /* Chat has one lifetime for every line, so the first expired line and all older lines are gone. */
        if (past >= WC3_CHAT_FADE_MS) {
            stack->count = i;
            return true;
        }
        uint8_t const alpha = past <= 0 ? UINT8_MAX : (WC3_CHAT_FADE_MS - past) * UINT8_MAX / WC3_CHAT_FADE_MS;
        changed |= line->alpha != alpha;
        line->alpha = alpha;
    }
    return changed;
}

void UI_WriteChatLines(gameClient_t const *client) {
    if (client->ps.number >= MAX_CLIENTS) return;
    chatLines_t const *stack = chat_lines + client->ps.number;
    if (!stack->count) return;
    cstring_t const height = Stb_IniCacheFind(&game.config.misc, "Misc", "WorldFrameChatMessage");
    float const configured = height ? (float)atof(height) : 0;
    float const line_height = configured > 0 ? configured : 0.013f;
    /* A fixed width wrapped early on wide screens. Retail starts at the viewport but ends near the HUD edge. */
    uiFrame_t box = { .flags.type = FT_FRAME, .parent = UI_EnsureWideRoot() };
    box.flagsvalue |= UIFLAG_CLIP_CHILDREN;
    box.size.height = UI_BASE_HEIGHT - WC3_CHAT_BOTTOM;
    UI_SetFramePoint(&box.points.x[FPP_MIN], FPP_MIN, UI_PARENT, WC3_CHAT_LEFT, false);
    UI_SetFramePoint(&box.points.x[FPP_MAX], FPP_MID, UI_PARENT, 0.375f, false);
    UI_SetFramePoint(&box.points.y[FPP_MAX], FPP_MAX, UI_PARENT, -WC3_CHAT_BOTTOM, true);
    UI_WriteProxyFrame(&box, NULL, 0);

    uiLabel_t label = {
        .textalignx = FONT_JUSTIFYLEFT,
        .textaligny = FONT_JUSTIFYTOP,
        .font = GI_FontIndex(&gi, Theme_String("MessageFont", "Fonts\\FRIZQT__.TTF"),
                             (uint32_t)(line_height * 1000.0f + 0.5f)),
        .lineheight = (uint16_t)(line_height * UI_FRAMEPOINT_SCALE),
        .shadowx = (int16_t)(hud.msg_text.Font.ShadowOffset.x * UI_FRAMEPOINT_SCALE),
        .shadowy = (int16_t)(hud.msg_text.Font.ShadowOffset.y * UI_FRAMEPOINT_SCALE),
        .shadow = hud.msg_text.Font.ShadowColor,
    };

    uint32_t previous = UI_PARENT;
    FOR_LOOP(i, stack->count) {
        chatLine_t const *line = stack->lines + i;
        if (!line->alpha) break;
        uiFrame_t frame = {
            .flags.type = FT_TEXT,
            .parent = box.number,
            .size.height = line_height,
            .color = { 255, 255, 255, line->alpha },
            .text = line->text,
            .textLength = strlen(line->text),
        };
        frame.flagsvalue |= UIFLAG_SIZE_TO_CONTENT;
        UI_SetFramePoint(&frame.points.x[FPP_MIN], FPP_MIN, UI_PARENT, 0, false);
        UI_SetFramePoint(&frame.points.x[FPP_MAX], FPP_MAX, UI_PARENT, 0, false);
        UI_SetFramePoint(&frame.points.y[FPP_MAX], i ? FPP_MIN : FPP_MAX, previous, 0, true);
        UI_WriteProxyFrame(&frame, &label, sizeof(label));
        previous = frame.number;
    }
}

#ifdef BZ_TESTS
cstring_t UI_TestChatLine(gameClient_t const *client, uint32_t age) {
    if (client->ps.number >= MAX_CLIENTS || age >= chat_lines[client->ps.number].count) return "";
    return chat_lines[client->ps.number].lines[age].text;
}
#endif
