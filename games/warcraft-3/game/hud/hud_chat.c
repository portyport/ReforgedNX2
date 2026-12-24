/*
 * hud_chat.c — a multiplayer game's Messaging dialog (F12, the Chat button), 1.29.2's ChatDialog.fdf
 * (docs/games/warcraft-3/chat.md, issue #571).
 *
 * A radio button per chat target, Enter's checked, each running chatto. The Send to Player popup lists the other
 * humans who play and runs `chatto player N` (a command popup: each row's player number follows a tab), and its radio
 * button names the player the popup shows. The history is the player's message log, a line each; OK closes. chatto
 * authors the dialog again with UI_WINDOW_REFRESH, which a client without it open drops. An observer's dialog takes
 * only the observers. A single-player game's F12 stays the Message Log (hud_log.c).
 */

#include "hud_local.h"
#include "hud_window_state.h"

/* Load ChatDialog.fdf once per map (UI_LoadHud zeroes hud); a missing frame leaves the dialog unbound. */
static bool ChatEnsureLoaded(void) {
    if (hud.chat.ChatDialog) return true;
    if (!ChatDialog_Load(&hud.chat)) {
        fprintf(stderr, "WC3 chat: UI\\FrameDef\\UI\\ChatDialog.fdf did not bind; no Messaging dialog\n");
        memset(&hud.chat, 0, sizeof(hud.chat));
        return false;
    }
    UI_CenterFrame(hud.chat.ChatDialog);
    return true;
}

/* One radio button: checked when it is Enter's target, running `command` when it may be picked, disabled when not. */
static void ChatRadio(frameDef_t *radio, bool checked, cstring_t command) {
    radio->CheckBox.Checked = checked;
    UI_SetEnabled(radio, *command != '\0');
    UI_SetOnClick(radio, "%s", command);
}

/* The Send to Player popup: the other humans who play, each row "name<TAB>number"; its title the shown player. */
static void ChatPlayerPopup(chatChoices_t const *c) {
    frameDef_t *popup = hud.chat.ChatPlayerMenu, *menu = UI_PopupMenuFrame(popup);
    frameDef_t *title = UI_PopupTitleTextFrame(popup);
    edict_t *shown = c->count ? G_GetPlayerEntityByNumber(c->shown) : NULL;
    UINAME row;
    UI_MenuClearItems(menu);
    FOR_LOOP(i, c->count) {
        edict_t *player = G_GetPlayerEntityByNumber(c->players[i]);
        snprintf(row, sizeof(row), "%s\t%u", player && player->client ? player->client->ps.name : "", c->players[i]);
        UI_MenuAddItem(menu, row, (int32_t)c->players[i]);
    }
    UI_PlacePopupParts(popup, (float)MAX(c->count, 1u) * menu->Menu.Item.Height + menu->Menu.Border * 2.0f);
    if (title) UI_SetText(title, "%s", shown && shown->client && shown->client->ps.name ? shown->client->ps.name : "");
    UI_SetEnabled(popup, c->count > 0);
    UI_SetOnClick(popup, "%s", c->count ? UI_WINDOW_COMMAND_POPUP_PREFIX "chatto player" : "");
}

void UI_WriteChatDialog(edict_t *ent, bool refresh) {
    gameClient_t *client = ent ? ent->client : NULL;
    chatChoices_t c;
    char commands[CHAT_TO_COUNT][32] = { { 0 } };

    if (!client || !client->connected || G_IsSinglePlayer()) return;
    UI_SetCurrentClient(client);
    if (!ChatEnsureLoaded()) { UI_SetCurrentClient(NULL); return; }
    G_ChatChoices(client, &c);
    frameDef_t *const radios[CHAT_TO_COUNT] = {
        [CHAT_TO_ALL] = hud.chat.ChatEveryoneRadioButton,
        [CHAT_TO_ALLIES] = hud.chat.ChatAlliesRadioButton,
        [CHAT_TO_OBSERVERS] = hud.chat.ChatObserversRadioButton,
        [CHAT_TO_PLAYER] = hud.chat.ChatPlayerRadioButton,
    };
    FOR_LOOP(to, CHAT_TO_COUNT)
        if (to != CHAT_TO_PLAYER && (!c.watches || to == CHAT_TO_OBSERVERS))
            snprintf(commands[to], sizeof(*commands), "chatto %s", G_ChatToName(to));
    if (c.count) snprintf(commands[CHAT_TO_PLAYER], sizeof(*commands), "chatto player %u", c.shown);
    FOR_LOOP(to, CHAT_TO_COUNT) if (radios[to]) ChatRadio(radios[to], c.to == to, commands[to]);
    ChatPlayerPopup(&c);
    UI_SetTextPointer(hud.chat.ChatHistoryDisplay, UI_MessageLogText(client));
    UI_SetOnClick(hud.chat.ChatAcceptButton, UI_WINDOW_CLOSE_NOTIFY_ACTION);
    /* TODO: measured in the single-player Log, which F12 closes; Messaging needs a multiplayer game in 1.29.2. */
    UI_SetWindowKey(hud.chat.ChatDialog, HUD_KEY_F12, UI_WINDOW_CLOSE_NOTIFY_ACTION);
    UI_WriteWindow(ent, hud.chat.ChatDialog, &MAKE(uiWindowDef_t, .id = BZ_WC3_WINDOW_CHAT,
        .class_id = BZ_WC3_WINDOW_CHAT,
        .flags = UI_WINDOW_MOVABLE | UI_WINDOW_MODAL | UI_WINDOW_UNIQUE | UI_WINDOW_NO_PAUSE |
                 (refresh ? UI_WINDOW_REFRESH : 0)));
    UI_SetCurrentClient(NULL);
}
