#include "g_local.h"
#include "script/handle_ids.h"
#include "common/ui_constants.h"
#include "script/texttag.h"
#include "script/multiboard.h"

/* One TE_TEXT_TAG's values, worked out once by G_SendTextTag and written again for each client that a tag shown to
 * only some players goes to (gi.unicast drains the message buffer). */
typedef struct {
    vec3_t origin;
    int32_t id, attached, font;
    uint32_t visible, life_ms, fade_ms;
    color32_t color;
} textTagMsg_t;

static int32_t multiboard_index(multiboard_t const *board) {
    uintptr_t ptr = (uintptr_t)board, base = (uintptr_t)level.multiboards;
    size_t span = sizeof(level.multiboards);
    if (!board || ptr < base || ptr >= base + span ||
        (ptr - base) % sizeof(*board) != 0 || !board->inuse) return -1;
    return (int32_t)((ptr - base) / sizeof(*board));
}

static int32_t texttag_index(texttag_t const *tag) {
    uintptr_t ptr = (uintptr_t)tag, base = (uintptr_t)level.texttags;
    size_t span = sizeof(level.texttags);
    if (!tag || ptr < base || ptr >= base + span ||
        (ptr - base) % sizeof(*tag) != 0 || !tag->inuse) return -1;
    return (int32_t)((ptr - base) / sizeof(*tag));
}

/* Dirty/visibility bits address client slots, while JASS players use WC3 numbers. */
static uint32_t multiboard_client_mask(uint32_t player) {
    FOR_LOOP(i, MIN((uint32_t)game.max_clients, (uint32_t)MAX_CLIENTS))
        if (game.clients[i].ps.number == player) return 1u << i;
    return 0;
}

static uint32_t multiboard_all_client_mask(void) {
    uint32_t count = MIN((uint32_t)game.max_clients, (uint32_t)MAX_CLIENTS);
    return count ? (uint32_t)((1ull << count) - 1ull) : 0;
}

/* Cells live in one block of exactly rows*cols. Retail documents no size limit: the 1.29.2 World Editor GUI stops at
 * 32 rows and 28 columns (TriggerData.txt _MultiboardSetRowCount_Limits/_MultiboardSetColumnCount_Limits), and maps
 * pass more through JASS (Warlock 0.99c asks for 31 columns). The only refusal is a block one gi.MemAlloc(long) call
 * cannot hold on every platform (MAX_MULTIBOARD_CELLS). Cells both sizes share keep their content; new cells start
 * shown and empty. */
bool G_ResizeMultiboard(multiboard_t *board, uint32_t rows, uint32_t cols) {
    uint64_t count = (uint64_t)rows * cols;
    struct gmultiboardcell_s *cells = NULL;
    if (count > MAX_MULTIBOARD_CELLS) {
        fprintf(stderr, "WC3 multiboard: %u x %u cells exceed the allocator's size; keeping %u x %u\n",
                (unsigned)rows, (unsigned)cols, (unsigned)board->rows, (unsigned)board->cols);
        return false;
    }
    if (count) cells = gi.MemAlloc((long)(count * sizeof(*cells)));
    FOR_LOOP(row, rows) FOR_LOOP(col, cols) {
        struct gmultiboardcell_s *cell = &cells[row * cols + col];
        if (row < board->rows && col < board->cols) *cell = board->cells[row * board->cols + col];
        else cell->show_value = cell->show_icon = true;
    }
    if (board->cells) gi.MemFree(board->cells);
    board->cells = cells;
    ARRAY_COUNT(board->cells) = (uint32_t)count;
    board->rows = rows;
    board->cols = cols;
    return true;
}

multiboard_t *G_AllocMultiboard(void) {
    FOR_LOOP(i, MAX_MULTIBOARDS) if (!level.multiboards[i].inuse) {
        multiboard_t *board = &level.multiboards[i];
        memset(board, 0, sizeof(*board));
        board->inuse = true;
        board->serial = ++level.board_serial;
        board->script_id = G_AllocJassObjectId(NULL);
        return board;
    }
    return NULL;
}

