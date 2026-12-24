#ifndef WC3_SESSION_PLAYER_QUIT_H
#define WC3_SESSION_PLAYER_QUIT_H

#include "g_local.h"
#include "hud/score_screen_table.h"

/* Per-player multiplayer exit and score screen (issue #1049). Single-player and last-client exits use
 * score_transition in core/g_main.c; a quitting player in an active multiplayer match gets its own frozen
 * score snapshot and leaves only itself on OK (or immediately when do_score_screen is false). */

bool G_ScoreTransitionOwnsExit(void);
void G_CaptureScoreSnapshot(wc3ScoreSnapshot_t *snapshot);

void G_RequestPlayerQuit(edict_t *ent, bool do_score_screen);
bool G_PlayerQuitPending(void);
void G_FlushPlayerQuits(void);
bool G_PlayerQuitAwaiting(edict_t const *player);
bool G_PlayerQuitContinue(edict_t *player);
bool G_PlayerQuitGuest(edict_t *player); /* OK on the score screen of the whole game; false: the session ends */
bool G_PlayerQuitViewer(edict_t *player, wc3ScoreSnapshot_t const **snapshot, wc3ScoreView_t **view,
                        uint8_t **tab, uint8_t **scroll);
void G_PlayerQuitDisconnect(edict_t *edict);
void G_PlayerQuitReset(void);

#endif
