#include <limits.h>

#include "client.h"

#define PLAYERSTATE_RESOURCE_FOOD_CAP 4
#define PLAYERSTATE_RESOURCE_FOOD_USED 5

static uiFrame_t frames[MAX_LAYOUT_OBJECTS];
static uint32_t num_frames = 0;
static uint32_t layout_runtime_layer = MAX_LAYOUT_LAYERS;
static bool entity_overlay_context;
/* Set whenever frames or the root are replaced; the first layout query then fits content containers. */
static bool layout_fit_pending;
void SCR_SetEntityOverlayContext(bool active) { entity_overlay_context = active; }
static struct {
    rect_t rect;
    bool calculated;
} runtimes[MAX_LAYOUT_OBJECTS];

#define UI_LISTBOX_FRAME_ROWS "FRAME_ROWS"
#define MAX_UI_TEXT_ELLIPSIS 512 // bytes; the longest cut SCR_EllipsisText builds, past a JASS title's 256 with codes

static bool SCR_IsFrameRowsList(uiFrame_t const *frame) {
    uiListBox_t const *list;
    return frame && frame->flags.type == FT_LISTBOX && frame->buffer.data &&
           frame->buffer.size >= sizeof(uiListBox_t) &&
           (list = frame->buffer.data) && !strcmp(list->fetchCommand, UI_LISTBOX_FRAME_ROWS);
}

static bool SCR_FrameRowsScroll(uiFrame_t const *frame, uiFrame_t const **row_out,
                                uint32_t *offset_out, bool *listed_out) {
    uiFrame_t const *owner = NULL, *row = frame;
    uiListBox_t const *list;
    rect_t const *view;
    uint32_t count = 0, index = UINT32_MAX, depth = 0;
    int visible, max_scroll, offset;
    float item_height;

    if (listed_out) *listed_out = false;
    if (!frame || frame->flags.type == FT_SCROLLBAR) return true;
    /* Frame zero is the synthetic layout root and parents itself. Stop there;
     * the depth bound also protects malformed parent cycles. */
    while (row && row->number != 0 && row->parent < num_frames && depth++ < num_frames) {
        uiFrame_t const *parent = frames + row->parent;
        if (SCR_IsFrameRowsList(parent)) { owner = parent; break; }
        if (parent->flags.type == FT_LISTBOX) return true;
        row = parent;
    }
    if (!owner || !row || row->parent != owner->number || row->flags.type == FT_SCROLLBAR) return true;
    if (listed_out) *listed_out = true;
    list = owner->buffer.data;
    item_height = list->itemHeight;
    if (item_height <= 0.0f) return true;
    FOR_LOOP(i, num_frames) {
        uiFrame_t const *sibling = frames + i;
        if (sibling->parent == owner->number && sibling->flags.type != FT_SCROLLBAR) {
            if (sibling == row) index = count;
            count++;
        }
    }
    if (index == UINT32_MAX) return false;
    view = SCR_LayoutRect(owner);
    visible = MAX((int)floorf(view->h / item_height + 0.0001f), 1);
    max_scroll = MAX((int)count - visible, 0);
    offset = (int)lroundf(MIN(MAX(owner->value, 0.0f), 1.0f) * max_scroll);
    if (row_out) *row_out = row;
    if (offset_out) *offset_out = (uint32_t)offset;
    return (int)index >= offset && (int)index < offset + visible;
}

bool SCR_LayoutFrameRowsVisible(uiFrame_t const *frame) {
    bool listed;
    bool visible = SCR_FrameRowsScroll(frame, NULL, NULL, &listed);
    return !listed || visible;
}

static void SCR_ApplyFrameRowsScroll(uiFrame_t const *frame, rect_t *rect) {
    uiFrame_t const *row = NULL;
    uint32_t offset = 0;
    bool listed;
    bool visible = SCR_FrameRowsScroll(frame, &row, &offset, &listed);
    if (listed && !visible) {
        rect->w = rect->h = 0.0f;
        return;
    }
    if (listed && frame == row) {
        uiListBox_t const *list = frames[row->parent].buffer.data;
        rect->y -= (float)offset * list->itemHeight;
    }
}

/* Server-authored layers anchor to the canvas HUD root: the whole scene under stretch/expand policies, the
 * centered authored 4:3 area under UI_CANVAS_EXPAND_CENTER.  World-hover replaces this root with a projected
 * point and UIFLAG_EXTEND_WIDESCREEN_X frames reach the full scene regardless of the root. */
rect_t SCR_LayoutSceneRect(void) { return CL_Canvas()->root; }

vec2_t get_x(rect_t const *rect) {
    return (vec2_t) { rect->x, rect->x + rect->w };
}

vec2_t get_y(rect_t const *rect) {
    return (vec2_t) { rect->y, rect->y + rect->h };
}

vec2_t SCR_GetAxisBounds(rect_t const *rect, bool is_x_axis) {
    return is_x_axis ? get_x(rect) : get_y(rect);
}

float SCR_NormalizeAnchorOffset(uiFramePoint_t const *p, bool is_x_axis) {
    int16_t offset = is_x_axis ? p->offset : -p->offset;
    return offset / UI_FRAMEPOINT_SCALE;
}

rect_t const *SCR_LayoutRectByNumber(uiFrame_t const *context, uint32_t number) {
    if (number == UI_PARENT) {
        return SCR_LayoutRect(frames+context->parent);
    } else {
        return SCR_LayoutRect(frames+number);
    }
}

