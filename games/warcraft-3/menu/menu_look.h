#ifndef MENU_LOOK_H
#define MENU_LOOK_H

#include "menu_local.h"

/* The menu's look: the Theme option, its background video and the campaign screen's (menu_look.c). */
int UI_Theme(void);               /* wc3Theme_t, resolved */
uint32_t UI_ThemeVersion(void);   /* 0 the Reign of Chaos scene and logo, 1 The Frozen Throne's */
/* Puts the theme's logo at x, y from a corner of `parent`. */
void UI_PlaceMenuLogo(frameDef_t *sprite, frameDef_t *parent, UIFRAMEPOINT corner, float x, float y);
cstring_t UI_ThemeMusic(cstring_t key);
bool UI_DrawMenuVideo(void);      /* the main menu's, false when the 3D scene is wanted */
bool UI_DrawCampaignVideo(cstring_t backdrop); /* the campaign's war3skins key; false when the 3D scene is wanted */
void UI_LookFrame(void);          /* takes a changed theme over at once */

#endif
