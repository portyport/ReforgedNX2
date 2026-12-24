#include "client.h"
#include "ui_layout.h"
#include "keys_name.h"

#define KEY_MAX_RETIRED 8 // bindings; a game's retired defaults (the shipped config.cfg names 2)

/* A default an earlier version shipped and this one does not ("bindretired" in the shipped config.cfg). */
typedef struct {
    keyCode_t key;
    uint32_t mods;
    UINAME binding;
} retiredBind_t;

static UINAME keybindings[KEY_MOD_COUNT][MAX_KEYS];
static UINAME keydefaults[KEY_MOD_COUNT][MAX_KEYS]; /* the shipped config.cfg's; the player's file holds the rest */
static retiredBind_t keyretired[KEY_MAX_RETIRED];
static uint32_t num_keyretired;
static bool key_changes; /* the player's file said "bindchanges": its bindings are all their own */
static uint8_t key_down_mods[MAX_KEYS];
static uint8_t key_down_set[MAX_KEYS];

void Key_SetBinding(keyCode_t key, uint32_t mods, cstring_t binding) {
    mods &= KEY_MOD_MASK;
    if (binding)
        snprintf(keybindings[mods][key], sizeof(keybindings[mods][key]), "%s", binding);
    else
        memset(keybindings[mods][key], 0, sizeof(keybindings[mods][key]));
}

cstring_t Key_GetBinding(keyCode_t key, uint32_t mods) {
    return keybindings[mods & KEY_MOD_MASK][key];
}

static cstring_t Key_FindBinding(keyCode_t key, uint32_t mods) {
    uint32_t const slot = mods & KEY_MOD_MASK;
    cstring_t kb = keybindings[slot][key];

    if (kb[0]) return kb;

    /* Mouse gameplay handlers need the held modifier state for semantics such
     * as WC3 Shift order queuing.  An explicit modified mouse bind still wins
     * (for example ALT+MOUSE1 pan); otherwise inherit the plain mouse-button
     * bind so Shift+MOUSE1/MOUSE2 reaches +select/+smart.  Keyboard strokes
     * remain exact and therefore keep control-group/hotkey modifiers isolated. */
    if (slot && key >= K_MOUSE1 && key <= K_MOUSE3) {
        kb = keybindings[0][key];
        if (kb[0]) return kb;
    }
    return NULL;
}

#ifdef BZ_TESTS
cstring_t Key_FindBindingForTest(keyCode_t key, uint32_t mods) { return Key_FindBinding(key, mods); }
#endif

static void Key_Bind_f(void) {
    keyCode_t keynum;
    uint32_t mods;

    if (Cmd_Argc() < 2) {
        fprintf(stderr, "bind <key> [command] : attach a command to a key\n");
        return;
    }
    if (!Key_ParseName(Cmd_Argv(1), &keynum, &mods)) {
        fprintf(stderr, "\"%s\" isn't a valid key\n", Cmd_Argv(1));
        return;
    }
    if (Cmd_Argc() == 2) {
        fprintf(stderr, "\"%s\" = \"%s\"\n", Cmd_Argv(1), Key_GetBinding(keynum, mods));
        return;
    }
    Key_SetBinding(keynum, mods, Cmd_ArgsFrom(2));
}

static void Key_Unbind_f(void) {
    keyCode_t keynum;
    uint32_t mods;

    if (Cmd_Argc() != 2) {
        fprintf(stderr, "unbind <key> : remove commands from a key\n");
        return;
    }
    if (!Key_ParseName(Cmd_Argv(1), &keynum, &mods)) {
        fprintf(stderr, "\"%s\" isn't a valid key\n", Cmd_Argv(1));
        return;
    }
    Key_SetBinding(keynum, mods, NULL);
}

static void Key_Unbindall_f(void) {
    FOR_LOOP(m, KEY_MOD_COUNT) {
        FOR_LOOP(i, MAX_KEYS)
            Key_SetBinding((keyCode_t)i, m, NULL);
    }
}

static void Key_WriteBindName(FILE *file, keyCode_t key, uint32_t mods, cstring_t binding) {
    char name[64];

    Key_FormatName(key, mods, name, sizeof(name));
    if (file) {
        fprintf(file, "bind %s \"", name);
        for (cstring_t p = binding; *p; p++) {
            if (*p == '"') fputc('\\', file);
            fputc(*p, file);
        }
        fprintf(file, "\"\n");
        return;
    }
    fprintf(stderr, "%s \"%s\"\n", name, binding);
}

static void Key_Bindlist_f(void) {
    FOR_LOOP(i, MAX_KEYS) {
        FOR_LOOP(m, KEY_MOD_COUNT) {
            if (keybindings[m][i][0])
                Key_WriteBindName(NULL, (keyCode_t)i, m, keybindings[m][i]);
        }
    }
}

/* The player's config.cfg: only the bindings that differ from the shipped ones, "unbind" for a default taken off, below
 * the line that says so (bindchanges). It used to hold every binding, so a default that changed in a later version never
 * reached a player, and one the player took off came back at the next start (#3244). */
