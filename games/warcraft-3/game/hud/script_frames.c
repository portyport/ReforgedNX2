/* The frames a map's script made, as each player's client gets them (svc_frames).
 *
 * Maps set texts, bars and places many times a second on hundreds of frames, so the client keeps the frames and is
 * sent only what is different, once a server frame at most. frame_layout.c places them; a frame looks as the FDF frame
 * it was made from does, with what the script said over it. */
#include "script_frames.h"
#include "hud_local.h"
#include "script/frame_layout.h"
#include "script/frame_text.h"

#define FRAMES_PER_SEND (24u * 1024u) // bytes a player is sent in one server frame; the rest follows in the next ones,
                                      // so a map's 2000 new frames never fill a guest's reliable stream (144 KB)
#define FRAMES_PER_MESSAGE (128u * 1024u) // bytes in one message of a STATE record; half of MAX_MSGLEN

/* What a client was sent of a frame. */
typedef struct {
    uint32_t style;    /* 0: nothing yet */
    float scale;
    int16_t rect[4];
    uint16_t owner;
    uint8_t alpha;
} sentFrame_t;

typedef struct {
    bool reset;        /* the client has to forget what it has first */
    bool pending;      /* the last send did not hold everything */
    bool cinematic;
    uint32_t revision, hovered, shown_hover;
    uint32_t next;     /* where in the order the first frame stands that the last message had no room for */
    uint32_t count;
    uint16_t order[MAX_JASS_FRAMES]; /* id and SVFRAME_* bits, the first painted first */
    sentFrame_t frame[MAX_JASS_FRAMES + 1];
} sentFrames_t;

static sentFrames_t *sent[MAX_CLIENTS]; /* by client; made with the first frame it gets */

static jassFrame_t *G_FrameSeenBy(uint32_t id, uint32_t player) { return G_JassFrameFor(G_JassFrameById(id), player); }

static color32_t G_FrameColor(uint32_t argb, uint8_t alpha) {
    return MAKE(color32_t, (uint8_t)(argb >> 16), (uint8_t)(argb >> 8), (uint8_t)argb,
                (uint8_t)((argb >> 24) * alpha / 255u));
}

static void G_ScaleBackdrop(uiBackdrop_t *backdrop, float scale) {
    backdrop->CornerSize *= scale, backdrop->BackgroundSize *= scale;
    FOR_LOOP(i, 4) backdrop->BackgroundInsets[i] *= scale;
}

/* Sizes a script grows a text through would each take one of the 256 fonts, so the big ones come in steps. */
static uint32_t G_FrameFontSize(float em) {
    uint32_t const size = (uint32_t)MAX(1.0f, em * 1000.0f + 0.5f), step = size > 40 ? 4 : size > 20 ? 2 : 1;
    return size / step * step;
}

/* The texture the script gave the part of a button that `part` names, 0 when it left the template's. */
static uint32_t G_ButtonPartImage(jassFrame_t const *button, cstring_t part, uint32_t player) {
    jassFrame_t const *pool;
    uint32_t range;
    G_JassFramePoolRange(&pool, &range);
    FOR_LOOP(i, part && *part ? range : 0) {
        if (!pool[i].inuse || pool[i].parent_id != button->id || !pool[i].embedded || strcmp(pool[i].name, part)) continue;
        jassFrame_t const *const f = G_JassFrameFor((jassFrame_t *)pool + i, player);
        if (f->texture[0]) return UI_LoadTexture(f->texture, false);
    }
    return 0;
}

static void G_PatchButton(jassFrame_t const *f, frameDef_t const *def, void *payload, float scale, uint32_t player) {
    bool const check = f->type == FT_CHECKBOX || f->type == FT_GLUECHECKBOX || f->type == FT_SIMPLECHECKBOX;
    uiCheckBox_t *const box = payload;
    uiGlueTextButton_t *const glue = payload;
    cstring_t const names[] = { def->Control.Backdrop.Normal, def->Control.Backdrop.Pushed, def->Control.Backdrop.Disabled,
                                def->Control.Backdrop.DisabledPushed };
    uiBackdrop_t *const art[] = { check ? &box->normal : &glue->normal, check ? &box->pushed : &glue->pushed,
                                  check ? &box->disabled : &glue->disabled,
                                  check ? &box->disabledPushed : &glue->disabledPushed };
    FOR_LOOP(i, sizeof(art) / sizeof(*art)) {
        uint32_t const image = G_ButtonPartImage(f, names[i], player);
        if (image) art[i]->Background = image;
        G_ScaleBackdrop(art[i], scale);
    }
    if (check) return;
    glue->pushedTextOffset.x *= scale, glue->pushedTextOffset.y *= scale;
}

