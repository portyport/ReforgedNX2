/*
 * advanced_options.c -- Warcraft III's Advanced Options (AdvancedOptionsPane.fdf) on the single-player custom game
 * (Skirmish.fdf) and the LAN and Internet create screens (LocalMultiplayerCreate.fdf). There is one pane: each screen
 * moves it into its own AdvancedOptionsPaneContainer when it opens. The host's choice is one word of 1.29.2 map flags
 * (common/game_options.h), published to the lobby with `lobby_options` (game_setup.c) and played by the game as
 * IsMapFlagSet sees it (game/g_game_options.c). docs/games/warcraft-3/lobby-options.md has the measured bits.
 */
#include "../menu_local.h"
#include "../menu_screen.h"
#include "../generated/advanced_options_pane.h"
#include "../generated/advanced_options_display.h"
#include "common/game_options.h"
#include "common/edition.h"

/* The pane and the options it shows. options lives for the process: leaving and reopening a create screen keeps the
 * host's last choice (TODO: whether 1.29.2 keeps it between games is not measured). */
static struct {
    AdvancedOptionsPane_t pane;
    frameDef_t *join;  /* Join In Progress, Open Work Work's own checkbox (AdvancedOptions_AddJoin) */
    frameDef_t *delay; /* Observer Delay, Open Work Work's own popup under it (AdvancedOptions_AddDelay) */
    frameDef_t *saves; /* Host Keeps Saves, Open Work Work's own checkbox under Visibility (AdvancedOptions_AddSaves) */
    frameDef_t *edition; /* Edition, the single-player popup in Host Keeps Saves' place (AdvancedOptions_AddEdition) */
    uint32_t options;
    bool multiplayer; /* the screen it was last bound to: single player disables Random Races and Observers */
} adv = { .options = WC3_GAME_OPTIONS_DEFAULT };

#define ADV_JOIN WC3_OPT_CHECKS // menu_advanced_check index of Join In Progress, after the pane's five checkboxes
#define ADV_SAVES (WC3_OPT_CHECKS + 1) // menu_advanced_check index of Host Keeps Saves, after Join In Progress

static struct {
    cstring_t label, value, caption;
    uint32_t mask;
} const host_rows[] = {
    { "JoinInProgressLabel", "JoinInProgressValue", "Join In Progress:", WC3_MAP_OBSERVERS_JOIN },
    { "ObserverDelayLabel", "ObserverDelayValue", "Observer Delay:", WC3_MAP_OBSERVERS_DELAY },
    { "HostKeepsSavesLabel", "HostKeepsSavesValue", "Host Keeps Saves:", WC3_MAP_HOST_SAVES },
};

/* Join In Progress (issue #557, beyond 1.29.2): people may join the running LAN game as observers. It belongs to the
 * Observers popup, so it sits right under it, a copy of the Random Hero row with Visibility moved down one row, and it
 * is greyed out unless the popup says Full Observers: a late referee would get a referee's pause from nobody's choice
 * (the game-design skill's dependent-control call, docs/games/warcraft-3/observers.md). The pane may be loaded
 * again after the menu's resources were shut down; the copy is made once per load. */
static void AdvancedOptions_AddJoin(void) {
    frameDef_t *label;
    if ((adv.join = UI_FindChildFrame(adv.pane.AdvancedOptionsPane, "JoinInProgressCheckBox"))) return;
    label = UI_CloneFrameTree(adv.pane.RandomHeroLabel, adv.pane.AdvancedOptionsPane);
    adv.join = UI_CloneFrameTree(adv.pane.RandomHeroCheckBox, adv.pane.AdvancedOptionsPane);
    if (!label || !adv.join) {
        fprintf(stderr, "AdvancedOptions: cannot add Join In Progress to the pane\n");
        return;
    }
    strlcpy(label->Name, "JoinInProgressLabel", sizeof(label->Name));
    strlcpy(adv.join->Name, "JoinInProgressCheckBox", sizeof(adv.join->Name));
    UI_SetText(label, "%s", host_rows[0].caption);
    UI_SetPoint(label, FRAMEPOINT_TOPLEFT, adv.pane.ObserversLabel, FRAMEPOINT_BOTTOMLEFT, 0.0f, -0.004f);
    UI_SetPoint(adv.pane.MapVisibilityLabel, FRAMEPOINT_TOPLEFT, label, FRAMEPOINT_BOTTOMLEFT, 0.0f, -0.004f);
    UI_SetPoint(adv.join, FRAMEPOINT_TOPRIGHT, adv.pane.ObserversMenu, FRAMEPOINT_BOTTOMRIGHT, 0.0f, -0.004f);
    UI_SetPoint(adv.pane.MapVisibilityMenu, FRAMEPOINT_TOPRIGHT, adv.join, FRAMEPOINT_BOTTOMRIGHT, 0.0f, -0.004f);
}

