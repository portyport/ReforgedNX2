/* Where the frames that a map's script made are (g_jass_frame.c holds what the script said of them).
 *
 * The game places them, not the client: a script reads sizes back, hidden frames are places to hang others on, and the
 * client then gets plain rectangles. Each axis is solved by itself: a frame hangs on up to three lines there, of
 * other frames or of the screen. Lines can chain through thousands of frames, so nothing here recurses. */
#include "frame_layout.h"
#include "frame_text.h"
#include "common/ui_command_grid.h"
#include "hud/hud_local.h"
#include "hud/hud_portrait.h"

enum { LINE_NEW, LINE_OPEN, LINE_DONE }; // a frame's axis: not looked at, waiting for the frames it hangs on, solved

typedef struct {
    float lo, hi; /* left and right, or bottom and top; from the bottom left corner of the 4:3 screen */
    uint8_t state;
    bool placed;
} frameSpan_t;

static frameLayout_t layout;
static jassFrame_t const *seen[MAX_JASS_FRAMES + 1]; /* by id, as the player has them; NULL for none */
static frameSpan_t spans[2][MAX_JASS_FRAMES + 1];      /* by axis and id */
static uint32_t ordered;                               /* G_JassFrameOrderRevision of layout.order */

/* What of the same parent is painted first: the world, then the simple frames, which are in a layer below the others,
 * then what hangs in the console, then the rest. */
static int G_FrameRank(jassFrame_t const *f) {
    if (f->origin_type == 17) return 0; /* ORIGIN_FRAME_WORLD_FRAME */
    if (f->origin_type == 18 || (f->origin_type < 0 && G_JassFrameIsSimple(f))) return 1; /* ORIGIN_FRAME_SIMPLE_UI_PARENT */
    return f->origin_type >= 0 ? 2 : 3;
}

static int G_CompareFrames(void const *a, void const *b) {
    jassFrame_t const *const l = G_JassFrameById(*(uint16_t const *)a), *const r = G_JassFrameById(*(uint16_t const *)b);
    if (l->parent_id != r->parent_id) return l->parent_id < r->parent_id ? -1 : 1;
    int const rank = G_FrameRank(l) - G_FrameRank(r);
    if (rank) return rank;
    if (l->level != r->level) return l->level < r->level ? -1 : 1;
    return l->serial < r->serial ? -1 : l->serial > r->serial;
}

/* Parents before their children, all of a frame's before its next brother; the lists of popups after everything. */
static void G_OrderFrames(void) {
    static uint16_t sorted[MAX_JASS_FRAMES], first[MAX_JASS_FRAMES + 1], stack[MAX_JASS_FRAMES];
    static uint16_t children[MAX_JASS_FRAMES + 1], top[MAX_JASS_FRAMES];
    jassFrame_t const *pool;
    uint32_t range, count = 0, open = 0, tops = 0;
    if (ordered == G_JassFrameOrderRevision()) return;
    ordered = G_JassFrameOrderRevision();
    G_JassFramePoolRange(&pool, &range);
    FOR_LOOP(i, range) if (pool[i].inuse) sorted[count++] = (uint16_t)pool[i].id;
    qsort(sorted, count, sizeof(*sorted), G_CompareFrames);
    memset(children, 0, sizeof(children));
    FOR_LOOP(i, count) {
        uint32_t const parent = G_JassFrameById(sorted[i])->parent_id;
        if (!children[parent]++) first[parent] = (uint16_t)i;
    }
    layout.count = 0;
    for (uint32_t i = children[0]; i > 0; i--) stack[open++] = sorted[first[0] + i - 1];
    while (open || tops) {
        bool const last = !open;
        uint16_t const id = last ? top[--tops] : stack[--open];
        if (!last && G_JassFrameById(id)->on_top) {
            top[tops++] = id;
            continue;
        }
        layout.order[layout.count++] = id;
        for (uint32_t i = children[id]; i > 0; i--) stack[open++] = sorted[first[id] + i - 1];
    }
}

/* The two bars at the top, which a script can move (hud/script_console.c). */
static bool G_IsStockBar(jassFrame_t const *f) {
    return f->origin_type == JASS_FRAME_STOCK && (!strcmp(f->name, "UpperButtonBarFrame") || !strcmp(f->name, "ResourceBarFrame"));
}

