/*
 * hud.c — FDF → uiframe serialization bridge.
 *
 * Converts parsed FRAMEDEF trees (from stb_fdf.h) into uiFrame_t wire
 * format for transmission via svc_layout.  These functions need gi for
 * network writes, so they live in the game module rather than menu_fdf.c.
 *
 * HUD panels have been split into sibling files in game/hud/:
 *   hud_write.c     — frame-write primitives, theme, text formatting
 *   hud_console.c   — ConsoleUI backdrop, minimap, resource bar
 *   hud_commands.c  — command buttons, build queue, inventory
 *   hud_infopanel.c — info panel, multiselect, per-frame update stubs
 *   hud_quests.c    — quest dialog
 *   hud_log.c       — persistent single-player message log
 *   hud_cinematic.c — cinematic layer, interface toggle, message overlay
 */

#include "hud_local.h"
#include "chat_lines.h"
#include "upkeep_notice.h"
#include "hud_parts.h"
#include "../g_tournament.h"
#include "hud_utils.h"

hud_t hud;

/* frames[] is defined in fdf_parser.c (common/) */

#define MAX_FRAMES_WRITE 1024
static frameDef_t const *framesWritten[MAX_FRAMES_WRITE];
static frameDef_t const * *frameptr;

void UI_ResetFrameWriteList(void) {
    frameptr = framesWritten;
}

static bool AddFrame(frameDef_t const *frame) {
    if (frameptr - framesWritten < MAX_FRAMES_WRITE) {
        *(frameptr++) = frame;
        return true;
    }
    return false;
}

static uint32_t FindFrameNumber(frameDef_t const *frame, uint32_t def) {
    for (frameDef_t const * *it = framesWritten; it < frameptr; it++) {
        if (*it == frame) {
            def = (uint32_t)(it - framesWritten) + 1;
        }
    }
    return def;
}

uint32_t UI_FindFrameNumber(cstring_t name) {
    frameDef_t *frame = UI_FindFrame(name);
    return frame ? FindFrameNumber(frame, 0) : 0;
}

#define CONVERT_UV(DEST, SRC) \
    DEST[0] = SRC.min.x * 0xff; \
    DEST[1] = SRC.max.x * 0xff; \
    DEST[2] = SRC.min.y * 0xff; \
    DEST[3] = SRC.max.y * 0xff;

static void UI_CopyFrameBase(uiFrame_t *dest, frameDef_t const *src) {
    AddFrame(src);
    FOR_LOOP(i, FPP_COUNT) {
        dest->points.x[i].targetPos = src->Points.x[i].targetPos;
        dest->points.x[i].used = src->Points.x[i].used;
        dest->points.x[i].relativeTo = FindFrameNumber(src->Points.x[i].relativeTo, UI_PARENT);
        dest->points.x[i].offset = (int16_t)(src->Points.x[i].offset * UI_FRAMEPOINT_SCALE);
        dest->points.y[i].targetPos = src->Points.y[i].targetPos;
        dest->points.y[i].used = src->Points.y[i].used;
        dest->points.y[i].relativeTo = FindFrameNumber(src->Points.y[i].relativeTo, UI_PARENT);
        dest->points.y[i].offset = (int16_t)(src->Points.y[i].offset * UI_FRAMEPOINT_SCALE);
    }
    static char tooltip[1024];
    cstring_t tooltip_text = NULL;
    tooltip[0] = '\0';
    if (src->Tip && src->Ubertip) {
        snprintf(tooltip, sizeof(tooltip), "%s\n%s", src->Tip, src->Ubertip);
        tooltip_text = tooltip;
    } else if (src->Tip) {
        tooltip_text = src->Tip;
    } else if (src->Ubertip) {
        tooltip_text = src->Ubertip;
    }
    CONVERT_UV(dest->tex.coord, src->Texture.TexCoord);
    dest->number = FindFrameNumber(src, 0);
    dest->parent = FindFrameNumber(src->Parent, 0);
    dest->color = src->Color;
    dest->size.width = src->Width;
    dest->size.height = src->Height;
    dest->tex.index = UI_LiveImage(src->Texture.Image);
    dest->tex.index2 = UI_LiveImage(src->Texture.Image2);
    dest->flags.type = src->Type;
    dest->flags.alphaMode = src->AlphaMode;
    dest->flagsvalue |= src->ui_flags & (UIFLAG_EXTEND_WIDESCREEN_X | UIFLAG_MINIMAP_PREVIEW |
        UIFLAG_SPRITE_OVERLAY | UIFLAG_TEXTURE_OVERLAY | UIFLAG_TEXT_OVERLAY | UIFLAG_TEXT_RANK_MASK |
        UIFLAG_SIZE_TO_CONTENT | UIFLAG_CLIP_CHILDREN);
    dest->value = src->Value;
    if (src->disabled) dest->flagsvalue |= UIFRAME_DISABLED;
    dest->textLength = src->TextLength;
    dest->stat = src->Stat;
    dest->text = src->Text;
    dest->tooltip = tooltip_text;
    dest->onclick = src->OnClick;
    /* FDF ControlShortcutKey is the native glue-button keyboard shortcut.
     * Expose it to the existing modal window hotkey dispatcher (e.g. score
     * screen OK = O). Other FDF-authored shortcuts benefit automatically. */
    /* Avoid interpreting unexpanded localization keys like KEY_SAVE_E as
     * the K shortcut. Expand when the skin has a single-character value. */
    {
        cstring_t shortcut = src->Control.ShortcutKey;
        cstring_t resolved = shortcut && shortcut[0] && shortcut[1]
            ? UI_GetString(shortcut) : shortcut;
        dest->hotkey = resolved && resolved[0] && !resolved[1] ? resolved[0] : 0;
    }
}

static uiBackdrop_t MakeBackdrop(frameDef_t const *frame) {
    if (!frame) return (uiBackdrop_t){ 0 };
    return MAKE(uiBackdrop_t,
        .CornerFlags = frame->Backdrop.CornerFlags,
        .TileBackground = frame->Backdrop.TileBackground,
        .Background = UI_LiveImage(frame->Backdrop.Background),
        .CornerSize = frame->Backdrop.CornerSize,
        .BackgroundSize = frame->Backdrop.BackgroundSize,
        .BackgroundInsets = {
            frame->Backdrop.BackgroundInsets[0],
            frame->Backdrop.BackgroundInsets[1],
            frame->Backdrop.BackgroundInsets[2],
            frame->Backdrop.BackgroundInsets[3],
        },
        .EdgeFile = UI_LiveImage(frame->Backdrop.EdgeFile),
        .Opaque = !frame->Backdrop.BlendAll, /* WC3 FDF: no BackdropBlendAll means texture alpha is ignored */
        .Mirrored = frame->Backdrop.Mirrored,
    );
}