static void G_PatchSimpleButton(jassFrame_t const *f, frameDef_t const *def, uiSimpleButton_t *button, uint32_t player) {
    cstring_t const names[] = { def->Button.NormalTexture, def->Button.PushedTexture, def->Button.DisabledTexture };
    uiSimpleButtonState_t *const art[] = { &button->normal, &button->pushed, &button->disabled };
    FOR_LOOP(i, sizeof(art) / sizeof(*art)) {
        uint32_t const image = G_ButtonPartImage(f, names[i], player);
        if (image) art[i]->texture = image;
    }
}

static uint32_t G_UsedLines(jassFrameLine_t const *lines, uint32_t *part) {
    uint32_t used = 0;
    FOR_LOOP(i, FPP_COUNT) if (lines[i].used) used++, *part = i;
    return used;
}

/* A text without a size is as large as the game measures it, which is a little off what the client draws. It keeps
 * the side it hangs on in place, and room beside it so that the client does not break its line. */
static void G_FitText(jassFrame_t const *f, uiLabel_t *label, rect_t *rect) {
    uint32_t part = 0;
    if (f->type != FT_TEXT) return;
    if (f->height <= 0.0f && G_UsedLines(f->y, &part) == 1)
        label->textaligny = part == FPP_MIN ? FONT_JUSTIFYTOP : part == FPP_MAX ? FONT_JUSTIFYBOTTOM : FONT_JUSTIFYMIDDLE;
    if (f->width > 0.0f || G_UsedLines(f->x, &part) != 1) return;
    if (!strpbrk(f->text, "\n") && !strstr(f->text, "|n") && !strstr(f->text, "|N"))
        label->textalignx = part == FPP_MIN ? FONT_JUSTIFYLEFT : part == FPP_MAX ? FONT_JUSTIFYRIGHT : FONT_JUSTIFYCENTER;
    float const room = rect->w * 0.25f + 0.01f;
    if (label->textalignx != FONT_JUSTIFYLEFT) rect->x -= label->textalignx == FONT_JUSTIFYRIGHT ? room : room * 0.5f;
    rect->w += room;
}

static void G_AlignText(jassFrame_t const *f, uiLabel_t *label) {
    static uint8_t const horizontal[] = { FONT_JUSTIFYLEFT, FONT_JUSTIFYCENTER, FONT_JUSTIFYRIGHT };
    static uint8_t const vertical[] = { FONT_JUSTIFYTOP, FONT_JUSTIFYMIDDLE, FONT_JUSTIFYBOTTOM };
    if (!f->aligned) return;
    if (f->vert_align < 3) label->textaligny = vertical[f->vert_align]; /* TEXT_JUSTIFY_TOP, _MIDDLE, _BOTTOM */
    if (f->horz_align >= 3 && f->horz_align < 6) label->textalignx = horizontal[f->horz_align - 3]; /* _LEFT and on */
}

/* A label as the client gets it: how the FDF frame says, or the top left as retail's frame of plain type TEXT. */
static uiLabel_t G_FrameLabel(jassFrame_t const *f, float scale) {
    float em;
    cstring_t const font = G_JassFrameFont(f, &em);
    float const unit = UI_FRAMEPOINT_SCALE * scale;
    uiLabel_t label = { .textalignx = FONT_JUSTIFYLEFT, .textaligny = FONT_JUSTIFYTOP };
    if (f->def) {
        label.textalignx = f->def->Font.Justification.Horizontal, label.textaligny = f->def->Font.Justification.Vertical;
        label.offsetx = (int16_t)(f->def->Font.Justification.Offset.x * unit);
        label.offsety = (int16_t)(f->def->Font.Justification.Offset.y * unit);
        label.shadowx = (int16_t)(f->def->Font.ShadowOffset.x * unit);
        label.shadowy = (int16_t)(f->def->Font.ShadowOffset.y * unit);
        label.shadow = f->def->Font.ShadowColor;
    }
    label.font = UI_FdfFontIndex(font, G_FrameFontSize(em * scale));
    label.lineheight = (uint16_t)(em * unit);
    G_AlignText(f, &label);
    return label;
}