float SCR_GetAnchor(uiFrame_t const *f,
                    uiFramePoint_t const *p,
                    vec2_t (*get)(rect_t const *))
{
    bool const is_x_axis = (get == get_x);
    vec2_t b = SCR_GetAxisBounds(SCR_LayoutRectByNumber(f, p->relativeTo), is_x_axis);
    float offset = SCR_NormalizeAnchorOffset(p, is_x_axis);
    if (p->targetPos == FPP_MID) {
        return (b.x + b.y) / 2 + offset;
    } else if (p->targetPos == FPP_MAX) {
        return b.y + offset;
    } else {
        return b.x + offset;
    }
}

vec2_t SCR_SolveAxisPosition(uiFrame_t const *frame,
                              uiFramePoints_t const points,
                              float width,
                              bool is_x_axis,
                              bool assigned_size)
{
    uiFramePoint_t const *pmin = points + FPP_MIN;
    uiFramePoint_t const *pmid = points + FPP_MID;
    uiFramePoint_t const *pmax = points + FPP_MAX;
    vec2_t (*get)(rect_t const *) = is_x_axis ? get_x : get_y;

    /* Warcraft preserves an authored Width/Height when both opposing anchors
     * exist.  Horizontal layout is left/min anchored; vertical layout is
     * bottom/max anchored (Open Work Work stores UI Y in top-left coordinates).
     * Only an auto-sized axis stretches between min and max. */
    if (assigned_size && pmin->used && pmax->used) {
        if (is_x_axis) {
            return (vec2_t) {
                SCR_GetAnchor(frame, pmin, get),
                width,
            };
        }
        return (vec2_t) {
            SCR_GetAnchor(frame, pmax, get) - width,
            width,
        };
    }

    if (pmid->used) {
        return (vec2_t) {
            SCR_GetAnchor(frame, pmid, get) - width / 2,
            width,
        };
    } else if (pmin->used && pmax->used) {
        float anchor_min = SCR_GetAnchor(frame, pmin, get);
        float anchor_max = SCR_GetAnchor(frame, pmax, get);
        return (vec2_t) {
            anchor_min,
            anchor_max - anchor_min,
        };
    } else if (pmax->used) {
        return (vec2_t) {
            SCR_GetAnchor(frame, pmax, get) - width,
            width,
        };
    } else {
        return (vec2_t) {
            SCR_GetAnchor(frame, pmin, get),
            width,
        };
    }
}

vec2_t get_position(uiFrame_t const *frame,
                     uiFramePoints_t const p,
                     float width,
                     vec2_t (*get)(rect_t const *),
                     bool assigned_size)
{
    return SCR_SolveAxisPosition(frame, p, width, get == get_x, assigned_size);
}

static vec2_t SCR_MeasureSizeToContent(uiFrame_t const *f, float avl) {
    uiNameTag_t const *t = f->buffer.data;
    drawText_t d = SCR_GetDrawText(f, avl, SCR_GetStringValue(f), &t->text);
    vec2_t s = re.GetTextSize(&d);
    return (vec2_t){ MAX(t->min_width, s.x + t->padding_x * 2), s.y + t->padding_y * 2 };
}

/* Context bindings read only recipient-filtered snapshot state already present on the client. */
entityState_t const *SCR_LayoutContextEntity(void) {
    entityState_t const *ent;

    if (!cl.hover_entity || cl.hover_entity >= MAX_CLIENT_ENTITIES) return NULL;
    ent = &cl.ents[cl.hover_entity].current;
    if (!CL_EntityAllowsWorldHover(ent)) return NULL;
    return ent;
}

bool SCR_LayoutEntityContextActive(void) {
    return layout_runtime_layer == LAYER_WORLD_HOVER;
}

bool SCR_LayoutContextValue(uint32_t stat, float *value) {
    entityState_t const *ent;

    if (!value) return false;
    if (stat == UI_STAT_LOADING_PROGRESS) {
        *value = cl.loading_progress;
        return true;
    }
    if (stat >= UI_STAT_LOADING_PLAYER_PROGRESS && stat < UI_STAT_LOADING_PLAYER_PROGRESS + UI_LOADING_PLAYERS) {
        /* "player:percent" pairs from the server; a player not listed has not reported yet. */
        unsigned const player = stat - UI_STAT_LOADING_PLAYER_PROGRESS;
        cstring_t text = cl.configstrings[CS_LOADING_PROGRESS];
        unsigned number, percent;
        int read = 0;
        *value = 0.0f;
        while (text && sscanf(text, "%u:%u%n", &number, &percent, &read) == 2) {
            if (number == player) *value = MIN(percent, 100u) / 100.0f;
            text += read;
        }
        return true;
    }
    if (stat == UI_STAT_SELECTION_TIMED_STATUS) {
        *value = cl.playerstate.stats[UI_PLAYERSTAT_SELECTION_TIMED_STATUS] / (float)USHRT_MAX;
        return true;
    }

    if (!SCR_LayoutEntityContextActive()) return false;
    ent = SCR_LayoutContextEntity();
    if (!ent) return false;
    switch (stat) {
        case UI_STAT_CONTEXT_HEALTH:
            if (!(ent->flags & EF_HOVER_HEALTH)) return false;
            *value = ent->stats[ENT_HEALTH] / 255.0f;
            break;
        case UI_STAT_CONTEXT_MANA:
            if (!(ent->flags & (entity_overlay_context ? EF_OVERLAY_MANA : EF_HOVER_MANA))) return false;
            *value = ent->stats[ENT_MANA] / 255.0f;
            break;
        default:
            return false;
    }
    return true;
}

