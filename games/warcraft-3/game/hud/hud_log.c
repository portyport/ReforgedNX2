/*
 * hud_log.c — Single-player Warcraft III Message Log dialog.
 *
 * DisplayText* presentation remains transient in hud_cinematic.c.  This file
 * owns the separate bounded history shown by the stock LogDialog.fdf frames.
 */

#include "hud_local.h"
#include "hud_window_state.h"

void UI_LoadHudLog(void) {
    if (hud.log.LogDialog) return;
    if (!LogDialog_Load(&hud.log)) return;
    /* LogDialog.fdf gives no anchor; 1.29.2 lifts the Log 0.0485 above the screen's centre, just under the top bar.
     * It sat centred, about 50 px lower at 800x600, until measured (#815). */
    UI_CenterFrame(hud.log.LogDialog);
    UI_SetPoint(hud.log.LogDialog, FRAMEPOINT_CENTER, NULL, FRAMEPOINT_CENTER, 0.0f, 0.0485f);
    UI_SetOnClick(hud.log.LogOkButton, UI_WINDOW_CLOSE_NOTIFY_ACTION);
    UI_SetWindowKey(hud.log.LogDialog, HUD_KEY_F12, UI_WINDOW_CLOSE_NOTIFY_ACTION);
}

void UI_MessageLogAppend(edict_t *ent, cstring_t text) {
    gameClient_t *client;
    uint32_t index;

    if (!ent || !(client = ent->client) || !text || !*text) return;

    if (client->message_log.count < WC3_MESSAGE_LOG_MAX_ENTRIES) {
        index = (client->message_log.first + client->message_log.count) % WC3_MESSAGE_LOG_MAX_ENTRIES;
        client->message_log.count++;
    } else {
        index = client->message_log.first;
        client->message_log.first = (client->message_log.first + 1) % WC3_MESSAGE_LOG_MAX_ENTRIES;
    }
    snprintf(client->message_log.entries[index], WC3_MESSAGE_LOG_ENTRY_SIZE, "%s", text);
}

/* The log oldest first, an entry a line, for the Log and the Messaging dialog's history alike. The Log put a blank
 * line between entries until 1.29.2 was measured without one (#814). */
cstring_t UI_MessageLogText(gameClient_t const *client) {
    size_t used = 0;

    hud.log_text[0] = '\0';
    if (!client) return hud.log_text;

    for (uint32_t i = 0; i < client->message_log.count; i++) {
        uint32_t index = (client->message_log.first + i) % WC3_MESSAGE_LOG_MAX_ENTRIES;
        int written = snprintf(hud.log_text + used, sizeof(hud.log_text) - used,
                               "%s%s", i ? "|n" : "", client->message_log.entries[index]);
        if (written < 0) break;
        if ((size_t)written >= sizeof(hud.log_text) - used) {
            used = sizeof(hud.log_text) - 1;
            break;
        }
        used += (size_t)written;
    }
    hud.log_text[used] = '\0';
    return hud.log_text;
}

static void UI_WriteLogWindow(edict_t *ent) {
    gameClient_t *client;

    if (!ent || !(client = ent->client) || !client->connected) return;
    UI_SetCurrentClient(client);
    if (!hud.log.LogDialog) {
        UI_SetCurrentClient(NULL);
        return;
    }

    UI_SetTextPointer(hud.log.LogArea, UI_MessageLogText(client));
    UI_SetOnClick(hud.log.LogOkButton, UI_WINDOW_CLOSE_NOTIFY_ACTION);
    UI_WriteWindow(ent, hud.log.LogDialog, &MAKE(uiWindowDef_t,
        .id = BZ_WC3_WINDOW_LOG, .class_id = BZ_WC3_WINDOW_LOG,
        .flags = UI_WINDOW_MOVABLE | UI_WINDOW_MODAL | UI_WINDOW_UNIQUE));
    UI_SetCurrentClient(NULL);
}

void UI_ShowLog(edict_t *ent) {
    if (!ent || !ent->client) return;
    UI_WriteLogWindow(ent);
}
