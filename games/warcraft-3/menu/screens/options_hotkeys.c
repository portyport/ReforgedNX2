/*
 * menu/screens/options_hotkeys.c — the Options' Hotkeys page (docs/games/warcraft-3/hotkey-editor.md).
 *
 * Layout picks the data's keys (Classic: Custom Keyboard Shortcuts off), the Grid (QWER, ASDF, ZXCV on the card's
 * rows) or the player's own CustomKeys.txt (Custom). Race, Units, Unit and Card choose one of a unit's cards, shown
 * below as the 4 by 3 card with each button's icon and key; a click on a button and a key press rebinds it, and a key
 * another button of that card has is named as a conflict. The clicked button stays chosen: an ability's gets a Quick
 * Cast row of its own (Default, On, Off; Space cycles it), kept in the file as QuickCast=1 or 0. Every change is
 * written to <home>/CustomKeyBindings/CustomKeys.txt at once, the file the game reads at each map
 * (docs/games/warcraft-3/custom-keys.md); a player's own file is kept as CustomKeys.bak.txt before the page first
 * replaces it.
 *
 * OptionsMenu.fdf has no such page, so its rows are made as every other page's of ours are (common/options_pages.h),
 * and a button beside the Gameplay page's Custom Keyboard Shortcuts opens it. The card is native command buttons, which
 * no glue FDF defines, so its cells are made here (.claude/rules/ui.md).
 */
#include "../menu_screen.h"
#include "options_local.h"
#include "common/hotkeys.h"

#define HK_PREFIX "Hotkeys" // frame-name prefix; the card's frames are Hotkeys<name>, as the page's are (hk_page)
#define HK_MAX_UNITS 32 // units; one popup's items (UI_MAX_MENU_ITEMS), and a race has fewer of each kind
#define HK_KEY_ESCAPE 27 // SDL keycode of Esc: stops waiting for a key
#define HK_KEY_SPACE 32 // SDL keycode of Space: cycles the chosen ability's Quick Cast; no button's key is a space

/* The page's popup rows, from the top. */
typedef enum {
    HK_ROW_LAYOUT,
    HK_ROW_RACE,
    HK_ROW_KIND,
    HK_ROW_UNIT,
    HK_ROW_CARD,
    HK_ROW_QUICK, /* the chosen ability's Quick Cast, hidden without one */
    HK_ROWS,
} hkRow_t;

/* The Units popup's kinds, and how a unit of a race's file is told apart: a hero's rawcode starts with a capital,
 * a building is marked in UnitBalance.slk (TFT) or UnitUI.slk (RoC). */
typedef enum {
    HK_HEROES,
    HK_UNITS,
    HK_BUILDINGS,
    HK_KINDS,
} hkKind_t;

/* The Quick Cast row's items in order, its command's values: the Interface option's, the button's own on and off. */
typedef enum {
    HK_QC_DEFAULT,
    HK_QC_ON,
    HK_QC_OFF,
    HK_QC_CHOICES,
} hkQuickCast_t;

/* A unit's row of UnitAbilities.slk. */
typedef struct {
    uint32_t id;
    char *abil, *hero;
} hkAbilities_t;

/* A unit's building flag, of UnitBalance.slk or UnitUI.slk. */
typedef struct {
    uint32_t id;
    bool bldg;
} hkBuilding_t;

/* The page's state, for the life of the menu library: the data is read once, the player's file at each Options init
 * and after each write. */
static struct {
    stbIniCache_t data, custom;
    char *text; /* the player's CustomKeys.txt, NULL without one */
    hkAbilities_t *abil;
    hkBuilding_t *bldg[2];
    uint32_t nabil, nbldg[2];
    bool loaded;
    uint32_t race, kind, unit, card;
    char units[HK_MAX_UNITS][8];
    uint32_t nunits;
    hotkeysButton_t buttons[HOTKEYS_MAX_BUTTONS];
    uint32_t nbuttons;
    int32_t chosen;   /* the button waiting for its key, -1 for none */
    int32_t selected; /* the button last clicked, whose Quick Cast the row shows; -1 for none */
    frameDef_t *rows[HK_ROWS][2], *cells[COMMAND_CARD_CELLS], *keys[COMMAND_CARD_CELLS], *status;
    frameDef_t *plates[COMMAND_CARD_CELLS]; /* the dark square under each key letter */
    char note[sizeof(PATHSTR) + 64]; /* what the last change did, shown beside the card until the next; holds a path */
} hk = { .chosen = -1, .selected = -1 };

static slkField_t const hk_abil_schema[] = {
    { "", offsetof(hkAbilities_t, id), STB_SLK_FOURCC },
    { "abilList", offsetof(hkAbilities_t, abil), STB_SLK_STR },
    { "heroAbilList", offsetof(hkAbilities_t, hero), STB_SLK_STR },
    { NULL },
};