static uiHighlight_t MakeHighlight(frameDef_t const *frame) {
    if (!frame) return (uiHighlight_t){ 0 };
    return MAKE(uiHighlight_t,
        .alphaFile = UI_LiveImage(frame->Highlight.AlphaFile),
        .alphaMode = frame->Highlight.AlphaMode,
    );
}

static uiLabel_t MakeLabel(frameDef_t const *frame) {
    /* Retail FDF text steps one authored FrameFont size per line (as menu_render.c does for glue text).
     * Previously lineheight stayed 0 unless Font.LineHeight was set, so the client fell back to 1.33x the
     * TrueType line box (~1.62x FrameFont size) and pushed two-line button labels out over their top border. */
    float const line_height = frame->Font.LineHeight > 0.0f ? frame->Font.LineHeight : frame->Font.Size;
    return MAKE(uiLabel_t,
        .textalignx = frame->Font.Justification.Horizontal,
        .textaligny = frame->Font.Justification.Vertical,
        /* Label offsets share the fixed-point wire scale used by frame points;
         * assigning normalized FDF floats directly truncated authored padding. */
        .offsetx = frame->Font.Justification.Offset.x * UI_FRAMEPOINT_SCALE,
        .offsety = frame->Font.Justification.Offset.y * UI_FRAMEPOINT_SCALE,
        .font = UI_LiveFont(frame->Font.Index),
        .lineheight = (uint16_t)(line_height * UI_FRAMEPOINT_SCALE),
        /* FDF FontShadowOffset/FontShadowColor, which the client did not get before: the text drew unshaded. */
        .shadowx = (int16_t)(frame->Font.ShadowOffset.x * UI_FRAMEPOINT_SCALE),
        .shadowy = (int16_t)(frame->Font.ShadowOffset.y * UI_FRAMEPOINT_SCALE),
        .shadow = frame->Font.ShadowColor,
        .flags = frame->Font.LabelFlags,
    );
}

static frameDef_t const *UI_ButtonPart(frameDef_t const *frame, cstring_t name) {
    if (!frame || !name || !*name) return NULL;
    return UI_FindFrameNear(frame, name);
}

/* Blizzard's EscMenu templates clone these child names into every stock
 * GLUETEXTBUTTON/GLUECHECKBOX. The cached child FRAMEDEF can already contain a
 * placeholder image by the time the server-authored window is serialized, so
 * the original skin key is no longer recoverable from the image configstring.
 * The child role itself is stable, however. Resolve the stock role through
 * war3skins for the concrete local player instead of trusting the cached art. */
bool UI_ControlBackdropSkin(cstring_t name, uiControlSkin_t *skin) {
    if (!name || !skin) return false;
    *skin = (uiControlSkin_t){ 0 };

    if (!strcmp(name, "ButtonBackdropTemplate") ||
        !strcmp(name, "EscMenuButtonBackdropTemplate")) {
        skin->background = "EscMenuButtonBackground";
        skin->edge = "EscMenuButtonBorder";
    } else if (!strcmp(name, "ButtonPushedBackdropTemplate") ||
               !strcmp(name, "EscMenuButtonPushedBackdropTemplate")) {
        skin->background = "EscMenuButtonPushedBackground";
        skin->edge = "EscMenuButtonPushedBorder";
    } else if (!strcmp(name, "ButtonDisabledBackdropTemplate") ||
               !strcmp(name, "EscMenuButtonDisabledBackdropTemplate")) {
        skin->background = "EscMenuButtonDisabledBackground";
        skin->edge = "EscMenuButtonDisabledBorder";
    } else if (!strcmp(name, "ButtonDisabledPushedBackdropTemplate") ||
               !strcmp(name, "EscMenuButtonDisabledPushedBackdropTemplate")) {
        skin->background = "EscMenuButtonDisabledPushedBackground";
        skin->edge = "EscMenuButtonDisabledPushedBorder";
    } else if (!strcmp(name, "EscMenuCheckBoxBackdrop")) {
        skin->background = "EscMenuCheckBoxBackground";
    } else if (!strcmp(name, "EscMenuCheckBoxPushedBackdrop")) {
        skin->background = "EscMenuCheckBoxPushedBackground";
    } else if (!strcmp(name, "EscMenuDisabledCheckBoxBackdrop")) {
        skin->background = "EscMenuDisabledCheckBoxBackground";
    } else {
        return false;
    }
    return true;
}

cstring_t UI_ControlHighlightSkin(cstring_t name) {
    if (!name) return NULL;
    if (!strcmp(name, "ButtonMouseOverHighlightTemplate") ||
        !strcmp(name, "EscMenuButtonMouseOverHighlightTemplate")) {
        return "EscMenuButtonMouseOverHighlight";
    }
    if (!strcmp(name, "EscMenuCheckHighlightTemplate")) {
        return "EscMenuCheckBoxCheckHighlight";
    }
    if (!strcmp(name, "EscMenuDisabledCheckHighlightTemplate")) {
        return "EscMenuDisabledCheckHighlight";
    }
    return NULL;
}

static uint32_t UI_ControlThemeImage(cstring_t key) {
    if (!key || !*key) return 0;
    return GI_ImageIndex(&gi, UI_ThemeImagePath(key));
}

/* True when a control's backdrop part authors a skin key of its own instead of the stock role's key. */
static bool UI_PartHasOwnSkin(frameDef_t const *part, cstring_t role_key) {
    cstring_t key = part->Type == FT_BACKDROP ? UI_ImageKey(part->Backdrop.Background) : "";
    return *key && !strchr(key, '\\') && !strchr(key, '/') && role_key && strcmp(key, role_key);
}

static uiBackdrop_t MakeButtonBackdrop(frameDef_t const *frame, cstring_t name) {
    frameDef_t const *part = UI_ButtonPart(frame, name);
    uiBackdrop_t result = { 0 };
    uiControlSkin_t skin;
    uint32_t themed;

    if (!part) return result;
    if (part->Type == FT_BACKDROP) result = MakeBackdrop(part);
    else if (part->Type == FT_TEXTURE) result.Background = UI_LiveImage(part->Texture.Image);
    else return result;

    /* MultiBoard.fdf names its minimize button's backdrops ButtonBackdropTemplate and so on, like the EscMenu
     * templates, but authors its own skin keys (MultiboardMinimizeButtonEnabled, MultiboardBorder); the stock role's
     * EscMenu art replaced them. A part whose background is another skin key keeps its own art. */
    if ((UI_ControlBackdropSkin(name, &skin) || UI_ControlBackdropSkin(part->Name, &skin)) &&
        !UI_PartHasOwnSkin(part, skin.background)) {
        themed = UI_ControlThemeImage(skin.background);
        if (themed) result.Background = themed;
        themed = UI_ControlThemeImage(skin.edge);
        if (themed) result.EdgeFile = themed;
    }
    return result;
}