/* Context-bound presentation occupies no layout space when that capability is absent.
 * Keep zero mana visible when the mana capability exists, and keep segmented cargo
 * visible for an empty holder as long as its authored capacity is nonzero. */
bool SCR_LayoutContextFrameVisible(uiFrame_t const *frame) {
    entityState_t const *ent;
    float value;

    if (!frame) return false;
    if (!SCR_LayoutEntityContextActive()) return true;
    if (entity_overlay_context && frame->stat == UI_STAT_CONTEXT_NAME) return false;
    if (frame->stat == UI_STAT_CONTEXT_NAME) {
        ent = SCR_LayoutContextEntity();
        return ent && ent->name;
    }
    if (frame->stat == UI_STAT_CONTEXT_HEALTH)
        return SCR_LayoutContextValue(frame->stat, &value) && value > 0.0f;
    if (frame->stat == UI_STAT_CONTEXT_MANA)
        return SCR_LayoutContextValue(frame->stat, &value);
    if (frame->flags.type != FT_SEGMENTED_STATUSBAR) return true;

    ent = SCR_LayoutContextEntity();
    if (!ent || frame->stat >= ENT_STAT_COUNT) return false;
    uint8_t const packed = ent->stats[frame->stat];
    if (entity_overlay_context && (ent->player != cl.playerstate.number || !EntityCargoCount(packed))) return false;
    return EntityCargoCapacity(packed) > 0;
}

cstring_t SCR_GetStringValue(uiFrame_t const *frame) {
    static char text[1024] = { 0 };
    cstring_t edit_text = CL_WindowEditTextValue(frame ? frame->number : 0);

    if (edit_text) return edit_text;
    if (frame && frame->stat == UI_STAT_CLIENT_MESSAGE_TEXT) {
        /* Each line editor has its own prompt frame; value names it (0 messagemode, 1 messagemode2). */
        if ((uint32_t)frame->value != CL_ChatMode()) return "";
        snprintf(text, sizeof(text), "%s%s_", frame->text ? frame->text : "", CL_ChatText());
        return text;
    }
    if (frame->stat == UI_STAT_LOADING_STATUS_TEXT)
        return (cl.loading_waiting || cl.loading_alternate) && frame->tooltip && *frame->tooltip
            ? frame->tooltip : frame->text ? frame->text : "";
    if (frame->stat == UI_STAT_GAME_CLOCK_TEXT) {
        uint32_t const seconds = cl.playerstate.stats[UI_PLAYERSTAT_GAME_CLOCK];
        snprintf(text, sizeof(text), "%u:%02u:%02u", (unsigned)(seconds / 3600u), (unsigned)(seconds / 60u % 60u),
                 (unsigned)(seconds % 60u));
        return text;
    }
    if (frame->stat == UI_STAT_SELECTION_HEALTH_TEXT) {
        snprintf(text, sizeof(text), "%u / %u",
                 (unsigned)cl.playerstate.stats[UI_PLAYERSTAT_SELECTION_HEALTH],
                 (unsigned)cl.playerstate.stats[UI_PLAYERSTAT_SELECTION_MAX_HEALTH]);
        return text;
    } else if (frame->stat == UI_STAT_SELECTION_MANA_TEXT) {
        uint32_t max_mana = cl.playerstate.stats[UI_PLAYERSTAT_SELECTION_MAX_MANA];
        if (max_mana) {
            snprintf(text, sizeof(text), "%u / %u",
                     (unsigned)cl.playerstate.stats[UI_PLAYERSTAT_SELECTION_MANA],
                     (unsigned)max_mana);
        } else {
            text[0] = '\0';
        }
        return text;
    } else if (SCR_LayoutEntityContextActive() && frame->stat == UI_STAT_CONTEXT_NAME) {
        entityState_t const *ent = SCR_LayoutContextEntity();
        cstring_t const name = ent ? CL_EntityName(ent->name) : NULL;
        if (!name) { text[0] = '\0'; return text; }
        /* The server offsets present resource values by one so zero remains a
         * distinct, valid depleted-mine value instead of meaning absent. */
        if ((ent->hover_value & ENT_HOVER_LABELED_VALUE) && frame->tooltip && *frame->tooltip) {
            snprintf(text, sizeof(text), "%s\n%s %u", name,
                     frame->tooltip, (unsigned)(ent->hover_value & ENT_HOVER_NUMBER_MASK));
            return text;
        }
        if (ent->hover_value && !(ent->hover_value & ENT_HOVER_LABELED_VALUE) && frame->text && *frame->text) {
            snprintf(text, sizeof(text), "%s\n%s %u", name,
                     frame->text, (unsigned)(ent->hover_value - 1));
            return text;
        }
        return name;
    } else if (frame->stat >= MAX_STATS && frame->stat < MAX_STATS + PLAYERTEXT_COUNT) {
        /* cl_subtitles 0 (Options, Sound, Subtitles) leaves cinematic and transmission dialogue unwritten. */
        if (cl.playerstate.texts[frame->stat - MAX_STATS] &&
            (frame->stat != MAX_STATS + PLAYERTEXT_DIALOGUE || Cvar_Integer("cl_subtitles", 1))) {
            strlcpy(text, cl.playerstate.texts[frame->stat - MAX_STATS], sizeof(text));
        } else {
            memset(text, 0, sizeof(text));
        }
    } else if (frame->stat == PLAYERSTATE_RESOURCE_FOOD_USED) {
        uint32_t food_used = cl.playerstate.stats[PLAYERSTATE_RESOURCE_FOOD_USED];
        uint32_t food_made = cl.playerstate.stats[PLAYERSTATE_RESOURCE_FOOD_CAP];
        uint32_t food_ceiling = cl.playerstate.stats[PLAYERSTATE_FOOD_CAP_CEILING];
        if (food_ceiling) food_made = MIN(food_made, food_ceiling);
        if (food_made) snprintf(text, sizeof(text), "%d/%d", food_used, food_made);
        else snprintf(text, sizeof(text), "%d", food_used);
    } else if (frame->stat > 0) {
        if (frame->stat < MAX_STATS) snprintf(text, sizeof(text), "%u", (unsigned)cl.playerstate.stats[frame->stat]);
        else text[0] = '\0';
    } else if (frame->text) {
        return frame->text;
    } else {
        text[0] = '\0';
    }
    return text;
}

