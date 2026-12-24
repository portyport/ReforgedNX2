/*
 * hud_save_replay.c - the score screen's Save Replay panel and its Yes/No box (issue #843), as 1.29.2 showed them
 * (docs/architecture/replays.md#save-replay): ScoreScreen.fdf's SaveReplayPanel over the score screen, the replays
 * folder's replays newest first in MapListBox's chooser, a click on one filling the name box; the box asking before
 * an overwrite or a delete is Glue\DialogWar3.fdf's with its question icon. The commands are g_score_replay.c's.
 */

#include "hud_local.h"
#include "common/replay_chooser.h"
#include "../generated/dialog_war3.h"

#define REPLAY_ASK_ICON "UI\\Widgets\\Glues\\dialogbox-question.blp" // DialogWar3's icon for a question, as the glue's

/* The panel's frames, bound and its chooser made once a level (UI_ResetHud clears them with the templates). */
static bool ReplayPanelReady(void) {
    SaveReplayPanel_t *p = &hud.replay_panel;
    if (p->SaveReplayPanel) return true;
    if (!SaveReplayPanel_Load(p) || !UI_MakeFileList(&MAKE(uiFileList_t, .list = &hud.replay_list,
            .art = &hud.replay_list_art, .slot = p->ReplayListFrame, .edit = p->SaveReplayFileEditBox,
            .text = p->SaveReplayFileEditBoxText, .name = "SaveReplayFileList"))) {
        fprintf(stderr, "WC3 replay: ScoreScreen.fdf's SaveReplayPanel did not load; no Save Replay panel\n");
        memset(p, 0, sizeof(*p));
        return false;
    }
    /* Its FDF centres it on ScoreScreenFrame, which fills the screen but is another window's. */
    UI_CenterFrame(p->SaveReplayPanel);
    UI_SetOnClick(p->SaveReplayCancelButton, UI_WINDOW_CLOSE_ACTION);
    /* 1.29.2 greyed Save until the box held a name and Delete until a replay was selected, and Enter in the box
     * saved; the client keeps both up to date as the viewer types and picks (uiEditBox_t, uiListBox_t). */
    p->SaveReplayFileEditBox->Edit.EnterTarget = p->SaveReplayFileEditBox->Edit.Enables = p->SaveReplaySaveButton;
    hud.replay_list.ListBox.Enables = p->SaveReplayDeleteButton;
    hud.replay_list.Font.LabelFlags |= UILABEL_ICONS;
    return true;
}

/* The first row inside a folder is the selected parent. The root opens without a selection. */
bool UI_ShowSaveReplay(edict_t *ent, cstring_t dir) {
    replayRows_t rows = { 0 };
    if (!ent || !ent->client) return false;
    UI_SetCurrentClient(ent->client); /* its decorated EscMenu art follows the viewer's race, as the game menu's */
    if (!ReplayPanelReady()) {
        UI_SetCurrentClient(NULL);
        return false;
    }
    rows.file = UI_LoadTexture("ui\\widgets\\glues\\icon-file-melee.blp", false);
    rows.folder = UI_LoadTexture("ui\\widgets\\glues\\icon-folder.blp", false);
    /* A NULL directory is a guest's chooser. Send only the row art, parent label and callback, never host names. */
    SaveReplayPanel_t *p = &hud.replay_panel;
    UI_SetOnClick(p->SaveReplaySaveButton, "%s", dir ? "scorescreen_replay_save \"{SaveReplayFileEditBox}\"" : UI_REPLAY_SAVE);
    UI_SetOnClick(p->SaveReplayDeleteButton, "%s", dir ? "scorescreen_replay_delete \"{SaveReplayFileList}\"" : UI_REPLAY_DELETE);
    cstring_t fetch = dir ? "scorescreen_replay" : UI_REPLAY_LOCAL "scorescreen_replay";
    strlcpy(hud.replay_list.ListBox.FetchCommand, fetch, sizeof(hud.replay_list.ListBox.FetchCommand));
    hud.replay_list.ListBox.SelectFirst = dir && *dir;
    if (!dir || *dir) {
        UI_EnsureFDF("UI\\FrameDef\\GlobalStrings.fdf");
        rows.up = UI_LoadTexture("ui\\widgets\\glues\\icon-folder-up.blp", false);
        strlcpy(rows.parent, UI_GetString("UP_ONE_LEVEL"), sizeof(rows.parent));
        if (dir) ReplayAddRow("../", &rows);
    }
    if (dir) gi.VisitCatalog(GAME_CATALOG_REPLAYS, dir, ReplayAddRow, &rows);
    else snprintf(rows.text, sizeof(rows.text), "%u %u %u %s", rows.file, rows.folder, rows.up, rows.parent);
    /* UI_SetText formats into 1024 bytes and cut longer lists in the middle of a name. */
    UI_SetTextPointer(&hud.replay_list, rows.text);
    UI_SetText(hud.replay_panel.SaveReplayFileEditBoxText, "%s", "");
    UI_WriteWindowStart(&MAKE(uiWindowDef_t, .id = BZ_WC3_WINDOW_SAVE_REPLAY, .class_id = BZ_WC3_WINDOW_SAVE_REPLAY,
        .flags = UI_WINDOW_MODAL | UI_WINDOW_UNIQUE | UI_WINDOW_PRESENTATION | UI_WINDOW_FREE_CURSOR));
    UI_WriteFrameWithChildren(hud.replay_panel.SaveReplayPanel, NULL);
    UI_WriteFrame(&hud.replay_list);
    UI_WriteFrameWithChildren(hud.replay_list_art.MapListScrollBar, &hud.replay_list);
    UI_WriteWindowEnd(ent);
    UI_SetTextPointer(&hud.replay_list, NULL);
    UI_SetCurrentClient(NULL);
    return true;
}