static slkField_t const hk_bldg_schema[] = {
    { "", offsetof(hkBuilding_t, id), STB_SLK_FOURCC },
    { "isbldg", offsetof(hkBuilding_t, bldg), STB_SLK_BOOL },
    { NULL },
};

/* The rows as a page of the Options lists its settings. None of them is a cvar: HK_SetRow gives each its items and its
 * command, and the first member is only what its frames are named after. */
static optionsControl_t const hk_controls[HK_ROWS] = {
    [HK_ROW_LAYOUT] = { HK_PREFIX "Layout", OPT_CHOICE, 0, "Layout:" },
    [HK_ROW_RACE] = { HK_PREFIX "Race", OPT_CHOICE, 0, "COLON_RACE" },
    [HK_ROW_KIND] = { HK_PREFIX "Kind", OPT_CHOICE, 0, "Units:" },
    [HK_ROW_UNIT] = { HK_PREFIX "Unit", OPT_CHOICE, 0, "Unit:" },
    [HK_ROW_CARD] = { HK_PREFIX "Card", OPT_CHOICE, 0, "Card:" },
    [HK_ROW_QUICK] = { HK_PREFIX "QuickCast", OPT_CHOICE, 0, "Quick Cast:" },
};
#define HK_LINE(ROW) { OPTL_CONTROL, NULL, &hk_controls[ROW] }
static optionsLine_t const hk_lines[] = {
    { OPTL_NOTE, "Click a button below, then press its new key." },
    HK_LINE(HK_ROW_LAYOUT),
    HK_LINE(HK_ROW_RACE),
    HK_LINE(HK_ROW_KIND),
    HK_LINE(HK_ROW_UNIT),
    HK_LINE(HK_ROW_CARD),
    HK_LINE(HK_ROW_QUICK),
};
static optionsPage_t const hk_page = OPT_PAGE(HK_PREFIX, "hotkeys", "Hotkeys", NULL, hk_lines);

static cstring_t const hk_kind_names[HK_KINDS] = { "SCORESCREEN_TAB2", "SCORESCREEN_TAB1", "Buildings" };
static cstring_t const hk_qc_values[HK_QC_CHOICES] = { NULL, "1", "0" }; /* QuickCast= of each choice; Default: none */

/* A file of the data, NUL-terminated, or of the player's folder by its full path; NULL when there is none. */
static char *HK_Read(cstring_t name) {
    void *buf = NULL;
    int const size = mi.FS_ReadFile(name, &buf);
    char *text = size >= 0 && buf ? malloc((size_t)size + 1) : NULL;
    if (text) memcpy(text, buf, (size_t)size), text[size] = '\0';
    if (buf) mi.FS_FreeFile(buf);
    return text;
}

static uint32_t HK_Slk(cstring_t name, slkField_t const *schema, void **rows, uint32_t stride) {
    char *text = HK_Read(name);
    uint32_t const n = text ? Stb_SlkLoadBuffer(text, schema, rows, stride) : 0;
    if (!text) mi.Printf("Hotkeys: no %s\n", name);
    free(text);
    return n;
}

/* The profile files the page knows the buttons of, as one text, and the unit tables; once per run of the library. */
static void HK_LoadData(void) {
    /* Where 3.0 has most abilities' and units' icons (common/casc_tables.inc); no button's place, so not Grid's to move. */
    static cstring_t const icons[] = { "Units\\CampaignAbilityFunc.txt", "Units\\CampaignUnitFunc.txt" };
    size_t at = 0;
    uint32_t files = 0;
    char *all = NULL, *grown;
    if (hk.loaded) return;
    hk.loaded = true;
    while (hotkeys_files[files]) files++;
    FOR_LOOP(i, files + sizeof(icons) / sizeof(*icons)) {
        cstring_t const *file = i < files ? &hotkeys_files[i] : &icons[i - files];
        char *text = HK_Read(*file);
        size_t const n = text ? strlen(text) : 0;
        if (!text) {
            mi.Printf("Hotkeys: no %s\n", *file);
            continue;
        }
        if ((grown = realloc(all, at + n + 2))) all = grown, memcpy(all + at, text, n), at += n, all[at++] = '\n';
        else mi.Printf("Hotkeys: out of memory for %s\n", *file);
        free(text);
    }
    if (all) all[at] = '\0', Stb_IniCacheLoadBuffer(&hk.data, all);
    free(all);
    hk.nabil = HK_Slk("Units\\UnitAbilities.slk", hk_abil_schema, (void **)&hk.abil, sizeof(*hk.abil));
    hk.nbldg[0] = HK_Slk("Units\\UnitBalance.slk", hk_bldg_schema, (void **)&hk.bldg[0], sizeof(**hk.bldg));
    hk.nbldg[1] = HK_Slk("Units\\UnitUI.slk", hk_bldg_schema, (void **)&hk.bldg[1], sizeof(**hk.bldg));
}

