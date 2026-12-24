/*
 * g_cinematic_skip.c — on a shared co-op seat only the host's Escape skips a cinematic (issue #2137, owner decision
 * 2026-12-14, docs/games/warcraft-3/coop-campaign.md#who-skips-a-cinematic).
 *
 * Both machines of a Share Units seat play the host's one campaign player, so the map's EVENT_PLAYER_END_CINEMATIC
 * handler cannot tell them apart: Escape from either ended the scene for both. The acting view (core/g_views.c) says
 * which machine sent the command; an extra view is a guest's. A guest's skip is refused, and the guest's machine
 * alone shows a hint in the cinematic layer, the only layer cinematic mode leaves visible. A seat one machine plays
 * (single player, an ordinary multiplayer game) never acts in a view and skips as before.
 */
#include "g_local.h"
#include "player/cinematic_skip.h"

#define SKIP_STRINGS "UI\\OpenWorkWorkGameStrings.txt" // the game's own texts beside retail's, shipped in share/
#define SKIP_SECTION "OpenWorkWorkGameStrings"           // that file's one section
#define SKIP_KEY "OWWSTRING_COOP_HOST_SKIPS"              // the hint; GlobalStrings.fdf has nothing like it

/* The hint's text, read once: retail 1.29.2 has no co-op campaign and no string for it. A data set without the file
 * shows the key, said once, as UI_GetString shows a missing GlobalStrings key. */
static cstring_t G_CinematicSkipText(void) {
    static char text[160];
    stbIniCache_t ini = { 0 };
    cstring_t value;

    if (text[0]) return text;
    value = Stb_IniCacheLoad(&ini, SKIP_STRINGS) ? Stb_IniCacheFind(&ini, SKIP_SECTION, SKIP_KEY) : NULL;
    if (!value || !*value) fprintf(stderr, "G_CinematicSkipText: %s has no %s; showing the key\n", SKIP_STRINGS, SKIP_KEY);
    snprintf(text, sizeof(text), "%s", value && *value ? value : SKIP_KEY);
    Stb_IniCacheFree(&ini);
    return text;
}

/* Whether the machine acting in clent's client may not skip: a guest's (an extra view). The guest's machine then
 * shows the hint for DisplayTextToPlayer's automatic duration of its text. */
bool G_CinematicSkipRefused(edict_t *clent) {
    gameClient_t *c = clent ? clent->client : NULL;
    if (G_ClientActingView(c) <= 0) return false; /* the host's machine (view 0), or a seat one machine plays (-1) */
    G_SetViewSkipHint(c, G_Time() + (uint32_t)(UI_MessageDuration(G_CinematicSkipText()) * 1000.0f));
    return true;
}

/* The hint the acting view's machine shows now, NULL when none (every machine but a refused guest's). */
cstring_t G_CinematicSkipHint(gameClient_t const *c) { return G_ViewSkipHint(c) ? G_CinematicSkipText() : NULL; }
