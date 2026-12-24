#ifndef WC3_HOTKEYS_H
#define WC3_HOTKEYS_H

/* The Options' Hotkeys page's game knowledge (docs/games/warcraft-3/hotkey-editor.md): which profile files hold the
 * command buttons, the Grid layout (QWER, ASDF, ZXCV on the card's three rows), a unit's cards as the data lays them
 * out, and edits of a CustomKeys.txt text (docs/games/warcraft-3/custom-keys.md), the file the game reads. Pure:
 * the menu reads the files (options_hotkeys.c), these functions only turn texts into texts. */

#include "common/stb_slk.h"
#include "command_card.h"

#define HOTKEYS_FILE "CustomKeyBindings/CustomKeys.txt" // under <home>; the file the client sends (world_w3.c)
#define HOTKEYS_BACKUP "CustomKeyBindings/CustomKeys.bak.txt" // under <home>; a player's own file, before Grid replaced it
#define HOTKEYS_MARK "// Open Work Work hotkeys: " // first line of a file the page wrote, then its layout's name
#define HOTKEYS_MAX_BUTTONS 48 // buttons; a unit's card before layout: 5 commands, abilities, Trains and Researches
#define HOTKEYS_QUICK_CAST "QuickCast" // CustomKeys.txt key: a button's own Quick Cast, 1 on, 0 off, none the option's
#define HOTKEYS_ESCAPE "512" // CustomKeyInfo.txt's key code for Esc: the Cancel buttons', which no layout moves

/* The page's layouts, its Layout popup's items in order: the data's keys (Custom Keyboard Shortcuts off), the grid
 * the page writes, the player's own file. */
typedef enum {
    HOTKEYS_CLASSIC,
    HOTKEYS_GRID,
    HOTKEYS_CUSTOM,
    HOTKEYS_LAYOUTS,
} hotkeysLayout_t;

/* A unit's cards: its command card, the build menu of a builder, the learn menu of a hero. */
typedef enum {
    HOTKEYS_CARD_COMMANDS,
    HOTKEYS_CARD_BUILD,
    HOTKEYS_CARD_LEARN,
    HOTKEYS_CARDS,
} hotkeysCard_t;

/* A button's three profile keys: where it sits, its key, its tooltip. An ability's off button (Unbuttonpos) and a
 * hero's learn button (Researchbuttonpos) have their own. */
typedef struct {
    cstring_t pos, hotkey, tip;
} hotkeysKeys_t;

/* A race of the page's Race popup: its name in the UI strings, the profile file listing its units, its Build
 * command. */
typedef struct {
    cstring_t name, units, build;
} hotkeysRace_t;

/* What a unit's cards are made of: the data (profile files, Func and Strings), the player's file (NULL for the
 * Classic layout), the unit's rows of UnitAbilities.slk (abilList, heroAbilList) and UnitBalance.slk (isbldg), its
 * Builds list and its race's Build command. */
typedef struct {
    stbIniCache_t const *data, *custom;
    cstring_t unit, abilities, heroabil, build, cmdbuild;
    bool building;
} hotkeysUnit_t;

/* One button of a card: its section, which of its keys the card shows, and the cell it takes after layout. */
typedef struct {
    char section[16];
    hotkeysKeys_t const *keys;
    int8_t cell;
} hotkeysButton_t;

#define HOTKEYS_RACES 4 // races; the Race popup's: Human, Orc, Undead, Night Elf
extern hotkeysRace_t const hotkeys_races[HOTKEYS_RACES];
extern hotkeysKeys_t const hotkeys_keys[3]; /* Buttonpos, Unbuttonpos, Researchbuttonpos and theirs */
extern cstring_t const hotkeys_files[];     /* the profile files Grid moves the buttons of, NULL-terminated */
extern cstring_t const hotkeys_layout_names[HOTKEYS_LAYOUTS];

char Hotkeys_GridKey(int32_t cell);
cstring_t Hotkeys_Value(stbIniCache_t const *data, stbIniCache_t const *custom, cstring_t section, cstring_t key);
char *Hotkeys_Grid(stbIniCache_t const *data);
char *Hotkeys_Set(cstring_t text, cstring_t section, cstring_t key, cstring_t value);
char *Hotkeys_Tip(cstring_t tip, char key);
char *Hotkeys_Bind(cstring_t text, stbIniCache_t const *data, cstring_t section, hotkeysKeys_t const *keys, char letter);
void Hotkeys_Name(hotkeysUnit_t const *in, cstring_t section, string_t out, uint32_t size);
uint32_t Hotkeys_Card(hotkeysUnit_t const *in, hotkeysCard_t card, hotkeysButton_t *out);
int32_t Hotkeys_Conflict(hotkeysUnit_t const *in, hotkeysButton_t const *card, uint32_t count, uint32_t which);
hotkeysLayout_t Hotkeys_LayoutOf(cstring_t text, bool on);
bool Hotkeys_HasQuickCast(hotkeysUnit_t const *in, hotkeysButton_t const *b);

#endif