static void HK_Path(cstring_t rel, string_t out, uint32_t size) { mi.UserPath(rel, out, size); }

/* The player's CustomKeys.txt again, after a write or at an Options init. */
static void HK_LoadCustom(void) {
    PATHSTR path;
    HK_Path(HOTKEYS_FILE, path, sizeof(path));
    free(hk.text);
    Stb_IniCacheFree(&hk.custom);
    if ((hk.text = HK_Read(path))) Stb_IniCacheLoadBuffer(&hk.custom, hk.text);
}

static hotkeysLayout_t HK_Layout(void) {
    cstring_t const on = mi.Cvar_String("cl_custom_keys", "0");
    return Hotkeys_LayoutOf(hk.text, on && atoi(on));
}

/* Writes a file of the player's folder; false, with the note saying so, when it cannot. */
static bool HK_Write(cstring_t rel, cstring_t text) {
    PATHSTR path;
    HK_Path(rel, path, sizeof(path));
    if (mi.FS_WriteFile(path, text, (int)strlen(text))) return true;
    snprintf(hk.note, sizeof(hk.note), "|cffff4040Could not write %s.|r", path);
    return false;
}

/* The player's own file (not one the page wrote as Grid) is kept before the page replaces it. */
static bool HK_Backup(void) {
    if (!hk.text || Hotkeys_LayoutOf(hk.text, true) == HOTKEYS_GRID || !HK_Write(HOTKEYS_BACKUP, hk.text)) return false;
    snprintf(hk.note, sizeof(hk.note), "Your CustomKeys.txt is kept as CustomKeys.bak.txt.");
    return true;
}

static stbIniCache_t const *HK_Custom(void) { return HK_Layout() == HOTKEYS_CLASSIC ? NULL : &hk.custom; }

static hkAbilities_t const *HK_Abilities(cstring_t unit) {
    FOR_LOOP(i, hk.nabil) if (hk.abil[i].id == FS_SLKKey(unit)) return &hk.abil[i];
    return NULL;
}

static bool HK_IsBuilding(cstring_t unit) {
    FOR_LOOP(t, 2) FOR_LOOP(i, hk.nbldg[t]) if (hk.bldg[t][i].id == FS_SLKKey(unit) && hk.bldg[t][i].bldg) return true;
    return false;
}

static hkKind_t HK_KindOf(cstring_t unit) {
    return unit[0] >= 'A' && unit[0] <= 'Z' ? HK_HEROES : HK_IsBuilding(unit) ? HK_BUILDINGS : HK_UNITS;
}

/* The chosen unit as the data describes it, for hotkeys.c. */
static hotkeysUnit_t HK_Unit(void) {
    cstring_t const unit = hk.unit < hk.nunits ? hk.units[hk.unit] : "";
    hkAbilities_t const *abil = HK_Abilities(unit);
    return (hotkeysUnit_t){ .data = &hk.data, .custom = HK_Custom(), .unit = unit, .abilities = abil ? abil->abil : NULL,
                            .heroabil = abil ? abil->hero : NULL, .build = Stb_IniCacheFind(&hk.data, unit, "Builds"),
                            .cmdbuild = hotkeys_races[hk.race].build, .building = HK_IsBuilding(unit) };
}

/* Collects the race's units of the chosen kind, in the order of its profile file. */
static void HK_UnitVisit(cstring_t section, cstring_t key, cstring_t value, void *context) {
    (void)key, (void)value, (void)context;
    if (hk.nunits >= HK_MAX_UNITS || strlen(section) != 4 || HK_KindOf(section) != hk.kind) return;
    FOR_LOOP(i, hk.nunits) if (!strcmp(hk.units[i], section)) return;
    snprintf(hk.units[hk.nunits++], sizeof(*hk.units), "%s", section);
}

static void HK_ListUnits(void) {
    char *text = HK_Read(hotkeys_races[hk.race].units);
    stbIniCache_t file = { 0 };
    hk.nunits = 0;
    if (text && Stb_IniCacheLoadBuffer(&file, text)) Stb_IniCacheVisit(&file, HK_UnitVisit, NULL);
    else mi.Printf("Hotkeys: no %s\n", hotkeys_races[hk.race].units);
    Stb_IniCacheFree(&file);
    free(text);
}

