/* svc_frames: the frames a game keeps on the client and changes one at a time, such as those a map's own script makes.
 *
 * A layout (cl_layout.c) comes whole and is laid out here each time it is drawn. These come placed, each is replaced
 * by itself, and they are painted strictly in the order the game gave. */
#include <SDL2/SDL.h>
#include "client.h"
#include "ui_layout.h"

#define KEPT_FRAME_NUMBER 0x10000u // added to a frame's id when it is drawn, so no layout frame has its number

typedef struct {
    uiFrame_t frame;  /* its texts and payload follow in the same block */
    uint32_t owner;   /* the frame the pointer is on when it is over this one, 0 for none */
} keptFrame_t;

static keptFrame_t *kept[MAX_KEPT_FRAMES + 1]; /* by id */
static rect_t places[MAX_KEPT_FRAMES + 1];     /* UI units from the top left of the 4:3 HUD */
static uint16_t painted[MAX_KEPT_FRAMES];      /* id and SVFRAME_* bits, the first painted first */
static uint32_t num_painted;
static uint32_t pointed, pressed;              /* ids under the pointer and under the held button, 0 for none */
static uint32_t told;                          /* the id of the last frame_hover sent */
static uint32_t clicked, clicked_ms;           /* the last frame pressed, for a double click */

#define DOUBLE_CLICK_MS 500u // Windows' own default

void CL_ClearFrames(void) {
    FOR_LOOP(i, MAX_KEPT_FRAMES + 1) SAFE_DELETE(kept[i], MemFree);
    num_painted = pointed = pressed = told = clicked = 0;
    CL_ClearFrameInput();
}

static cstring_t CL_KeepText(char **room, cstring_t text) {
    if (!text) return NULL;
    size_t const size = strlen(text) + 1;
    char *const out = memcpy(*room, text, size);
    *room += size;
    return out;
}

/* The message's strings and payload live only as long as it does. */
static keptFrame_t *CL_KeepFrame(uiFrame_t const *frame) {
    size_t const texts = (frame->text ? strlen(frame->text) + 1 : 0) + (frame->onclick ? strlen(frame->onclick) + 1 : 0);
    keptFrame_t *const out = MemAlloc((long)(sizeof(*out) + frame->buffer.size + texts));
    char *room = (char *)(out + 1);
    out->frame = *frame;
    out->frame.buffer.data = frame->buffer.size ? memcpy(room, frame->buffer.data, frame->buffer.size) : NULL;
    room += frame->buffer.size;
    out->frame.text = CL_KeepText(&room, frame->text);
    out->frame.onclick = CL_KeepText(&room, frame->onclick);
    out->frame.tooltip = NULL;
    out->frame.number = frame->number + KEPT_FRAME_NUMBER;
    out->owner = frame->parent <= MAX_KEPT_FRAMES ? frame->parent : 0;
    out->frame.parent = 0;
    return out;
}

static bool CL_FramesLeft(sizeBuf_t const *msg, uint32_t size) {
    return msg->readcount <= msg->cursize && size <= msg->cursize - msg->readcount;
}

static bool CL_ReadFrameOrder(sizeBuf_t *msg) {
    if (!CL_FramesLeft(msg, 2)) return false;
    uint32_t const count = (uint16_t)MSG_ReadShort(msg);
    if (count > MAX_KEPT_FRAMES || !CL_FramesLeft(msg, count * 2)) return false;
    num_painted = 0;
    FOR_LOOP(i, count) {
        uint16_t const entry = (uint16_t)MSG_ReadShort(msg);
        uint32_t const id = entry & SVFRAME_ID;
        if (id && id <= MAX_KEPT_FRAMES) painted[num_painted++] = entry;
    }
    return true;
}

static bool CL_ReadFramePlaces(sizeBuf_t *msg) {
    if (!CL_FramesLeft(msg, 2)) return false;
    uint32_t const count = (uint16_t)MSG_ReadShort(msg);
    if (!CL_FramesLeft(msg, count * 10)) return false; /* five shorts each */
    FOR_LOOP(i, count) {
        uint32_t const id = (uint16_t)MSG_ReadShort(msg);
        float at[4];
        FOR_LOOP(k, 4) at[k] = (int16_t)MSG_ReadShort(msg) / SVFRAME_UNITS;
        if (id && id <= MAX_KEPT_FRAMES) places[id] = MAKE(rect_t, at[0], at[1], at[2], at[3]);
    }
    return true;
}

