/*
 * hotkeys.c — the Options' Hotkeys page's game knowledge (docs/games/warcraft-3/hotkey-editor.md).
 *
 * Reforged's hotkey editor offers a Grid layout, QWER, ASDF and ZXCV on the command card's three rows, so a button's
 * key is where it sits; 1.29.2 has only a hand-edited CustomKeys.txt. The page writes that file (the game reads it,
 * g_custom_keys.c): Grid gives every button of the race, neutral and command profile files the letter of its cell,
 * and a change of one button sets one key of the file. A unit's cards are built from the data as the game builds
 * them (G_GetCommandButtons): the commands, what it researches, trains and upgrades to, its abilities, laid out by
 * CommandCard_Place.
 */
#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#ifndef _WIN32
#include <strings.h>
#endif

#include "hotkeys.h"

#define HOTKEYS_GRID_KEYS "QWERASDFZXCV" // the Grid layout's letter of each card cell, row by row from the top left
#define HOTKEYS_HIGHLIGHT "|cffffcc00" // the data's colour code around a tooltip's key letter
#define HOTKEYS_TIP_KEY " (" HOTKEYS_HIGHLIGHT "%c|r)" // what a rewritten tooltip ends in: its key, highlighted

/* A text growing as it is written. */
typedef struct {
    char *text;
    size_t at, size;
    char section[16];
    stbIniCache_t const *data;
} hotkeysText_t;

hotkeysRace_t const hotkeys_races[HOTKEYS_RACES] = {
    { "HUMAN", "Units\\HumanUnitFunc.txt", "CmdBuildHuman" },
    { "ORC", "Units\\OrcUnitFunc.txt", "CmdBuildOrc" },
    { "UNDEAD", "Units\\UndeadUnitFunc.txt", "CmdBuildUndead" },
    { "NIGHT_ELF", "Units\\NightElfUnitFunc.txt", "CmdBuildNightElf" },
};

hotkeysKeys_t const hotkeys_keys[3] = {
    { "Buttonpos", "Hotkey", "Tip" },
    { "Unbuttonpos", "Unhotkey", "Untip" },
    { "Researchbuttonpos", "Researchhotkey", "Researchtip" },
};

/* CustomKeysSample.txt's scope (every race's units, heroes, buildings, upgrades and abilities, and the shared
 * commands) and the neutral ones, the Taverns' heroes and the shops': Func files hold the positions, Strings the keys
 * and tips. Campaign and item buttons keep the data's keys. */
cstring_t const hotkeys_files[] = {
    "Units\\CommandFunc.txt",
    "Units\\CommandStrings.txt",
    "Units\\CommonAbilityFunc.txt",
    "Units\\CommonAbilityStrings.txt",
    "Units\\HumanUnitFunc.txt",
    "Units\\HumanUnitStrings.txt",
    "Units\\HumanAbilityFunc.txt",
    "Units\\HumanAbilityStrings.txt",
    "Units\\HumanUpgradeFunc.txt",
    "Units\\HumanUpgradeStrings.txt",
    "Units\\OrcUnitFunc.txt",
    "Units\\OrcUnitStrings.txt",
    "Units\\OrcAbilityFunc.txt",
    "Units\\OrcAbilityStrings.txt",
    "Units\\OrcUpgradeFunc.txt",
    "Units\\OrcUpgradeStrings.txt",
    "Units\\UndeadUnitFunc.txt",
    "Units\\UndeadUnitStrings.txt",
    "Units\\UndeadAbilityFunc.txt",
    "Units\\UndeadAbilityStrings.txt",
    "Units\\UndeadUpgradeFunc.txt",
    "Units\\UndeadUpgradeStrings.txt",
    "Units\\NightElfUnitFunc.txt",
    "Units\\NightElfUnitStrings.txt",
    "Units\\NightElfAbilityFunc.txt",
    "Units\\NightElfAbilityStrings.txt",
    "Units\\NightElfUpgradeFunc.txt",
    "Units\\NightElfUpgradeStrings.txt",
    "Units\\NeutralUnitFunc.txt",
    "Units\\NeutralUnitStrings.txt",
    "Units\\NeutralAbilityFunc.txt",
    "Units\\NeutralAbilityStrings.txt",
    NULL,
};