/* A popup row's items and command, the item `selected` shown; without items the row is hidden. */
static void HK_SetRow(hkRow_t row, optionsMenuItem_t const *items, uint32_t count, uint32_t selected, cstring_t what) {
    frameDef_t *popup = hk.rows[row][1], *menu = popup ? UI_FindChildFrame(popup, popup->Popup.MenuFrame) : NULL;
    if (!hk.rows[row][0] || !menu) return;
    UI_SetHidden(hk.rows[row][0], !count), UI_SetHidden(popup, !count);
    if (!count) return;
    OptionsMenu_SetPopupItems(popup, menu, items, count, selected);
    UI_SetOnClick(menu, "menu_hotkeys %s %%u", what);
}

/* The chosen button's Quick Cast choice in the file; Default without one, and for every button under Classic. */
static hkQuickCast_t HK_QuickCastOf(hotkeysUnit_t const *unit, hotkeysButton_t const *b) {
    cstring_t const v = Hotkeys_Value(unit->data, unit->custom, b->section, HOTKEYS_QUICK_CAST);
    return !v ? HK_QC_DEFAULT : !strcmp(v, "1") ? HK_QC_ON : !strcmp(v, "0") ? HK_QC_OFF : HK_QC_DEFAULT;
}

/* The chosen ability, NULL when the chosen button has no Quick Cast of its own (a command, a train button). */
static hotkeysButton_t const *HK_QuickCastButton(hotkeysUnit_t const *unit) {
    hotkeysButton_t const *b = hk.selected >= 0 ? &hk.buttons[hk.selected] : NULL;
    return b && Hotkeys_HasQuickCast(unit, b) ? b : NULL;
}

/* The Quick Cast row, for the chosen ability only: Default names what the Interface page's option makes of it, so the
 * player sees what the button does without leaving the page (game-design skill, menus-and-screens.md: show the state
 * where it is changed). */
static void HK_QuickCastRow(hotkeysUnit_t const *unit) {
    static char fallback[48];
    cstring_t const on = mi.Cvar_String("cl_quick_cast", "0");
    hotkeysButton_t const *b = HK_QuickCastButton(unit);
    optionsMenuItem_t const items[HK_QC_CHOICES] = {
        { fallback, HK_QC_DEFAULT },
        { "On", HK_QC_ON },
        { "Off", HK_QC_OFF },
    };
    snprintf(fallback, sizeof(fallback), "Default (%s)", on && atoi(on) ? "On" : "Off");
    HK_SetRow(HK_ROW_QUICK, items, b ? HK_QC_CHOICES : 0, b ? HK_QuickCastOf(unit, b) : 0, "quickcast");
}

/* A button's icon. An upgrade's Art is a list, one icon for each level, and the card shows the first; the whole list
 * used to be taken as one file name, which drew the missing texture's pink square (#3243). The commands' Art is a
 * war3skins.txt key (CommandMove), the others' a path. */
static uint32_t HK_Icon(hotkeysUnit_t const *unit, hotkeysButton_t const *b) {
    cstring_t const list = Hotkeys_Value(unit->data, unit->custom, b->section,
                                         b->keys == &hotkeys_keys[2] ? "Researchart" : "Art");
    PATHSTR art;
    if (!list) return 0;
    snprintf(art, sizeof(art), "%.*s", (int)strcspn(list, ","), list);
    return UI_LoadTexture(art, !strchr(art, '\\'));
}

