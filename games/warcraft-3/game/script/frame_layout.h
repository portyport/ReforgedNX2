#ifndef WC3_FRAME_LAYOUT_H
#define WC3_FRAME_LAYOUT_H

#include "../g_jass_frame.h"

/* Where one frame of a map's script is for one player, and how it shows there. */
typedef struct {
    float x, y, w, h; /* UI units from the top left corner of the 4:3 screen */
    float scale;      /* its own times its parents' */
    uint8_t alpha;    /* likewise */
    bool visible;     /* with all its parents */
    bool placed;      /* its anchors give it a place on both axes */
} frameBox_t;

typedef struct {
    uint32_t player;
    uint32_t hovered; /* id of the frame pointed at, whose tooltip shows; 0 for none */
    bool cinematic;   /* the interface is hidden, and with it what hangs in the console */
} frameView_t;

typedef struct {
    frameBox_t box[MAX_JASS_FRAMES + 1];     /* by frame id */
    uint16_t order[MAX_JASS_FRAMES];         /* ids of all frames, the first painted first */
    uint32_t count;
} frameLayout_t;

/* The layout of every frame for one player; the same storage every time. */
frameLayout_t const *G_LayOutJassFrames(frameView_t const *view);

#endif
