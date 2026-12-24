/*
 * hud_save_splash.c - the "Saving Game..." box of a multiplayer save (g_mp_save.c, issue #554).
 *
 * GameSaveSplashDialog.fdf as 1.29.2 drew it on LAN: centred 0.1 above the screen's centre (the box's centre at 0.40
 * of the 0.60-high screen), its text white (255,255,255) on the saver's screen and green (0,255,0) on the others'.
 */

#include "hud_local.h"
#include "../generated/game_save_splash_dialog.h"

void UI_ShowSaveSplash(edict_t *ent, bool saver) {
    GameSaveSplashDialog_t splash;
    if (!ent || !ent->client) return;
    UI_SetCurrentClient(ent->client); /* its decorated EscMenu art follows the viewer's race, as the game menu's */
    UI_EnsureFDF("UI\\FrameDef\\GlobalStrings.fdf"); /* its Text "SAVING_GAME" resolves as the FDF loads */
    if (!GameSaveSplashDialog_Load(&splash) || !splash.GameSaveSplashText) {
        fprintf(stderr, "WC3 save: GameSaveSplashDialog.fdf did not load; saving without its box\n");
        UI_SetCurrentClient(NULL);
        return;
    }
    UI_CenterFrame(splash.GameSaveSplashDialog); /* drops any other anchor; then the measured lift */
    UI_SetPoint(splash.GameSaveSplashDialog, FRAMEPOINT_CENTER, NULL, FRAMEPOINT_CENTER, 0.0f, 0.1f);
    /* HACK: the FDF gives its DialogBackdrop no anchors, as ScriptDialog's (g_dialog.c) and GameResultDialog's
     * (hud_game_result.c); the client draws a backdrop by its own bounds only, so it is pinned to the dialog's. */
    if (splash.GameSaveSplashBackdrop && !splash.GameSaveSplashBackdrop->AnyPointsSet)
        UI_SetAllPoints(splash.GameSaveSplashBackdrop);
    splash.GameSaveSplashText->Font.Color = saver ? COLOR32_WHITE : MAKE(color32_t, 0, 255, 0, 255);
    UI_WriteWindow(ent, splash.GameSaveSplashDialog, &MAKE(uiWindowDef_t, .id = BZ_WC3_WINDOW_SAVE_SPLASH,
        .class_id = BZ_WC3_WINDOW_SAVE_SPLASH, .flags = UI_WINDOW_UNIQUE));
    UI_SetCurrentClient(NULL);
}

void UI_HideSaveSplash(edict_t *ent) {
    if (ent && ent->client) UI_CloseWindow(ent, BZ_WC3_WINDOW_SAVE_SPLASH);
}