/* Every row from the data and the player's file, then the card. */
static void HK_Refresh(void) {
    static char names[HK_MAX_UNITS + HOTKEYS_CARDS][64];
    optionsMenuItem_t items[HK_MAX_UNITS];
    hotkeysUnit_t const unit = HK_Unit();
    uint32_t n = 0, card = 0;
    bool shown = false;
    FOR_LOOP(i, HOTKEYS_LAYOUTS) items[i] = (optionsMenuItem_t){ hotkeys_layout_names[i], (int32_t)i };
    HK_SetRow(HK_ROW_LAYOUT, items, HOTKEYS_LAYOUTS, HK_Layout(), "layout");
    FOR_LOOP(i, HOTKEYS_RACES) items[i] = (optionsMenuItem_t){ hotkeys_races[i].name, (int32_t)i };
    HK_SetRow(HK_ROW_RACE, items, HOTKEYS_RACES, hk.race, "race");
    FOR_LOOP(i, HK_KINDS) items[i] = (optionsMenuItem_t){ hk_kind_names[i], (int32_t)i };
    HK_SetRow(HK_ROW_KIND, items, HK_KINDS, hk.kind, "kind");
    FOR_LOOP(i, hk.nunits) {
        Hotkeys_Name(&unit, hk.units[i], names[i], sizeof(names[i]));
        items[i] = (optionsMenuItem_t){ names[i], (int32_t)i };
    }
    HK_SetRow(HK_ROW_UNIT, items, hk.nunits, hk.unit, "unit");
    /* The cards the unit has: its own, named after it, the build menu and the learn menu, named as the buttons that
     * open them are. */
    FOR_LOOP(c, HOTKEYS_CARDS) {
        cstring_t const opener = c == HOTKEYS_CARD_BUILD ? unit.cmdbuild : "CmdSelectSkill";
        hotkeysButton_t probe[HOTKEYS_MAX_BUTTONS];
        if (c != HOTKEYS_CARD_COMMANDS && !Hotkeys_Card(&unit, (hotkeysCard_t)c, probe)) continue;
        Hotkeys_Name(&unit, c == HOTKEYS_CARD_COMMANDS ? unit.unit : opener, names[HK_MAX_UNITS + c], sizeof(*names));
        if (hk.card == c) card = n, shown = true;
        items[n++] = (optionsMenuItem_t){ names[HK_MAX_UNITS + c], (int32_t)c };
    }
    if (!shown) hk.card = HOTKEYS_CARD_COMMANDS, card = 0;
    HK_SetRow(HK_ROW_CARD, items, hk.nunits ? n : 0, card, "card");
    hk.nbuttons = hk.nunits ? Hotkeys_Card(&unit, hk.card, hk.buttons) : 0;
    if (hk.chosen >= (int32_t)hk.nbuttons) hk.chosen = -1;
    if (hk.selected >= (int32_t)hk.nbuttons) hk.selected = -1;
    HK_QuickCastRow(&unit);
    FOR_LOOP(i, COMMAND_CARD_CELLS) if (hk.cells[i]) UI_SetHidden(hk.cells[i], true), UI_SetText(hk.keys[i], "%s", "");
    FOR_LOOP(i, hk.nbuttons) {
        hotkeysButton_t const *b = &hk.buttons[i];
        cstring_t const key = Hotkeys_Value(unit.data, unit.custom, b->section, b->keys->hotkey);
        bool const clash = Hotkeys_Conflict(&unit, hk.buttons, hk.nbuttons, i) >= 0;
        if (!hk.cells[b->cell]) continue;
        UI_SetHidden(hk.cells[b->cell], false);
        hk.cells[b->cell]->Texture.Image = HK_Icon(&unit, b);
        UI_SetText(hk.keys[b->cell], "%s%c%s", clash ? "|cffff4040" : "", hk.chosen == (int32_t)i ? '?' : key ? *key : ' ',
                   clash ? "|r" : "");
        UI_SetHidden(hk.plates[b->cell], !key && hk.chosen != (int32_t)i); /* no empty dark square */
    }
    if (hk.status) UI_SetText(hk.status, "%s", hk.note);
}

/* The note for a button just bound: its new key, and the button of the card that has it too. */
static void HK_NoteConflict(uint32_t which) {
    hotkeysUnit_t const unit = HK_Unit();
    int32_t const other = Hotkeys_Conflict(&unit, hk.buttons, hk.nbuttons, which);
    char mine[64], theirs[64];
    Hotkeys_Name(&unit, hk.buttons[which].section, mine, sizeof(mine));
    if (other < 0) {
        snprintf(hk.note, sizeof(hk.note), "%s is now on its new key.", mine);
        return;
    }
    Hotkeys_Name(&unit, hk.buttons[other].section, theirs, sizeof(theirs));
    snprintf(hk.note, sizeof(hk.note), "|cffff4040Conflict:|r %s and %s share a key on this card; only one will work.",
             mine, theirs);
}

/* Replaces the file with text and reads it back; the option goes on, as the file is now what the player chose. Like the
 * file it stays when Options is cancelled. */
static void HK_Save(char *text) {
    if (text && HK_Write(HOTKEYS_FILE, text)) OptionsMenu_SetKept(OPTC_CUSTOM_KEYS, "1");
    free(text);
    HK_LoadCustom();
}

/* The page's file as the base of a change: the Grid becomes Custom once a button is moved off it, the player's own
 * file stays theirs. A change made under Classic (classic) starts from the data's keys, the player's file, which is
 * off, kept aside. */
static char *HK_Base(bool classic) {
    char mark[64];
    snprintf(mark, sizeof(mark), "%s%s\n", HOTKEYS_MARK, hotkeys_layout_names[HOTKEYS_CUSTOM]);
    if (classic || !hk.text) {
        if (classic) HK_Backup();
        return strdup(mark);
    }
    if (Hotkeys_LayoutOf(hk.text, true) == HOTKEYS_GRID) {
        char *text = malloc(strlen(mark) + strlen(hk.text) + 1);
        if (text) strcpy(text, mark), strcat(text, strchr(hk.text, '\n') + 1);
        return text;
    }
    return strdup(hk.text);
}

/* The note for the chosen ability's Quick Cast: what its key does now, named in words beside the row (the card shows
 * no mark of it). */