static uiHighlight_t MakeButtonHighlight(frameDef_t const *frame, cstring_t name) {
    frameDef_t const *part = UI_ButtonPart(frame, name);
    uiHighlight_t result = { 0 };
    cstring_t skin_key;
    uint32_t themed;

    if (!part) return result;
    if (part->Type == FT_HIGHLIGHT) {
        result = MAKE(uiHighlight_t,
            .alphaFile = UI_LiveImage(part->Highlight.AlphaFile),
            .alphaMode = part->Highlight.AlphaMode,
        );
    } else if (part->Type == FT_TEXTURE) {
        result = MAKE(uiHighlight_t,
            .alphaFile = UI_LiveImage(part->Texture.Image),
            .alphaMode = part->AlphaMode,
        );
    } else {
        return result;
    }

    skin_key = UI_ControlHighlightSkin(name);
    if (!skin_key) skin_key = UI_ControlHighlightSkin(part->Name);
    themed = UI_ControlThemeImage(skin_key);
    if (themed) result.alphaFile = themed;
    return result;
}

static cstring_t UI_ButtonStateName(cstring_t preferred, cstring_t fallback) {
    return preferred && *preferred ? preferred : fallback;
}

static uiGlueTextButton_t MakeGlueTextButton(frameDef_t const *frame) {
    cstring_t normal = UI_ButtonStateName(frame->Control.Backdrop.Normal, frame->Button.NormalTexture);
    cstring_t pushed = UI_ButtonStateName(frame->Control.Backdrop.Pushed, frame->Button.PushedTexture);
    cstring_t disabled = UI_ButtonStateName(frame->Control.Backdrop.Disabled, frame->Button.DisabledTexture);
    cstring_t disabled_pushed = UI_ButtonStateName(frame->Control.Backdrop.DisabledPushed, disabled);
    cstring_t highlight = UI_ButtonStateName(frame->Control.Backdrop.MouseOver, frame->Button.UseHighlight);
    uiGlueTextButton_t result = {
        .normal = MakeButtonBackdrop(frame, normal),
        .pushed = MakeButtonBackdrop(frame, UI_ButtonStateName(pushed, normal)),
        .disabled = MakeButtonBackdrop(frame, UI_ButtonStateName(disabled, normal)),
        .disabledPushed = MakeButtonBackdrop(frame, UI_ButtonStateName(disabled_pushed, disabled)),
        .highlight = MakeButtonHighlight(frame, highlight),
        .pushedTextOffset = frame->Button.PushedTextOffset,
        .disabledText = UI_ButtonDisabledText(frame),
    };

    if (!result.pushed.Background && !result.pushed.EdgeFile) result.pushed = result.normal;
    if (!result.disabled.Background && !result.disabled.EdgeFile) result.disabled = result.normal;
    if (!result.disabledPushed.Background && !result.disabledPushed.EdgeFile)
        result.disabledPushed = result.disabled;
    return result;
}

static uiCheckBox_t MakeCheckBox(frameDef_t const *frame) {
    cstring_t normal = UI_ButtonStateName(frame->Control.Backdrop.Normal, frame->Button.NormalTexture);
    cstring_t pushed = UI_ButtonStateName(frame->Control.Backdrop.Pushed, frame->Button.PushedTexture);
    cstring_t disabled = UI_ButtonStateName(frame->Control.Backdrop.Disabled, frame->Button.DisabledTexture);
    cstring_t disabled_pushed = UI_ButtonStateName(frame->Control.Backdrop.DisabledPushed, disabled);
    uiCheckBox_t result = {
        .normal = MakeButtonBackdrop(frame, normal),
        .pushed = MakeButtonBackdrop(frame, UI_ButtonStateName(pushed, normal)),
        .disabled = MakeButtonBackdrop(frame, UI_ButtonStateName(disabled, normal)),
        .disabledPushed = MakeButtonBackdrop(frame, UI_ButtonStateName(disabled_pushed, disabled)),
        .mouseOver = MakeButtonHighlight(frame, frame->Control.Backdrop.MouseOver),
        .checked = MakeButtonHighlight(frame, frame->CheckBox.CheckHighlight),
        .disabledChecked = MakeButtonHighlight(frame, frame->CheckBox.DisabledCheckHighlight),
    };

    if (!result.pushed.Background && !result.pushed.EdgeFile) result.pushed = result.normal;
    if (!result.disabled.Background && !result.disabled.EdgeFile) result.disabled = result.normal;
    if (!result.disabledPushed.Background && !result.disabledPushed.EdgeFile)
        result.disabledPushed = result.disabled;
    if (!result.disabledChecked.alphaFile) result.disabledChecked = result.checked;
    return result;
}


/* Server-authored Warcraft FDF scrollbars keep their increment/decrement/thumb
 * buttons as child frames.  Those children are control art, not standalone
 * layout objects, so serialize the complete legacy scrollbar payload here. */
static uiBackdrop_t MakeScrollBarImage(uint32_t image) {
    return MAKE(uiBackdrop_t,
        .Background = image,
    );
}

static uint32_t UI_ScrollBarThemeImage(cstring_t key, cstring_t fallback) {
    uint32_t image = UI_ControlThemeImage(key);
    if (!image && fallback && *fallback)
        image = GI_ImageIndex(&gi, UI_ResolveTextureAlias(fallback));
    return image;
}