static bool CL_ReadFrameLooks(sizeBuf_t *msg) {
    while (CL_FramesLeft(msg, sizeof(uint32_t) + sizeof(uint16_t))) {
        uiFrame_t frame = { 0 };
        uint32_t bits = 0;
        uint32_t const id = MSG_ReadEntityBits(msg, &bits);
        if (!id && !bits) return true;
        frame.tex.coord[1] = frame.tex.coord[3] = 0xff;
        MSG_ReadDeltaUIFrame(msg, &frame, id, bits);
        if (!CL_FramesLeft(msg, 1)) return false;
        frame.buffer.size = (uint8_t)MSG_ReadByte(msg);
        if (!CL_FramesLeft(msg, frame.buffer.size)) return false;
        frame.buffer.data = msg->data + msg->readcount;
        msg->readcount += frame.buffer.size;
        if (!id || id > MAX_KEPT_FRAMES) continue;
        bool const same = kept[id] && kept[id]->frame.flags.type == frame.flags.type;
        bool const had_focus = same && kept[id]->frame.stat;
        if (same && frame.flags.type == FT_TEXTAREA) frame.value = kept[id]->frame.value; /* how far it is scrolled */
        SAFE_DELETE(kept[id], MemFree);
        kept[id] = CL_KeepFrame(&frame);
        CL_FrameEditSent(id, &kept[id]->frame, had_focus);
    }
    return false;
}

void CL_ParseFrames(sizeBuf_t *msg) {
    int const flags = MSG_ReadByte(msg);
    if (flags >= 0 && flags & SVFRAMES_RESET) CL_ClearFrames();
    if (flags >= 0 && (!(flags & SVFRAMES_ORDER) || CL_ReadFrameOrder(msg)) && CL_ReadFramePlaces(msg) &&
        CL_ReadFrameLooks(msg)) return;
    fprintf(stderr, "CL_ParseFrames: malformed message\n");
    msg->readcount = msg->cursize;
}

/* The 4:3 HUD's left edge on the canvas; the frames may lie beside it. */
static vec2_t CL_FramesOrigin(void) {
    rect_t const root = SCR_LayoutSceneRect();
    return MAKE(vec2_t, root.x + (root.w - UI_BASE_WIDTH) * 0.5f, root.y);
}

uiFrame_t *CL_KeptFrame(uint32_t id, rect_t *at) {
    if (!id || id > MAX_KEPT_FRAMES || !kept[id]) return NULL;
    vec2_t const origin = CL_FramesOrigin();
    if (at) *at = MAKE(rect_t, places[id].x + origin.x, places[id].y + origin.y, places[id].w, places[id].h);
    return &kept[id]->frame;
}

/* A place of the screen as a script's frames count it: from the bottom left corner of the 4:3 interface, upwards. */
vec2_t CL_FramePoint(int x, int y) {
    vec2_t const origin = CL_FramesOrigin(), at = SCR_ScreenToUI(x, y);
    return MAKE(vec2_t, at.x - origin.x, UI_BASE_HEIGHT - (at.y - origin.y));
}

/* The topmost frame there with one of the bits, as its entry in the order; 0 for none. */
static uint32_t CL_FrameAt(vec2_t const *point, uint32_t bits) {
    vec2_t const origin = CL_FramesOrigin(), at = { point->x - origin.x, point->y - origin.y };
    for (uint32_t i = num_painted; i > 0; i--) {
        uint32_t const id = painted[i - 1] & SVFRAME_ID;
        if ((painted[i - 1] & bits) && kept[id] && Rect_contains(places + id, &at)) return painted[i - 1];
    }
    return 0;
}

static bool CL_FramesReachable(void) { return num_painted && cls.state == ca_active && !SCR_LayoutModalActive(); }

bool CL_FramesBlock(vec2_t const *point) {
    return CL_FramesReachable() && CL_FrameAt(point, SVFRAME_BLOCKS | SVFRAME_POINTER) != 0;
}

void CL_FrameCommand(cstring_t format, ...) {
    char command[1024];
    va_list args;
    va_start(args, format);
    vsnprintf(command, sizeof(command), format, args);
    va_end(args);
    MSG_WriteByte(&cls.netchan.message, clc_stringcmd);
    SZ_Printf(&cls.netchan.message, "%s", command);
}

/* The frame under the pointer, again for every picture: the frames move below a pointer that rests. */
static void CL_PointAtFrames(void) {
    int const x = (int)mouse.origin.x, y = (int)mouse.origin.y;
    vec2_t const point = SCR_ScreenToUI(x, y);
    uint32_t const entry = CL_FramesReachable() && !CL_WindowMouseOver(x, y) ? CL_FrameAt(&point, SVFRAME_POINTER) : 0;
    pointed = entry ? kept[entry & SVFRAME_ID]->owner : 0;
    uint32_t const watched = entry & SVFRAME_HOVER ? pointed : 0;
    if (watched == told) return;
    told = watched;
    CL_FrameCommand("frame_hover %u", (unsigned)watched);
}