/* The console's other frames are drawn by the HUD, which a script cannot move, so their places are the HUD's own. */
static rect_t G_StockFrameRect(jassFrame_t const *f) {
    int slot = f->origin_index;
    bool command = f->origin_type == 1, item = f->origin_type == 7; /* ORIGIN_FRAME_COMMAND_BUTTON, _ITEM_BUTTON */
    if (f->origin_type == JASS_FRAME_STOCK) {
        command = sscanf(f->name, "CommandButton_%2d", &slot) == 1;
        item = !command && sscanf(f->name, "InventoryButton_%1d", &slot) == 1;
    }
    if (command && slot >= 0 && slot < 12) { // the command card's buttons
        vec2_t const at = UI_CommandPosition(slot % 4, slot / 4);
        return (rect_t){ at.x, at.y, 0.039f, 0.039f };
    }
    if (item && slot >= 0 && slot < 6) { // the inventory's slots
        invSlotRect_t const at = HUD_InventorySlotRect((uint32_t)slot, 6);
        return (rect_t){ at.x, at.y, at.size, at.size };
    }
    if (G_IsStockBar(f)) return (rect_t){ *f->name == 'U' ? 0 : UI_BASE_WIDTH - f->width, 0, f->width, f->height };
    if (f->origin_type == 8) return (rect_t){ 0.009375f, 0.455f, 0.139375f, 0.138125f }; /* ORIGIN_FRAME_MINIMAP */
    if (f->origin_type == 16) /* ORIGIN_FRAME_PORTRAIT */
        return (rect_t){ WC3_HUD_PORTRAIT_X, WC3_HUD_PORTRAIT_Y, WC3_HUD_PORTRAIT_WIDTH, WC3_HUD_PORTRAIT_HEIGHT };
    return (rect_t){ 0, 0, UI_BASE_WIDTH, UI_BASE_HEIGHT };
}

/* The part of a frame at `at` of a line: 0 left or top, 1 the middle, 2 right or bottom. */
static float G_SpanAt(frameSpan_t const *span, uint32_t axis, uint32_t at) {
    if (at == FPP_MID) return (span->lo + span->hi) * 0.5f;
    return (at == FPP_MIN) == (axis == 0) ? span->lo : span->hi;
}

static bool G_LineHolds(jassFrameLine_t const *line) {
    jassFrame_t const *const to = line->used && line->relative_id ? seen[line->relative_id] : NULL;
    return line->used && (!line->relative_id || (to && to->serial == line->relative_serial));
}

/* A template's part without a place on an axis fills its parent, as a button's text and backdrops do. */
static bool G_FrameFillsParent(jassFrame_t const *f, jassFrameLine_t const *lines, uint32_t axis) {
    if (!f->def || !f->parent_id || f->origin_type >= 0 || lines[0].used || lines[1].used || lines[2].used) return false;
    return f->embedded || f->type == FT_TEXT || (axis ? f->height : f->width) <= 0.0f;
}

/* A frame this one hangs on along the axis that is not solved yet, 0 for none. */
static uint32_t G_NextOpenLine(jassFrame_t const *f, uint32_t axis) {
    jassFrameLine_t const *const lines = axis ? f->y : f->x;
    FOR_LOOP(i, FPP_COUNT) {
        if (!G_LineHolds(lines + i) || !lines[i].relative_id) continue;
        if (spans[axis][lines[i].relative_id].state == LINE_NEW) return lines[i].relative_id;
    }
    if (G_FrameFillsParent(f, lines, axis) && spans[axis][f->parent_id].state == LINE_NEW) return f->parent_id;
    return 0;
}

static float G_FrameExtent(jassFrame_t const *f, uint32_t axis) {
    float const scale = layout.box[f->id].scale, extent = axis ? f->height : f->width;
    if (extent > 0.0f || f->type != FT_TEXT) return MAX(extent, 0.0f) * scale;
    frameSpan_t const *const across = &spans[0][f->id];
    vec2_t const text = G_JassFrameTextSize(f, axis && across->placed ? (across->hi - across->lo) / scale : 0.0f);
    return (axis ? text.y : text.x) * scale;
}