static uiScrollBar_t MakeScrollBar(frameDef_t const *frame) {
    uiScrollBar_t result = { 0 };
    /* Retail's grey border and knob on a slider that cannot be moved, as Game Speed in a LAN game. It had the live ones
     * and looked as if it worked. */
    bool const off = frame && frame->disabled;
    uint32_t track = UI_ScrollBarThemeImage("EscMenuSliderBackground", "UI\\Widgets\\EscMenu\\Human\\slider-background.blp");
    uint32_t border = UI_ScrollBarThemeImage(off ? "EscMenuSliderDisabledBorder" : "EscMenuSliderBorder", "UI\\Widgets\\EscMenu\\Human\\slider-border.blp");
    uint32_t thumb = UI_ScrollBarThemeImage(off ? "EscMenuSliderDisabledThumbButton" : "EscMenuSliderThumbButton", "UI\\Widgets\\EscMenu\\Human\\slider-knob.blp");
    uint32_t up = GI_ImageIndex(&gi, UI_ResolveTextureAlias(
        "UI\\Widgets\\Glues\\GlueScreen-Scrollbar-UpArrow.blp"));
    uint32_t down = GI_ImageIndex(&gi, UI_ResolveTextureAlias(
        "UI\\Widgets\\Glues\\GlueScreen-Scrollbar-DownArrow.blp"));

    frameDef_t const *part;

    if (!frame) return result;

    /* Keep authored backdrop geometry when present, but make stock EscMenu art
     * deterministic for cached FDF templates just like buttons/checkboxes.
     * The track is the ControlBackdrop child (EscMenuSliderTemplate, EscMenuScrollBarTemplate), which holds the corner
     * flags, insets and border. This read the slider's own backdrop, which is empty: the tiled background drew without
     * its border, a black bar. A control without one keeps its own backdrop. */
    part = UI_ButtonPart(frame, frame->Control.Backdrop.Normal);
    result.background = MakeBackdrop(part && part->Type == FT_BACKDROP ? part : frame);
    if (track) result.background.Background = track;
    if (border) result.background.EdgeFile = border;
    if (!result.background.CornerSize) result.background.CornerSize = 0.006f;
    if (!result.background.BackgroundSize) result.background.BackgroundSize = 0.006f;
    result.background.Opaque = false; /* stock slider art relies on texture alpha */
    result.background.TileBackground = true;

    result.decButton = MakeScrollBarImage(up);
    result.incButton = MakeScrollBarImage(down);
    result.thumbButton = MakeScrollBarImage(thumb);
    return result;
}

static void UI_PrepareScrollBar(frameDef_t const *owner) {
    frameDef_t *scrollbar = NULL;
    float inset;

    if (!owner) return;
    if (owner->Type == FT_TEXTAREA) {
        if (!owner->TextArea.ScrollBar[0]) return;
        scrollbar = UI_FindFrameNear(owner, owner->TextArea.ScrollBar);
        inset = owner->TextArea.Inset;
    } else if (owner->Type == FT_LISTBOX) {
        /* A gameplay window may promote an authored TextArea/ChatDisplay to a
         * selectable ListBox.  The type union no longer retains TextArea's
         * scrollbar name, but the authored scrollbar remains a direct child. */
        FOR_LOOP(i, MAX_UI_CLASSES) {
            frameDef_t *child = frames + i;
            if (child->Parent == owner && child->Type == FT_SCROLLBAR) {
                scrollbar = child;
                break;
            }
        }
        inset = owner->ListBox.Border;
    } else {
        return;
    }
    if (!scrollbar || scrollbar->hidden) return;

    /* Blizzard scrolling controls attach their scrollbar to the right edge of
     * the viewport even when the scrollbar template itself supplies only a
     * width. Reproduce that relationship before flattening the FDF tree. */
    memset(&scrollbar->Points, 0, sizeof(scrollbar->Points));
    scrollbar->AnyPointsSet = true;
    if (owner->Type == FT_LISTBOX &&
        !strcmp(owner->ListBox.FetchCommand, "FRAME_ROWS")) {
        /* Child-row lists reserve their full authored width for the buttons;
         * put the bar just outside that viewport. */
        UI_SetPoint(scrollbar, FRAMEPOINT_TOPLEFT, owner, FRAMEPOINT_TOPRIGHT, 0.002f, 0.0f);
        UI_SetPoint(scrollbar, FRAMEPOINT_BOTTOMLEFT, owner, FRAMEPOINT_BOTTOMRIGHT, 0.002f, 0.0f);
    } else {
        UI_SetPoint(scrollbar, FRAMEPOINT_TOPRIGHT, owner, FRAMEPOINT_TOPRIGHT,
                    -inset, -inset);
        UI_SetPoint(scrollbar, FRAMEPOINT_BOTTOMRIGHT, owner, FRAMEPOINT_BOTTOMRIGHT,
                    -inset, inset);
    }
    if (scrollbar->Width <= 0.0f) scrollbar->Width = 0.015f;
}

static uiSimpleButtonState_t MakeSimpleButtonState(frameDef_t const *frame,
                                                    cstring_t texture_name,
                                                    buttonText_t const *button_text,
                                                    color32_t fallback_color)
{
    frameDef_t const *texture = UI_ButtonPart(frame, texture_name);
    frameDef_t const *text = button_text && button_text->frame[0]
        ? UI_ButtonPart(frame, button_text->frame)
        : NULL;
    color32_t fontcolor = text && text->Font.Color.a
        ? text->Font.Color
        : fallback_color.a ? fallback_color : COLOR32_WHITE;
    uiSimpleButtonState_t result = {
        .texture = UI_LiveImage(texture && texture->Type == FT_TEXTURE
            ? texture->Texture.Image : frame->Texture.Image),
        .font = UI_LiveFont(text ? text->Font.Index : frame->Font.Index),
        .fontcolor = fontcolor,
    };
    box2_t const uv = texture && texture->Type == FT_TEXTURE
        ? texture->Texture.TexCoord
        : frame->Texture.TexCoord;
    CONVERT_UV(result.texcoord, uv);
    return result;
}

static uiSimpleButton_t MakeSimpleButton(frameDef_t const *frame) {
    uiSimpleButton_t result = {
        .normal = MakeSimpleButtonState(frame, frame->Button.NormalTexture,
                                        &frame->Button.NormalText, frame->Font.Color),
        .pushed = MakeSimpleButtonState(frame,
                                        UI_ButtonStateName(frame->Button.PushedTexture,
                                                           frame->Button.NormalTexture),
                                        &frame->Button.NormalText, frame->Font.Color),
        .disabled = MakeSimpleButtonState(frame,
                                          UI_ButtonStateName(frame->Button.DisabledTexture,
                                                             frame->Button.NormalTexture),
                                          &frame->Button.DisabledText,
                                          frame->Font.DisabledColor.a
                                              ? frame->Font.DisabledColor
                                              : frame->Font.Color),
        .highlight = MakeSimpleButtonState(frame, frame->Button.UseHighlight,
                                           &frame->Button.HighlightText,
                                           frame->Font.HighlightColor.a
                                               ? frame->Font.HighlightColor
                                               : frame->Font.Color),
    };
    if (!result.pushed.texture) result.pushed = result.normal;
    if (!result.disabled.texture) result.disabled = result.normal;
    return result;
}

