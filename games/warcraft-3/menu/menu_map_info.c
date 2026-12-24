/*
 * menu_map_info.c - Warcraft III map info pane runtime layout.
 */

#include "menu_local.h"
#include "generated/map_info_pane.h"

static void UI_SetPointIfPresent(frameDef_t *frame,
                                 UIFRAMEPOINT point,
                                 frameDef_t const *relative,
                                 UIFRAMEPOINT relative_point,
                                 float x,
                                 float y)
{
    if (frame && relative) {
        UI_SetPoint(frame, point, relative, relative_point, x, y);
    }
}

static void UI_SetHiddenIfPresent(frameDef_t *frame, bool hidden) {
    if (frame) {
        UI_SetHidden(frame, hidden);
    }
}

/* Stretch a text row across the pane `gap` below `above`: the previous row's bottom, or the top of the pane (the
 * row's parent). One 0.0148 pitch per row, as retail spaces the metadata lines. */
static void UI_SpanMapInfoRow(frameDef_t *row, frameDef_t const *above, float gap) {
    bool const top = row && above == row->Parent;
    if (!row || !above) return;
    UI_SetSize(row, 0.0f, 0.0148f);
    UI_SetPoint(row, FRAMEPOINT_TOPLEFT, above, top ? FRAMEPOINT_TOPLEFT : FRAMEPOINT_BOTTOMLEFT, 0.0f, -gap);
    UI_SetPoint(row, FRAMEPOINT_TOPRIGHT, above, top ? FRAMEPOINT_TOPRIGHT : FRAMEPOINT_BOTTOMRIGHT, 0.0f, -gap);
}

/* The player icon, the name and, when shown, the Blizzard seal are one row centred 0.0117 below the pane top. The name
 * frame takes its text's width, so the icons hang off its sides at MapInfoPane.fdf's 0.0025 gaps. */
static void UI_CentreMapInfoName(MapInfoPane_t const *pane) {
    float const seal = pane->AuthIcon && !pane->AuthIcon->hidden ? pane->AuthIcon->Width + 0.0025f : 0.0f;
    float const x = (pane->MaxPlayersIcon->Width + 0.0025f - seal) * 0.5f;
    UI_SetPoint(pane->MapNameValue, FRAMEPOINT_CENTER, pane->MapInfoPane, FRAMEPOINT_TOP, x, -0.0117f);
}

/* Retail shows the pane's AuthIcon right of the name for a map that carries Blizzard's strong signature
 * (mapInfo_t.strongSigned); every screen showing a map sets it, as the FDF leaves it on. The FDF's bnet-blizzard.blp is
 * only the blue logo: Game.dll draws Icon-Map-Blizzard.blp, the logo on a scroll, one of four map-authentication icons
 * in War3.mpq's UI\Widgets\Glues that no data file names. */
void UI_ShowMapInfoAuth(MapInfoPane_t const *pane, bool shown) {
    if (!pane || !pane->AuthIcon)
        return;
    UI_SetHidden(pane->AuthIcon, !shown);
    if (shown)
        pane->AuthIcon->Backdrop.Background = UI_LoadTexture("UI\\Widgets\\Glues\\Icon-Map-Blizzard.blp", false);
    if (pane->MapNameValue && pane->MaxPlayersIcon)
        UI_CentreMapInfoName(pane);
}

/* A line of the pane's small text in the middle of the preview's box, for the screen to say why it is empty: an empty
 * box says nothing, and a compact pane has no description to say it in. Made once per pane, as its child `name`. */
frameDef_t *UI_MapPreviewNote(MapInfoPane_t const *pane, cstring_t name) {
    frameDef_t *note = UI_FindChildFrame(pane->MapInfoPane, name);
    if (note || !pane->MapDescValue || !pane->MinimapImageBackdrop ||
        !(note = UI_CloneFrameTree(pane->MapDescValue, pane->MapInfoPane)))
        return note;
    snprintf(note->Name, sizeof(note->Name), "%s", name);
    note->Font.Justification.Horizontal = FONT_JUSTIFYCENTER, note->Font.Justification.Vertical = FONT_JUSTIFYMIDDLE;
    note->AnyPointsSet = false; /* the description's anchors came with the clone: below its label, to the bottom */
    UI_SetSize(note, pane->MinimapImage ? pane->MinimapImage->Width : 0.13125f, 0.0f);
    UI_SetPoint(note, FRAMEPOINT_CENTER, pane->MinimapImageBackdrop, FRAMEPOINT_CENTER, 0.0f, 0.0f);
    UI_SetHidden(note, false);
    return note;
}

/* Retail MapInfoPane.fdf leaves these anchors to the native pane. The full pane follows retail 1.29.2's Custom Game
 * (Skirmish.fdf container, 0.234375 x 0.2875), measured from its 2560x1440 capture: the player icon and the name are
 * one row centred 0.0117 below the top, the authored 0.13125 preview starts 0.0327 below the top, the metadata rows
 * start at 0.174 with a 0.0148 pitch and reach both pane edges (labels left, values right), and the description
 * label, as tall as its 0.013 font as retail sizes a lone text line, sits 0.0075 below them with its text filling the
 * rest of the pane. Insetting the rows by 0.012 and giving
 * the description 0.245 of a 0.234375 pane pushed the text over the panel border (issue #42). Compact panes (lobby,
 * LAN join) have no description; their preview is fitted into the slot above the rows. */