cstring_t const hotkeys_layout_names[HOTKEYS_LAYOUTS] = { "Classic", "Grid", "Custom" };

/* The commands every unit that moves has, in G_GetCommandButtons' order. */
static cstring_t const hotkeys_unit_commands[] = { "CmdMove", "CmdStop", "CmdHoldPos", "CmdAttack", "CmdPatrol" };

static bool HK_Append(hotkeysText_t *t, cstring_t format, ...) {
    va_list args;
    int need;
    va_start(args, format);
    need = vsnprintf(NULL, 0, format, args);
    va_end(args);
    if (need < 0) return false;
    if (t->at + (size_t)need + 1 > t->size) {
        size_t const size = MAX(t->size * 2, t->at + (size_t)need + 256);
        char *grown = realloc(t->text, size);
        if (!grown) {
            fprintf(stderr, "Hotkeys: out of memory for %u bytes\n", (unsigned)size);
            return false;
        }
        t->text = grown, t->size = size;
    }
    va_start(args, format);
    vsnprintf(t->text + t->at, t->size - t->at, format, args);
    va_end(args);
    t->at += (size_t)need;
    return true;
}

/* The Grid layout's letter of a card cell (0 to 11, row by row); 0 off the card. */
char Hotkeys_GridKey(int32_t cell) { return cell >= 0 && cell < COMMAND_CARD_CELLS ? HOTKEYS_GRID_KEYS[cell] : 0; }

/* The cell an "x,y" names, -1 for none. */
static int32_t HK_Cell(cstring_t pos) {
    int x, y;
    return pos && sscanf(pos, "%d,%d", &x, &y) == 2 && x >= 0 && x < COMMAND_CARD_COLUMNS && y >= 0 &&
           y < COMMAND_CARD_ROWS ? y * COMMAND_CARD_COLUMNS + x : -1;
}

/* A key's value as the player's card has it: the player's file first, then the data. */
cstring_t Hotkeys_Value(stbIniCache_t const *data, stbIniCache_t const *custom, cstring_t section, cstring_t key) {
    cstring_t const mine = custom ? Stb_IniCacheFind(custom, section, key) : NULL;
    return mine ? mine : Stb_IniCacheFind(data, section, key);
}

/* Whether a button has a key a player presses: Esc (Cancel) and passive buttons, which have none, are left alone. */
static bool HK_Pressable(cstring_t hotkey) { return hotkey && *hotkey && strcmp(hotkey, HOTKEYS_ESCAPE); }

/* A tooltip with its new key: the data marks the old letter inside a word (Train |cffffcc00F|rootman), which loses
 * its colour, and each tooltip (each level's of a comma list, whose texts may stand in quotes) ends in the new key, as
 * the grid files players share do. A list without quotes, as the data writes the hero abilities' and upgrades', used
 * to get the key at its end only, so every level but the last showed none. */
char *Hotkeys_Tip(cstring_t tip, char key) {
    hotkeysText_t t = { 0 };
    size_t const mark = strlen(HOTKEYS_HIGHLIGHT);
    bool quoted = tip[0] == '"', open = false; /* this level's text stands in quotes; p is inside them */
    for (cstring_t p = tip; *p; p++) {
        if (!strncasecmp(p, HOTKEYS_HIGHLIGHT, mark) && p[mark] && p[mark + 1] == '|' && (p[mark + 2] | 32) == 'r') {
            HK_Append(&t, "%c", p[mark]), p += mark + 2;
            continue;
        }
        if (quoted && *p == '"') {
            if (open) HK_Append(&t, HOTKEYS_TIP_KEY, key);
            open = !open;
        }
        if (!open && *p == ',') {
            if (!quoted) HK_Append(&t, HOTKEYS_TIP_KEY, key);
            quoted = p[1] == '"';
        }
        HK_Append(&t, "%c", *p);
    }
    if (!quoted) HK_Append(&t, HOTKEYS_TIP_KEY, key);
    return t.text ? t.text : calloc(1, 1);
}