/* WC3 text breaks lines with the |n escape (drawn by the renderer) as well as '\n'. Counting only '\n' gave a
 * "Title|nSecond line" text a one-line box, so its second line was drawn over whatever hung below it. */
static bool UI_IsSingleLineText(cstring_t text) {
    return !text || (!strpbrk(text, "\r\n") && !strstr(text, "|n") && !strstr(text, "|N"));
}

bool UI_BuildFrameForWrite(frameDef_t const *frame,
                                  uiFrame_t *out,
                                  uint8_t *typedata,
                                  uint32_t typedata_max,
                                  string_t textbuf,
                                  uint32_t textbuf_max)
{
    struct { uint8_t *data; uint32_t maxsize; uint32_t cursize; bool overflowed; } buf = {
        .data = typedata, .maxsize = typedata_max,
    };

    if (!frame || !out || !typedata || typedata_max == 0 || !textbuf || textbuf_max == 0) {
        return false;
    }

    memset(out, 0, sizeof(*out));
    memset(typedata, 0, typedata_max);
    memset(textbuf, 0, textbuf_max);

    UI_CopyFrameBase(out, frame);

    switch (frame->Type) {
        case FT_BACKDROP: {
            uiBackdrop_t data = MakeBackdrop(frame);
            if (buf.cursize + sizeof(data) <= buf.maxsize) {
                memcpy(buf.data + buf.cursize, &data, sizeof(data));
                buf.cursize += sizeof(data);
            } else { buf.overflowed = true; }
            break;
        }
        case FT_HIGHLIGHT: {
            uiHighlight_t data = MakeHighlight(frame);
            if (buf.cursize + sizeof(data) <= buf.maxsize) {
                memcpy(buf.data + buf.cursize, &data, sizeof(data));
                buf.cursize += sizeof(data);
            } else { buf.overflowed = true; }
            break;
        }
        case FT_TOOLTIPTEXT: {
            uiTooltip_t data = { .background = MakeBackdrop(frame), .text = MakeLabel(frame) };
            if (buf.cursize + sizeof(data) <= buf.maxsize) {
                memcpy(buf.data + buf.cursize, &data, sizeof(data));
                buf.cursize += sizeof(data);
            } else { buf.overflowed = true; }
            break;
        }
        case FT_NAMETAG: {
            uiNameTag_t data = { .background = MakeBackdrop(frame), .text = MakeLabel(frame),
                                 .padding_x = 0.008f, .padding_y = 0.006f };
            if (buf.cursize + sizeof(data) <= buf.maxsize) {
                memcpy(buf.data + buf.cursize, &data, sizeof(data)); buf.cursize += sizeof(data);
            } else { buf.overflowed = true; }
            break;
        }
        case FT_STRING:
        case FT_TEXT: {
            uiLabel_t data = MakeLabel(frame);
            /* Match the local FDF renderer: a single-line text frame with no
             * authored Width/Height uses the declared FDF font size for its
             * layout height.  Renderer glyph bounds are drawing metrics, not
             * the authored line box used by anchor chains.  A frame anchored at
             * both its top and bottom spans them and justifies its text there:
             * the font-size height was kept bottom-anchored by the client, which
             * dropped MultiBoard.fdf's title to the bottom of its title strip. */
            if (frame->Width == 0.0f && frame->Height == 0.0f && frame->Font.Size > 0.0f &&
                UI_IsSingleLineText(frame->Text) && !(out->points.y[FPP_MIN].used && out->points.y[FPP_MAX].used))
                out->size.height = frame->Font.Size;
            if (!out->points.x[FPP_MIN].used && !out->points.x[FPP_MID].used && !out->points.x[FPP_MAX].used) {
                uint32_t anchor = frame->Font.Justification.Horizontal ^ 1;
                out->points.x[anchor].targetPos = anchor;
                out->points.x[anchor].relativeTo = UI_PARENT;
                out->points.x[anchor].used = 1;
            }
            if (!out->points.y[FPP_MIN].used && !out->points.y[FPP_MID].used && !out->points.y[FPP_MAX].used) {
                uint32_t anchor = frame->Font.Justification.Vertical ^ 1;
                out->points.y[anchor].targetPos = anchor;
                out->points.y[anchor].relativeTo = UI_PARENT;
                out->points.y[anchor].used = 1;
            }
            out->color = frame->Font.Color;
            if (frame->Parent && frame->Parent->disabled &&
                (frame->Font.DisabledColor.a || frame->Font.DisabledColor.r ||
                 frame->Font.DisabledColor.g || frame->Font.DisabledColor.b)) {
                out->color = frame->Font.DisabledColor;
            }
            if (buf.cursize + sizeof(data) <= buf.maxsize) {
                memcpy(buf.data + buf.cursize, &data, sizeof(data));
                buf.cursize += sizeof(data);
            } else { buf.overflowed = true; }
            break;
        }
        case FT_TEXTAREA: {
            /* EscMenuTextAreaTemplate (the Game Menu's Help and Tips) names a ControlBackdrop and no FrameFont; 1.29.2
             * draws that box, and its text in MasterFont at HUD_TEXTAREA_FONT's size (probes ht1, ht2, #929). Its lines
             * sit TextAreaLineHeight + TextAreaLineGap apart: 15 px at 800x600 for Help and Tips (0.015), where the
             * font's own advance gave 21 (#965). */
            uiTextArea_t data = {
                .font = UI_LiveFont(frame->Font.Index),
                .lineheight = (uint16_t)((frame->TextArea.LineHeight + frame->TextArea.LineGap) * UI_FRAMEPOINT_SCALE),
                .inset = frame->TextArea.Inset,
                .background = MakeButtonBackdrop(frame, frame->Control.Backdrop.Normal),
            };
            if (!data.font && gi.RegisterMedia)
                data.font = GI_FontIndex(&gi, Theme_String("MasterFont", "Fonts\\FRIZQT__.TTF"), HUD_TEXTAREA_FONT);
            if (buf.cursize + sizeof(data) <= buf.maxsize) {
                memcpy(buf.data + buf.cursize, &data, sizeof(data));
                buf.cursize += sizeof(data);
            } else { buf.overflowed = true; }
            break;
        }
        case FT_EDITBOX:
        case FT_GLUEEDITBOX:
        case FT_SLASHCHATBOX: {
            /* An edit's colour carries the selection highlight only. Its backdrop draws untinted. */
            out->color = frame->Edit.HighlightColor;
            frameDef_t const *text_frame = frame->Edit.TextFrame[0]
                ? UI_FindFrameNear(frame, frame->Edit.TextFrame)
                : NULL;
            cstring_t save_debug = gi.CvarString("wc3_save_menu_debug", "0");
            if (save_debug && atoi(save_debug) >= 2 &&
                !strcmp(frame->Name, "SaveGameFileEditBox")) {
                fprintf(stderr,
                        "WC3_SAVE_MENU edit-serialize root=%s textRef=\"%s\" "
                        "textFound=%d textHidden=%d textVisible=%d textParent=%s "
                        "textType=%d text=\"%s\"\n",
                        frame->Name, frame->Edit.TextFrame, text_frame != NULL,
                        text_frame ? text_frame->hidden : -1,
                        text_frame ? !!(text_frame->ui_flags & UIFLAG_VISIBLE) : 0,
                        text_frame && text_frame->Parent ? text_frame->Parent->Name : "<none>",
                        text_frame ? text_frame->Type : -1,
                        text_frame ? text_frame->Text : "");
            }
            uiEditBox_t data = {
                .background = MakeButtonBackdrop(frame, frame->Control.Backdrop.Normal),
                .font = UI_LiveFont(text_frame ? text_frame->Font.Index : frame->Font.Index),
                .borderSize = frame->Edit.BorderSize,
                .textColor = frame->Edit.TextColor.a ? frame->Edit.TextColor
                    : (text_frame ? text_frame->Font.Color : frame->Font.Color),
                .cursorColor = frame->Edit.CursorColor.a ? frame->Edit.CursorColor : COLOR32_WHITE,
                .maxChars = frame->Edit.MaxChars ? frame->Edit.MaxChars : 255,
                .enterTarget = UI_WrittenTarget(frame, frame->Edit.EnterTarget),
                .enables = UI_WrittenTarget(frame, frame->Edit.Enables),
            };
            if (!data.background.Background && !data.background.EdgeFile)
                data.background = MakeBackdrop(frame);
            strlcpy(data.id, frame->Name, sizeof(data.id));
            if (buf.cursize + sizeof(data) <= buf.maxsize) {
                memcpy(buf.data + buf.cursize, &data, sizeof(data));
                buf.cursize += sizeof(data);
            } else { buf.overflowed = true; }
            break;
        }
        case FT_LISTBOX: {
            uiLabel_t label = MakeLabel(frame);
            if (!label.font && gi.RegisterMedia)
                label.font = GI_FontIndex(&gi, "Fonts\\FRIZQT__.TTF", HUD_FONT_SIZE);
            uiListBox_t data = {
                .background = MakeBackdrop(frame),
                .text = label,
                .border = frame->ListBox.Border,
                .itemHeight = frame->Font.Size > 0.0f ? frame->Font.Size * 1.33f : 0.018f,
                .editTarget = FindFrameNumber(frame->ListBox.EditTarget, 0),
                .enables = UI_WrittenTarget(frame, frame->ListBox.Enables),
            };
            strlcpy(data.id, frame->Name, sizeof(data.id));
            strlcpy(data.fetchCommand, frame->ListBox.FetchCommand, sizeof(data.fetchCommand));
            /* Save choosers wait for a click to fill the edit. Load hides it and keeps its first row selected. */
            data.selectedIndex = (!data.editTarget || frame->ListBox.SelectFirst) && frame->Text && *frame->Text ? 0 : -1;
            if (buf.cursize + sizeof(data) <= buf.maxsize) {
                memcpy(buf.data + buf.cursize, &data, sizeof(data));
                buf.cursize += sizeof(data);
            } else { buf.overflowed = true; }
            break;
        }
        case FT_MENU: {
            /* A popup's item list travels like a list box, one row per item; the client opens it under its
             * popup and picks the row (cl_window.c). The FDF's MenuItem rows are the defaults. */
            uiListBox_t data = {
                .background = MakeButtonBackdrop(frame, frame->Control.Backdrop.Normal),
                .text = MakeLabel(frame),
                .border = frame->Menu.Border,
                .itemHeight = frame->Menu.Item.Height,
                .selectedIndex = -1,
            };
            uint32_t used = 0;
            if (!data.text.font && gi.RegisterMedia)
                data.text.font = GI_FontIndex(&gi, "Fonts\\FRIZQT__.TTF", HUD_FONT_SIZE);
            FOR_LOOP(i, frame->Menu.ItemCount) {
                cstring_t const item = UI_GetString(frame->Menu.Items[i].text);
                int n = snprintf(textbuf + used, textbuf_max - used, "%s%s", i ? "\n" : "", item);
                if (n < 0 || used + (uint32_t)n >= textbuf_max) {
                    fprintf(stderr, "UI: menu %s items exceed %u bytes\n", frame->Name, (unsigned)textbuf_max);
                    buf.overflowed = true;
                    break;
                }
                used += (uint32_t)n;
            }
            out->text = textbuf;
            out->textLength = used;
            strlcpy(data.id, frame->Name, sizeof(data.id));
            if (buf.cursize + sizeof(data) <= buf.maxsize) {
                memcpy(buf.data + buf.cursize, &data, sizeof(data));
                buf.cursize += sizeof(data);
            } else { buf.overflowed = true; }
            break;
        }
        case FT_SCROLLBAR:
        case FT_SLIDER: {
            uiScrollBar_t data = MakeScrollBar(frame);
            float range = frame->Slider.MaxValue - frame->Slider.MinValue;
            out->value = range > 0.0f
                ? (frame->Slider.InitialValue - frame->Slider.MinValue) / range
                : 0.0f;
            out->value = MAX(0.0f, MIN(out->value, 1.0f));
            if (buf.cursize + sizeof(data) <= buf.maxsize) {
                memcpy(buf.data + buf.cursize, &data, sizeof(data));
                buf.cursize += sizeof(data);
            } else { buf.overflowed = true; }
            break;
        }
        case FT_SIMPLEBUTTON: {
            uiSimpleButton_t data = MakeSimpleButton(frame);
            cstring_t text_key = frame->OnClick[0] || !frame->Button.DisabledText.text[0]
                ? frame->Button.NormalText.text
                : frame->Button.DisabledText.text;
            if ((!out->text || !*out->text) && text_key && *text_key)
                out->text = UI_GetString(text_key);
            if (buf.cursize + sizeof(data) <= buf.maxsize) {
                memcpy(buf.data + buf.cursize, &data, sizeof(data));
                buf.cursize += sizeof(data);
            } else { buf.overflowed = true; }
            break;
        }
        case FT_CHECKBOX:
        case FT_GLUECHECKBOX:
        case FT_SIMPLECHECKBOX: {
            uiCheckBox_t data = MakeCheckBox(frame);
            out->value = frame->CheckBox.Checked ? 1.0f : 0.0f;
            if (buf.cursize + sizeof(data) <= buf.maxsize) {
                memcpy(buf.data + buf.cursize, &data, sizeof(data));
                buf.cursize += sizeof(data);
            } else { buf.overflowed = true; }
            break;
        }
        case FT_BUTTON:
        case FT_TEXTBUTTON:
        case FT_POPUPMENU:
        case FT_GLUEPOPUPMENU:
        case FT_GLUETEXTBUTTON:
        case FT_GLUEBUTTON: {
            uiGlueTextButton_t data = MakeGlueTextButton(frame);
            if (buf.cursize + sizeof(data) <= buf.maxsize) {
                memcpy(buf.data + buf.cursize, &data, sizeof(data));
                buf.cursize += sizeof(data);
            } else { buf.overflowed = true; }
            break;
        }
        case FT_BUILDQUEUE: {
            uint32_t size = sizeof(uiBuildQueue_t) + sizeof(uiBuildQueueItem_t) * frame->BuildQueue.NumQueue;
            uiBuildQueue_t *data = (uiBuildQueue_t *)(buf.data + buf.cursize);
            if (buf.cursize + size > buf.maxsize) { buf.overflowed = true; break; }
            data->firstitem = 0;
            data->buildtimer = 0;
            data->itemoffset = 0.0f;
            data->numitems = frame->BuildQueue.NumQueue;
            memcpy(data->items, frame->BuildQueue.Queue, sizeof(uiBuildQueueItem_t) * data->numitems);
            buf.cursize += size;
            break;
        }
        case FT_MULTISELECT: {
            uint32_t size = sizeof(uiMultiselect_t) + sizeof(uiMultiselectItem_t) * frame->Multiselect.NumItems;
            uiMultiselect_t *data = (uiMultiselect_t *)(buf.data + buf.cursize);
            if (buf.cursize + size > buf.maxsize) { buf.overflowed = true; break; }
            data->hp_bar = frame->Multiselect.HpBar;
            data->mana_bar = frame->Multiselect.ManaBar;
            data->focus_highlight = 0;
            data->offset = MAKE(vec2_t, 0.031f, 0.050f);
            data->numcolumns = 6;
            data->numitems = frame->Multiselect.NumItems;
            memcpy(data->items, frame->Multiselect.Items, sizeof(uiMultiselectItem_t) * data->numitems);
            FOR_LOOP(i, data->numitems) data->items[i].flags = 0;
            buf.cursize += size;
            break;
        }
        case FT_MODEL:
        case FT_SPRITE:
        case FT_PORTRAIT:
        case FT_LOADING_BAR:
            out->tex.index = frame->Portrait.model;
            break;
        default:
            break;
    }

    if (buf.overflowed) {
        out->buffer.size = 0;
        out->buffer.data = NULL;
        return false;
    }
    out->buffer.size = buf.cursize;
    out->buffer.data = buf.data;
    out->flags.type = frame->Type;
    return true;
}

