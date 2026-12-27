/*
 * hud_menu_gameplay.c — the rows of the in-game Options dialog's Gameplay page about the game that runs
 * (docs/gameplay-and-sound-options.md#in-game-options): retail's Game Speed slider and its two read-only rows, Custom
 * Keyboard Shortcuts and Difficulty, moved to the end of the page's second column. The settings above them are in the
 * tables both Options screens share (common/options_pages.h, hud_menu_options.c).
 */
#include "hud_local.h"
#include "common/options_pages.h"

/* The read-only Custom Keyboard Shortcuts row: the option as this player's map loaded with it (g_custom_keys.c). */
void UI_ShowGameMenuCustomKeys(EscMenuOptionsPanel_t *o, gameClient_t const *client) {
    if (o->CustomKeysValue) UI_SetText(o->CustomKeysValue, "%s", UI_GetString(G_CustomKeysOn(client) ? "ON" : "OFF"));
}

/* The read-only Difficulty row, at each open: the map is known only after the HUD loads (G_LoadMap). 1.29.2 shows none
 * in a melee game (issue #706); a campaign mission's shows the difficulty it plays at (GetGameDifficulty). */
void UI_ShowGameMenuDifficulty(EscMenuOptionsPanel_t *o) {
    static cstring_t const names[] = { "EASY", "NORMAL", "HARD", "INSANE" }; /* GlobalStrings, by gamedifficulty */
    /* Retail shows the row after Campaign and hides it on a direct load of a campaign map (#1014). */
    bool const shown = level.setup.campaign_session;
    if (!o->DifficultyLabel || !o->DifficultyValue) return;
    UI_SetHidden(o->DifficultyLabel, !shown), UI_SetHidden(o->DifficultyValue, !shown);
    if (shown) UI_SetText(o->DifficultyValue, "%s", UI_GetString(names[MIN(level.setup.difficulty, 3u)]));
}

/* A read-only value where the row's control would stand. */
static void EscGameplayValue(optionsWide_t const *wide, float *y, frameDef_t *label, frameDef_t *value, cstring_t help) {
    OptionsWide_Row(wide, 1, y, OPTS_CHECK, label, value);
    if (label) label->Tip = help;
    if (!value) return;
    value->Font.Justification.Horizontal = FONT_JUSTIFYLEFT, value->Font.Justification.Vertical = FONT_JUSTIFYMIDDLE;
    UI_SetSize(value, wide->control, 0);
    value->Tip = help;
}

/* Once per load of the Esc FDF: the rows below the page's own, from `y` down. */
void UI_ConfigureGameMenuGameplay(EscMenuOptionsPanel_t *o, struct optionsWide_s const *wide, float y) {
    frameDef_t *const labels[] = { o->GameSpeedLabel, o->CustomKeysLabel, o->DifficultyLabel };
    FOR_LOOP(i, sizeof(labels) / sizeof(*labels)) /* in the colour of every row's */
        if (labels[i] && o->GameSpeedValue) labels[i]->Font.Color = o->GameSpeedValue->Font.Color;
    if (o->GameSpeedSlider) {
        UI_SetEnabled(o->GameSpeedSlider, false); /* the game's speed: a server setting, not a client cvar */
        OptionsWide_Row(wide, 1, &y, OPTS_ROW, o->GameSpeedLabel, o->GameSpeedSlider);
        if (o->GameSpeedLabel) o->GameSpeedLabel->Tip = "How fast the game runs. A map can lock it, and in multiplayer the host picks it.";
        o->GameSpeedSlider->Tip = o->GameSpeedLabel ? o->GameSpeedLabel->Tip : NULL;
        if (o->GameSpeedValue) { /* beside the slider */
            o->GameSpeedValue->AnyPointsSet = false;
            UI_SetPoint(o->GameSpeedValue, FRAMEPOINT_RIGHT, o->GameSpeedSlider, FRAMEPOINT_LEFT, -0.006f, 0);
        }
    }
    EscGameplayValue(wide, &y, o->CustomKeysLabel, o->CustomKeysValue, "Whether this map uses your own keys. You pick them in the main menu's Options, before a map loads.");
    EscGameplayValue(wide, &y, o->DifficultyLabel, o->DifficultyValue, "The difficulty you picked for this campaign.");
}