/* A button's new key as its data's hotkey is written: one letter per level of a comma list (Hotkey=W,W,W). */
static void HK_Letters(cstring_t hot, char letter, char *out, size_t size) {
    size_t at = 0;
    out[at++] = letter;
    for (cstring_t p = hot; p && (p = strchr(p, ',')) && at + 2 < size; p++) out[at++] = ',', out[at++] = letter;
    out[at] = '\0';
}

/* One position key of the data: the winning assignment of a section gives its key and tooltip the cell's letter. */
static void HK_GridVisit(cstring_t section, cstring_t key, cstring_t value, void *context) {
    hotkeysText_t *t = context;
    FOR_LOOP(k, sizeof(hotkeys_keys) / sizeof(*hotkeys_keys)) {
        hotkeysKeys_t const *keys = &hotkeys_keys[k];
        cstring_t hot, tip;
        char letter, letters[64];
        if (strcasecmp(key, keys->pos) || Stb_IniCacheFind(t->data, section, key) != value) continue;
        if (!(letter = Hotkeys_GridKey(HK_Cell(value))) || !HK_Pressable(hot = Stb_IniCacheFind(t->data, section, keys->hotkey)))
            return;
        if (strcmp(t->section, section)) {
            HK_Append(t, "[%s]\n", section);
            snprintf(t->section, sizeof(t->section), "%s", section);
        }
        HK_Letters(hot, letter, letters, sizeof(letters));
        HK_Append(t, "%s=%s\n", keys->hotkey, letters);
        if ((tip = Stb_IniCacheFind(t->data, section, keys->tip))) {
            char *mine = Hotkeys_Tip(tip, letter);
            HK_Append(t, "%s=%s\n", keys->tip, mine);
            free(mine);
        }
    }
}

/* The Grid layout as a CustomKeys.txt text: every button of the data with a key gets its cell's letter. */
char *Hotkeys_Grid(stbIniCache_t const *data) {
    hotkeysText_t t = { .data = data };
    HK_Append(&t, "%s%s\n", HOTKEYS_MARK, hotkeys_layout_names[HOTKEYS_GRID]);
    Stb_IniCacheVisit(data, HK_GridVisit, &t);
    return t.text;
}

/* The line after p's, or the text's end. */
static cstring_t HK_NextLine(cstring_t p) {
    cstring_t const end = strchr(p, '\n');
    return end ? end + 1 : p + strlen(p);
}

/* Whether a line is the [section] header, or any header when section is NULL. */
static bool HK_Header(cstring_t line, cstring_t section) {
    size_t const n = section ? strlen(section) : 0;
    return line[0] == '[' && (!section || (!strncmp(line + 1, section, n) && line[n + 1] == ']'));
}

/* Whether a line assigns key, in any case, as the game's reader matches keys. */
static bool HK_Assigns(cstring_t line, cstring_t key) {
    size_t const n = strlen(key);
    cstring_t p = line + n;
    if (strncasecmp(line, key, n)) return false;
    while (*p == ' ') p++;
    return *p == '=';
}

/* A CustomKeys.txt text with one key set: every assignment of it in the section is replaced (the game's reader
 * answers with any of them), else it is added below the section's header, else the section is added at the end. A NULL
 * value takes every assignment of the key away (a button's Quick Cast back to Default). The player's other lines and
 * comments stay as they are. */
char *Hotkeys_Set(cstring_t text, cstring_t section, cstring_t key, cstring_t value) {
    hotkeysText_t t = { 0 };
    cstring_t first = NULL;
    bool inside = false, set = false;
    for (cstring_t line = text; *line; line = HK_NextLine(line))
        if (HK_Header(line, section)) {
            first = first ? first : line;
            for (cstring_t l = HK_NextLine(line); *l && !HK_Header(l, NULL); l = HK_NextLine(l)) set |= HK_Assigns(l, key);
        }
    for (cstring_t line = text, next; *line; line = next) {
        next = HK_NextLine(line);
        if (HK_Header(line, NULL)) inside = HK_Header(line, section);
        if (inside && HK_Assigns(line, key)) {
            if (value) HK_Append(&t, "%.*s=%s\n", (int)(strchr(line, '=') - line), line, value);
            continue;
        }
        HK_Append(&t, "%.*s", (int)(next - line), line);
        if (line == first && !set && value) HK_Append(&t, "%s%s=%s\n", next[-1] == '\n' ? "" : "\n", key, value);
    }
    if (!first && value) HK_Append(&t, "%s%s[%s]\n%s=%s\n", t.at && t.text[t.at - 1] != '\n' ? "\n" : "", t.at ? "\n" : "",
                          section, key, value);
    return t.text ? t.text : calloc(1, 1);
}

