/* hud_file_list.c — a file chooser in a game-authored panel: MapListBox.fdf's list, with its backdrop and scrollbar,
 * cloned into the panel's empty list frame, as the game menu's Save/Load panel (hud_menu.c) and the score screen's
 * Save Replay panel (hud_save_replay.c) show their files; and the names such a panel accepts. */
#include "hud_local.h"
#include "common/replay_chooser.h"

/* `in->list` becomes the FT_LISTBOX named in->name filling in->slot; a click on a row puts its value into in->edit.
 * The list is a FRAMEDEF of the caller's, not a pooled frame: write it and its scrollbar after the panel. */
bool UI_MakeFileList(uiFileList_t const *in) {
    frameDef_t *root;
    if (!in->slot || !MapListBox_Load(in->art) || !(root = UI_CloneFrameTree(in->art->MapListBox, in->slot)) ||
        !MapListBox_Bind(in->art, root)) {
        fprintf(stderr, "WC3 HUD: failed to instantiate MapListBox in %s\n", in->slot ? in->slot->Name : "<none>");
        return false;
    }
    UI_SetPoint(root, FRAMEPOINT_TOPLEFT, in->slot, FRAMEPOINT_TOPLEFT, 0.0f, 0.0f);
    UI_SetPoint(root, FRAMEPOINT_BOTTOMRIGHT, in->slot, FRAMEPOINT_BOTTOMRIGHT, 0.0f, 0.0f);
    /* Retail supplies list state inside this chooser; using only the empty slot lost its backdrop and scrollbar. */
    UI_InitFrame(in->list, FT_LISTBOX);
    snprintf(in->list->Name, sizeof(in->list->Name), "%s", in->name);
    UI_SetParent(in->list, root);
    UI_SetPoint(in->list, FRAMEPOINT_TOPLEFT, root, FRAMEPOINT_TOPLEFT, 0.0f, 0.0f);
    /* The native chooser stops above the adjacent filename box; the old full-height child left only a 0.002 gap. */
    UI_SetPoint(in->list, FRAMEPOINT_BOTTOMRIGHT, root, FRAMEPOINT_BOTTOMRIGHT, 0.0f, 0.010f);
    /* The list serializes Backdrop. Copying Texture lost both the fill and the edge of MapListBoxBackdrop. */
    in->list->Backdrop = in->art->MapListBoxBackdrop->Backdrop;
    FOR_LOOP(i, 4)
        in->list->ListBox.Border = MAX(in->list->ListBox.Border, in->art->MapListBoxBackdrop->Backdrop.BackgroundInsets[i]);
    in->list->ListBox.EditTarget = in->edit;
    UI_SetParent(in->art->MapListScrollBar, in->list);
    /* MapListBox.fdf supplies only TOPRIGHT; retail list setup stretches the scrollbar to the chooser height. */
    UI_SetPoint(in->art->MapListScrollBar, FRAMEPOINT_TOPRIGHT, in->list, FRAMEPOINT_TOPRIGHT, 0.0f, 0.0f);
    UI_SetPoint(in->art->MapListScrollBar, FRAMEPOINT_BOTTOMRIGHT, in->list, FRAMEPOINT_BOTTOMRIGHT, 0.0f, 0.0f);
    if (in->text) in->list->Font = in->text->Font;
    return true;
}

/* A name a panel may save as or delete: one file in its folder, which every platform can store, and one that fits a
 * quoted command argument. */
bool UI_FileNameSafe(cstring_t name) { return UI_ChooserName(name); }