static cstring_t SCR_GetTimeOfDayValue(uiFrame_t const *frame) {
    static char text[16];
    uint32_t day_minutes, total_minutes;
    uint64_t scaled;
    float day_hours;

    if (!frame || frame->stat != UI_PLAYERSTAT_ENV_PHASE) return "";
    day_hours = frame->value > 0.0f ? frame->value : 24.0f;
    day_minutes = (uint32_t)(day_hours * 60.0f + 0.5f);
    if (!day_minutes) day_minutes = 24u * 60u;

    /* The server replicates normalized day phase in a uint16_t. Reconstruct the
     * displayed game clock from that same phase; frame.value carries DayHours
     * so non-default gameplay constants stay coherent without layout resends. */
    scaled = (uint64_t)cl.playerstate.stats[UI_PLAYERSTAT_ENV_PHASE] * day_minutes;
    total_minutes = (uint32_t)((scaled + UINT16_MAX / 2u) / UINT16_MAX);
    total_minutes %= day_minutes;
    snprintf(text, sizeof(text), "%02u:%02u",
             (unsigned)(total_minutes / 60u), (unsigned)(total_minutes % 60u));
    return text;
}

cstring_t SCR_GetTooltipText(uiFrame_t const *frame) {
    static char text[2048];
    cstring_t src, token, value, suffix;
    size_t prefix;

    if (!frame || !frame->tooltip) return NULL;
    src = frame->tooltip;
    token = strstr(src, "{time}");
    if (token) {
        value = SCR_GetTimeOfDayValue(frame);
        suffix = token + strlen("{time}");
    } else {
        token = strstr(src, "{value}");
        if (!token) return src;
        value = SCR_GetStringValue(frame);
        suffix = token + strlen("{value}");
    }

    prefix = (size_t)(token - src);
    snprintf(text, sizeof(text), "%.*s%s%s", (int)prefix, src,
             value ? value : "", suffix);
    return text;
}

/* A text frame's label, copied out of the layout's byte stream: payloads sit there unaligned, and a frame may carry
 * fewer bytes than a uiLabel_t. Reading the label in place read a payload-less STRING frame's label past the end of
 * the layout (#1979). A payload too short for a label draws as the zero label, as the edit box's text did already. */
uiLabel_t SCR_FrameLabel(uiFrame_t const *frame) {
    uiLabel_t label = { 0 };
    if (frame->buffer.data && frame->buffer.size >= sizeof(label)) memcpy(&label, frame->buffer.data, sizeof(label));
    return label;
}

drawText_t SCR_GetDrawText(uiFrame_t const *frame,
                      float avl_width,
                      cstring_t text,
                      uiLabel_t const *label)
{
    font_t const *font = CL_Font(label->font);
    color32_t color = frame->color;

    /* A team colour index in color.r: the RGB of the palette this player chose, at the frame's alpha. */
    if (frame->flagsvalue & UIFLAG_TEAM_COLOR) {
        uint8_t const alpha = color.a;
        color = re.TeamColor(color.r), color.a = alpha;
    }

    /* FDF edit boxes own their text presentation. The STRING/TEXT child is
     * the editable value carrier, but its standalone label style may be empty
     * or transparent because retail rendering takes the font/text color from
     * the parent edit control. Mirror that contract for transient windows. */
    if (frame->parent < SCR_NumFrames()) {
        uiFrame_t const *parent = SCR_Frame(frame->parent);
        if (parent && (parent->flags.type == FT_EDITBOX ||
                       parent->flags.type == FT_GLUEEDITBOX ||
                       parent->flags.type == FT_SLASHCHATBOX) &&
            parent->buffer.data && parent->buffer.size >= sizeof(uiEditBox_t)) {
            uiEditBox_t const *edit = parent->buffer.data;
            if (edit->font) font = CL_Font(edit->font);
            if (edit->textColor.a) color = edit->textColor;
        }
    }

    return MAKE(drawText_t,
                .font = font,
                .text = text,
                .color = color,
                .halign = label->textalignx,
                .valign = label->textaligny,
                /* An unconditional icon table turned a map's literal <Icon,1> into a picture (#534). */
                .icons = label->flags & UILABEL_ICONS ? cl.pics : NULL,
                .lineHeight = 1.33,
                .lineAdvance = label->lineheight / UI_FRAMEPOINT_SCALE,
                /* FDF shadow offsets point up for positive y; the screen's y points down. */
                .shadowOffset = MAKE(vec2_t, label->shadowx / UI_FRAMEPOINT_SCALE, -label->shadowy / UI_FRAMEPOINT_SCALE),
                .shadowColor = label->shadow,
                .flags = label->flags & UILABEL_CUT_AT_WRAP ? DRAW_CUT_AT_WRAP : 0,
                .maxLines = (uint8_t)(label->flags >> UILABEL_LINES_SHIFT),
                .textWidth = avl_width);
}