static color32_t G_FrameTextColor(jassFrame_t const *f, uint8_t alpha, uint32_t player) {
    jassFrame_t const *const button = f->embedded ? G_FrameSeenBy(f->parent_id, player) : NULL;
    bool const disabled = !f->enabled || (button && !button->enabled);
    if (disabled && f->def && f->def->Font.DisabledColor.a) {
        color32_t color = f->def->Font.DisabledColor;
        color.a = (uint8_t)((uint32_t)color.a * alpha / 255u);
        return color;
    }
    if (f->colored || !f->def) return G_FrameColor(f->text_color, alpha);
    color32_t color = f->def->Font.Color;
    color.a = (uint8_t)((uint32_t)color.a * alpha / 255u);
    return color;
}

static float G_FrameFraction(jassFrame_t const *f) {
    float const low = f->has_min_max ? f->min_value : 0.0f, high = f->has_min_max ? f->max_value : 1.0f;
    return high > low ? MAX(0.0f, MIN((f->value - low) / (high - low), 1.0f)) : 0.0f;
}

/* What the script changed of the frame's template, written over it while the wire frame is built. */
static void G_DressTemplate(jassFrame_t const *f, frameDef_t *def) {
    def->Type = f->type, def->Text = f->text, def->hidden = false, def->disabled = !f->enabled;
    def->Color = COLOR32_WHITE;
    memset(&def->Points, 0, sizeof(def->Points));
    def->CheckBox.Checked = f->value >= 0.5f;
    if (f->model[0]) def->Portrait.model = GI_ModelIndex(&gi, f->model);
    if (!f->texture[0]) return;
    uint32_t const image = UI_LoadTexture(f->texture, false);
    if (f->type != FT_BACKDROP) {
        def->Texture.Image = image;
        return;
    }
    def->Backdrop.Background = image;
    def->Backdrop.TileBackground = f->texture_flag == 1;
    def->Backdrop.BlendAll = f->texture_blend;
}

/* A frame that shows nothing by itself and holds others, or one the engine has no picture of. */
static bool G_FrameTypeDraws(uint32_t type) {
    switch (type) {
        case FT_BACKDROP: case FT_TEXT: case FT_STRING: case FT_TEXTURE: case FT_SIMPLESTATUSBAR: case FT_SPRITE:
        case FT_MODEL: case FT_HIGHLIGHT: case FT_TEXTAREA: case FT_EDITBOX: case FT_GLUEEDITBOX: case FT_SLASHCHATBOX:
        case FT_SCROLLBAR: case FT_SLIDER: case FT_POPUPMENU: case FT_GLUEPOPUPMENU: case FT_CHECKBOX:
        case FT_GLUECHECKBOX: case FT_SIMPLECHECKBOX: case FT_BUTTON: case FT_TEXTBUTTON: case FT_GLUETEXTBUTTON:
        case FT_GLUEBUTTON: case FT_SIMPLEBUTTON: return true;
        default: return false;
    }
}

/* The writing in the box is its inner text frame's, which is not sent by itself. */
static void G_PatchEdit(jassFrame_t const *f, uiEditBox_t *edit, float scale, uint32_t player) {
    jassFrame_t const *pool, *text = f;
    uint32_t range;
    float em;
    G_JassFramePoolRange(&pool, &range);
    FOR_LOOP(i, f->font[0] ? 0 : range)
        if (pool[i].inuse && pool[i].parent_id == f->id && pool[i].embedded && pool[i].type == FT_TEXT)
            text = G_JassFrameFor((jassFrame_t *)pool + i, player);
    cstring_t const font = G_JassFrameFont(text, &em);
    edit->font = UI_FdfFontIndex(font, G_FrameFontSize(em * scale));
    edit->borderSize *= scale;
    if (f->colored) edit->textColor = G_FrameColor(f->text_color, 255);
    if (f->text_size_limit) edit->maxChars = MIN(f->text_size_limit, 255u);
    G_ScaleBackdrop(&edit->background, scale);
}

