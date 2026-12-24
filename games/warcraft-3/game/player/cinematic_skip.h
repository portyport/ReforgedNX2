#ifndef PLAYER_CINEMATIC_SKIP_H
#define PLAYER_CINEMATIC_SKIP_H

/* Who may skip a cinematic on a shared co-op seat (player/g_cinematic_skip.c, issue #2137,
 * docs/games/warcraft-3/coop-campaign.md#who-skips-a-cinematic): the host's machine only. A guest's Escape is refused
 * and its machine shows a short hint, which core/g_views.c keeps per view and hud/hud_cinematic.c draws in the
 * cinematic layer. */

#include "g_local.h"

bool G_CinematicSkipRefused(edict_t *clent);
cstring_t G_CinematicSkipHint(gameClient_t const *c);
/* core/g_views.c: the hint's end (G_Time ms) for the extra view acting now, and whether that view shows it now */
void G_SetViewSkipHint(gameClient_t *c, uint32_t end);
bool G_ViewSkipHint(gameClient_t const *c);

#endif
