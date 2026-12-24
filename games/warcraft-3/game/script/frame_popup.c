/* POPUPMENU frames of a map's script: a face with the chosen item, and a list below it that a click opens.
 *
 * The list is made of ordinary frames, so the client knows nothing of popups. They are made with the popup and only
 * shown and hidden, for each player by himself. Behind the list a button without a picture covers the screen: a click
 * beside the list closes it and does nothing else. The pointer on an item shows its words again in the menu's highlight
 * colour, as the item's tooltip. */
#include "frame_popup.h"
#include "frame_layout.h"

#define POPUP_ITEM_HEIGHT 0.014f // UI units; EscMenuPopupMenuMenuTemplate's, for a menu that names none
#define POPUP_BORDER 0.009f      // UI units; likewise
#define POPUP_ARROW 0.011f       // UI units; the arrow of the same templates
#define SCREEN_SIDE 1.0f         // UI units beside the 4:3 screen that still are on a wide one

enum { TOP_LEFT = 0, TOP_RIGHT = 2, LEFT = 3, RIGHT = 5, BOTTOM_LEFT = 6, BOTTOM_RIGHT = 8 }; /* common.j's framepointtype */

static jassFrame_t *G_PopupPart(jassFrame_t const *popup, cstring_t name) {
    jassFrame_t const *pool;
    uint32_t range;
    G_JassFramePoolRange(&pool, &range);
    FOR_LOOP(i, name && *name ? range : 0)
        if (pool[i].inuse && pool[i].parent_id == popup->id && !strcmp(pool[i].name, name)) return G_JassFrameById(i + 1);
    return NULL;
}

static bool G_HasLines(jassFrame_t const *f) {
    FOR_LOOP(i, FPP_COUNT) if (f->x[i].used || f->y[i].used) return true;
    return false;
}

/* The words fill their frame, on the left as in the game's own popups. */
static jassFrame_t *G_PopupWords(jassFrame_t *parent, frameDef_t const *font, cstring_t text) {
    jassFrame_t *const words = G_JassFrameAddPart(parent, FT_TEXT);
    if (!words) return NULL;
    words->def = font, words->colored = !font->Font.Color.a; /* then in white, which a new frame has */
    words->aligned = true, words->vert_align = 1, words->horz_align = 3; /* TEXT_JUSTIFY_MIDDLE, TEXT_JUSTIFY_LEFT */
    strlcpy(words->text, text, sizeof(words->text));
    return words;
}

static float G_PopupItemHeight(frameDef_t const *menu) { return menu->Menu.Item.Height > 0.0f ? menu->Menu.Item.Height : POPUP_ITEM_HEIGHT; }
static float G_PopupBorder(frameDef_t const *menu) { return menu->Menu.Border > 0.0f ? menu->Menu.Border : POPUP_BORDER; }

static void G_MakePopupItem(jassFrame_t const *popup, jassFrame_t *menu, uint32_t index) {
    frameDef_t const *const def = menu->def;
    float const border = G_PopupBorder(def), height = G_PopupItemHeight(def), top = -border - height * index;
    jassFrame_t *const item = G_JassFrameAddPart(menu, FT_BUTTON);
    if (!item) return;
    item->popup_id = popup->id, item->popup_item = index + 1, item->height = height;
    G_JassFrameSetPoint(item, TOP_LEFT, menu, TOP_LEFT, border, top);
    G_JassFrameSetPoint(item, TOP_RIGHT, menu, TOP_RIGHT, -border, top);
    G_PopupWords(item, def, def->Menu.Items[index].text);
    jassFrame_t *const lit = G_PopupWords(item, def, def->Menu.Items[index].text);
    if (!lit) return;
    color32_t const color = def->Menu.TextHighlightColor;
    if (color.a) lit->colored = true, lit->text_color = 0xff000000u | (uint32_t)color.r << 16 | (uint32_t)color.g << 8 | color.b;
    G_JassFrameSetTooltip(item, lit);
}

static void G_MakePopupFace(jassFrame_t *popup, frameDef_t const *def) {
    jassFrame_t *const title = G_PopupPart(popup, def->Popup.TitleFrame), *const arrow = G_PopupPart(popup, def->Popup.ArrowFrame);
    float const inset = def->Popup.ButtonInset, arrow_width = arrow && arrow->width > 0.0f ? arrow->width : POPUP_ARROW;
    popup->popup_id = popup->id;
    if (arrow) {
        arrow->popup_id = popup->id;
        if (!G_HasLines(arrow)) G_JassFrameSetPoint(arrow, RIGHT, popup, RIGHT, -inset, 0.0f);
    }
    if (title) {
        title->popup_id = popup->id;
        if (!G_HasLines(title)) {
            G_JassFrameSetPoint(title, TOP_LEFT, popup, TOP_LEFT, inset, 0.0f);
            G_JassFrameSetPoint(title, BOTTOM_RIGHT, popup, BOTTOM_RIGHT, -inset - arrow_width, 0.0f);
        }
        jassFrame_t *const label = G_PopupPart(title, title->def ? title->def->Text : NULL);
        if (label) label->aligned = true, label->vert_align = 1, label->horz_align = 3; /* as in G_PopupWords */
    }
}