/* Whether a card's button has a Quick Cast of its own: an ability's (the rawcode's A) own button, with a key to press.
 * The commands, training, building and research keep their click (docs/games/warcraft-3/quick-cast.md); whether the
 * ability asks for a target is the game's code, not the data's, so a no-target spell has the row too and the row says
 * Quick Cast only acts on a target (docs/games/warcraft-3/hotkey-editor.md). */
bool Hotkeys_HasQuickCast(hotkeysUnit_t const *in, hotkeysButton_t const *b) {
    return b->keys == &hotkeys_keys[0] && b->section[0] == 'A' && strlen(b->section) == 4 &&
           Hotkeys_Value(in->data, in->custom, b->section, b->keys->hotkey);
}

/* A CustomKeys.txt text with one button's key set to letter, every level of it, and its tooltip made from the
 * data's (a tooltip the file already rewrote would end in two keys). */
char *Hotkeys_Bind(cstring_t text, stbIniCache_t const *data, cstring_t section, hotkeysKeys_t const *keys, char letter) {
    cstring_t const tip = Stb_IniCacheFind(data, section, keys->tip);
    char letters[64], *out, *mine, *both;
    HK_Letters(Stb_IniCacheFind(data, section, keys->hotkey), letter, letters, sizeof(letters));
    if (!(out = Hotkeys_Set(text, section, keys->hotkey, letters)) || !tip) return out;
    mine = Hotkeys_Tip(tip, letter), both = Hotkeys_Set(out, section, keys->tip, mine);
    free(mine), free(out);
    return both;
}

/* A button's name for the page: its Name, else its tooltip without colour codes (the commands have only tooltips),
 * else its section. An upgrade has one for each level, in quotes or not: the first, where the page's notes used to
 * name the whole list of one without quotes. */
void Hotkeys_Name(hotkeysUnit_t const *in, cstring_t section, string_t out, uint32_t size) {
    cstring_t const name = Stb_IniCacheFind(in->data, section, "Name");
    cstring_t const tip = name ? NULL : Stb_IniCacheFind(in->data, section, "Tip"), text = name ? name : tip;
    uint32_t at = 0;
    if (!size) return;
    if (!text) {
        snprintf(out, size, "%s", section);
        return;
    }
    for (cstring_t p = text; *p && at + 1 < size; p++) {
        if (p[0] == '|' && (p[1] | 32) == 'c' && strlen(p) >= 10) p += 9;
        else if (p[0] == '|' && (p[1] | 32) == 'r') p++;
        else if (*p == '"' ? p != text : *p == ',' && *text != '"') break; /* the first level's ends here */
        else if (*p != '"') out[at++] = *p;
    }
    out[at] = '\0';
}

/* Adds the buttons of a comma list with the given keys, those with a key a player presses. */
static void HK_AddList(hotkeysUnit_t const *in, cstring_t list, hotkeysKeys_t const *keys, hotkeysButton_t *out,
                       uint32_t *count) {
    char item[16];
    for (cstring_t p = list; p && *p && *count < HOTKEYS_MAX_BUTTONS; p += *p == ',') {
        size_t const n = strcspn(p, ",");
        snprintf(item, sizeof(item), "%.*s", (int)MIN(n, sizeof(item) - 1), p), p += n;
        if (*item && HK_Pressable(Hotkeys_Value(in->data, in->custom, item, keys->hotkey)))
            out[*count] = (hotkeysButton_t){ .keys = keys }, snprintf(out[(*count)++].section, sizeof(out->section), "%s", item);
    }
}

/* A unit's card as the data (and the player's file) lays it out, the buttons the card shows in card order with their
 * cells: the commands, the Build and Hero Abilities buttons, what it researches, trains and upgrades to, its
 * abilities; the build menu with what it builds; the learn menu with its hero abilities. The menus' Cancel holds 3,2. */
