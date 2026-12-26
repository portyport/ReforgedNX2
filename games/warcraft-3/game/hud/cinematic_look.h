#ifndef WC3_HUD_CINEMATIC_LOOK_H
#define WC3_HUD_CINEMATIC_LOOK_H

#include "hud_local.h"

/* 3.0's CinematicPanel.fdf authors two letterboxes, and the graphics mode's files fit one of them. */
void UI_SetCinematicLook(CinematicPanel_t *panel, bool modern, bool scene, bool portrait);
/* Clear saved template geometry before UI_ClearTemplates() reuses the static frames[] slots. */
void UI_ResetCinematicLook(void);
/* The mounted files are the Reforged or Definitive ones. */
bool UI_ModernArt(void);

#endif