/* A board's lifetime for G_JassHandleSerial (jassHost_t.HandleSerial): 0 once G_FreeMultiboard clears the slot, so
 * a destroyed board's handle no longer names the board created in its slot, as in 1.29.2. BattleShips PRO's vote
 * countdown cut its new kill board's 11th row (Player 12) through the old handle. 0 for anything but a board slot. */
uint32_t G_MultiboardSerial(handle_t value) {
    uintptr_t const ptr = (uintptr_t)value, base = (uintptr_t)level.multiboards;
    bool const slot = ptr >= base && ptr < base + sizeof(level.multiboards) && !((ptr - base) % sizeof(multiboard_t));
    return slot ? ((multiboard_t const *)value)->serial : 0;
}

void G_FreeMultiboard(multiboard_t *board) {
    int32_t index = multiboard_index(board);
    if (index < 0) return;
    FOR_LOOP(i, MAX_MULTIBOARD_ITEMS) {
        multiboardItem_t *item = &level.multiboard_items[i];
        if (item->inuse && item->board == index) item->board = -1;
    }
    level.multiboard_dirty_clients |= board->displayed_clients;
    if (board->cells) gi.MemFree(board->cells);
    G_EndJassNumber(board->script_id);
    memset(board, 0, sizeof(*board));
}

/* Map replacement and shutdown clear `level` wholesale; release every board's cell block first. */
void G_ClearMultiboardRegistry(void) {
    FOR_LOOP(i, MAX_MULTIBOARDS) {
        multiboard_t *board = &level.multiboards[i];
        if (board->cells) gi.MemFree(board->cells);
        board->cells = NULL;
        ARRAY_COUNT(board->cells) = 0;
    }
}

void G_SetMultiboardDisplayed(multiboard_t *board, player_t *player, bool displayed) {
    uint32_t mask;
    if (multiboard_index(board) < 0) return;
    mask = player ? multiboard_client_mask(PLAYER_NUM(player)) : multiboard_all_client_mask();
    if (displayed) {
        /* The multiboard slot belongs to the viewer, not to the board. A
         * displayed map board replaces the previously visible board. */
        FOR_LOOP(i, MAX_MULTIBOARDS) {
            multiboard_t *other = &level.multiboards[i];
            if (other != board && other->inuse) other->displayed_clients &= ~mask;
        }
        board->displayed_clients |= mask;
    } else board->displayed_clients &= ~mask;
    level.multiboard_dirty_clients |= mask;
}

bool G_IsMultiboardDisplayed(multiboard_t const *board, player_t const *player) {
    uint32_t mask;
    if (!board || !board->inuse) return false;
    if (player) return board->displayed_clients & multiboard_client_mask(PLAYER_NUM(player));
    mask = multiboard_all_client_mask();
    return mask && (board->displayed_clients & mask) == mask;
}

void G_SuppressMultiboardDisplay(player_t *player, bool suppress) {
    uint32_t mask = player ? multiboard_client_mask(PLAYER_NUM(player)) : multiboard_all_client_mask();
    if (suppress) level.multiboard_suppressed_clients |= mask;
    else level.multiboard_suppressed_clients &= ~mask;
    level.multiboard_dirty_clients |= mask;
}

bool G_IsMultiboardSuppressed(player_t const *player) {
    uint32_t mask = player ? multiboard_client_mask(PLAYER_NUM(player)) : multiboard_all_client_mask();
    return mask && (level.multiboard_suppressed_clients & mask) == mask;
}

multiboard_t *G_VisibleMultiboard(uint32_t client_index) {
    uint32_t mask;
    if (client_index >= (uint32_t)game.max_clients || client_index >= MAX_CLIENTS) return NULL;
    mask = 1u << client_index;
    if (level.multiboard_suppressed_clients & mask) return NULL;
    FOR_LOOP(i, MAX_MULTIBOARDS)
        if (level.multiboards[i].inuse && (level.multiboards[i].displayed_clients & mask))
            return &level.multiboards[i];
    return NULL;
}

void G_SetMultiboardMinimized(multiboard_t *board, player_t *player, bool minimized) {
    uint32_t mask;
    if (multiboard_index(board) < 0) return;
    mask = player ? multiboard_client_mask(PLAYER_NUM(player)) : multiboard_all_client_mask();
    if (minimized) board->minimized_clients |= mask; else board->minimized_clients &= ~mask;
    level.multiboard_dirty_clients |= mask;
}