void UI_LayoutMapInfoPane(frameDef_t *frame) {
    MapInfoPane_t pane, authored;
    float width, height, row_top, map_top, scale = 1.0f;
    bool compact;

    if (!frame || !MapInfoPane_Bind(&pane, frame) || !MapInfoPane_Load(&authored)) {
        return;
    }
    /* A clone anchored to its container's corners has no size of its own: use the container's. */
    width = frame->Width > 0.0f || !frame->Parent ? frame->Width : frame->Parent->Width;
    height = frame->Height > 0.0f || !frame->Parent ? frame->Height : frame->Parent->Height;
    compact = height > 0.0f && height < 0.25f;
    row_top = compact ? 0.163f : 0.174f;
    /* The gold mines of (2)BootyBay's war3map.mmp sit 3.5 px (0.00145) lower at 2560x1440 in retail than at 0.03125;
     * compact panes keep their slot and centre the preview in it below. */
    map_top = compact ? 0.03125f : 0.0327f;

    /* The player icon replaces the FDF chain to hang off the name; the seal keeps its FDF anchor right of it. */
    if (pane.MapNameValue && pane.MaxPlayersIcon) {
        pane.MapNameValue->AnyPointsSet = pane.MaxPlayersIcon->AnyPointsSet = false;
        UI_SetSize(pane.MapNameValue, 0.0f, 0.020f);
        UI_CentreMapInfoName(&pane);
        UI_SetPoint(pane.MaxPlayersIcon, FRAMEPOINT_RIGHT, pane.MapNameValue, FRAMEPOINT_LEFT, -0.0025f, 0.0f);
    }

    /* Size the preview from the authored template every time: the setup screen lays a pane out at its compact FDF
     * height before the custom-game height, and scaling the clone's own size kept that shrink for good. */
    if (pane.MinimapImage && pane.MinimapImageBackdrop && authored.MinimapImage && authored.MinimapImageBackdrop) {
        if (compact)
            scale = MIN(1.0f, (row_top - map_top - 0.002f) / authored.MinimapImageBackdrop->Height);
        UI_SetSize(pane.MinimapImage, authored.MinimapImage->Width * scale, authored.MinimapImage->Height * scale);
        UI_SetSize(pane.MinimapImageBackdrop, authored.MinimapImageBackdrop->Width * scale, authored.MinimapImageBackdrop->Height * scale);
        if (compact)
            map_top += (pane.MinimapImageBackdrop->Height - pane.MinimapImage->Height) * 0.5f;
    }
    UI_SetPointIfPresent(pane.MinimapImage, FRAMEPOINT_TOP, frame, FRAMEPOINT_TOP, 0.0f, -map_top);

    frameDef_t *const labels[] = { pane.SuggestedPlayersLabel, pane.MapSizeLabel, pane.MapTilesetLabel };
    frameDef_t *const values[] = { pane.SuggestedPlayersValue, pane.MapSizeValue, pane.MapTilesetValue };
    FOR_LOOP(i, 3) {
        UI_SpanMapInfoRow(labels[i], i ? labels[i - 1] : frame, i ? 0.0f : row_top);
        UI_SetPointIfPresent(values[i], FRAMEPOINT_TOPLEFT, labels[i], FRAMEPOINT_TOPLEFT, 0.0f, 0.0f);
        UI_SetPointIfPresent(values[i], FRAMEPOINT_BOTTOMRIGHT, labels[i], FRAMEPOINT_BOTTOMRIGHT, 0.0f, 0.0f);
    }

    UI_SetHiddenIfPresent(pane.MapDescLabel, compact);
    UI_SetHiddenIfPresent(pane.MapDescValue, compact);
    if (!compact) {
        UI_SpanMapInfoRow(pane.MapDescLabel, pane.MapTilesetLabel, 0.0075f);
        UI_SetSize(pane.MapDescLabel, 0.0f, pane.MapDescLabel->Font.Size);
        /* Menu text wraps only at an explicit width (a 0 width sizes the frame to its text), so the description
         * takes the pane's width rather than a right anchor, and runs from below its label to the pane bottom. */
        if (pane.MapDescValue) {
            UI_SetSize(pane.MapDescValue, width, 0.0f);
            UI_SetPoint(pane.MapDescValue, FRAMEPOINT_TOPLEFT, pane.MapDescLabel, FRAMEPOINT_BOTTOMLEFT, 0.0f, -0.002f);
            UI_SetPoint(pane.MapDescValue, FRAMEPOINT_BOTTOMLEFT, frame, FRAMEPOINT_BOTTOMLEFT, 0.0f, 0.0f);
        }
    }
}