/* Observer Delay (issue #1261, beyond 1.29.2): how far behind the game a late observer watches, so that it cannot
 * tell a player what the others do now. It belongs to Join In Progress, so it sits right under that checkbox and is
 * greyed out unless it is checked (the dependent-control rule again); a popup like Visibility's, of which it is a copy,
 * because it is one choice of four. None is a new game's, as Join In Progress starts off: a host who lets strangers in
 * sees the choice right below. Visibility moves down one more row. The rows are ours; GlobalStrings has none. */
static void AdvancedOptions_AddDelay(void) {
    frameDef_t *const above = UI_FindChildFrame(adv.pane.AdvancedOptionsPane, "JoinInProgressLabel");
    frameDef_t *label, *menu;
    if ((adv.delay = UI_FindChildFrame(adv.pane.AdvancedOptionsPane, "ObserverDelayMenu"))) return;
    adv.delay = above && adv.join ? UI_CloneFrameTree(adv.pane.MapVisibilityMenu, adv.pane.AdvancedOptionsPane) : NULL;
    label = adv.delay ? UI_CloneFrameTree(adv.pane.MapVisibilityLabel, adv.pane.AdvancedOptionsPane) : NULL;
    if (!label || !(menu = UI_PopupMenuFrame(adv.delay))) {
        fprintf(stderr, "AdvancedOptions: cannot add Observer Delay to the pane\n");
        adv.delay = NULL;
        return;
    }
    strlcpy(label->Name, "ObserverDelayLabel", sizeof(label->Name));
    strlcpy(adv.delay->Name, "ObserverDelayMenu", sizeof(adv.delay->Name));
    strlcpy(menu->Name, "ObserverDelayPopupMenuMenu", sizeof(menu->Name));
    strlcpy(adv.delay->Popup.MenuFrame, menu->Name, sizeof(adv.delay->Popup.MenuFrame)); /* or it finds Visibility's */
    UI_SetText(label, "%s", host_rows[1].caption);
    UI_MenuClearItems(menu);
    FOR_LOOP(i, sizeof(wc3_option_observer_delay) / sizeof(*wc3_option_observer_delay))
        UI_MenuAddItem(menu, wc3_option_observer_delay[i].label, (int32_t)i);
    UI_SetPoint(label, FRAMEPOINT_TOPLEFT, above, FRAMEPOINT_BOTTOMLEFT, 0.0f, -0.004f);
    UI_SetPoint(adv.pane.MapVisibilityLabel, FRAMEPOINT_TOPLEFT, label, FRAMEPOINT_BOTTOMLEFT, 0.0f, -0.004f);
    UI_SetPoint(adv.delay, FRAMEPOINT_TOPRIGHT, adv.join, FRAMEPOINT_BOTTOMRIGHT, 0.0f, -0.004f);
    UI_SetPoint(adv.pane.MapVisibilityMenu, FRAMEPOINT_TOPRIGHT, adv.delay, FRAMEPOINT_BOTTOMRIGHT, 0.0f, -0.004f);
}

/* The three rows Open Work Work adds stand 0.004 apart (was 0.008 with two): the pane's Map Info button sits right under
 * Visibility, and a third row at 0.008 overlapped it at every resolution (#2209). */

/* Host Keeps Saves (#2209, beyond 1.29.2): every multiplayer save stays on the host's machine and only the host may
 * save, for games that want the fog to hold (a save is the whole world; docs/architecture/fog-leaks.md). A host rule
 * like the checkboxes above, so a copy of the Random Hero row; not an observer matter, so it sits under Visibility, the
 * pane's last row, where it moves nothing. Off by default: 1.29.2 writes the host's save on every machine. */