static void CL_PressFrame(uint32_t id, bool watched, vec2_t const *point) {
    uint32_t const now = SDL_GetTicks();
    bool const twice = id && id == clicked && now - clicked_ms < DOUBLE_CLICK_MS;
    CL_FramePress(id, point);
    pressed = id, clicked = twice ? 0 : id, clicked_ms = now;
    if (!watched) return;
    CL_FrameCommand("frame_mouse %u down", (unsigned)id);
    if (twice) CL_FrameCommand("frame_mouse %u double", (unsigned)id);
}

/* The wheel still turns what it turned before where no frame wants it. */
static bool CL_FramesWheel(uint32_t entry, int32_t ticks) {
    uint32_t const id = entry ? kept[entry & SVFRAME_ID]->owner : 0;
    if (!id || !ticks) return false;
    if (entry & SVFRAME_HOVER) CL_FrameCommand("frame_mouse %u wheel %d", (unsigned)id, (int)ticks);
    return CL_FrameWheel(id, ticks);
}

/* True when the event was one of the frames': nothing below them gets it. */
bool CL_FramesMouseEvent(menuMouseEvent_t event, int32_t button, vec2_t const *point) {
    if (event == MENU_MOUSE_UP && button == SDL_BUTTON_LEFT && pressed) {
        uint32_t const entry = CL_FramesReachable() ? CL_FrameAt(point, SVFRAME_POINTER) : 0, id = pressed;
        pressed = 0;
        if (!CL_FrameDrag(point, true) && entry && kept[id] && !CL_FrameTakesInput(&kept[id]->frame) && kept[entry & SVFRAME_ID]->owner == id && SCR_LayoutFrameHasClickCommand(&kept[id]->frame))
            CL_FrameCommand("%s", kept[id]->frame.onclick);
        return true;
    }
    if (event == MENU_MOUSE_MOVE && pressed && CL_FrameDrag(point, false)) return true;
    uint32_t const entry = CL_FramesReachable() ? CL_FrameAt(point, SVFRAME_POINTER) : 0;
    if (event == MENU_MOUSE_SCROLL) return CL_FramesWheel(entry, MENU_MOUSE_PARAM_Y(button));
    if (event == MENU_MOUSE_DOWN && button == SDL_BUTTON_LEFT)
        CL_PressFrame(entry ? kept[entry & SVFRAME_ID]->owner : 0, entry & SVFRAME_HOVER, point);
    if (!entry || event == MENU_MOUSE_UP) return false;
    return event == MENU_MOUSE_DOWN || event == MENU_MOUSE_MOVE;
}

static void CL_DrawFrameSprite(uiFrame_t const *frame, rect_t const *at, void const *id) {
    model_t const *const model = CL_Model(frame->tex.index);
    if (!model) return;
    /* A model stands on its frame's bottom left corner and is as large as it was made, times the frame's scale. */
    re.DrawSprite(&MAKE(drawSprite_t, .model = model, .anim = frame->text && *frame->text ? frame->text : "Stand",
                        .x = at->x, .y = at->y + at->h, .tint = frame->color, .scale = frame->size.width,
                        .id = id, .scope = kept));
}

/* A held button's label moves with it. */
static void CL_PushFrameText(uiFrame_t const *frame, uint32_t owner, rect_t *at) {
    keptFrame_t const *const button = owner && owner == pressed && owner == pointed ? kept[owner] : NULL;
    uiGlueTextButton_t art;
    if (!button || frame->flags.type != FT_TEXT || !SCR_LayoutFrameHasClickCommand(&button->frame)) return;
    if (button->frame.flags.type != FT_GLUETEXTBUTTON || button->frame.buffer.size < sizeof(art)) return;
    memcpy(&art, button->frame.buffer.data, sizeof(art));
    at->x += art.pushedTextOffset.x, at->y -= art.pushedTextOffset.y;
}

void CL_DrawFrames(void) {
    vec2_t const origin = CL_FramesOrigin();
    CL_PointAtFrames();
    if (!num_painted) return;
    SCR_Clear(NULL); /* the drawers look for a frame's parent in the layout drawn last */
    FOR_LOOP(i, num_painted) {
        uint32_t const id = painted[i] & SVFRAME_ID;
        keptFrame_t const *const f = kept[id];
        if (!f) continue; /* named in the order, still on its way */
        rect_t at = { places[id].x + origin.x, places[id].y + origin.y, places[id].w, places[id].h };
        CL_PushFrameText(&f->frame, f->owner, &at);
        if (f->frame.flags.type == FT_SPRITE) {
            CL_DrawFrameSprite(&f->frame, &at, places + id);
            continue;
        }
        uiFrame_t shown = f->frame;
        shown.value = CL_FrameValueShown(id, &f->frame);
        SCR_DrawKeptFrame(&shown, &at, pointed == id, pressed == id);
        CL_DrawFrameEdit(id, &f->frame, &at);
    }
}