static void G_MakePopupMenu(jassFrame_t *popup, frameDef_t const *def) {
    jassFrame_t *const menu = G_PopupPart(popup, def->Popup.MenuFrame);
    if (!menu || !menu->def || !menu->def->Menu.ItemCount) return;
    menu->popup_id = popup->id, menu->on_top = true, menu->visible = false;
    menu->height = 2.0f * G_PopupBorder(menu->def) + G_PopupItemHeight(menu->def) * menu->def->Menu.ItemCount;
    jassFrame_t *const back = G_PopupPart(menu, menu->def->Control.Backdrop.Normal);
    if (back) back->embedded = false; /* there is no button that draws it */
    jassFrame_t *const beside = G_JassFrameAddPart(menu, FT_BUTTON);
    if (beside) {
        beside->popup_id = popup->id, beside->level = -1;
        G_JassFrameSetAbsPoint(beside, TOP_LEFT, -SCREEN_SIDE, UI_BASE_HEIGHT);
        G_JassFrameSetAbsPoint(beside, BOTTOM_RIGHT, UI_BASE_WIDTH + SCREEN_SIDE, 0.0f);
    }
    FOR_LOOP(i, menu->def->Menu.ItemCount) G_MakePopupItem(popup, menu, i);
}

void G_MakeFramePopup(jassFrame_t *popup) {
    frameDef_t const *const def = popup->def;
    if (!def) return;
    player_t *const context = currentplayer;
    currentplayer = NULL; /* its parts are everybody's, as the frames of the template are */
    G_MakePopupFace(popup, def);
    G_MakePopupMenu(popup, def);
    G_ShowPopupItem(popup);
    currentplayer = context;
}

void G_ShowPopupItem(jassFrame_t *popup) {
    jassFrame_t *const title = popup->def ? G_PopupPart(popup, popup->def->Popup.TitleFrame) : NULL;
    jassFrame_t const *const menu = title ? G_PopupPart(popup, popup->def->Popup.MenuFrame) : NULL;
    float const value = G_JassFrameRead(popup)->value;
    if (!menu || !menu->def || !(value >= 0.0f && value < menu->def->Menu.ItemCount)) return;
    G_JassFrameSetText(title, menu->def->Menu.Items[(uint32_t)value].text);
}

/* Below the popup, or above it where the screen ends too soon. */
static void G_PlacePopupMenu(jassFrame_t const *popup, jassFrame_t *menu, uint32_t player) {
    frameBox_t const *const box = G_LayOutJassFrames(&(frameView_t){ .player = player })->box + popup->id;
    float const height = menu->height * box->scale;
    bool const above = box->y + box->h + height > UI_BASE_HEIGHT && box->y >= height;
    G_JassFrameClearAllPoints(menu);
    G_JassFrameSetPoint(menu, above ? BOTTOM_LEFT : TOP_LEFT, popup, above ? TOP_LEFT : BOTTOM_LEFT, 0.0f, 0.0f);
    G_JassFrameSetPoint(menu, above ? BOTTOM_RIGHT : TOP_RIGHT, popup, above ? TOP_RIGHT : BOTTOM_RIGHT, 0.0f, 0.0f);
}

bool G_ClickPopup(jassFrame_t *frame, uint32_t player) {
    jassFrame_t *const popup = G_JassFrameById(frame->popup_id);
    jassFrame_t *const menu = popup && popup->def ? G_PopupPart(popup, popup->def->Popup.MenuFrame) : NULL;
    if (!menu || !menu->on_top || !G_JassFrameFor(popup, player)->enabled) return false;
    player_t *const context = currentplayer;
    currentplayer = G_GetPlayerByNumber(player);
    bool const open = !G_JassFrameRead(menu)->visible;
    if (open) G_PlacePopupMenu(popup, menu, player);
    G_JassFrameSetVisible(menu, open);
    if (frame->popup_item) G_JassFrameSetValue(popup, frame->popup_item - 1.0f);
    currentplayer = context;
    return frame->popup_item != 0;
}