static void AdvancedOptions_AddSaves(void) {
    frameDef_t *label;
    if ((adv.saves = UI_FindChildFrame(adv.pane.AdvancedOptionsPane, "HostKeepsSavesCheckBox"))) return;
    label = UI_CloneFrameTree(adv.pane.RandomHeroLabel, adv.pane.AdvancedOptionsPane);
    adv.saves = UI_CloneFrameTree(adv.pane.RandomHeroCheckBox, adv.pane.AdvancedOptionsPane);
    if (!label || !adv.saves) {
        fprintf(stderr, "AdvancedOptions: cannot add Host Keeps Saves to the pane\n");
        adv.saves = NULL;
        return;
    }
    strlcpy(label->Name, "HostKeepsSavesLabel", sizeof(label->Name));
    strlcpy(adv.saves->Name, "HostKeepsSavesCheckBox", sizeof(adv.saves->Name));
    UI_SetText(label, "%s", host_rows[2].caption);
    UI_SetPoint(label, FRAMEPOINT_TOPLEFT, adv.pane.MapVisibilityLabel, FRAMEPOINT_BOTTOMLEFT, 0.0f, -0.004f);
    UI_SetPoint(adv.saves, FRAMEPOINT_TOPRIGHT, adv.pane.MapVisibilityMenu, FRAMEPOINT_BOTTOMRIGHT, 0.0f, -0.004f);
}

/* Edition: which rules and data a single-player custom game plays, where the install holds both (common/edition.h).
 * It takes Host Keeps Saves' place, which single player could only ever grey out. */
static cstring_t const edition_rows[] = { "The Frozen Throne", "Reign of Chaos" };

static void AdvancedOptions_AddEdition(void) {
    frameDef_t *label, *menu;
    if ((adv.edition = UI_FindChildFrame(adv.pane.AdvancedOptionsPane, "EditionMenu"))) return;
    adv.edition = UI_CloneFrameTree(adv.pane.MapVisibilityMenu, adv.pane.AdvancedOptionsPane);
    label = adv.edition ? UI_CloneFrameTree(adv.pane.MapVisibilityLabel, adv.pane.AdvancedOptionsPane) : NULL;
    if (!label || !(menu = UI_PopupMenuFrame(adv.edition))) {
        fprintf(stderr, "AdvancedOptions: cannot add Edition to the pane\n");
        adv.edition = NULL;
        return;
    }
    strlcpy(label->Name, "EditionLabel", sizeof(label->Name));
    strlcpy(adv.edition->Name, "EditionMenu", sizeof(adv.edition->Name));
    strlcpy(menu->Name, "EditionPopupMenuMenu", sizeof(menu->Name));
    strlcpy(adv.edition->Popup.MenuFrame, menu->Name, sizeof(adv.edition->Popup.MenuFrame));
    UI_SetText(label, "%s", "Edition:");
    UI_MenuClearItems(menu);
    FOR_LOOP(i, sizeof(edition_rows) / sizeof(*edition_rows)) UI_MenuAddItem(menu, edition_rows[i], (int32_t)i);
    UI_SetPoint(label, FRAMEPOINT_TOPLEFT, adv.pane.MapVisibilityLabel, FRAMEPOINT_BOTTOMLEFT, 0.0f, -0.004f);
    UI_SetPoint(adv.edition, FRAMEPOINT_TOPRIGHT, adv.pane.MapVisibilityMenu, FRAMEPOINT_BOTTOMRIGHT, 0.0f, -0.004f);
}