void UI_HideSaveReplay(edict_t *ent) { UI_CloseWindow(ent, BZ_WC3_WINDOW_SAVE_REPLAY); }

/* The Yes/No box over the panel: GlobalStrings' `key` (OVERWRITE_REPLAY_MESSAGE, DELETE_REPLAY_MESSAGE) with the
 * replay's name for its %s. Yes closes the box and sends `yes`; No only closes it, leaving the panel as it was. */
bool UI_AskSaveReplay(edict_t *ent, cstring_t key, cstring_t name, cstring_t yes) {
    DialogWar3_t box;
    cstring_t message, at;
    if (!ent || !ent->client) return false;
    UI_SetCurrentClient(ent->client);
    UI_EnsureFDF("UI\\FrameDef\\GlobalStrings.fdf"); /* YES and NO resolve as DialogWar3.fdf loads */
    if (!DialogWar3_Load(&box)) {
        fprintf(stderr, "WC3 replay: Glue\\DialogWar3.fdf did not load; no %s box\n", key);
        UI_SetCurrentClient(NULL);
        return false;
    }
    message = UI_GetString(key), at = strstr(message, "%s");
    if (at) UI_SetText(box.DialogText, "%.*s%s%s", (int)(at - message), message, name, at + 2);
    else UI_SetText(box.DialogText, "%s", message);
    UI_CenterFrame(box.DialogWar3); /* the FDF gives it no anchor; the glue centred it on the screen */
    /* HACK: the FDF gives its DialogBackdrop no anchors, as GameSaveSplashDialog's (hud_save_splash.c); the client
     * draws a backdrop by its own bounds only, so it is pinned to the dialog's. */
    if (!box.DialogBackdrop->AnyPointsSet) UI_SetAllPoints(box.DialogBackdrop);
    /* A BACKDROP: its image is its background, as the glue's DialogWar3 sets it (menu_dialog.c). */
    box.DialogIcon->Backdrop.Background = UI_LoadTexture(REPLAY_ASK_ICON, false);
    UI_SetHidden(box.DialogButtonOKBackdrop, true);
    UI_SetHidden(box.DialogButtonYesBackdrop, false);
    UI_SetHidden(box.DialogButtonNoBackdrop, false);
    if (yes) UI_SetOnClick(box.DialogButtonYes, UI_WINDOW_CLOSE_COMMAND_PREFIX "%s", yes);
    else UI_SetOnClick(box.DialogButtonYes, UI_REPLAY_CONFIRM);
    UI_SetOnClick(box.DialogButtonNo, UI_WINDOW_CLOSE_ACTION);
    UI_WriteWindow(ent, box.DialogWar3, &MAKE(uiWindowDef_t, .id = BZ_WC3_WINDOW_REPLAY_ASK,
        .class_id = BZ_WC3_WINDOW_REPLAY_ASK,
        .flags = UI_WINDOW_MODAL | UI_WINDOW_UNIQUE | UI_WINDOW_PRESENTATION | UI_WINDOW_FREE_CURSOR));
    UI_SetCurrentClient(NULL);
    return true;
}
