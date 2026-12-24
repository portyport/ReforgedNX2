#ifndef g_jass_frame_h
#define g_jass_frame_h

#include "g_local.h"

#define MAX_JASS_FRAMES ((uint32_t)MAX_KEPT_FRAMES)
#define JASS_FRAME_POINTS 9u /* FRAMEPOINT_TOPLEFT (0) .. FRAMEPOINT_BOTTOMRIGHT (8), row by row */
#define JASS_FRAME_TEXT 1024 // bytes; longer than any string a JASS or Lua script can hand over (1023)

/* One line a frame hangs on. A point of common.j sets one of each axis (its column and its row), which is also how an
 * FDF template keeps its anchors, so both are kept alike. */
typedef struct {
    bool used;
    uint8_t at; /* of the frame it is relative to: 0 left or top, 1 middle, 2 right or bottom */
    uint32_t relative_id; /* 0: a place on the screen, from its bottom left corner */
    uint32_t relative_serial; /* of that frame: a destroyed one's id goes to another */
    float offset; /* UI units, right and up */
} jassFrameLine_t;

typedef struct {
    uint32_t style;
    float width;
    vec2_t size;
} jassFrameMeasure_t;

#define JASS_FRAME_STOCK 1000 // origin_type of a console frame found by name; far past any originframetype
#define JASS_FRAME_STOCK_CHILDREN 16 // children a console frame says it has; maps ask for places up to 10

typedef struct {
    bool inuse;
    bool visible;
    bool enabled;
    bool focused;
    bool cage_mouse;
    bool has_min_max;
    bool texture_blend;
    bool is_tooltip; /* BlzFrameSetTooltip gave it to a frame: shows while that one is pointed at */
    bool listens; /* a trigger waits for a mouse event of it */
    bool colored, aligned; /* the script set the text's colour, its alignment */
    bool embedded; /* art of the button it is in, which draws it */
    bool on_top; /* painted with all it holds after every other frame */
    uint8_t type; /* FRAMETYPE */
    uint32_t id;
    uint32_t key; /* place and a stamp: tells it from the frames that had its id before */
    uint32_t serial; /* counts creations: of two brothers the later one is on top */
    uint32_t style; /* revision of what it looks like, places aside */
    uint32_t parent_id;
    uint32_t tooltip_id;
    uint32_t popup_id, popup_item; /* the POPUPMENU it belongs to or is; which of its items, from 1 (frame_popup.c) */
    int32_t create_context;
    int32_t priority;
    int32_t level;
    int32_t origin_type; /* -1 for script-created frames, >= 0 for BlzGetOriginFrame, JASS_FRAME_STOCK */
    int32_t origin_index; /* BlzGetOriginFrame's; of a console frame's child its place + 1, 0 for one with a name */
    int32_t texture_flag;
    int32_t model_camera;
    int32_t sprite_anim; /* place of the model's animation */
    int32_t font_flags;
    char name[128];
    char type_name[64];
    char inherits[128];
    char text[JASS_FRAME_TEXT];
    char texture[256];
    char model[256];
    char font[256];
    float font_height;
    float width, height, scale;
    float value, min_value, max_value, step_size;
    uint32_t text_color, vertex_color;
    uint32_t text_size_limit;
    uint8_t alpha;
    uint8_t vert_align, horz_align;
    jassFrameLine_t x[FPP_COUNT], y[FPP_COUNT]; /* by the part of the frame that hangs there: left or top first */
    frameDef_t const *def; /* the FDF frame it was made from */
    jassFrameMeasure_t measured[2]; /* G_JassFrameTextSize's last answers: free, wrapped */
    struct jassFrameCopy_s *copies; /* what the script changed for single players, of the frame itself only */
} jassFrame_t;

/* The frame as one player has it. A native called for one player alone (docs/games/warcraft-3/jass-local-player.md)
 * writes here; one called for everybody writes the frame and all its copies. */
typedef struct jassFrameCopy_s {
    struct jassFrameCopy_s *next;
    uint32_t player;
    jassFrame_t frame;
} jassFrameCopy_t;

/* Every record a setter has to write now: G_JassFrameWritten(frame, NULL) first, then what follows the last. */
jassFrame_t *G_JassFrameWritten(jassFrame_t *frame, jassFrame_t *last);
#define FOR_EACH_JASS_FRAME_WRITTEN(FRAME, IT) \
    for (jassFrame_t *IT = G_JassFrameWritten(FRAME, NULL); IT; IT = G_JassFrameWritten(FRAME, IT))