void Key_WriteBindings(FILE *file) {
    if (!file) return;
    fprintf(file, "bindchanges\n");
    FOR_LOOP(i, MAX_KEYS) {
        FOR_LOOP(m, KEY_MOD_COUNT) {
            char name[64];
            if (!strcmp(keybindings[m][i], keydefaults[m][i])) continue;
            if (keybindings[m][i][0]) {
                Key_WriteBindName(file, (keyCode_t)i, m, keybindings[m][i]);
                continue;
            }
            Key_FormatName((keyCode_t)i, m, name, sizeof(name));
            fprintf(file, "unbind %s\n", name);
        }
    }
}

/* bindretired <key> <command>: a default earlier versions shipped, named by the shipped config.cfg. */
static void Key_Retired_f(void) {
    retiredBind_t *r = &keyretired[num_keyretired];
    if (num_keyretired >= KEY_MAX_RETIRED || Cmd_Argc() < 3 || !Key_ParseName(Cmd_Argv(1), &r->key, &r->mods)) {
        fprintf(stderr, "bindretired: \"%s\" left out\n", Cmd_ArgsFrom(1));
        return;
    }
    snprintf(r->binding, sizeof(r->binding), "%s", Cmd_ArgsFrom(2));
    num_keyretired++;
}

static void Key_Changes_f(void) { key_changes = true; }

/* Before the shipped config.cfg. */
void Key_BeginConfigs(void) {
    num_keyretired = 0, key_changes = false;
    memset(keydefaults, 0, sizeof(keydefaults));
}

/* After the shipped config.cfg, before the player's. */
void Key_KeepDefaults(void) { memcpy(keydefaults, keybindings, sizeof(keydefaults)); }

/* After the player's config.cfg. One of an earlier version (no "bindchanges") holds every binding of its day, so a
 * retired default in it is that version's, not the player's: today's default takes its place. Q opened the Quest Log
 * instead of pressing a card's Q button for everyone who had played 0.17.1 or before (#3244). */
void Key_DropRetired(void) {
    FOR_LOOP(i, key_changes ? 0 : num_keyretired) {
        retiredBind_t const *r = &keyretired[i];
        char name[64];
        if (strcmp(keybindings[r->mods][r->key], r->binding)) continue;
        Key_SetBinding(r->key, r->mods, keydefaults[r->mods][r->key]);
        Key_FormatName(r->key, r->mods, name, sizeof(name));
        fprintf(stderr, "Key %s: an earlier version's default \"%s\" is now \"%s\"\n", name, r->binding,
                keydefaults[r->mods][r->key]);
    }
}

void Key_Init(void) {
    Cmd_AddCommand("bind", Key_Bind_f);
    Cmd_AddCommand("bindretired", Key_Retired_f);
    Cmd_AddCommand("bindchanges", Key_Changes_f);
    Cmd_AddCommand("unbind", Key_Unbind_f);
    Cmd_AddCommand("unbindall", Key_Unbindall_f);
    Cmd_AddCommand("bindlist", Key_Bindlist_f);
}

void Key_Event(keyCode_t key, uint32_t mods, bool down, uint32_t time) {
    cstring_t kb;
    char cmd[1024];

    if (!key) return;

    /* Full-screen movies own keyboard input. Escape skips; every other key is
     * consumed so it cannot activate the hidden menu/game underneath. */
    if (CL_MovieKeyEvent(key, down)) return;

    /* Forward to UI library if in menu mode */
    if (CL_MenuActive() && cls.key_dest == key_menu && menu.KeyEvent) {
        menu.KeyEvent(key, mods, down, time);
        return;
    }

    /* Key-up still reaches +command releases so focusing a window cannot leave an earlier gameplay command stuck. */
    if (cls.key_dest == key_game && down && (CL_WindowKeyEvent(key, mods) || CL_FrameEditKey(key, mods))) return;

    if (down) {
        key_down_mods[key] = (uint8_t)(mods & KEY_MOD_MASK);
        key_down_set[key] = 1;
    } else if (key_down_set[key]) {
        mods = key_down_mods[key];
        key_down_set[key] = 0;
    }

    kb = Key_FindBinding(key, mods);
    if (!kb || !*kb) {
        if (down) SCR_LayoutKeyEvent(key, mods);
        else CL_QuickCastRelease(key, mods);
        return;
    }

    if (key == K_ESCAPE && down && SCR_LayoutKeyEvent(key, mods)) {
        return;
    }

    /* Run now, not queued (Quake 2 queued): a script's pending wait held a scripted click's binding (Cbuf_ExecuteNow). */
    if (!down) {
        if (*kb == '+') {
            snprintf(cmd, sizeof(cmd), "-%s %i %i\n", kb+1, key, time);
            Cbuf_ExecuteNow(cmd);
        }
        return;
    }

    if (kb[0] == '+') {    // button commands add keynum and time as a parm
        snprintf(cmd, sizeof(cmd), "%s %i %i\n", kb, key, time);
        Cbuf_ExecuteNow(cmd);
    } else {
        Cbuf_ExecuteNow(kb);
    }
}

keyCode_t Key_Named(cstring_t name) { return Key_TokenToKeynum(name); }