static void HK_NoteQuickCast(hotkeysUnit_t const *unit, hotkeysButton_t const *b) {
    cstring_t const on = mi.Cvar_String("cl_quick_cast", "0");
    hkQuickCast_t const choice = HK_QuickCastOf(unit, b);
    char name[64];
    Hotkeys_Name(unit, b->section, name, sizeof(name));
    if (choice == HK_QC_DEFAULT)
        snprintf(hk.note, sizeof(hk.note), "%s follows the Interface page's Quick Cast (%s).", name,
                 on && atoi(on) ? "On" : "Off");
    else
        snprintf(hk.note, sizeof(hk.note), "Quick Cast %s for %s only: its key %s.", choice == HK_QC_ON ? "on" : "off",
                 name, choice == HK_QC_ON ? "casts at the cursor when it needs a target" : "waits for the click");
}

/* The chosen ability's Quick Cast set to `choice` in the file, which, as a rebind, becomes the player's Custom one. */
static void HK_SetQuickCast(hkQuickCast_t choice) {
    hotkeysUnit_t const unit = HK_Unit();
    hotkeysButton_t const *b = HK_QuickCastButton(&unit);
    char *base;
    if (!b || choice >= HK_QC_CHOICES) return;
    base = HK_Base(HK_Layout() == HOTKEYS_CLASSIC);
    HK_Save(base ? Hotkeys_Set(base, b->section, HOTKEYS_QUICK_CAST, hk_qc_values[choice]) : NULL);
    free(base);
    hotkeysUnit_t const now = HK_Unit(); /* a change under Classic made the file Custom: read it, not the data alone */
    HK_NoteQuickCast(&now, b);
}

static void HK_SetLayout(hotkeysLayout_t layout) {
    hk.chosen = -1, hk.note[0] = '\0';
    if (layout == HOTKEYS_CLASSIC) OptionsMenu_SetKept(OPTC_CUSTOM_KEYS, "0");
    if (layout == HOTKEYS_GRID) {
        HK_Backup();
        HK_Save(Hotkeys_Grid(&hk.data));
    }
    if (layout == HOTKEYS_CUSTOM && hk.text && Hotkeys_LayoutOf(hk.text, true) == HOTKEYS_CUSTOM)
        OptionsMenu_SetKept(OPTC_CUSTOM_KEYS, "1");
    else if (layout == HOTKEYS_CUSTOM) HK_Save(HK_Base(false));
}

/* menu_hotkeys <row> <value>: a popup's pick or a click on the card (docs/games/warcraft-3/hotkey-editor.md). */
void OptionsMenu_Hotkeys(void) {
    cstring_t const what = mi.Cmd_Argv(1);
    uint32_t const value = (uint32_t)atoi(mi.Cmd_Argv(2));
    if (!strcmp(what, "layout") && value < HOTKEYS_LAYOUTS) HK_SetLayout((hotkeysLayout_t)value);
    else if (!strcmp(what, "quickcast") && value < HK_QC_CHOICES) hk.chosen = -1, HK_SetQuickCast((hkQuickCast_t)value);
    else if (!strcmp(what, "race") && value < HOTKEYS_RACES) hk.race = value, hk.unit = 0, hk.card = 0, HK_ListUnits();
    else if (!strcmp(what, "kind") && value < HK_KINDS) hk.kind = value, hk.unit = 0, hk.card = 0, HK_ListUnits();
    else if (!strcmp(what, "unit") && value < hk.nunits) hk.unit = value, hk.card = 0;
    else if (!strcmp(what, "card") && value < HOTKEYS_CARDS) hk.card = value;
    else if (!strcmp(what, "cell") && value < COMMAND_CARD_CELLS) {
        hk.chosen = -1;
        FOR_LOOP(i, hk.nbuttons) if (hk.buttons[i].cell == (int8_t)value) hk.chosen = (int32_t)i;
        hk.selected = hk.chosen;
        if (hk.chosen >= 0) {
            char name[64];
            hotkeysUnit_t const unit = HK_Unit();
            Hotkeys_Name(&unit, hk.buttons[hk.chosen].section, name, sizeof(name));
            snprintf(hk.note, sizeof(hk.note), "Press the new key for %s (Esc keeps it%s).", name,
                     HK_QuickCastButton(&unit) ? "; Space sets its Quick Cast" : "");
        }
    } else mi.Printf("menu_hotkeys: no %s %s\n", what, mi.Cmd_Argv(2));
    if (strcmp(what, "cell") && strcmp(what, "quickcast")) hk.selected = -1; /* another card: nothing chosen on it */
    HK_Refresh();
}