bool G_IsMultiboardMinimized(multiboard_t const *board, player_t const *player) {
    uint32_t mask;
    if (!board || !board->inuse) return false;
    if (player) return board->minimized_clients & multiboard_client_mask(PLAYER_NUM(player));
    mask = multiboard_all_client_mask();
    return mask && (board->minimized_clients & mask) == mask;
}

void G_MarkMultiboardDirty(multiboard_t const *board) {
    if (multiboard_index(board) < 0) return;
    level.multiboard_dirty_clients |= board->displayed_clients ? board->displayed_clients : multiboard_all_client_mask();
}

/* Negative counts empty the board, as before; there is no upper clamp (see G_ResizeMultiboard). */
void G_MultiboardSetRowCount(multiboard_t *board, int32_t count) {
    if (multiboard_index(board) >= 0 && G_ResizeMultiboard(board, (uint32_t)MAX(count, 0), board->cols))
        G_MarkMultiboardDirty(board);
}

void G_MultiboardSetColumnCount(multiboard_t *board, int32_t count) {
    if (multiboard_index(board) >= 0 && G_ResizeMultiboard(board, board->rows, (uint32_t)MAX(count, 0)))
        G_MarkMultiboardDirty(board);
}

struct gmultiboardcell_s *G_MultiboardCell(multiboard_t *board, int32_t row, int32_t col) {
    if (multiboard_index(board) < 0 || row < 0 || col < 0) return NULL;
    if ((uint32_t)row >= board->rows || (uint32_t)col >= board->cols) return NULL;
    return &board->cells[(uint32_t)row * board->cols + (uint32_t)col];
}

multiboardItem_t *G_MultiboardGetItem(multiboard_t *board, int32_t row, int32_t col) {
    int32_t board_id = multiboard_index(board);
    if (board_id < 0 || !G_MultiboardCell(board, row, col)) return NULL;
    FOR_LOOP(i, MAX_MULTIBOARD_ITEMS) if (!level.multiboard_items[i].inuse) {
        multiboardItem_t *item = &level.multiboard_items[i];
        memset(item, 0, sizeof(*item));
        item->inuse = true;
        item->refs = 1;
        item->script_id = G_AllocJassObjectId(NULL);
        item->board = board_id;
        item->row = row;
        item->col = col;
        return item;
    }
    return NULL;
}

void G_MultiboardReleaseItem(multiboardItem_t *item) {
    uintptr_t ptr = (uintptr_t)item, base = (uintptr_t)level.multiboard_items;
    size_t span = sizeof(level.multiboard_items);
    if (!item || ptr < base || ptr >= base + span ||
        (ptr - base) % sizeof(*item) != 0 || !item->inuse) return;
    if (item->refs > 1) { item->refs--; return; }
    G_EndJassNumber(item->script_id);
    memset(item, 0, sizeof(*item));
}

multiboard_t *G_MultiboardItemBoard(multiboardItem_t const *item) {
    if (!item || !item->inuse || item->board < 0 || item->board >= MAX_MULTIBOARDS) return NULL;
    return level.multiboards[item->board].inuse ? &level.multiboards[item->board] : NULL;
}

texttag_t *G_AllocTextTag(void) {
    FOR_LOOP(i, MAX_TEXTTAGS) if (!level.texttags[i].inuse) {
        texttag_t *tag = &level.texttags[i];
        uint32_t generation = tag->generation + 1;
        memset(tag, 0, sizeof(*tag));
        tag->inuse = true;
        tag->generation = generation ? generation : 1;
        tag->visible_clients = multiboard_all_client_mask();
        tag->permanent = true;
        tag->color = MAKE(color32_t, 255, 255, 255, 255);
        tag->height = 0.024f;
        return tag;
    }
    return NULL;
}

void G_FreeTextTag(texttag_t *tag) {
    uint32_t generation;
    if (texttag_index(tag) < 0) return;
    G_TextTagPresentation(tag, true);
    generation = tag->generation;
    memset(tag, 0, sizeof(*tag));
    tag->generation = generation;
}

