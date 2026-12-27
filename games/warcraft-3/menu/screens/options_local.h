#ifndef OPTIONS_LOCAL_H
#define OPTIONS_LOCAL_H

/* The main menu's Options screen, shared by its sources: options_menu.c shows a page and answers the commands,
 * options_pages.c makes the pages and their tabs, options_controls.c keeps every control and its cvar in step and
 * options_hotkeys.c is the Hotkeys page. common/options_pages.h lists what stands on a page, for the in-game dialog too
 * (docs/design/patterns/options-pages.md). */

#include "../menu_local.h"
#include "../generated/options_menu.h"
#include "common/options_pages.h"

/* options_menu.c */
#define OPTIONS_QUENCHING OPTP_COUNT // page; the Quenching Mod, the last tab, which the main menu's own button opens too
#define OPTIONS_EDGE 0.045f // FDF units: from the wide panel's side to its rows, past the border's art
#define OPTIONS_TABS (OPTP_COUNT + 1)
#define OPTIONS_HOTKEYS OPTIONS_TABS // page; Hotkeys, which opens from Gameplay and has no tab
void OptionsMenu_ShowPage(uint32_t page); /* an optionsPageId_t, OPTIONS_QUENCHING or OPTIONS_HOTKEYS */
void OptionsMenu_SetPopupItems(frameDef_t *popup, frameDef_t *menu, optionsMenuItem_t const *items, uint32_t count,
                               uint32_t selected);

/* options_pages.c */
optionsArt_t OptionsMenu_Art(OptionsMenu_t const *menu);
/* A tab's page, from 0. Inline, for the tables are each source's own copy and a setting is known by its address: a page of
 * another source's had every language in its list and not the installed ones. */
static inline optionsPage_t const *OptionsMenu_Page(uint32_t tab) { return tab < OPTP_COUNT ? &options_pages[tab] : &quenching_page; }
bool OptionsMenu_BuildPages(OptionsMenu_t const *menu);
void OptionsMenu_ShowTabs(OptionsMenu_t const *menu, uint32_t up);
void OptionsMenu_RefreshPages(OptionsMenu_t const *menu, frameDef_t const *panel); /* the page's that is up */
void OptionsMenu_ShowQuenching(void); /* what the Quenching Mod page says is installed */
extern bool options_console; /* options_pages.c, and the lines its pages left out */
extern uint32_t options_skip;

/* options_controls.c */
void OptionsMenu_InitControls(OptionsMenu_t const *menu);
void OptionsMenu_RefreshControls(OptionsMenu_t const *menu);
void OptionsMenu_KeepSettings(void);
void OptionsMenu_PutBackSettings(void);
void OptionsMenu_SetKept(optionsControlId_t id, cstring_t value);

/* options_hotkeys.c (docs/games/warcraft-3/hotkey-editor.md) */
void OptionsMenu_InitHotkeys(OptionsMenu_t const *menu);
void OptionsMenu_OpenHotkeys(void);
bool OptionsMenu_HotkeysKey(int key);

#endif