/* The row the saved choice is on; only a single storage offers it, and only to single player. */
static void AdvancedOptions_ShowEdition(void) {
    bool const shown = !adv.multiplayer && mi.Cvar_String && atoi(mi.Cvar_String(WC3_SINGLE_STORAGE_CVAR, "0")) != 0;
    frameDef_t *const pane = adv.pane.AdvancedOptionsPane;
    frameDef_t *const label = UI_FindChildFrame(pane, "EditionLabel");
    if (!adv.edition) return;
    UI_SetHidden(adv.edition, !shown);
    UI_SetHidden(label, !shown);
    /* The LAN rows are greyed in single player anyway, and with Edition they would run under Map Info. */
    UI_SetHidden(adv.saves, shown);
    UI_SetHidden(adv.join, shown);
    UI_SetHidden(adv.delay, shown);
    UI_SetHidden(UI_FindChildFrame(pane, "HostKeepsSavesLabel"), shown);
    UI_SetHidden(UI_FindChildFrame(pane, "JoinInProgressLabel"), shown);
    UI_SetHidden(UI_FindChildFrame(pane, "ObserverDelayLabel"), shown);
    UI_SetPoint(adv.pane.MapVisibilityLabel, FRAMEPOINT_TOPLEFT,
                shown ? adv.pane.ObserversLabel : UI_FindChildFrame(pane, "ObserverDelayLabel"),
                FRAMEPOINT_BOTTOMLEFT, 0.0f, -0.004f);
    UI_SetPoint(adv.pane.MapVisibilityMenu, FRAMEPOINT_TOPRIGHT, shown ? adv.pane.ObserversMenu : adv.delay,
                FRAMEPOINT_BOTTOMRIGHT, 0.0f, -0.004f);
    if (shown) UI_SetText(UI_PopupTitleTextFrame(adv.edition), "%s",
                          edition_rows[atoi(mi.Cvar_String(WC3_SKIRMISH_EDITION_CVAR, "1")) == 0]);
    UI_SetOnClick(UI_PopupMenuFrame(adv.edition), "menu_advanced_edition");
    UI_SetHidden(UI_PopupMenuFrame(adv.edition), true);
}

/* An Edition popup row (menu_advanced_edition), edition_rows' order. */
void AdvancedOptions_SetEdition(uint32_t row) {
    if (row >= sizeof(edition_rows) / sizeof(*edition_rows) || !mi.Cvar_Set) return;
    mi.Cvar_Set(WC3_SKIRMISH_EDITION_CVAR, row ? "0" : "1");
    AdvancedOptions_ShowEdition();
}

bool AdvancedOptions_Load(void) {
    bool const ok = AdvancedOptionsPane_Load(&adv.pane);
    if (ok) AdvancedOptions_AddJoin(), AdvancedOptions_AddDelay(), AdvancedOptions_AddSaves(), AdvancedOptions_AddEdition();
    return ok;
}

static bool AdvancedOptions_FullObservers(uint32_t bits) {
    return (bits & WC3_MAP_OBSERVER_MASK) == (WC3_MAP_OBSERVERS | WC3_MAP_OBSERVERS_ON_DEATH);
}

uint32_t AdvancedOptions_Bits(void) {
    uint32_t lan_only = WC3_MAP_OBSERVER_MASK | WC3_MAP_OBSERVERS_JOIN | WC3_MAP_OBSERVERS_DELAY | WC3_MAP_HOST_SAVES;
    uint32_t bits;

    FOR_LOOP(i, WC3_OPT_CHECKS) if (wc3_option_checks[i].lan_only) lan_only |= wc3_option_checks[i].flags;
    bits = adv.multiplayer ? adv.options : adv.options & ~lan_only;
    bits = AdvancedOptions_FullObservers(bits) ? bits : bits & ~WC3_MAP_OBSERVERS_JOIN;
    return bits & WC3_MAP_OBSERVERS_JOIN ? bits : bits & ~WC3_MAP_OBSERVERS_DELAY; /* no late observer to delay */
}

/* The Observer Delay popup shows the host's row, and takes clicks only while Join In Progress is on. */
static void AdvancedOptions_ShowDelay(void) {
    uint32_t const row = (adv.options & WC3_MAP_OBSERVERS_DELAY) >> WC3_MAP_OBSERVERS_DELAY_SHIFT;
    if (!adv.delay) return;
    UI_SetText(UI_PopupTitleTextFrame(adv.delay), "%s", wc3_option_observer_delay[row].label);
    UI_SetEnabled(adv.delay, (AdvancedOptions_Bits() & WC3_MAP_OBSERVERS_JOIN) != 0);
    UI_SetOnClick(UI_PopupMenuFrame(adv.delay), "menu_advanced_delay");
    UI_SetHidden(UI_PopupMenuFrame(adv.delay), true);
}

static frameDef_t *AdvancedOptions_CheckBox(uint32_t index) {
    frameDef_t *const boxes[ADV_SAVES + 1] = {
        adv.pane.LockTeamsCheckBox,
        adv.pane.TeamsTogetherCheckBox,
        adv.pane.AdvSharedControlCheckBox,
        adv.pane.RandomRacesCheckBox,
        adv.pane.RandomHeroCheckBox,
        adv.join,
        adv.saves,
    };
    return index <= ADV_SAVES ? boxes[index] : NULL;
}