/* 1.29.2 ends a text tag that is not permanent when its age reaches its lifespan, and its slot of the 100 is free
 * again, as after DestroyTextTag; maps float damage and bounty texts this way and never destroy them. Only the client
 * faded such a tag: the game kept its slot, and the 101st CreateTextTag of a game ended its thread with "texttag
 * registry is full". The age also makes a later update send what is left of the lifespan, not all of it again. */
void G_RunTextTags(void) {
    FOR_LOOP(i, MAX_TEXTTAGS) {
        texttag_t *tag = &level.texttags[i];
        if (!tag->inuse || tag->suspended) continue;
        tag->age += FRAMETIME / 1000.0f;
        if (!tag->permanent && tag->age >= tag->lifespan) G_FreeTextTag(tag);
    }
}

static uint32_t texttag_color_bits(color32_t color) {
    return (uint32_t)color.r | ((uint32_t)color.g << 8) |
           ((uint32_t)color.b << 16) | ((uint32_t)color.a << 24);
}

void G_TextTagPresentation(texttag_t *tag, bool remove) {
    int32_t index = texttag_index(tag);
    uint32_t visible_players = 0;
    if (index < 0) return;
    FOR_LOOP(i, MIN((uint32_t)game.max_clients, (uint32_t)MAX_CLIENTS)) {
        uint32_t player = game.clients[i].ps.number;
        if ((tag->visible_clients & (1u << i)) && player < 32)
            visible_players |= 1u << player;
    }
    G_SendTextTag(tag, index, visible_players, remove);
}

/* Whether every connected player draws the tag: the client shows a tag only to the players in its mask
 * (cl_tent.c), so then one message serves every machine. */
static bool texttag_shown_to_all(uint32_t visible_players) {
    FOR_LOOP(i, MIN((uint32_t)game.max_clients, (uint32_t)MAX_CLIENTS)) {
        gameClient_t const *client = &game.clients[i];
        uint32_t const number = client->ps.number;
        if (client->connected && (number >= 32 || !(visible_players & (1u << number)))) return false;
    }
    return true;
}

static void texttag_write(texttag_t const *tag, textTagMsg_t const *m, bool remove) {
    gi.Write(PF_BYTE, &(int32_t){ svc_temp_entity });
    gi.Write(PF_BYTE, &(int32_t){ TE_TEXT_TAG });
    gi.Write(PF_SHORT, &m->id);
    gi.Write(PF_LONG, &(int32_t){ (int32_t)tag->generation });
    gi.Write(PF_BYTE, &(int32_t){ remove ? 0 : 1 });
    if (!remove) {
        gi.Write(PF_LONG, &(int32_t){ (int32_t)m->visible });
        gi.Write(PF_POSITION, &m->origin);
        gi.Write(PF_LONG, &m->attached);
        gi.Write(PF_FLOAT, &tag->height_offset);
        gi.Write(PF_STRING, tag->text);
        gi.Write(PF_LONG, &(int32_t){ (int32_t)texttag_color_bits(m->color) });
        gi.Write(PF_SHORT, &m->font);
        /* The exact em, which the font's whole size rounds by up to 1.2 px at 720 lines: 1.29.2 scales a tag's steps
         * to its height rounded to the pixel, 33 px for size 20, where font size 28 is 33.6 (#1403). */
        gi.Write(PF_FLOAT, &(float){ tag->height * UI_BASE_HEIGHT });
        gi.Write(PF_LONG, &(int32_t){ (int32_t)m->life_ms });
        gi.Write(PF_LONG, &(int32_t){ (int32_t)m->fade_ms });
        /* The client draws these in canvas units a second; a JASS velocity is the share of the viewport's height a
         * second (1.29.2: 0.04 rose 35 px/s at 900 lines, issue #739). Sent as it stood, it rose 1/0.6 too fast. */
        gi.Write(PF_FLOAT, &(float){ tag->suspended ? 0 : tag->xvel * UI_BASE_HEIGHT });
        gi.Write(PF_FLOAT, &(float){ tag->suspended ? 0 : tag->yvel * UI_BASE_HEIGHT });
        gi.Write(PF_BYTE, &(int32_t){ tag->permanent || tag->suspended });
    }
}