typedef struct {
    uiFrame_t frame;
    _Alignas(8) uint8_t payload[UINT8_MAX + 1];
    char text[JASS_FRAME_TEXT], onclick[32];
} builtFrame_t;

static void G_BuildScriptFrame(jassFrame_t const *f, frameBox_t const *box, uint32_t player, builtFrame_t *out) {
    static FRAMEDEF plain, saved;
    bool const draws = G_FrameTypeDraws(f->type);
    /* UI_BuildFrameForWrite finds a button's parts by the names in its template and near it, so the template itself is
     * dressed for the call. A HUD reset empties the templates; the frame is a plain one of its type then. */
    frameDef_t *def = f->def && f->def->inuse ? (frameDef_t *)f->def : &plain;
    if (def == &plain) UI_InitFrame(&plain, f->type);
    saved = *def;
    G_DressTemplate(f, def);
    UI_ResetFrameWriteList();
    if (!draws || !UI_BuildFrameForWrite(def, &out->frame, out->payload, UINT8_MAX, out->text, sizeof(out->text)))
        memset(&out->frame, 0, sizeof(out->frame)), out->frame.flags.type = FT_FRAME;
    uiFrame_t *const frame = &out->frame;
    if (frame->flags.type == FT_BACKDROP) G_ScaleBackdrop((uiBackdrop_t *)out->payload, box->scale);
    else if (frame->flags.type == FT_SIMPLEBUTTON) G_PatchSimpleButton(f, def, (uiSimpleButton_t *)out->payload, player);
    else if (G_JassFrameIsEdit(f)) G_PatchEdit(f, (uiEditBox_t *)out->payload, box->scale, player);
    else if (G_JassFrameIsButton(f) && f->type != FT_SLIDER && draws) G_PatchButton(f, def, out->payload, box->scale, player);
    *def = saved;
    memset(&frame->points, 0, sizeof(frame->points));
    memset(&frame->size, 0, sizeof(frame->size));
    frame->tooltip = frame->onclick = NULL, frame->hotkey = 0, frame->stat = 0;
    frame->text = f->text, frame->textLength = 0;
    frame->color = G_FrameColor(0xffffffffu, box->alpha);
    if (f->type == FT_TEXTURE || f->type == FT_SIMPLESTATUSBAR || f->type == FT_SPRITE || f->type == FT_MODEL)
        frame->color = G_FrameColor(f->vertex_color, box->alpha);
    if (f->type == FT_SIMPLESTATUSBAR || f->type == FT_SLIDER) frame->value = G_FrameFraction(f);
    if (f->type == FT_SCROLLBAR) frame->value = 1.0f - G_FrameFraction(f); /* the client counts from the top */
    if (G_JassFrameIsEdit(f)) frame->stat = f->focused;
    if (f->type == FT_TEXT || f->type == FT_STRING) {
        rect_t ignored = { 0 };
        uiLabel_t *const label = (uiLabel_t *)out->payload;
        *label = G_FrameLabel(f, box->scale);
        G_FitText(f, label, &ignored);
        frame->color = G_FrameTextColor(f, box->alpha, player);
    }
    if (f->type == FT_SPRITE || f->type == FT_MODEL) {
        bool const bar = !strcasecmp(f->type_name, "STATUSBAR");
        frame->flags.type = FT_SPRITE, frame->value = 0.0f, frame->size.width = box->scale;
        if (bar) snprintf(out->text, sizeof(out->text), "#0@%.4f", G_FrameFraction(f));
        else snprintf(out->text, sizeof(out->text), "#%d", (int)MAX(f->sprite_anim, 0));
        frame->text = out->text;
    }
    cstring_t const command = G_JassFrameIsSlider(f) ? "frame_value" : G_JassFrameIsEdit(f) ? "frame_text" :
                              G_JassFrameIsButton(f) ? "frame_click" : NULL;
    if (!command) return;
    snprintf(out->onclick, sizeof(out->onclick), "%s %u", command, (unsigned)f->key);
    frame->onclick = out->onclick;
}