_Static_assert(sizeof(uiNameTag_t) <= UINT8_MAX, "uiNameTag_t exceeds the one-byte layout payload size");

static void UI_WriteBuiltFrame(frameDef_t const *frame, float value, bool override_value, uiSizeToTextParams_t const *fit) {
    UINAME textbuf;
    uiFrame_t tmp;
    uint8_t typedata[256] = { 0 };
    uiNameTag_t sized;

    if (!UI_BuildFrameForWrite(frame, &tmp, typedata, sizeof(typedata), textbuf, sizeof(textbuf))) {
        return;
    }
    if (override_value) tmp.value = value;
    if (fit && fit->measure_text) {
        if (tmp.points.x[FPP_MIN].used && tmp.points.x[FPP_MAX].used)
            fprintf(stderr, "UI_WriteBuiltFrame: UIFLAG_SIZE_TO_CONTENT ignored when both x anchors are set (%s)\n",
                    frame->Name[0] ? frame->Name : "?");
        sized = (uiNameTag_t){
            .text = {
                .font = fit->font,
                .textalignx = FONT_JUSTIFYLEFT,
                .textaligny = FONT_JUSTIFYTOP,
            },
            .padding_x = fit->padding_x,
            .min_width = fit->min_width,
        };
        tmp.flagsvalue |= UIFLAG_SIZE_TO_CONTENT;
        tmp.size.width = 0.0f;
        tmp.text = *fit->measure_text ? fit->measure_text : " ";
        tmp.buffer.data = &sized;
        tmp.buffer.size = sizeof(sized);
    }
    if (ui_window_writing) {
        tmp.text = (cstring_t)(uintptr_t)UI_WindowTextOffset(tmp.text);
        tmp.tooltip = (cstring_t)(uintptr_t)UI_WindowTextOffset(tmp.tooltip);
        tmp.onclick = (cstring_t)(uintptr_t)UI_WindowTextOffset(tmp.onclick);
    }
    /* FDF frames and proxy frames share one wire namespace; previously the first proxy overwrote frame 1. */
    ui_next_frame_number = UI_NextProxyFrameNumber(ui_next_frame_number, tmp.number);
    /* Window strings are arena offsets; the normal codec dereferenced offset 1 as an inline string. */
    gi.Write(ui_window_writing ? PF_UIWINDOWFRAME : PF_UIFRAME, &tmp);
}

