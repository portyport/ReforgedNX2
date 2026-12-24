/*
 * cl_quick_cast.c — Quick Cast's half on the client: report the cursor with a command button's hotkey
 * (docs/games/warcraft-3/quick-cast.md).
 *
 * Every command button's hotkey goes to the game as "quickcast <entity> <x> <y> <command>": the entity and the ground
 * point under the cursor, "-" for what it does not hit (all three over the HUD), then the command the hotkey sends
 * anyway. Letting that key go sends "-quickcast" with the cursor again and the held order words. Whether to finish a
 * target mode, and when, is the game's decision: the button's own Quick Cast in the player's CustomKeys.txt, else the
 * player's option cl_quick_cast, which reaches the game as userinfo (issue #2136). The client only reports its own
 * input: where the pointer is when the key moves.
 */
#include "client.h"

static int quick_key; /* the hotkey whose press went as a Quick Cast, until it is let go; 0 none */

/* The entity a click at (x, y) takes. 1.29.2's Gather takes the tree though a unit behind it is marked (#3088). */
bool CL_TraceClick(float x, float y, uint32_t *number) {
    cl.viewDef.trace_scenery = (cl.playerstate.stats[UI_PLAYERSTAT_CURSOR_FLAGS] & CURSOR_INPUT_SCENERY) != 0;
    bool const hit = re.TraceEntity(&cl.viewDef, x, y, number);
    cl.viewDef.trace_scenery = false;
    return hit;
}

/* The cursor's "<entity> <x> <y>", traced as a world click traces it (CL_InputModeSelect). */
static cstring_t CL_QuickCastTarget(void) {
    static char text[48];
    int const x = (int)mouse.origin.x, y = (int)mouse.origin.y;
    bool const world = !SCR_LayoutHitTest(x, y) && !CL_WindowMouseOver(x, y);
    uint32_t number = 0;
    vec3_t point;
    char ent[16] = "-";
    if (world && CL_TraceClick(x, y, &number)) snprintf(ent, sizeof(ent), "%u", (unsigned)number);
    if (world && re.TraceLocation(&cl.viewDef, x, y, &point))
        snprintf(text, sizeof(text), "%s %d %d", ent, (int)point.x, (int)point.y);
    else
        snprintf(text, sizeof(text), "%s - -", ent);
    return text;
}

/* What goes before the command of `key`'s command button: "quickcast <target> ". Always, since only the game knows
 * which spell the button opens and whether the player quick casts it; before #2136 it went only with the option on. */
cstring_t CL_QuickCastPrefix(int key) {
    static char text[64];
    quick_key = key;
    snprintf(text, sizeof(text), "quickcast %s ", CL_QuickCastTarget());
    return text;
}

/* The Quick Cast key let go: the game casts an area spell held for it where the cursor is now. */
void CL_QuickCastRelease(int key, uint32_t mods) {
    if (!quick_key || key != quick_key) return;
    quick_key = 0;
    MSG_WriteByte(&cls.netchan.message, clc_stringcmd);
    SZ_Printf(&cls.netchan.message, "-quickcast %s%s", CL_QuickCastTarget(), CL_OrderModifierWords(mods));
}