/* Bytes of the token at `p` a cut must not split: a |cAARRGGBB colour code, a |r or |n, or one UTF-8 character. */
static size_t SCR_TextTokenLength(cstring_t p) {
    uint8_t const c = (uint8_t)*p;
    if (c == '|' && (p[1] == 'c' || p[1] == 'C') && strspn(p + 2, "0123456789abcdefABCDEF") >= 8) return 10;
    if (c == '|' && p[1] && strchr("rRnN", p[1])) return 2;
    return c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1;
}

/* A UILABEL_ELLIPSIS text wider than `width`: the most whole characters that fit with "..." after them, as 1.29.2
 * cuts a timer dialog's long title before its time ("Next Payload ..."); the text itself when it fits. Measured on
 * one line with the label's font, so a colour code takes no room. The result lives until the next call. */
cstring_t SCR_EllipsisText(uiFrame_t const *frame, float width, cstring_t text, uiLabel_t const *label) {
    static char cut[MAX_UI_TEXT_ELLIPSIS];
    drawText_t dt = SCR_GetDrawText(frame, width, text, label);
    size_t fit = 0, len = 0;
    if (!text || re.GetTextSize(&dt).x <= width) return text;
    for (dt.text = cut; text[len] && len + 4 < sizeof(cut); fit = len) {
        len += SCR_TextTokenLength(text + len);
        snprintf(cut, sizeof(cut), "%.*s...", (int)len, text);
        if (re.GetTextSize(&dt).x > width) break;
    }
    snprintf(cut, sizeof(cut), "%.*s...", (int)fit, text);
    return cut;
}

static bool SCR_IsWithin(uint32_t number, uint32_t box) {
    for (uint32_t depth = 0; number && number < num_frames && depth < num_frames; depth++)
        if ((number = frames[number].parent) == box) return true;
    return false;
}

/* True when every vertical anchor of the frame leads, through frames anchored the same way, to the box's top edge:
 * such a frame keeps its place when the box grows. Frames hung from the box's centre or bottom (its backdrop) or
 * from outside it are not content. `known` holds the answers found for this box, 1 for no and 2 for yes: each frame is
 * followed once, and one that is being followed counts as no, which ends a circle. A frame was followed again for every
 * anchor that led to it, so a host's 40 rows that hang on each other three ways kept the client busy for good. */
static bool SCR_FollowsTop(uint32_t number, uint32_t box, uint8_t *known) {
    bool anchored = false;
    if (known[number]) return known[number] == 2;
    known[number] = 1;
    FOR_LOOP(i, FPP_COUNT) {
        uiFramePoint_t const *p = frames[number].points.y + i;
        uint32_t const target = p->relativeTo == UI_PARENT ? frames[number].parent : p->relativeTo;
        if (!p->used) continue;
        if (target == box ? p->targetPos != FPP_MIN
                          : target >= num_frames || !SCR_FollowsTop(target, box, known)) return false;
        anchored = true;
    }
    if (anchored) known[number] = 2;
    return anchored;
}

/* UIFLAG_SIZE_TO_CONTENT on a frame without a payload (a container such as a script dialog) grows it to enclose its
 * top-anchored content plus frame.value of bottom padding; its authored height stays the minimum. Content sizes come
 * from client text measurement, so this runs at the first layout query after frames or the root change, and the
 * provisional rects are dropped once a box grows. */
static void SCR_FitContentHeights(void) {
    layout_fit_pending = false;
    for (uint32_t c = 1; c < num_frames; c++) {
        uiFrame_t *box = frames + c;
        float top, bottom;
        if (!(box->flagsvalue & UIFLAG_SIZE_TO_CONTENT) || box->buffer.size ||
            (box->points.y[FPP_MIN].used && box->points.y[FPP_MAX].used)) continue;
        uint8_t known[MAX_LAYOUT_OBJECTS] = { 0 };
        top = bottom = SCR_LayoutRect(box)->y;
        for (uint32_t d = 1; d < num_frames; d++) {
            rect_t const *r;
            if (!SCR_IsWithin(d, c) || !SCR_FollowsTop(d, c, known)) continue;
            r = SCR_LayoutRect(frames + d);
            if (r->h > 0.0f) bottom = MAX(bottom, r->y + r->h);
        }
        if (bottom - top + box->value <= box->size.height) continue;
        box->size.height = bottom - top + box->value;
        for (uint32_t i = 1; i < num_frames; i++) runtimes[i].calculated = false;
    }
}

/* Client-owned placement after layout, such as an open popup menu under its popup; lasts until the next prepare. */
void SCR_LayoutPlaceFrame(uiFrame_t const *frame, rect_t const *rect) {
    runtimes[frame->number].rect = *rect;
    runtimes[frame->number].calculated = true;
}

/* A row of the hover layer is as wide as the thing under the cursor is big: `value` gives the width for one world unit of
 * its selection radius. Elsewhere `value` on a plain frame means something else, such as a content box's padding. */