static bool G_FrameIsUsed(jassFrame_t const *f) {
    return G_JassFrameIsButton(f) || G_JassFrameIsSlider(f) || G_JassFrameIsEdit(f) || f->type == FT_TEXTAREA;
}

/* Which frame the pointer over this one is on: a button's inner frames are the button. 0 for none. */
static uint32_t G_PointerOwner(jassFrame_t const *f, uint32_t player) {
    for (jassFrame_t const *up = f; up; up = G_FrameSeenBy(up->parent_id, player))
        if (up->origin_type < 0 && (G_FrameIsUsed(up) || up->tooltip_id || up->listens)) return up->id;
    return 0;
}

static bool G_FrameIsEditById(uint32_t id) {
    jassFrame_t const *const f = G_JassFrameById(id);
    return f && G_JassFrameIsEdit(f);
}

/* Whether the client gets this frame, and what the pointer does on it (SVFRAME_*). */
static bool G_FrameIsShown(jassFrame_t const *f, frameBox_t const *box, uint32_t owner, uint32_t *flags) {
    bool const button = G_FrameIsUsed(f), draws = G_FrameTypeDraws(f->type);
    bool const text = f->type == FT_TEXT, watched = owner == f->id;
    *flags = 0;
    if (f->embedded && text && G_FrameIsEditById(f->parent_id)) return false;
    if (f->origin_type >= 0 || !box->visible || !box->placed || box->w <= 0.0f || (f->embedded && !text)) return false;
    if ((text || f->type == FT_STRING) && !f->text[0] && !watched) return false;
    if (!button && !watched && (!draws || !box->alpha)) return false;
    /* A map turns off what it lays over its buttons, so that the pointer goes through. */
    if (!button && !f->enabled) return draws;
    jassFrame_t const *const on = owner ? G_JassFrameById(owner) : NULL;
    if (on || text) *flags |= SVFRAME_POINTER;
    if (on && (on->tooltip_id || on->listens)) *flags |= SVFRAME_HOVER;
    if (button || (draws && !G_JassFrameIsSimple(f) && f->type != FT_SPRITE && f->type != FT_MODEL && f->type != FT_HIGHLIGHT))
        *flags |= SVFRAME_BLOCKS;
    return true;
}

static int16_t G_WireUnits(float value) {
    return (int16_t)MAX((float)INT16_MIN, MIN(value * SVFRAME_UNITS, (float)INT16_MAX));
}

static void G_WireRect(jassFrame_t const *f, frameBox_t const *box, int16_t out[4]) {
    rect_t rect = { box->x, box->y, box->w, box->h };
    uiLabel_t label = { .textalignx = f->def ? f->def->Font.Justification.Horizontal : FONT_JUSTIFYLEFT };
    G_AlignText(f, &label);
    G_FitText(f, &label, &rect);
    out[0] = G_WireUnits(rect.x), out[1] = G_WireUnits(rect.y), out[2] = G_WireUnits(rect.w), out[3] = G_WireUnits(rect.h);
}

static void G_WriteShort(int32_t value) { gi.Write(PF_SHORT, &value); }

/* A button's text also changes with the button, whose being off greys it. */
static uint32_t G_FrameStyle(jassFrame_t const *f, uint32_t player) {
    jassFrame_t const *const button = f->embedded ? G_FrameSeenBy(f->parent_id, player) : NULL;
    uint32_t const style = f->style + (button ? button->style * 65599u : 0u); /* a hash's factor, as in sdbm */
    return style ? style : 1;
}

/* A frame that differs from what the client has of it. */
typedef struct {
    uint16_t id, owner, place; /* place: in the order */
    int16_t rect[4];
    bool move, look;
} frameChange_t;

/* What the client has to be told of a frame, at the place it has in the order. */
static bool G_FrameChange(sentFrames_t const *state, frameBox_t const *box, frameChange_t *out, uint32_t player) {
    jassFrame_t const *const f = G_FrameSeenBy(out->id, player);
    sentFrame_t const *const old = state->frame + out->id;
    G_WireRect(f, box, out->rect);
    out->move = !old->style || memcmp(old->rect, out->rect, sizeof(out->rect));
    out->look = old->style != G_FrameStyle(f, player) || old->scale != box->scale || old->alpha != box->alpha ||
                old->owner != out->owner;
    return out->move || out->look;
}