void UI_WriteFrame(frameDef_t const *frame) {
    UI_WriteBuiltFrame(frame, 0.0f, false, NULL);
}

void UI_WriteFrameValue(frameDef_t const *frame, float value) {
    UI_WriteBuiltFrame(frame, MAX(0.0f, MIN(value, 1.0f)), true, NULL);
}

uint32_t UI_GetWrittenFrameNumber(frameDef_t const *frame) {
    return FindFrameNumber(frame, 0);
}

void UI_WriteFrameWithChildrenSizedToText(uiSizeToTextParams_t const *params) {
    frameDef_t const *oldparent = NULL;
    frameDef_t const *frame;

    if (!params || !(frame = params->frame)) return;
    UI_PrepareScrollBar(frame);
    if (params->parent) {
        oldparent = frame->Parent;
        ((frameDef_t *)frame)->Parent = params->parent;
    }
    UI_WriteBuiltFrame(frame, 0.0f, false, params->measure_text ? params : NULL);
    if (params->parent) ((frameDef_t *)frame)->Parent = oldparent;

    FOR_LOOP(i, MAX_UI_CLASSES) {
        frameDef_t const *it = frames + i;
        if (it->Parent == frame && !it->hidden &&
            !UI_IsEmbeddedControlArtPart(frame, it)) {
            UI_WriteFrameWithChildren(it, NULL);
        }
    }
}