static float SCR_HoverRowWidth(uiFrame_t const *frame) {
    entityState_t const *ent = SCR_LayoutEntityContextActive() ? SCR_LayoutContextEntity() : NULL;
    return ent ? frame->value * ent->radius : 0.0f;
}

rect_t const *SCR_LayoutRect(uiFrame_t const *frame) {
    bool const assigned_width = frame->size.width > 0;
    bool const assigned_height = frame->size.height > 0;
    float grow = 0.0f;
    if (layout_fit_pending) SCR_FitContentHeights();
    if (runtimes[frame->number].calculated) {
        return &runtimes[frame->number].rect;
    } else {
        runtimes[frame->number].calculated = true; // done here to avoid recursion
    }
    if (!SCR_LayoutContextFrameVisible(frame)) {
        vec2_t const rect[] = {
            get_position(frame, frame->points.x, 0.0f, get_x, assigned_width),
            get_position(frame, frame->points.y, 0.0f, get_y, assigned_height),
        };
        runtimes[frame->number].rect = MAKE(rect_t, rect[0].x, rect[1].x, 0.0f, 0.0f);
        return &runtimes[frame->number].rect;
    }
    vec2_t elemsize = {0};
    float avl_space = runtimes[0].rect.w;
    drawText_t drawtext = {0};
    switch (frame->flags.type) {
        case FT_FRAME:
        case FT_SIMPLEFRAME:
            if ((frame->flagsvalue & UIFLAG_SIZE_TO_CONTENT) &&
                frame->buffer.data && frame->buffer.size >= sizeof(uiNameTag_t))
                elemsize = SCR_MeasureSizeToContent(frame, avl_space);
            else elemsize.x = SCR_HoverRowWidth(frame);
            break;
        case FT_STRING:
        case FT_TEXT: {
            uiLabel_t const label = SCR_FrameLabel(frame);
            /* A stretched label has no authored width. Measure at its anchors or wrapped rows overlap. */
            bool const grow_text = (frame->flagsvalue & UIFLAG_SIZE_TO_CONTENT) && assigned_height;
            bool const stretch = grow_text && frame->points.x[FPP_MIN].used && frame->points.x[FPP_MAX].used;
            if (assigned_width) avl_space = frame->size.width;
            else if (stretch) avl_space = get_position(frame, frame->points.x, 0, get_x, false).y;
            drawtext = SCR_GetDrawText(frame, avl_space, SCR_GetStringValue(frame), &label);
            /* A frame with a width is measured wrapped at it, as layout_text() draws it and retail sizes a TEXT frame
             * without a Height. Measured unwrapped, Loading.fdf's LoadingText got only its |n lines' height and the
             * wrapped lines, centred in it, ran up over the subtitle (docs/games/warcraft-3/loading-screen.md). */
            if (assigned_width || stretch) drawtext.flags |= DRAW_WORD_WRAP;
            elemsize = re.GetTextSize(&drawtext);
            if (grow_text && (assigned_width || stretch)) {
                /* The first line keeps its authored height. Add one advance for each further line. */
                drawText_t const line = SCR_GetDrawText(frame, avl_space, "", &label);
                grow = MAX(0.0f, elemsize.y - re.GetTextSize(&line).y);
            } else if (!assigned_width && frame->textLength > 0) {
                drawText_t space = SCR_GetDrawText(frame, avl_space, " ", &label);
                vec2_t const space_size = re.GetTextSize(&space);
                elemsize.x = (float)frame->textLength * space_size.x;
            }
            break;
        }
        case FT_NAMETAG: {
            uiNameTag_t const *tag = frame->buffer.data;
            if (frame->buffer.size < sizeof(*tag)) break; /* a short payload: SCR_LayoutDrawFrame draws no such tag */
            if (frame->flagsvalue & UIFLAG_SIZE_TO_CONTENT)
                elemsize = SCR_MeasureSizeToContent(frame, avl_space);
            else {
                drawtext = SCR_GetDrawText(frame, avl_space, SCR_GetStringValue(frame), &tag->text);
                elemsize = re.GetTextSize(&drawtext);
            }
            break;
        }
        case FT_TEXTURE:
        case FT_SIMPLESTATUSBAR:
        case FT_SEGMENTED_STATUSBAR: {
            /* NormalImage/HoverImage semantics: when the frame has no explicit
               size AND no anchors on either axis, it fills the parent rect
               completely (fill-parent button image behaviour). */
            bool has_x_anchor = frame->points.x[FPP_MIN].used || frame->points.x[FPP_MID].used || frame->points.x[FPP_MAX].used;
            bool has_y_anchor = frame->points.y[FPP_MIN].used || frame->points.y[FPP_MID].used || frame->points.y[FPP_MAX].used;
            bool no_explicit_size = frame->size.width == 0 && frame->size.height == 0;
            if (no_explicit_size && !has_x_anchor && !has_y_anchor) {
                /* Fill parent: copy parent rect directly. */
                rect_t const *pr = SCR_LayoutRect(frames + frame->parent);
                runtimes[frame->number].rect = *pr;
                return &runtimes[frame->number].rect;
            }
            if (frame->size.width > 0 && frame->size.height > 0) {
                elemsize.x = frame->size.width;
                elemsize.y = frame->size.height;
            } else {
                rect_t const *pr = SCR_LayoutRect(frames + frame->parent);
                elemsize.x = pr->w;
                elemsize.y = pr->h;
            }
            break;
        }
        default:
            break;
    }
    /* Measured size is ignored on a fully min+max-anchored axis; the frame stretches. */
    if (frame->size.width == 0 && !(frame->points.x[FPP_MIN].used && frame->points.x[FPP_MAX].used)) {
        ((uiFrame_t * )frame)->size.width = elemsize.x;
    }
    if (frame->size.height == 0 && !(frame->points.y[FPP_MIN].used && frame->points.y[FPP_MAX].used)) {
        ((uiFrame_t * )frame)->size.height = elemsize.y;
    }
    vec2_t const rect[] = {
        get_position(frame, frame->points.x, frame->size.width, get_x, assigned_width),
        get_position(frame, frame->points.y, frame->size.height + grow, get_y, assigned_height),
    };
    runtimes[frame->number].rect = (rect_t) {
        .x = rect[0].x,
        .y = rect[1].x,
        .w = rect[0].y,
        .h = rect[1].y,
    };
    if (frame->flagsvalue & UIFLAG_EXTEND_WIDESCREEN_X) {
        runtimes[frame->number].rect.x = 0.0f;
        runtimes[frame->number].rect.w = SCR_UICanvasWidth();
    }
    SCR_ApplyFrameRowsScroll(frame, &runtimes[frame->number].rect);
    return &runtimes[frame->number].rect;
}

