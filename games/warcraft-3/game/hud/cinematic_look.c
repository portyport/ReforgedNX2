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
 * one, but hung on the panel: the Classic frame it names is not sent. When Classic hides the portrait cover (no portrait)
 * or either mode hides the speaker text (speakerless line), re-anchor directly to the panel so text never dangles off a
 * hidden sibling frame. */
static cinematicPlace_t const modern_portrait = { FRAMEPOINT_BOTTOMLEFT, 0.0255f, 0.0270f, 0.1040f, 0.1100f };
static cinematicPlace_t const modern_speaker = { FRAMEPOINT_TOPLEFT, 0.1640f, 0.1190f, 0, 0 };
static cinematicPlace_t const classic_speaker_fallback = { FRAMEPOINT_TOPLEFT, 0.1590f, 0.1090f, 0, 0 };

static struct { frameDef_t const *frame; float w, h; __typeof__(((frameDef_t *)0)->Points) points; } classic_saved[4];

void UI_ResetCinematicLook(void) {
    memset(classic_saved, 0, sizeof(classic_saved));
}

bool UI_ModernArt(void) { return gi.CvarString && atoi(gi.CvarString("fs_graphics", "0")) != 0; }

/* Moves a frame to `place`, or back to the file's; `slot` keeps what the file said. */
static void UI_PlaceCinematicPart(uint32_t slot, frameDef_t *frame, frameDef_t const *panel, cinematicPlace_t const *place) {
    __typeof__(&classic_saved[0]) const was = &classic_saved[slot];
    if (!frame) return;
    if (place) {
        if (was->frame != frame)
            was->frame = frame, was->w = frame->Width, was->h = frame->Height, was->points = frame->Points;
        memset(&frame->Points, 0, sizeof(frame->Points));
        if (place->w > 0) UI_SetSize(frame, place->w, place->h);
        else frame->Width = was->w, frame->Height = was->h;
        UI_SetPoint(frame, place->point, panel, FRAMEPOINT_BOTTOMLEFT, place->x, place->y);
    } else if (was->frame == frame) {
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
    bool const speaker_hidden = panel->CinematicSpeakerText && panel->CinematicSpeakerText->hidden;
    UI_ShowCinematicPart(panel, "CinematicTopBorder", !modern);
    UI_ShowCinematicPart(panel, "CinematicBottomBorder", !modern);
    UI_ShowCinematicPart(panel, "CinematicPortraitCover", !modern && portrait);
    UI_ShowCinematicPart(panel, "HDCinematicPortraitCover", modern && portrait);
    /* Without a line to read there is nothing to shade; not checked against retail. */
    UI_ShowCinematicPart(panel, "HDCinematicBackground", modern && scene);
    UI_PlaceCinematicPart(0, panel->CinematicPortraitBackground, panel->CinematicPanel, modern ? &modern_portrait : NULL);
    UI_PlaceCinematicPart(1, panel->CinematicPortrait, panel->CinematicPanel, modern ? &modern_portrait : NULL);
    UI_PlaceCinematicPart(2, panel->CinematicSpeakerText, panel->CinematicPanel,
                          modern ? &modern_speaker : (!portrait ? &classic_speaker_fallback : NULL));
    UI_PlaceCinematicPart(3, panel->CinematicDialogueText, panel->CinematicPanel,
                          speaker_hidden ? (modern ? &modern_speaker : &classic_speaker_fallback) : NULL);
}
