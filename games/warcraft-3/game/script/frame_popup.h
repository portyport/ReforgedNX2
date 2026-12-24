#ifndef WC3_FRAME_POPUP_H
#define WC3_FRAME_POPUP_H

#include "../g_jass_frame.h"

/* Gives a POPUPMENU that was just made from its template the list that a click opens, and shows its first item. */
void G_MakeFramePopup(jassFrame_t *popup);
/* The popup's face names the item its value stands for; in the context that set the value. */
void G_ShowPopupItem(jassFrame_t *popup);
/* A player's click on the popup or on a frame that belongs to it. True when he chose an item. */
bool G_ClickPopup(jassFrame_t *frame, uint32_t player);

#endif
