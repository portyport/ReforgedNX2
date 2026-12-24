/*
 * hud_widget.c -- the panel of a selected item or destructable, as 1.29.2 shows it (#3068): its portrait without hit
 * points, its name, and an item's description below in gold. SimpleInfoPanel.fdf authors the item's two texts; its
 * destructable panel holds the same name alone, so one frame serves both.
 */
#include "hud_local.h"
#include "hud_portrait.h"
#include "hud_widget.h"
#include "common/w3_models.h"
#include "script/jass_item_text.h"

void HUD_WriteWidgetInfo(edict_t const *widget) {
    char buf[MAX_PATHLEN];
    bool const item = G_IsItem(widget);
    if (!hud.simple.SimpleInfoPanelItemDetail) return; /* UI_LoadHudInfoPanel has named the missing FDF */
    cstring_t const name = item ? G_ItemScriptText(widget->class_id, ITEM_TEXT_NAME)
                                : G_LevelString(G_DestructableName(widget, buf, sizeof(buf)));
    UI_SetText(hud.simple.SimpleItemNameValue, "%s", name ? name : "");
    cstring_t const text = item ? G_ItemScriptText(widget->class_id, ITEM_TEXT_DESCRIPTION) : NULL;
    UI_SetText(hud.simple.SimpleItemDescriptionValue, "%s", text ? text : "");
    UI_WriteFrame(&hud.bottom);
    UI_WriteFrameWithChildren(hud.simple.SimpleInfoPanelItemDetail, &hud.bottom);
}

void HUD_WriteWidgetPortrait(edict_t const *widget) {
    /* The team colour behind a barrel is the neutral one, black; zero would be the first player's red. */
    uiFrame_t frame = { .flags = { .type = FT_PORTRAIT }, .color = COLOR32_WHITE, .text = "Portrait",
                        .stat = PLAYER_NEUTRAL_PASSIVE };
    DestructableData_t const *row = G_IsItem(widget) ? NULL : widget->data.DestructableData;
    frame.tex.index = row && W3_AssetPath(row->portraitmodel) ? G_RegisterModel(row->portraitmodel) : widget->s.model;
    if (!frame.tex.index) return;
    UI_SetFrameRect(&frame, WC3_HUD_PORTRAIT_X, WC3_HUD_PORTRAIT_Y, WC3_HUD_PORTRAIT_WIDTH, WC3_HUD_PORTRAIT_HEIGHT);
    UI_WriteProxyFrame(&frame, NULL, 0);
}
