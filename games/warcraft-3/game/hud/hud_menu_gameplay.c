/*
 * hud_menu_gameplay.c — the in-game Options dialog's Gameplay page (Esc, Options), with the main menu's rows
 * (docs/gameplay-and-sound-options.md#in-game-options).
 *
 * EscMenuOptionsPanel.fdf's GameplayPanel has the Game Speed slider, the two scroll sliders, Disable Mouse Scroll, four
 * checkboxes (Enhanced Tooltips, Subgroup order, Formation toggle, Health Bars) and two read-only rows (Custom
 * Keyboard Shortcuts, Difficulty). It is retail's own page: every row keeps its frames and place. Each live control
 * names the client cvar it edits and how (UI_SetGameMenuOptionsControl), from the table both Options screens share
 * (common/options_controls.h). The settings retail does not have are on the pages hud_menu_options.c builds.
 */
#include "hud_local.h"
#include "common/options_pages.h"

/* Enhanced Tooltips, Subgroup order and the Formation toggle. Retail's "Always show Health Bars" row is Automatically
 * Save Replays here: the bars have a three-way pop-up of their own on the Interface page, and a second control for one
 * setting would disagree with it. */
static void EscGameplayCheckBoxes(EscMenuOptionsPanel_t *o) {
    frameDef_t *const box = o->HealthBarsCheckBox, *const text = o->HealthBarsLabel;
    if (!o->TooltipsCheckBox || !o->SubgroupCheckBox || !o->FormationToggleCheckBox || !box || !text || !o->CustomKeysValue) {
        fprintf(stderr, "WC3 menu: GameplayPanel has no checkbox rows\n");
        return;
    }
    UI_SetGameMenuOptionsControl(o->TooltipsCheckBox, &options_controls[OPTC_TOOLTIPS]);
    UI_SetGameMenuOptionsControl(o->SubgroupCheckBox, &options_controls[OPTC_SUBGROUP_ORDER]);
    UI_SetGameMenuOptionsControl(o->FormationToggleCheckBox, &options_controls[OPTC_FORMATION_TOGGLE]);
    UI_SetGameMenuOptionsControl(box, &options_controls[OPTC_AUTOSAVE_REPLAYS]);
    /* wraps where the page's read-only values end: German's ran on to the dialog's frame */
    OptionsPage_Say(text, options_controls[OPTC_AUTOSAVE_REPLAYS].label, o->CustomKeysValue->SetPoint.x - box->Width - text->SetPoint.x);
}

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

/* Gameplay page, once per load of the Esc FDF (UI_LoadHudMenu). The client's own settings below Difficulty grew the
 * dialog past a 720-line screen (issue #1214), so they have pages of their own. */
void UI_ConfigureGameMenuGameplay(EscMenuOptionsPanel_t *o) {
    UI_SetEnabled(o->GameSpeedSlider, false); /* the game's speed: a server setting, not a client cvar */
    UI_SetGameMenuOptionsControl(o->MouseScrollSlider, &options_controls[OPTC_MOUSE_SCROLL]);
    UI_SetGameMenuOptionsControl(o->MouseScrollDisable, &options_controls[OPTC_EDGE_SCROLL]);
    UI_SetGameMenuOptionsControl(o->KeyScrollSlider, &options_controls[OPTC_KEY_SCROLL]);
    EscGameplayCheckBoxes(o);
}