uint32_t Hotkeys_Card(hotkeysUnit_t const *in, hotkeysCard_t card, hotkeysButton_t *out) {
    hotkeysButton_t list[HOTKEYS_MAX_BUTTONS];
    int8_t from[HOTKEYS_MAX_BUTTONS], cells[HOTKEYS_MAX_BUTTONS];
    uint32_t count = 0, kept = 0;
    if (card == HOTKEYS_CARD_BUILD) HK_AddList(in, in->build, &hotkeys_keys[0], list, &count);
    if (card == HOTKEYS_CARD_LEARN) HK_AddList(in, in->heroabil, &hotkeys_keys[2], list, &count);
    if (card == HOTKEYS_CARD_COMMANDS) {
        FOR_LOOP(i, in->building ? 0 : sizeof(hotkeys_unit_commands) / sizeof(*hotkeys_unit_commands))
            HK_AddList(in, hotkeys_unit_commands[i], &hotkeys_keys[0], list, &count);
        if (in->build && *in->build) HK_AddList(in, in->cmdbuild, &hotkeys_keys[0], list, &count);
        if (in->heroabil && *in->heroabil) HK_AddList(in, "CmdSelectSkill", &hotkeys_keys[0], list, &count);
        /* 1.29.2's order for a type of its own (game/hud/card_order.c). The abilities used to come before the lists. */
        HK_AddList(in, Stb_IniCacheFind(in->data, in->unit, "Researches"), &hotkeys_keys[0], list, &count);
        HK_AddList(in, Stb_IniCacheFind(in->data, in->unit, "Trains"), &hotkeys_keys[0], list, &count);
        HK_AddList(in, Stb_IniCacheFind(in->data, in->unit, "Upgrade"), &hotkeys_keys[0], list, &count);
        HK_AddList(in, in->abilities, &hotkeys_keys[0], list, &count);
        HK_AddList(in, in->heroabil, &hotkeys_keys[0], list, &count);
        /* Only an uprooted Ancient has Eat Tree, and then none of its lists: the rooted card's buttons go first. */
        FOR_LOOP(i, in->building && count ? count - 1 : 0) {
            hotkeysButton_t const eat = list[i];
            if (strcmp(eat.section, "Aeat")) continue;
            memmove(list + i, list + i + 1, sizeof(*list) * (count - 1 - i));
            list[count - 1] = eat;
            break;
        }
    }
    FOR_LOOP(i, count) from[i] = (int8_t)HK_Cell(Hotkeys_Value(in->data, in->custom, list[i].section, list[i].keys->pos));
    CommandCard_Place(from, cells, count, card == HOTKEYS_CARD_COMMANDS ? 0 : 1u << (COMMAND_CARD_CELLS - 1));
    FOR_LOOP(i, count) if (cells[i] >= 0) out[kept] = list[i], out[kept++].cell = cells[i];
    return kept;
}

/* The other button of a card whose key is the same as button which's (as the player's card has them), -1 for none:
 * CustomKeyInfo.txt warns that only one of them works. */
int32_t Hotkeys_Conflict(hotkeysUnit_t const *in, hotkeysButton_t const *card, uint32_t count, uint32_t which) {
    cstring_t const mine = which < count ? Hotkeys_Value(in->data, in->custom, card[which].section, card[which].keys->hotkey) : NULL;
    FOR_LOOP(i, mine ? count : 0) {
        cstring_t const other = Hotkeys_Value(in->data, in->custom, card[i].section, card[i].keys->hotkey);
        if (i != which && other && toupper((unsigned char)*other) == toupper((unsigned char)*mine)) return (int32_t)i;
    }
    return -1;
}

/* The layout a CustomKeys.txt text holds while Custom Keyboard Shortcuts is on (on): the page's Grid as it wrote it,
 * else the player's own; Classic while it is off. */
hotkeysLayout_t Hotkeys_LayoutOf(cstring_t text, bool on) {
    char grid[64];
    snprintf(grid, sizeof(grid), "%s%s\n", HOTKEYS_MARK, hotkeys_layout_names[HOTKEYS_GRID]);
    return !on ? HOTKEYS_CLASSIC : text && !strncmp(text, grid, strlen(grid)) ? HOTKEYS_GRID : HOTKEYS_CUSTOM;
}