/* Maps set the same value again and again, so only a change counts as one. */
#define JASS_FRAME_SET(FRAME, FIELD, VALUE) \
    FOR_EACH_JASS_FRAME_WRITTEN(FRAME, written_) \
        if (written_->FIELD != (VALUE)) written_->FIELD = (VALUE), G_JassFrameTouch(written_)
#define JASS_FRAME_SET_STRING(FRAME, FIELD, VALUE) \
    FOR_EACH_JASS_FRAME_WRITTEN(FRAME, written_) \
        if (strncmp(written_->FIELD, VALUE, sizeof(written_->FIELD) - 1)) \
            strlcpy(written_->FIELD, VALUE, sizeof(written_->FIELD)), G_JassFrameTouch(written_)

jassFrame_t *G_JassFrameFor(jassFrame_t *frame, uint32_t player); /* the player's copy, or the frame */
jassFrame_t *G_JassFrameRead(jassFrame_t *frame); /* the same for the player whose context runs */
void G_JassFrameTouch(jassFrame_t *written); /* looks different now */
void G_JassFrameMoved(void); /* a place, a size or what is shown changed */
void G_JassFrameReordered(void); /* the hierarchy or a level changed */
uint32_t G_JassFrameRevision(void); /* changes with every change of any frame */
uint32_t G_JassFrameOrderRevision(void); /* with G_JassFrameReordered, a new frame and a destroyed one */
bool G_JassFrameHasMachine(gameClient_t const *client); /* somebody sees his frames: a player with a seat */
bool G_JassFrameIsSimple(jassFrame_t const *frame);
bool G_JassFrameIsButton(jassFrame_t const *frame);
bool G_JassFrameIsSlider(jassFrame_t const *frame); /* or a scroll bar */
bool G_JassFrameIsEdit(jassFrame_t const *frame); /* a box to type in */
jassFrame_t *G_JassFrameByKey(uint32_t key);
void G_JassFrameSetParent(jassFrame_t *frame, jassFrame_t const *parent);
void G_JassFrameSetSize(jassFrame_t *frame, float width, float height);
void G_JassFrameSetTooltip(jassFrame_t *frame, jassFrame_t *tooltip);
void G_JassFrameSetVisible(jassFrame_t *frame, bool visible);

void G_ClearJassFrames(void);
bool G_LoadTOCFile(cstring_t toc_path);
jassFrame_t *G_JassFrameGetOrigin(int32_t origin_type, int32_t index);
jassFrame_t *G_JassFrameCreate(cstring_t type_name, cstring_t name, jassFrame_t *owner,
                               cstring_t inherits, int32_t priority, int32_t create_context);
jassFrame_t *G_JassFrameAddPart(jassFrame_t *parent, uint8_t type); /* a frame without a name or a template */
void G_JassFrameCreateParts(jassFrame_t *frame, cstring_t template_name);
jassFrame_t *G_JassFrameByName(cstring_t name, int32_t create_context);
jassFrame_t *G_JassFrameById(uint32_t id); /* as everybody has it */
jassFrame_t *G_JassFrameFromHandle(handle_t h);
void G_JassFrameDestroy(jassFrame_t *frame);
uint32_t G_JassFrameChildrenCount(jassFrame_t const *parent);
jassFrame_t *G_JassFrameGetChild(jassFrame_t const *parent, int32_t index);
void G_JassFrameSetText(jassFrame_t *frame, cstring_t text);
void G_JassFrameAddText(jassFrame_t *frame, cstring_t text);
void G_JassFrameSetValue(jassFrame_t *frame, float value);
void G_JassFrameSetAbsPoint(jassFrame_t *frame, uint32_t point, float x, float y);
void G_JassFrameSetPoint(jassFrame_t *frame, uint32_t point, jassFrame_t const *relative,
                         uint32_t relative_point, float x, float y);
void G_JassFrameSetAllPoints(jassFrame_t *frame, jassFrame_t const *relative);
void G_JassFrameClearAllPoints(jassFrame_t *frame);
void G_JassFramePoolRange(jassFrame_t const **out_frames, uint32_t *out_count);

#endif