/* Two lines at different parts of the frame give it its size; a line alone takes the frame's. */
static void G_PlaceSpan(jassFrame_t const *f, uint32_t axis) {
    jassFrameLine_t const *const lines = axis ? f->y : f->x;
    frameSpan_t *const span = &spans[axis][f->id];
    float at[FPP_COUNT] = { 0 };
    bool held[FPP_COUNT];
    span->state = LINE_DONE;
    if (f->origin_type >= 0 && !(G_IsStockBar(f) && (lines[0].used || lines[1].used || lines[2].used))) {
        rect_t const r = G_StockFrameRect(f);
        span->lo = axis ? UI_BASE_HEIGHT - r.y - r.h : r.x;
        span->hi = axis ? UI_BASE_HEIGHT - r.y : r.x + r.w;
        span->placed = true;
        return;
    }
    if (G_FrameFillsParent(f, lines, axis)) {
        frameSpan_t const *const parent = &spans[axis][f->parent_id];
        span->placed = parent->state == LINE_DONE && parent->placed, span->lo = parent->lo, span->hi = parent->hi;
        return;
    }
    FOR_LOOP(i, FPP_COUNT) {
        uint32_t const part = axis ? FPP_MAX - i : i; /* from low to high: an axis' y lines go from top to bottom */
        jassFrameLine_t const *const line = lines + part;
        frameSpan_t const *const to = &spans[axis][line->relative_id];
        /* A line to a frame that hangs on this one again holds nothing; nor does one to a frame without a place. */
        held[i] = G_LineHolds(line) && (!line->relative_id || (to->state == LINE_DONE && to->placed));
        if (!held[i]) continue;
        at[i] = !line->relative_id ? line->offset
            : G_SpanAt(to, axis, line->at) + line->offset * layout.box[f->id].scale;
    }
    span->placed = held[0] || held[1] || held[2];
    if (!span->placed) return;
    if (held[0] && held[2]) span->lo = at[0], span->hi = at[2];
    else if (held[0] && held[1]) span->lo = at[0], span->hi = 2.0f * at[1] - at[0];
    else if (held[1] && held[2]) span->hi = at[2], span->lo = 2.0f * at[1] - at[2];
    else {
        float const extent = G_FrameExtent(f, axis);
        span->lo = held[0] ? at[0] : held[2] ? at[2] - extent : at[1] - extent * 0.5f;
        span->hi = span->lo + extent;
    }
    if (span->hi < span->lo) span->hi = span->lo;
}

static void G_SolveAxis(uint32_t axis) {
    static uint16_t stack[MAX_JASS_FRAMES + 1];
    FOR_LOOP(i, layout.count) {
        uint32_t open = 0;
        if (spans[axis][layout.order[i]].state != LINE_NEW) continue;
        stack[open++] = layout.order[i];
        spans[axis][layout.order[i]].state = LINE_OPEN;
        while (open) { /* a frame opens once, so the stack holds each at most once */
            uint32_t const id = stack[open - 1], next = G_NextOpenLine(seen[id], axis);
            if (next) spans[axis][next].state = LINE_OPEN, stack[open++] = (uint16_t)next;
            else G_PlaceSpan(seen[id], axis), open--;
        }
    }
}

/* The console and what hangs in it goes with ShowInterface(false); the boards and a map's other frames stay. */
static bool G_FrameHidesInCinematic(jassFrame_t const *f) {
    return f->origin_type == JASS_FRAME_STOCK && *f->name && strncmp(f->name, "Leaderboard", 11) && strcmp(f->name, "Multiboard");
}

static void G_InheritFrames(frameView_t const *view) {
    uint32_t tooltip = view->hovered && seen[view->hovered] ? seen[view->hovered]->tooltip_id : 0;
    FOR_LOOP(i, layout.count) {
        jassFrame_t const *const f = seen[layout.order[i]];
        frameBox_t *const box = &layout.box[f->id], *const parent = f->parent_id ? &layout.box[f->parent_id] : NULL;
        box->scale = f->scale * (parent ? parent->scale : 1.0f);
        box->alpha = parent ? (uint8_t)((uint32_t)f->alpha * parent->alpha / 255u) : f->alpha;
        box->visible = (f->is_tooltip ? f->id == tooltip : f->visible) && (!parent || parent->visible) &&
                       !(view->cinematic && G_FrameHidesInCinematic(f));
    }
}

frameLayout_t const *G_LayOutJassFrames(frameView_t const *view) {
    jassFrame_t const *pool;
    uint32_t range;
    G_OrderFrames();
    G_JassFramePoolRange(&pool, &range);
    memset(seen, 0, sizeof(seen));
    FOR_LOOP(i, range) if (pool[i].inuse) seen[pool[i].id] = G_JassFrameFor((jassFrame_t *)pool + i, view->player);
    FOR_LOOP(axis, 2) memset(spans[axis], 0, (range + 1) * sizeof(*spans[axis]));
    G_InheritFrames(view);
    G_SolveAxis(0);
    G_SolveAxis(1); /* second: a wrapped text is as tall as its width makes it */
    FOR_LOOP(i, layout.count) {
        uint32_t const id = layout.order[i];
        frameSpan_t const *const x = &spans[0][id], *const y = &spans[1][id];
        frameBox_t *const box = &layout.box[id];
        box->placed = x->placed && y->placed;
        box->x = x->lo, box->w = x->hi - x->lo;
        box->y = UI_BASE_HEIGHT - y->hi, box->h = y->hi - y->lo;
    }
    return &layout;
}