static uint32_t AdvancedOptions_CheckFlags(uint32_t index) {
    return index < WC3_OPT_CHECKS ? wc3_option_checks[index].flags :
           index == ADV_SAVES     ? WC3_MAP_HOST_SAVES : WC3_MAP_OBSERVERS_JOIN;
}

static void AdvancedOptions_ShowCheck(uint32_t index, uint32_t bits, bool enabled) {
    frameDef_t *box = AdvancedOptions_CheckBox(index);
    bool const on = (bits & AdvancedOptions_CheckFlags(index)) == AdvancedOptions_CheckFlags(index);
    if (!box) return;
    box->CheckBox.Checked = on;
    box->ui_flags = on ? box->ui_flags | UIFLAG_CHECKED : box->ui_flags & ~UIFLAG_CHECKED;
    UI_SetEnabled(box, enabled);
    UI_SetOnClick(box, "menu_advanced_check %u", (unsigned)index);
}

/* The editable popup titles and read-only lobby values use the same localized row names. */
static void AdvancedOptions_Rows(uint32_t bits, frameDef_t *observers, frameDef_t *visibility) {
    FOR_LOOP(i, sizeof(wc3_option_observers) / sizeof(*wc3_option_observers)) {
        if ((bits & WC3_MAP_OBSERVER_MASK) == wc3_option_observers[i].flags)
            UI_SetText(observers, "%s", UI_GetString(wc3_option_observers[i].key));
    }
    FOR_LOOP(i, sizeof(wc3_option_visibility) / sizeof(*wc3_option_visibility)) {
        if ((bits & WC3_MAP_FOG_MASK) == wc3_option_visibility[i].flags)
            UI_SetText(visibility, "%s", UI_GetString(wc3_option_visibility[i].key));
    }
}

/* Both LAN panels allow 0.125 for the title and rows. With extra rows, close the gaps and fit ten
 * lines below the title. Restore the inherited sizes and spacing when the selection changes. */
static void AdvancedOptions_SummarySize(AdvancedOptionsDisplay_t const *d, bool compact) {
    struct { frameDef_t *label, *value; } const rows[] = {
        { d->LockTeamsLabel, d->LockTeamsValue },
        { d->TeamsTogetherLabel, d->TeamsTogetherValue },
        { d->AdvSharedControlLabel, d->AdvSharedControlValue },
        { d->RandomRacesLabel, d->RandomRacesValue },
        { d->RandomHeroLabel, d->RandomHeroValue },
        { d->ObserversLabel, d->ObserversValue },
        { d->MapVisibilityLabel, d->MapVisibilityValue },
    };
    frameDef_t const *label = UI_FindFrame("StandardLabelTextTemplate");
    frameDef_t const *value = UI_FindFrame("StandardValueTextTemplate");
    if (!label || !value) {
        fprintf(stderr, "AdvancedOptions: missing standard summary text templates\n");
        return;
    }
    FOR_LOOP(i, sizeof(rows) / sizeof(*rows)) {
        rows[i].label->Font.Size = compact ? 0.0105f : label->Font.Size;
        rows[i].value->Font.Size = compact ? 0.0105f : value->Font.Size;
        if (i) rows[i].label->Points.y[FPP_MIN].offset = compact ? 0 : d->LockTeamsLabel->Points.y[FPP_MIN].offset;
    }
}