static uint32_t G_FrameChangeSize(frameChange_t const *change, uint32_t player) {
    jassFrame_t const *const f = G_FrameSeenBy(change->id, player);
    if (!change->look) return 10;
    return 10 + (f->type == FT_TEXT ? 50 : 200) + (uint32_t)strlen(f->text); /* bytes, as measured; art takes the most */
}

/* The changes that this message holds, moved to the front. What did not fit last time comes first: a map that changes
 * more than a message holds every time would otherwise never show its last frames change. */
static uint32_t G_ChooseChanges(sentFrames_t *state, frameChange_t *changes, uint32_t count, uint32_t player, uint32_t room) {
    static frameChange_t chosen[MAX_JASS_FRAMES];
    uint32_t first = 0, taken = 0, size = 0;
    while (first < count && changes[first].place < state->next) first++;
    for (; taken < count && size < room; taken++) {
        chosen[taken] = changes[(first + taken) % count];
        size += G_FrameChangeSize(chosen + taken, player);
    }
    state->next = taken < count ? changes[(first + taken) % count].place : 0;
    memcpy(changes, chosen, taken * sizeof(*chosen));
    return taken;
}

/* One message of what the client does not have; true when nothing is left. */
static bool G_WriteFrameChanges(edict_t *ent, sentFrames_t *state, frameLayout_t const *at, uint32_t player, uint32_t room) {
    static uint16_t order[MAX_JASS_FRAMES];
    static frameChange_t changes[MAX_JASS_FRAMES];
    static builtFrame_t built;
    uint32_t count = 0, changed = 0, moves = 0;
    FOR_LOOP(i, at->count) {
        uint32_t const id = at->order[i];
        jassFrame_t const *const f = G_FrameSeenBy(id, player);
        uint32_t const owner = G_PointerOwner(f, player);
        uint32_t flags;
        if (!G_FrameIsShown(f, at->box + id, owner, &flags)) continue;
        changes[changed] = (frameChange_t){ .id = (uint16_t)id, .owner = (uint16_t)owner, .place = (uint16_t)count };
        order[count++] = (uint16_t)(id | flags);
        if (G_FrameChange(state, at->box + id, changes + changed, player)) changed++;
    }
    uint32_t const sending = G_ChooseChanges(state, changes, changed, player, room);
    bool const whole = sending == changed;
    bool const ordered = state->reset || count != state->count || memcmp(order, state->order, count * sizeof(*order));
    if (!ordered && !sending) return whole;
    int32_t const op = svc_frames, flags = (state->reset ? SVFRAMES_RESET : 0) | (ordered ? SVFRAMES_ORDER : 0), end = 0;
    gi.Write(PF_BYTE, &op);
    gi.Write(PF_BYTE, &flags);
    if (ordered) {
        G_WriteShort((int32_t)count);
        FOR_LOOP(i, count) G_WriteShort(order[i]);
    }
    FOR_LOOP(i, sending) moves += changes[i].move;
    G_WriteShort((int32_t)moves);
    FOR_LOOP(i, sending) {
        frameChange_t const *const change = changes + i;
        if (!change->move) continue;
        G_WriteShort(change->id);
        FOR_LOOP(k, 4) G_WriteShort(change->rect[k]);
        memcpy(state->frame[change->id].rect, change->rect, sizeof(change->rect));
    }
    FOR_LOOP(i, sending) {
        uint32_t const id = changes[i].id;
        jassFrame_t const *const f = G_FrameSeenBy(id, player);
        if (!changes[i].look) continue;
        G_BuildScriptFrame(f, at->box + id, player, &built);
        built.frame.number = id, built.frame.parent = changes[i].owner;
        gi.Write(PF_UIFRAME, &built.frame);
        sentFrame_t *const old = state->frame + id;
        old->style = G_FrameStyle(f, player), old->owner = changes[i].owner;
        old->scale = at->box[id].scale, old->alpha = at->box[id].alpha;
    }
    gi.Write(PF_LONG, &end);
    G_WriteShort(0);
    gi.unicast(ent);
    state->reset = false, state->count = count;
    memcpy(state->order, order, count * sizeof(*order));
    return whole;
}