/* A key press while a button waits for its key: a letter or digit binds it, Esc keeps the old one. Space cycles the
 * chosen ability's Quick Cast, Default, On, Off, waiting or not: the keyboard's way to the row, since the page has no
 * focus to move, and no button's key is a space (game-design skill, accessibility.md: every action reachable from one
 * input). Returns whether the page took the key. */
bool OptionsMenu_HotkeysKey(int key) {
    hotkeysButton_t const *b = hk.chosen >= 0 ? &hk.buttons[hk.chosen] : NULL;
    char const letter = key >= 'a' && key <= 'z' ? (char)(key - 'a' + 'A') : key >= '0' && key <= '9' ? (char)key : 0;
    hotkeysUnit_t const unit = HK_Unit();
    hotkeysButton_t const *qc = HK_QuickCastButton(&unit);
    if (key == HK_KEY_SPACE && qc) {
        hk.chosen = -1;
        HK_SetQuickCast((hkQuickCast_t)((HK_QuickCastOf(&unit, qc) + 1) % HK_QC_CHOICES));
        HK_Refresh();
        return true;
    }
    if (!b || (!letter && key != HK_KEY_ESCAPE)) return false;
    if (letter) {
        char *base = HK_Base(HK_Layout() == HOTKEYS_CLASSIC);
        uint32_t const which = (uint32_t)hk.chosen;
        HK_Save(base ? Hotkeys_Bind(base, &hk.data, b->section, b->keys, letter) : NULL);
        free(base);
        hk.chosen = -1;
        HK_NoteConflict(which);
    } else {
        hk.chosen = -1;
        if (qc) HK_NoteQuickCast(&unit, qc); /* the row stays, so the note says what it holds */
        else hk.note[0] = '\0';
    }
    HK_Refresh();
    return true;
}

/* The way in: a button at the end of the Gameplay page's Custom Keyboard Shortcuts row, the option the page edits and
 * where 1.29.2 keeps hotkeys, so the page has no tab (owner decision, PR #1279). A copy of OK's, as tall as a popup to
 * fit the row, beside the checkbox. */
static void HK_BuildButton(OptionsMenu_t const *m) {
    frameDef_t *const box = OptionsPage_Control(m->GameplayPanel, &options_controls[OPTC_CUSTOM_KEYS]);
    frameDef_t *button = box ? OptionsPage_Copy(m->GameplayPanel, m->OKButton, HK_PREFIX, "EditButton") : NULL;
    if (!button) {
        mi.Printf("Options: no Custom Keyboard Shortcuts row for the Hotkeys button\n");
        return;
    }
    button->Control.TabFocusNext[0] = '\0';
    button->AnyPointsSet = false;
    UI_SetSize(button, 0.11f, 0.024f);
    UI_SetPoint(button, FRAMEPOINT_LEFT, box, FRAMEPOINT_RIGHT, 0.004f, 0.0f);
    OptionsPage_Hotkey(button, m->OptionsControlLayer, "|CffffffffH|Rotkeys");
    UI_SetOnClick(button, "menu_options_hotkeys");
}