/* Resolve the y-coordinate of frame 'idx' relative to a pmax-only container's
 * implicit top (which we treat as 0).  Follows pmin_y anchor chains, resolving
 * FPP_MAX target to (ref_y + ref_h).  Used only by SCR_InferContainerHeights
 * before runtimes[] are populated — never reads runtimes[].  `depth` counts the
 * steps: a host's frames may hang on each other in a circle, and following one
 * ran the stack full. */
static float scr_frame_abs_y(uint32_t idx, uint32_t depth) {
    if (idx == 0 || idx >= num_frames || depth > num_frames) return 0;
    uiFrame_t const *f = &frames[idx];
    uiFramePoint_t const *pmin_y = &f->points.y[FPP_MIN];
    if (!pmin_y->used) return 0;
    uint32_t rel = pmin_y->relativeTo;
    float parent_y = scr_frame_abs_y(rel == UI_PARENT ? f->parent : rel, depth + 1);
    float off = -((float)pmin_y->offset / UI_FRAMEPOINT_SCALE);
    if (pmin_y->targetPos == FPP_MAX) {
        float parent_h = (rel == UI_PARENT) ? frames[f->parent].size.height :
                         (rel < num_frames) ? frames[rel].size.height : 0;
        return parent_y + parent_h + off;
    }
    return parent_y + off;
}

/* Panels (CommandPanel, InfoPanel, etc.) can have only a Bottom anchor and
 * no explicit Height.  After wire parsing, for any FT_FRAME with size.height==0
 * and only pmax_y set, infer height from the max y-extent of all descendants. */
static void SCR_InferContainerHeights(void) {
    for (uint32_t p = num_frames; p-- > 1; ) {
        uiFrame_t const *f = &frames[p];
        if (f->size.height > 0) continue;
        if (f->flags.type != FT_FRAME) continue;
        if (f->points.y[FPP_MIN].used || f->points.y[FPP_MID].used) continue;
        if (!f->points.y[FPP_MAX].used) continue;

        /* Container top = 0 in relative coords (pmax-only frame has no pmin). */
        float container_y = scr_frame_abs_y(p, 0);

        /* Scan ALL descendants for max y-extent relative to this container. */
        float max_extent = 0;
        for (uint32_t c = 1; c < num_frames; c++) {
            /* The walk up the parents here had no end where two frames were each other's parent. */
            if (frames[c].size.height == 0 || !SCR_IsWithin(c, p)) continue;
            float abs_y = scr_frame_abs_y(c, 0);
            float extent = (abs_y - container_y) + frames[c].size.height;
            if (extent > max_extent) max_extent = extent;
        }
        if (max_extent > 0)
            ((uiFrame_t *)f)->size.height = max_extent;
    }
}

uiFrame_t const *SCR_ClearLayer(handle_t data, uint32_t layer) {
    uint32_t layout_size = 0;
    uint8_t *layout_data = (uint8_t *)data;

    layout_runtime_layer = layer < MAX_LAYOUT_LAYERS ? layer : MAX_LAYOUT_LAYERS;

    memset(runtimes, 0, sizeof(runtimes));
    memset(frames, 0, sizeof(frames));
    num_frames = 0;
    rect_t scene = SCR_LayoutSceneRect();
    frames[0].size.width = scene.w;
    frames[0].size.height = scene.h;
    frames[0].flags.type = FT_SCREEN;
    runtimes[0].rect = scene;
    runtimes[0].calculated = true;
    layout_fit_pending = true;

    if (!layout_data) {
        return frames;
    }

    memcpy(&layout_size, layout_data, sizeof(layout_size));

    sizeBuf_t msg = {
        .data = layout_data + sizeof(layout_size),
        .cursize = layout_size,
        .readcount = 0,
    };
    while (true) {
        uint32_t bits = 0;
        if (msg.readcount + sizeof(uint32_t) + sizeof(uint16_t) > msg.cursize) {
            break;
        }
        uint32_t nument = MSG_ReadEntityBits(&msg, &bits);
        if (nument == 0 && bits == 0)
            break;
        if (nument >= MAX_LAYOUT_OBJECTS) {
            break;
        }
        uiFrame_t *ent = &frames[nument];
        ent->tex.coord[1] = 0xff;
        ent->tex.coord[3] = 0xff;
        MSG_ReadDeltaUIFrame(&msg, ent, nument, bits);
        /* The parent is a 16-bit number from the host. One past the table was laid out as a frame all the same, and its
         * rectangle was stored wherever the number found there pointed. */
        if (ent->parent >= MAX_LAYOUT_OBJECTS) ent->parent = 0;
        if (msg.readcount + sizeof(uint8_t) > msg.cursize) {
            break;
        }
        /* Buffer length is an unsigned wire byte; values 128..255 must not sign-extend. */
        ent->buffer.size = (uint8_t)MSG_ReadByte(&msg);
        if (msg.readcount + ent->buffer.size > msg.cursize) {
            break;
        }
        ent->buffer.data = msg.data + msg.readcount;
        msg.readcount += ent->buffer.size;
        num_frames = MAX(num_frames, nument+1);
    }
    SCR_InferContainerHeights();
    return frames;
}

