/*
 * g_quick_cast.c — Quick Cast: a spell's hotkey finishes its own targeting at the cursor
 * (docs/games/warcraft-3/quick-cast.md, issue #569).
 *
 * The client wraps every command button's hotkey as "quickcast <entity> <x> <y> <command>", the entity and ground point
 * under the cursor ("-" where it hits none), and sends "-quickcast <entity> <x> <y> [queue]" when the key is let go.
 * The game runs the command as always. When that opens a spell's target mode and the player quick casts that spell
 * (the spell's own QuickCast in the player's CustomKeys.txt, issue #2136, else the player's Quick Cast option, which
 * its client sends as "userinfo cl_quick_cast"), it clicks the cursor's target for the player at once, through the
 * same "select" or "point" command a mouse click sends; a spell with an area preview waits for the release instead,
 * so the preview shows while the key is held. Everything else the hotkey does is unchanged, and the unit gets the
 * order a click gives. The client decides nothing: it reports the cursor, the game decides whether there is anything
 * to finish.
 */
#include "g_local.h"
#include "skills/s_skills.h"
#include "player/quick_cast.h"

static float qc_area[MAX_CLIENTS]; /* world units; the cursor area radius the game last sent each player */
static bool qc_held[MAX_CLIENTS];  /* an area spell's target mode, opened by a Quick Cast press, waits for its release */
static bool qc_on[MAX_CLIENTS];    /* the player's Quick Cast option, as its client last sent it; a preference, never
                                    * saved: the client sends it again before each begin */

static uint32_t G_QuickCastPlayer(edict_t const *clent) {
    return clent && clent->client ? clent->client->ps.number : MAX_CLIENTS;
}

/* Whether Shift's "queue" is among the words from `first` on. */
static bool G_QuickCastQueued(uint32_t argc, cstring_t argv[], uint32_t first) {
    for (uint32_t i = first; i < argc; i++)
        if (!strcmp(argv[i], "queue")) return true;
    return false;
}

/* The click on the cursor's target `at` (entity, x, y) the player would give, as the client's world click builds it:
 * a target mode that takes only points gets the ground point even over a unit, any other the unit under the cursor,
 * else the ground. A click the spell refuses fails as a real one does, its error shown and the target mode open. */
static void G_QuickCastClick(edict_t *clent, cstring_t const at[3], bool queue) {
    menu_t const *menu = &clent->client->menu;
    bool const ground = menu->on_location_selected && !menu->on_entity_selected;
    if (!ground && strcmp(at[0], "-"))
        G_ClientCommand(clent, queue ? 3 : 2, (cstring_t[]){ "select", at[0], "queue" });
    else if (strcmp(at[1], "-") && strcmp(at[2], "-"))
        G_ClientCommand(clent, queue ? 4 : 3, (cstring_t[]){ "point", at[1], at[2], "queue" });
}

/* "userinfo cl_quick_cast <0|1>" (G_UserinfoCommand): the player's option, for spells without a choice of their own. */
void G_SetQuickCast(edict_t const *clent, bool on) {
    uint32_t const player = G_QuickCastPlayer(clent);
    if (player < MAX_CLIENTS) qc_on[player] = on;
}

/* Whether the player quick casts the spell whose target mode is open: its own QuickCast (1 or 0, the only values the
 * file keeps, g_custom_keys.c), else the option. */
static bool G_QuickCastWanted(edict_t *clent, uint32_t player) {
    cstring_t const own = G_CustomKeyValue(player, GetClassName(S_SpellCurrentCode(clent, 0)), "QuickCast");
    return own ? *own == '1' : qc_on[player];
}

/* The press: run the hotkey's command, then finish the spell target mode it opened. One that was open before is not
 * the hotkey's, so it keeps waiting for a click. */
void CMD_QuickCast(edict_t *clent, uint32_t argc, cstring_t argv[]) {
    uint32_t const player = G_QuickCastPlayer(clent);
    bool open;
    if (argc < 5 || player >= MAX_CLIENTS) return;
    open = S_SpellTargetModeOpen(clent);
    qc_held[player] = false, qc_area[player] = 0;
    G_ClientCommand(clent, argc - 4, argv + 4);
    if (open || !S_SpellTargetModeOpen(clent) || !G_QuickCastWanted(clent, player)) return;
    if (qc_area[player] > 0) qc_held[player] = true;
    else G_QuickCastClick(clent, (cstring_t const *)argv + 1, G_QuickCastQueued(argc, argv, 6));
}

/* The release: an area spell's target mode the press left open is clicked where the cursor is now. Escape or a
 * right-click in between closed it (and cleared the area, G_QuickCastArea), so the release does nothing. */
void CMD_QuickCastRelease(edict_t *clent, uint32_t argc, cstring_t argv[]) {
    uint32_t const player = G_QuickCastPlayer(clent);
    if (argc < 4 || player >= MAX_CLIENTS || !qc_held[player]) return;
    qc_held[player] = false;
    if (S_SpellTargetModeOpen(clent)) G_QuickCastClick(clent, (cstring_t const *)argv + 1, G_QuickCastQueued(argc, argv, 4));
}

/* Every cursor area the game sends (S_SpellCursorSplat): a press reads whether its target mode has a preview, and
 * clearing the area (cancel, leaving target mode) drops a release still pending. */
void G_QuickCastArea(edict_t const *clent, float radius) {
    uint32_t const player = G_QuickCastPlayer(clent);
    if (player >= MAX_CLIENTS) return;
    qc_area[player] = radius;
    if (radius <= 0) qc_held[player] = false;
}