static void AdvancedOptions_HostRows(AdvancedOptionsDisplay_t const *d, uint32_t bits) {
    frameDef_t *above = d->MapVisibilityLabel;
    FOR_LOOP(i, sizeof(host_rows) / sizeof(*host_rows)) {
        frameDef_t *label = UI_FindChildFrame(d->AdvancedOptionsDisplay, host_rows[i].label);
        frameDef_t *value;
        if (!(bits & host_rows[i].mask)) {
            UI_SetHidden(label, true);
            continue;
        }
        if (!label) {
            label = UI_CloneFrameTree(d->MapVisibilityLabel, d->AdvancedOptionsDisplay);
            if (!label) {
                fprintf(stderr, "AdvancedOptions: cannot add %s to the summary\n", host_rows[i].label);
                continue;
            }
            value = UI_FindChildFrame(label, "MapVisibilityValue");
            strlcpy(label->Name, host_rows[i].label, sizeof(label->Name));
            strlcpy(value->Name, host_rows[i].value, sizeof(value->Name));
            UI_SetText(label, "%s", host_rows[i].caption);
        } else {
            value = UI_FindChildFrame(label, host_rows[i].value);
        }
        uint32_t const delay = (bits & WC3_MAP_OBSERVERS_DELAY) >> WC3_MAP_OBSERVERS_DELAY_SHIFT;
        UI_SetText(value, "%s", host_rows[i].mask == WC3_MAP_OBSERVERS_DELAY ?
                   wc3_option_observer_delay[delay].label : UI_GetString("YES"));
        UI_SetHidden(label, false);
        UI_SetPoint(label, FRAMEPOINT_TOPLEFT, above, FRAMEPOINT_BOTTOMLEFT, 0, 0);
        UI_SetPoint(label, FRAMEPOINT_TOPRIGHT, above, FRAMEPOINT_BOTTOMRIGHT, 0, 0);
        above = label;
    }
}

/* The lobby shows the host's transmitted flags independently of the local create screen's checkboxes. */
void AdvancedOptions_Summary(AdvancedOptionsDisplay_t const *display, uint32_t bits) {
    uint32_t shown = WC3_MAP_OBSERVER_MASK | WC3_MAP_FOG_MASK;
    uint32_t extra = 0;
    FOR_LOOP(i, sizeof(host_rows) / sizeof(*host_rows)) extra |= host_rows[i].mask;
    AdvancedOptions_SummarySize(display, bits & extra);
    AdvancedOptions_HostRows(display, bits);
    shown |= extra;
    FOR_LOOP(i, WC3_OPT_CHECKS) shown |= wc3_option_checks[i].flags;
    /* 1.29.2 shows the summary only once an option it lists differs from a new game's (#1277: none with defaults,
     * there with Random Hero or without Lock Teams); it was always shown. */
    UI_SetHidden(display->AdvancedOptionsDisplay, (bits & shown) == WC3_GAME_OPTIONS_DEFAULT);
    FOR_LOOP(i, WC3_OPT_CHECKS) {
        wc3GameOptionCheck_t const *check = &wc3_option_checks[i];
        frameDef_t *value = UI_FindChildFrame(display->AdvancedOptionsDisplay, check->label);
        UI_SetText(value, "%s", UI_GetString((bits & check->flags) == check->flags ? "YES" : "NO"));
    }
    AdvancedOptions_Rows(bits, display->ObserversValue, display->MapVisibilityValue);
}

/* Shows the options in the controls. Single player's custom game disables Random Races and the Observers popup and
 * shows them off, as 1.29.2 does; the LAN and Internet create screens enable all seven, for every map (measured:
 * maps with fixed player settings keep them enabled, so no map flag locks an option). */
static void AdvancedOptions_Show(void) {
    uint32_t const bits = AdvancedOptions_Bits();

    FOR_LOOP(i, WC3_OPT_CHECKS) AdvancedOptions_ShowCheck(i, bits, adv.multiplayer || !wc3_option_checks[i].lan_only);
    AdvancedOptions_ShowCheck(ADV_JOIN, bits, adv.multiplayer && AdvancedOptions_FullObservers(bits));
    AdvancedOptions_ShowCheck(ADV_SAVES, bits, adv.multiplayer); /* single player saves on its own machine anyway */
    frameDef_t *obs = UI_PopupTitleTextFrame(adv.pane.ObserversMenu);
    AdvancedOptions_Rows(bits, obs, UI_PopupTitleTextFrame(adv.pane.MapVisibilityMenu));
    /* Full Observers and Referees give the lobby its observer rows (game_setup.c); Observers on Defeat is the game's. */
    UI_SetEnabled(adv.pane.ObserversMenu, adv.multiplayer);
    UI_SetEnabled(adv.pane.MapVisibilityMenu, true);
    UI_SetOnClick(adv.pane.ObserversPopupMenuMenu, "menu_advanced_observers");
    UI_SetOnClick(adv.pane.MapVisibilityPopupMenuMenu, "menu_advanced_visibility");
    UI_SetHidden(adv.pane.ObserversPopupMenuMenu, true);
    UI_SetHidden(adv.pane.MapVisibilityPopupMenuMenu, true);
    AdvancedOptions_ShowDelay();
    AdvancedOptions_ShowEdition();
}