uiFrame_t const *SCR_Clear(handle_t data) {
    return SCR_ClearLayer(data, MAX_LAYOUT_LAYERS);
}

/* Window packets keep frame text in one trailing arena and encode frame string fields as uint32_t offsets. */
uiFrame_t const *SCR_ClearWindow(handle_t data) {
    uint32_t layout_size = 0, text_size, frame_end;
    uint8_t *layout_data = data;
    sizeBuf_t msg, scan;
    cstring_t text;

    SCR_Clear(NULL);
    /* Transient windows share the UI frame arena but have their own roots and
     * visibility context. Restore that context whenever one is re-prepared. */
    layout_runtime_layer = MAX_LAYOUT_LAYERS;
    if (data) {
        /* Window navigation asks for the current frame arena more than once
         * in a frame. Recreate layout geometry each time the window is
         * prepared, just as SCR_ClearLayer does for persistent layouts. */
        memset(runtimes, 0, sizeof(runtimes));
        memset(frames, 0, sizeof(frames));
        num_frames = 0;
        rect_t scene = SCR_LayoutSceneRect();
        frames[0].size.width = scene.w;
        frames[0].size.height = scene.h;
        frames[0].flags.type = FT_SCREEN;
        runtimes[0].rect = scene;
        runtimes[0].calculated = true;
        layout_fit_pending = true;
    }
    if (!layout_data) return frames;
    memcpy(&layout_size, layout_data, sizeof(layout_size));
    msg = MAKE(sizeBuf_t, .data = layout_data + sizeof(layout_size), .cursize = layout_size);
    scan = msg;
    while (scan.readcount + sizeof(uint32_t) + sizeof(uint16_t) <= scan.cursize) {
        uiFrame_t ent = { 0 };
        uint32_t bits, number = MSG_ReadEntityBits(&scan, &bits);
        if (!number && !bits) break;
        if (!MSG_ReadDeltaUIWindowFrame(&scan, &ent, number, bits) || scan.readcount >= scan.cursize) return frames;
        uint32_t payload = (uint8_t)MSG_ReadByte(&scan);
        if (payload > scan.cursize - scan.readcount) return frames;
        scan.readcount += payload;
    }
    frame_end = scan.readcount;
    if (scan.readcount + sizeof(uint32_t) > scan.cursize) return frames;
    text_size = MSG_ReadLong(&scan);
    if (text_size > scan.cursize - scan.readcount) return frames;
    text = (cstring_t)(scan.data + scan.readcount);
    msg.cursize = frame_end;
    while (msg.readcount + sizeof(uint32_t) + sizeof(uint16_t) <= msg.cursize) {
        uint32_t bits, number = MSG_ReadEntityBits(&msg, &bits);
        if (!number && !bits) break;
        if (number >= MAX_LAYOUT_OBJECTS) return frames;
        uiFrame_t *ent = &frames[number];
        ent->tex.coord[1] = ent->tex.coord[3] = 0xff;
        if (!MSG_ReadDeltaUIWindowFrame(&msg, ent, number, bits) || msg.readcount >= msg.cursize) return frames;
        if (ent->parent >= MAX_LAYOUT_OBJECTS) ent->parent = 0; /* past the table, as in SCR_ClearLayer */
        ent->text = ent->text ? text + (uint32_t)(uintptr_t)ent->text : NULL;
        ent->tooltip = ent->tooltip ? text + (uint32_t)(uintptr_t)ent->tooltip : NULL;
        ent->onclick = ent->onclick ? text + (uint32_t)(uintptr_t)ent->onclick : NULL;
        ent->buffer.size = (uint8_t)MSG_ReadByte(&msg);
        if (ent->buffer.size > msg.cursize - msg.readcount) return frames;
        ent->buffer.data = msg.data + msg.readcount;
        msg.readcount += ent->buffer.size;
        num_frames = MAX(num_frames, number + 1);
    }
    SCR_InferContainerHeights();
    return frames;
}

void SCR_SetLayoutRoot(rect_t const *root) {
    if (!root) return;
    frames[0].size.width = root->w; frames[0].size.height = root->h;
    runtimes[0].rect = *root; runtimes[0].calculated = true;
    layout_fit_pending = true;
}


uint32_t SCR_NumFrames(void) {
    return num_frames;
}

uiFrame_t *SCR_Frame(uint32_t number) {
    if (number >= MAX_LAYOUT_OBJECTS) {
        return NULL;
    }
    return frames + number;
}