void UI_WriteFrameWithChildren(frameDef_t const *frame, frameDef_t const *parent) {
    UI_WriteFrameWithChildrenSizedToText(&(uiSizeToTextParams_t){ .frame = frame, .parent = parent });
}

void UI_WriteFrameWithChildrenWithTriggers(edict_t *ent, frameDef_t const *frame, frameDef_t const *parent, uiTrigger_t const *triggers) {
    UI_PrepareScrollBar(frame);
    if (parent) {
        frameDef_t const *oldparent = frame->Parent;
        ((frameDef_t *)frame)->Parent = parent;
        UI_WriteFrame(frame);
        ((frameDef_t *)frame)->Parent = oldparent;
    } else {
        UI_WriteFrame(frame);
    }
    for (uiTrigger_t const *t = triggers; t->name; t++) {
        if (!strcmp(t->name, frame->Name)) {
            t->callback(ent, (frameDef_t *)frame);
        }
    }
    FOR_LOOP(i, MAX_UI_CLASSES) {
        frameDef_t const *it = frames + i;
        if (it->Parent == frame && !it->hidden &&
            !UI_IsEmbeddedControlArtPart(frame, it)) {
            UI_WriteFrameWithChildrenWithTriggers(ent, it, NULL, triggers);
        }
    }
}

void UI_WriteLayout(edict_t *ent, frameDef_t const *root, uint32_t layer) {
    UI_WriteStart(layer);
    UI_WriteFrameWithChildren(root, NULL);
    UI_WriteEnd(ent);
}

void UI_WriteWindow(edict_t *ent, frameDef_t const *root, uiWindowDef_t const *def) {
    UI_WriteWindowStart(def);
    UI_WriteFrameWithChildren(root, NULL);
    UI_WriteWindowEnd(ent);
}

void UI_WriteWithTriggers(edict_t *ent, frameDef_t const *root, uint32_t layer, uiTrigger_t const *triggers) {
    UI_WriteStart(layer);
    UI_WriteFrameWithChildrenWithTriggers(ent, root, NULL, triggers);
    UI_WriteEnd(ent);
}

/* Stubbed UI framework functions */
void UI_Init(void) {}
void UI_ClearCreateGameSlots(void) {}
void UI_AddCreateGameSlot(uint32_t slot, cstring_t name, cstring_t race, cstring_t color, uint32_t team) {
    (void)slot; (void)name; (void)race; (void)color; (void)team;
}

void UI_ResetHud(void) {
    G_TournamentReset();
    UI_ResetUpkeepNotices();
    UI_ResetChatLines();
    memset(&hud, 0, sizeof(hud));
    UI_ClearTemplates();
}

/* Retail positions the timer dialog, leaderboard and multiboard in game code, not FDF. On a 16:9 screen 1.29.2 puts
 * the timer dialog at the screen's top-right edge, mirroring the Hero shortcuts on the left, but hangs the multiboard
 * and leaderboard under the resource bar at the 4:3 HUD's edge (#466): two anchors, the second one per viewer. */
void UI_LoadHudCorner(void) {
    UI_InitFrame(&hud.corner, FT_SIMPLEFRAME);
    hud.corner.ui_flags |= UIFLAG_EXTEND_WIDESCREEN_X;
    UI_SetSize(&hud.corner, UI_BASE_WIDTH, UI_BASE_HEIGHT);
    UI_SetPoint(&hud.corner, FRAMEPOINT_TOPLEFT, NULL, FRAMEPOINT_TOPLEFT, 0.0f, 0.0f);
    UI_InitFrame(&hud.boards, FT_SIMPLEFRAME);
    UI_SetSize(&hud.boards, UI_BASE_WIDTH, UI_BASE_HEIGHT);
    UI_SetPoint(&hud.boards, FRAMEPOINT_TOPLEFT, NULL, FRAMEPOINT_TOPLEFT, 0.0f, 0.0f);
}

/* The board column follows the resource bar: the 4:3 HUD's edge in the Classic HUD, the screen's in the Modern HUD,
 * which pins the resource bar there (docs/architecture/ui-canvas.md). Each board layer writes it for its viewer. */
void UI_WriteBoardColumn(gameClient_t const *client) {
    hud.boards.ui_flags &= ~UIFLAG_EXTEND_WIDESCREEN_X;
    if (UI_ClientModernHud(client)) hud.boards.ui_flags |= UIFLAG_EXTEND_WIDESCREEN_X;
    UI_WriteFrame(&hud.boards);
}

void UI_LoadHud(void) {
    /* Parse every in-game panel once per level, after SV_Map has a live
     * CS_IMAGES table. Write paths then serialize hud.* without EnsureFDF. */
    UI_LoadHudConsole();
    UI_LoadHudInfoPanel();
    UI_LoadHudQuests();
    UI_LoadHudLog();
    UI_LoadHudMenu();
    UI_LoadHudAllies();
    UI_LoadHudGameResult();
    UI_LoadHudScoreScreen();
    UI_LoadHudCinematic();
    UI_LoadHudMessage();
    UI_LoadHudCorner();
    UI_LoadHudTimerDialogs();
    UI_LoadHudLeaderboards();
    UI_LoadHudMultiboard();
    UI_LoadHudLoading();
}

/* FDF host services — game module implementations using gi */
BZ_HOST_HIDDEN handle_t UI_FdfAlloc(long size) { return gi.MemAlloc(size); }
BZ_HOST_HIDDEN void UI_FdfFree(handle_t ptr) { gi.MemFree(ptr); }
BZ_HOST_HIDDEN int UI_FdfReadFile(cstring_t name, handle_t *out) {
    uint32_t size = 0;
    *out = Game_ReadFile(name, &size);
    return *out ? (int)size : -1;
}
BZ_HOST_HIDDEN void UI_FdfFreeFile(handle_t buf) { gi.MemFree(buf); }

/* Game module doesn't handle UI events or themes — stub these */
BZ_HOST_HIDDEN void UI_WireFrameTypeFunctions(frameDef_t *frame) { (void)frame; }
BZ_HOST_HIDDEN void UI_ClearTheme(void) {}

/* Game module doesn't load 3D models for UI — stub */
BZ_HOST_HIDDEN uint32_t UI_LoadModel(cstring_t file, bool decorate) {
    return file && *file ? GI_ModelIndex(&gi, decorate ? Theme_PlayerString(NULL, file, file) : file) : 0;
}