/* Moves the one pane into a screen's container and shows the options for that kind of game. */
void AdvancedOptions_Bind(frameDef_t *container, bool multiplayer) {
    if (!adv.pane.AdvancedOptionsPane || !container) {
        fprintf(stderr, "AdvancedOptions_Bind: %s missing\n", container ? "AdvancedOptionsPane" : "container");
        return;
    }
    adv.multiplayer = multiplayer;
    UI_SetParent(adv.pane.AdvancedOptionsPane, container);
    UI_SetPoint(adv.pane.AdvancedOptionsPane, FRAMEPOINT_TOPLEFT, container, FRAMEPOINT_TOPLEFT, 0.0f, 0.0f);
    UI_SetPoint(adv.pane.AdvancedOptionsPane, FRAMEPOINT_BOTTOMRIGHT, container, FRAMEPOINT_BOTTOMRIGHT, 0.0f, 0.0f);
    AdvancedOptions_Show();
}

/* A checkbox was clicked (menu_advanced_check): it has already toggled itself. */
void AdvancedOptions_Check(uint32_t index) {
    frameDef_t const *box = AdvancedOptions_CheckBox(index);

    if (!box) {
        fprintf(stderr, "AdvancedOptions_Check: no checkbox %u\n", (unsigned)index);
        return;
    }
    adv.options = box->CheckBox.Checked ? adv.options | AdvancedOptions_CheckFlags(index) :
                                          adv.options & ~AdvancedOptions_CheckFlags(index);
    if (index == ADV_JOIN) AdvancedOptions_ShowDelay();
}

/* An Observers popup row (menu_advanced_observers), in AdvancedOptionsPane.fdf's order. */
void AdvancedOptions_SetObservers(uint32_t row) {
    if (row >= sizeof(wc3_option_observers) / sizeof(*wc3_option_observers)) {
        fprintf(stderr, "AdvancedOptions_SetObservers: no row %u\n", (unsigned)row);
        return;
    }
    adv.options = (adv.options & ~WC3_MAP_OBSERVER_MASK) | wc3_option_observers[row].flags;
    /* Join In Progress follows the popup: greyed and off under anything but Full Observers, as Bits() publishes it */
    AdvancedOptions_ShowCheck(ADV_JOIN, AdvancedOptions_Bits(), adv.multiplayer && AdvancedOptions_FullObservers(adv.options));
    AdvancedOptions_ShowDelay();
}

/* An Observer Delay popup row (menu_advanced_delay), wc3_option_observer_delay's order. */
void AdvancedOptions_SetDelay(uint32_t row) {
    if (row >= sizeof(wc3_option_observer_delay) / sizeof(*wc3_option_observer_delay)) {
        fprintf(stderr, "AdvancedOptions_SetDelay: no row %u\n", (unsigned)row);
        return;
    }
    adv.options = (adv.options & ~WC3_MAP_OBSERVERS_DELAY) | row << WC3_MAP_OBSERVERS_DELAY_SHIFT;
    AdvancedOptions_ShowDelay(); /* the title, also for the console command without a click */
}

/* A Visibility popup row (menu_advanced_visibility). */
void AdvancedOptions_SetVisibility(uint32_t row) {
    if (row >= sizeof(wc3_option_visibility) / sizeof(*wc3_option_visibility)) {
        fprintf(stderr, "AdvancedOptions_SetVisibility: no row %u\n", (unsigned)row);
        return;
    }
    adv.options = (adv.options & ~WC3_MAP_FOG_MASK) | wc3_option_visibility[row].flags;
}

void AdvancedOptions_Check_f(void) { UI_MenuIndex(AdvancedOptions_Check); }
void AdvancedOptions_Observers_f(void) { UI_MenuIndex(AdvancedOptions_SetObservers); }
void AdvancedOptions_Visibility_f(void) { UI_MenuIndex(AdvancedOptions_SetVisibility); }
void AdvancedOptions_Delay_f(void) { UI_MenuIndex(AdvancedOptions_SetDelay); }
void AdvancedOptions_Edition_f(void) { UI_MenuIndex(AdvancedOptions_SetEdition); }