static frameLayout_t const *G_ClientFrameLayout(gameClient_t const *client, uint32_t hovered) {
    return G_LayOutJassFrames(&(frameView_t){ .player = client->ps.number, .hovered = hovered,
                                              .cinematic = client->ps.client_ui_state == CLIENT_UI_CINEMATIC });
}

static void G_SendClientFrames(edict_t *ent, uint32_t index) {
    gameClient_t const *const client = ent->client;
    sentFrames_t *state = sent[index];
    jassFrame_t const *pool;
    uint32_t range;
    G_JassFramePoolRange(&pool, &range);
    if (!state) {
        if (!range || !(state = sent[index] = gi.MemAlloc(sizeof(*state)))) return;
        memset(state, 0, sizeof(*state));
        state->reset = state->pending = true;
    }
    bool const cinematic = client->ps.client_ui_state == CLIENT_UI_CINEMATIC;
    if (!state->pending && state->revision == G_JassFrameRevision() && state->cinematic == cinematic &&
        state->shown_hover == state->hovered) return;
    state->revision = G_JassFrameRevision(), state->cinematic = cinematic, state->shown_hover = state->hovered;
    state->pending = !G_WriteFrameChanges(ent, state, G_ClientFrameLayout(client, state->hovered), client->ps.number,
                                          FRAMES_PER_SEND);
}

void G_SendScriptFrames(void) {
    FOR_LOOP(i, MIN(game.max_clients, MAX_CLIENTS)) {
        gameClient_t const *const client = game.clients + i;
        edict_t *const ent = client->connected ? G_GetPlayerEntityByNumber(client->ps.number) : NULL;
        if (ent && ent->client == client) G_SendClientFrames(ent, i);
    }
}

static uint32_t G_FrameClientIndex(gameClient_t const *client) {
    uint32_t const index = client ? (uint32_t)(client - game.clients) : MAX_CLIENTS;
    return index < MIN(game.max_clients, MAX_CLIENTS) ? index : MAX_CLIENTS;
}

void G_ResendScriptFrames(edict_t *ent) {
    uint32_t const index = G_FrameClientIndex(ent->client);
    if (index == MAX_CLIENTS || !sent[index]) return;
    memset(sent[index], 0, sizeof(*sent[index]));
    sent[index]->reset = sent[index]->pending = true;
}

void G_WriteScriptFrames(edict_t *ent) {
    uint32_t const index = G_FrameClientIndex(ent->client);
    if (index == MAX_CLIENTS || !sent[index]) return;
    sentFrames_t *const fresh = gi.MemAlloc(sizeof(*fresh));
    if (!fresh) return;
    memset(fresh, 0, sizeof(*fresh));
    fresh->reset = true;
    frameLayout_t const *const at = G_ClientFrameLayout(ent->client, sent[index]->hovered);
    while (!G_WriteFrameChanges(ent, fresh, at, ent->client->ps.number, FRAMES_PER_MESSAGE)) {}
    gi.MemFree(fresh);
}

void G_ForgetScriptFrames(void) {
    FOR_LOOP(i, MAX_CLIENTS) {
        if (!sent[i]) continue;
        memset(sent[i], 0, sizeof(*sent[i]));
        sent[i]->reset = sent[i]->pending = true;
    }
}

jassFrame_t *G_ShownScriptFrame(gameClient_t const *client, uint32_t id) {
    uint32_t const index = G_FrameClientIndex(client);
    jassFrame_t *const f = index < MAX_CLIENTS && sent[index] ? G_JassFrameById(id) : NULL;
    if (!f) return NULL;
    FOR_LOOP(i, sent[index]->count) if ((sent[index]->order[i] & SVFRAME_ID) == id) return f;
    return NULL;
}

uint32_t G_HoveredScriptFrame(gameClient_t const *client) {
    uint32_t const index = G_FrameClientIndex(client);
    return index < MAX_CLIENTS && sent[index] ? sent[index]->hovered : 0;
}

void G_HoverScriptFrame(gameClient_t const *client, uint32_t id) {
    uint32_t const index = G_FrameClientIndex(client);
    if (index < MAX_CLIENTS && sent[index]) sent[index]->hovered = id <= MAX_JASS_FRAMES ? id : 0;
}
