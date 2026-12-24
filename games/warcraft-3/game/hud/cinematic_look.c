/* Which of CinematicPanel.fdf's two letterboxes shows. Classic: a bar at the top and one at the bottom, edged by the
 * strips of `CinematicBorder`, and a small bordered portrait. Reforged: no bars, a shade that fades to the right behind
 * portrait and text, and `CinematicBorder`, there one picture of 512 x 512, as the portrait's frame. Fix: the Classic
 * frames were kept with the Reforged picture, whose parts then stood in both bars as a row of rods. */
#include "cinematic_look.h"

typedef struct {
    UIFRAMEPOINT point; /* of the frame, on the panel's bottom left corner */
    float x, y, w, h;   /* w 0: keeps its size */
} cinematicPlace_t;

/* The portrait stands inside HDCinematicPortraitCover (0.144 at 0.005, 0.01), whose opening is texels 75..440 by 62..450
 * of 512; the panel's own notes say that the game places it. The speaker stands beside that frame as beside the Classic
 * one, but hung on the panel: the Classic frame it names is not sent. */
static cinematicPlace_t const modern_portrait = { FRAMEPOINT_BOTTOMLEFT, 0.0255f, 0.0270f, 0.1040f, 0.1100f };
static cinematicPlace_t const modern_speaker = { FRAMEPOINT_TOPLEFT, 0.1640f, 0.1190f, 0, 0 };

bool UI_ModernArt(void) { return gi.CvarString && atoi(gi.CvarString("fs_graphics", "0")) != 0; }

/* Moves a frame to its modern place, or back to the file's; `slot` keeps what the file said. */
static void UI_PlaceCinematicPart(uint32_t slot, frameDef_t *frame, frameDef_t const *panel, cinematicPlace_t const *modern) {
    static struct { frameDef_t const *frame; float w, h; __typeof__(frame->Points) points; } classic[3];
    __typeof__(&classic[0]) const was = &classic[slot];
    if (!frame) return;
    if (modern && was->frame != frame) {
        was->frame = frame, was->w = frame->Width, was->h = frame->Height, was->points = frame->Points;
        memset(&frame->Points, 0, sizeof(frame->Points));
        if (modern->w > 0) UI_SetSize(frame, modern->w, modern->h);
        UI_SetPoint(frame, modern->point, panel, FRAMEPOINT_BOTTOMLEFT, modern->x, modern->y);
    } else if (!modern && was->frame == frame) {
        frame->Width = was->w, frame->Height = was->h, frame->Points = was->points;
        was->frame = NULL;
    }
}

static void UI_ShowCinematicPart(CinematicPanel_t *panel, cstring_t name, bool show) {
    frameDef_t *const frame = UI_FindChildFrame(panel->CinematicPanel, name);
    if (frame) UI_SetHidden(frame, !show);
}

void UI_SetCinematicLook(CinematicPanel_t *panel, bool modern, bool scene, bool portrait) {
    if (!UI_FindChildFrame(panel->CinematicPanel, "HDCinematicPortraitCover")) modern = false; /* a panel before 3.0 */
    UI_ShowCinematicPart(panel, "CinematicTopBorder", !modern);
    UI_ShowCinematicPart(panel, "CinematicBottomBorder", !modern);
    UI_ShowCinematicPart(panel, "CinematicPortraitCover", !modern && portrait);
    UI_ShowCinematicPart(panel, "HDCinematicPortraitCover", modern && portrait);
    /* Without a line to read there is nothing to shade; not checked against retail. */
    UI_ShowCinematicPart(panel, "HDCinematicBackground", modern && scene);
    UI_PlaceCinematicPart(0, panel->CinematicPortraitBackground, panel->CinematicPanel, modern ? &modern_portrait : NULL);
    UI_PlaceCinematicPart(1, panel->CinematicPortrait, panel->CinematicPanel, modern ? &modern_portrait : NULL);
    UI_PlaceCinematicPart(2, panel->CinematicSpeakerText, panel->CinematicPanel, modern ? &modern_speaker : NULL);
}