void G_SendTextTag(texttag_t const *tag, int32_t id, uint32_t visible_players, bool remove) {
    textTagMsg_t m = { .id = id, .attached = -1, .visible = visible_players };
    float lifetime, fadepoint;
    if (!gi.Write || !gi.multicast) return;
    if (!remove && (!tag->has_text || !tag->has_position || !tag->text[0] ||
                    !gi.RegisterMedia || tag->height <= 0.0f)) return;

    if (tag->unit && tag->unit->inuse) {
        m.origin = tag->unit->s.origin;
        m.origin.z += tag->height_offset;
        m.attached = (int32_t)(tag->unit - globals.edicts);
    } else {
        m.origin.x = tag->x;
        m.origin.y = tag->y;
        m.origin.z = CM_GetHeightAtPoint(tag->x, tag->y) + tag->height_offset;
    }
    /* The height is a share of the viewport's height, and 1.29.2 drew the font that tall: lines of size 15 (0.0345)
     * were 25-26 px apart at 720 lines. The factor was 500 font coordinates, 5/6 of the canvas (issue #781). */
    m.font = remove ? 0 : GI_FontIndex(&gi, Theme_String("MasterFont", "Fonts\\FRIZQT__.TTF"),
                                       (uint32_t)MAX(1.0f, tag->height * UI_BASE_HEIGHT * UI_FONT_COORD_SCALE + 0.5f));
    if (!remove && (m.font <= 0 || m.font >= MAX_FONTSTYLES)) return;

    float const age = MAX(0.0f, tag->age);
    lifetime = MAX(0.0f, tag->lifespan - age);
    fadepoint = MAX(0.0f, MIN(tag->fadepoint - age, lifetime));
    /* A hold sends a still label at its current opacity. Resume fades from that opacity over the time left. */
    m.color = tag->color;
    if (!tag->permanent && age > tag->fadepoint && tag->lifespan > tag->fadepoint)
        m.color.a = (uint8_t)(tag->color.a * lifetime / (tag->lifespan - tag->fadepoint));
    if (tag->suspended) lifetime = fadepoint = 0.0f;
    m.life_ms = (uint32_t)(lifetime * 1000.0f + 0.5f);
    m.fade_ms = (uint32_t)(fadepoint * 1000.0f + 0.5f);
    if (remove || texttag_shown_to_all(visible_players)) {
        texttag_write(tag, &m, remove);
        gi.multicast(&m.origin, MULTICAST_ALL);
        return;
    }
    /* A tag shown to some players only (SetTextTagVisibility under GetLocalPlayer, a mine's worker count) was
     * multicast with the mask the client applied when drawing, so its text, spot and unit reached every machine
     * (#2202, docs/architecture/fog-leaks.md). Each player's machine now gets only what it draws: the tag, or the
     * removal of a copy it was shown before. A computer's entity takes it for the replay's view of that player. */
    FOR_LOOP(i, MIN((uint32_t)game.max_clients, (uint32_t)MAX_CLIENTS)) {
        gameClient_t *client = &game.clients[i];
        uint32_t const number = client->ps.number;
        edict_t *ent = G_GetPlayerEntityByNumber(number);
        if (!ent || ent->client != client) continue;
        texttag_write(tag, &m, number >= 32 || !(visible_players & (1u << number)));
        gi.unicast(ent);
    }
}

void G_SetTextTagVisible(texttag_t *tag, player_t *player, bool visible) {
    uint32_t mask;
    if (texttag_index(tag) < 0) return;
    mask = player ? multiboard_client_mask(PLAYER_NUM(player)) : multiboard_all_client_mask();
    if (visible) tag->visible_clients |= mask; else tag->visible_clients &= ~mask;
    G_TextTagPresentation(tag, false);
}

bool G_IsTextTagVisible(texttag_t const *tag, player_t const *player) {
    uint32_t mask;
    if (!tag || !tag->inuse) return false;
    if (player) return tag->visible_clients & multiboard_client_mask(PLAYER_NUM(player));
    mask = multiboard_all_client_mask();
    return mask && (tag->visible_clients & mask) == mask;
}
