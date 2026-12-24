#ifndef WC3_SCRIPT_FRAMES_H
#define WC3_SCRIPT_FRAMES_H

#include "../g_jass_frame.h"

void G_SendScriptFrames(void);             /* what changed of the script's frames, to every connected player */
void G_ResendScriptFrames(edict_t *ent);   /* the player's client starts over: all of them at the next send */
void G_WriteScriptFrames(edict_t *ent);    /* all of them now, for a replay's STATE record */
void G_ForgetScriptFrames(void);           /* the registry was cleared */
/* The frame `id` as the player's client shows it and lets him use it, NULL when it does not. */
jassFrame_t *G_ShownScriptFrame(gameClient_t const *client, uint32_t id);
/* The frame the player points at; its tooltip shows. 0 for none. */
uint32_t G_HoveredScriptFrame(gameClient_t const *client);
void G_HoverScriptFrame(gameClient_t const *client, uint32_t id);

#endif