/* The card: twelve command buttons below the rows, each with its key in the corner, and the note beside them. */
static void HK_BuildCard(frameDef_t *panel, frameDef_t *below, frameDef_t const *label) {
    FOR_LOOP(i, COMMAND_CARD_CELLS) {
        frameDef_t *cell = UI_Spawn(FT_BUTTON, panel), *plate = cell ? UI_Spawn(FT_TEXTURE, cell) : NULL;
        frameDef_t *key = plate && label ? UI_CloneFrameTree(label, cell) : NULL;
        if (!cell || !plate || !key) {
            mi.Printf("Options: no frame for the Hotkeys page's card\n");
            return;
        }
        snprintf(cell->Name, sizeof(cell->Name), HK_PREFIX "Cell%u", (unsigned)i);
        snprintf(plate->Name, sizeof(plate->Name), HK_PREFIX "Plate%u", (unsigned)i);
        snprintf(key->Name, sizeof(key->Name), HK_PREFIX "Key%u", (unsigned)i);
        UI_SetSize(cell, 0.04f, 0.04f);
        UI_SetPoint(cell, FRAMEPOINT_TOPLEFT, below, FRAMEPOINT_BOTTOMLEFT, 0.044f * (float)(i % COMMAND_CARD_COLUMNS),
                    -0.016f - 0.044f * (float)(i / COMMAND_CARD_COLUMNS));
        /* The letter was drawn straight on the icon and vanished on bright art (#1348): a black square at 88% under
         * it keeps the yellow letter above 10:1 and a conflict's red above 4.5:1 even over white (game-design skill,
         * interface.md's readability floor). Spawned before the letter, so it draws under it. */
        UI_SetSize(plate, 0.015f, 0.015f);
        UI_SetPoint(plate, FRAMEPOINT_BOTTOMRIGHT, cell, FRAMEPOINT_BOTTOMRIGHT, 0.0f, 0.0f);
        plate->Texture.Image = UI_LoadTexture("Textures\\Black32.blp", false);
        plate->Color = MAKE(color32_t, 255, 255, 255, 224), plate->AlphaMode = BLEND_MODE_BLEND;
        plate->ui_flags |= UIFLAG_PASSTHROUGH;
        memset(&key->Points, 0, sizeof(key->Points));
        UI_SetSize(key, 0.015f, 0.015f);
        UI_SetPoint(key, FRAMEPOINT_BOTTOMRIGHT, cell, FRAMEPOINT_BOTTOMRIGHT, 0.0f, 0.0f);
        key->Font.Justification.Horizontal = FONT_JUSTIFYCENTER, key->Font.Justification.Vertical = FONT_JUSTIFYMIDDLE;
        key->ui_flags |= UIFLAG_PASSTHROUGH;
        UI_SetHidden(key, false); /* a copy of a hidden row's label */
        UI_SetOnClick(cell, "menu_hotkeys cell %u", (unsigned)i);
        hk.cells[i] = cell, hk.keys[i] = key;
    }
    if ((hk.status = label ? UI_CloneFrameTree(label, panel) : NULL)) {
        snprintf(hk.status->Name, sizeof(hk.status->Name), HK_PREFIX "Note");
        memset(&hk.status->Points, 0, sizeof(hk.status->Points));
        /* Right of the card, not below it: the Quick Cast row took the room below, and the note talks about the card's
         * chosen button, so it sits beside it (game-design skill, menus-and-screens.md: related things together). */
        UI_SetSize(hk.status, 0.19f, 0.128f);
        UI_SetPoint(hk.status, FRAMEPOINT_TOPLEFT, hk.cells[COMMAND_CARD_COLUMNS - 1], FRAMEPOINT_TOPRIGHT, 0.016f, 0.0f);
        hk.status->Font.Justification.Vertical = FONT_JUSTIFYTOP;
        UI_SetHidden(hk.status, false);
    }
}

/* The page shown: the data (once) and the player's file are read only now, not at each Options init. */
void OptionsMenu_OpenHotkeys(void) {
    HK_LoadData();
    HK_LoadCustom();
    HK_ListUnits();
    HK_Refresh();
}

/* The page's frames, made once per load of the options FDF (a panel found by its name means this load has it), by the art
 * every other page of ours is made of (OptionsMenu_BuildPages found all of it). */
void OptionsMenu_InitHotkeys(OptionsMenu_t const *m) {
    frameDef_t *panel = UI_FindFrame(HK_PREFIX "Panel");
    if (!panel) {
        optionsArt_t const art = OptionsMenu_Art(m);
        if (!(panel = UI_Spawn(FT_FRAME, m->OptionsControlLayer))) return;
        OptionsPage_Name(panel, hk_page.name, "Panel");
        if (!OptionsPage_Build(&(optionsBuild_t){ .panel = panel, .page = &hk_page }, &art)) return;
        frameDef_t *title = OptionsPage_Find(panel, HK_PREFIX, "Title"), *wide = UI_FindFrame("OptionsWide");
        if (title && wide) title->AnyPointsSet = false, UI_SetPoint(title, FRAMEPOINT_TOPLEFT, wide, FRAMEPOINT_TOPLEFT, OPTIONS_EDGE, -0.045f);
        HK_BuildCard(panel, OptionsPage_Find(panel, hk_controls[HK_ROW_QUICK].cvar, "Label"), art.heading);
        HK_BuildButton(m);
    }
    FOR_LOOP(i, HK_ROWS) {
        hk.rows[i][0] = OptionsPage_Find(panel, hk_controls[i].cvar, "Label");
        hk.rows[i][1] = OptionsPage_Control(panel, &hk_controls[i]);
    }
    FOR_LOOP(i, COMMAND_CARD_CELLS) {
        char name[32];
        snprintf(name, sizeof(name), HK_PREFIX "Cell%u", (unsigned)i), hk.cells[i] = UI_FindChildFrame(panel, name);
        snprintf(name, sizeof(name), HK_PREFIX "Key%u", (unsigned)i), hk.keys[i] = hk.cells[i] ? UI_FindChildFrame(hk.cells[i], name) : NULL;
        snprintf(name, sizeof(name), HK_PREFIX "Plate%u", (unsigned)i), hk.plates[i] = hk.cells[i] ? UI_FindChildFrame(hk.cells[i], name) : NULL;
    }
    hk.status = UI_FindChildFrame(panel, HK_PREFIX "Note");
    hk.chosen = hk.selected = -1, hk.note[0] = '\0';
}
