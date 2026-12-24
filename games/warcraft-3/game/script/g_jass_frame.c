/* g_jass_frame.c — Server-side Reforged 1.31+ Blz*Frame* registry and BlzLoadTOCFile. */
#include "g_jass_frame.h"
#include "core/map_control.h"
#include "hud/hud_local.h"
#include "hud/script_frames.h"
#include "jass/jass.h"
#include "script/frame_popup.h"
#include "script/frame_text.h"

#define JASS_FRAME_PARTS 128u // frames; UI_CloneFrameTree's limit for one template

static jassFrame_t g_jass_frames[MAX_JASS_FRAMES];
static uint32_t g_jass_frame_high_water, first_free, frame_serial, frame_revision, order_revision;
/* Of the last frame each place held: the tick of its creation or later. A saved game keeps triggers of frames that are
 * gone when it is loaded, and the clock tells those from the frames its map makes then. */
static uint32_t stamps[MAX_JASS_FRAMES];

/* The frames of the template used last: a map makes hundreds from one, and finding them reads every FDF frame. */
static struct {
    UINAME name;
    frameDef_t const *parts[JASS_FRAME_PARTS];
    uint32_t count;
} last_template;

#define MISSING_TEMPLATES 16 // names no FDF file of the game has, not looked for again until a map brings files
static UINAME missing_templates[MISSING_TEMPLATES];
static uint32_t next_missing;

_Static_assert(!(MAX_JASS_FRAMES & (MAX_JASS_FRAMES - 1)), "a key holds the frame's place in its low bits");

static void G_JassFrameFreeCopies(jassFrame_t *f) {
    while (f->copies) {
        jassFrameCopy_t *const copy = f->copies;
        f->copies = copy->next;
        gi.MemFree(copy);
    }
}

void G_ClearJassFrames(void) {
    FOR_LOOP(i, g_jass_frame_high_water) G_JassFrameFreeCopies(g_jass_frames + i);
    memset(g_jass_frames, 0, g_jass_frame_high_water * sizeof(*g_jass_frames));
    memset(stamps, 0, sizeof(stamps));
    memset(&last_template, 0, sizeof(last_template));
    memset(missing_templates, 0, sizeof(missing_templates));
    g_jass_frame_high_water = first_free = 0;
    G_JassFrameReordered();
    G_ForgetFrameFonts();
    G_ForgetScriptFrames();
}

uint32_t G_JassFrameRevision(void) { return frame_revision; }
uint32_t G_JassFrameOrderRevision(void) { return order_revision; }
void G_JassFrameMoved(void) { frame_revision++; }
void G_JassFrameReordered(void) { frame_revision++, order_revision++; }

void G_JassFrameTouch(jassFrame_t *written) {
    written->style = ++frame_revision;
    /* Its button draws a part's art, and a part's text goes grey with the button. */
    jassFrame_t *const button = written->embedded ? G_JassFrameById(written->parent_id) : NULL;
    if (button) button->style = frame_revision;
    for (jassFrameCopy_t *copy = button ? button->copies : NULL; copy; copy = copy->next) copy->frame.style = frame_revision;
}

static jassFrame_t *G_JassFrameAlloc(void) {
    for (uint32_t i = first_free; i < MAX_JASS_FRAMES; i++) {
        if (!g_jass_frames[i].inuse) {
            jassFrame_t *f = &g_jass_frames[i];
            first_free = i + 1;
            memset(f, 0, sizeof(*f));
            f->inuse = true;
            f->id = i + 1;
            stamps[i] = MAX(stamps[i] + 1, level.time / FRAMETIME + 1);
            f->key = stamps[i] * MAX_JASS_FRAMES + i;
            f->serial = ++frame_serial;
            f->origin_type = -1;
            f->visible = true;
            f->enabled = true;
            f->scale = 1.0f;
            f->alpha = 255;
            f->text_color = 0xFFFFFFFFu;
            f->vertex_color = 0xFFFFFFFFu;
            G_JassFrameReordered();
            f->style = frame_revision;
            if (i + 1 > g_jass_frame_high_water) g_jass_frame_high_water = i + 1;
            return f;
        }
    }
    static bool told;
    if (!told) fprintf(stderr, "WC3: BlzCreateFrame pool full (%u frames)\n", (unsigned)MAX_JASS_FRAMES);
    told = true;
    return NULL;
}

jassFrame_t *G_JassFrameByKey(uint32_t key) {
    jassFrame_t *const f = G_JassFrameById(key % MAX_JASS_FRAMES + 1);
    return f && f->key == key ? f : NULL;
}

bool G_JassFrameHasMachine(gameClient_t const *client) {
    return client->connected || (client->mapplayer && client->jass.controller == MAP_CONTROL_USER);
}

static jassFrameCopy_t *G_JassFrameCopyOf(jassFrame_t const *frame, uint32_t player) {
    jassFrameCopy_t *copy = frame->copies;
    while (copy && copy->player != player) copy = copy->next;
    return copy;
}

jassFrame_t *G_JassFrameFor(jassFrame_t *frame, uint32_t player) {
    jassFrameCopy_t *const copy = frame ? G_JassFrameCopyOf(frame, player) : NULL;
    return copy ? &copy->frame : frame;
}

/* Where one plays alone, what a script reads is what he has on his screen, as on his own machine. */
jassFrame_t *G_JassFrameRead(jassFrame_t *frame) {
    gameClient_t const *only = NULL;
    if (currentplayer) return G_JassFrameFor(frame, PLAYER_NUM(currentplayer));
    if (!frame || !frame->copies) return frame;
    FOR_LOOP(i, game.max_clients) {
        if (!game.clients[i].connected) continue;
        if (only) return frame;
        only = game.clients + i;
    }
    return only ? G_JassFrameFor(frame, only->ps.number) : frame;
}

/* What a player's context writes. Nobody sees a computer's frames, so a write for one is dropped, and where only one
 * plays his are everybody's: no copy is made then. */
static jassFrame_t *G_JassFrameWrittenAlone(jassFrame_t *frame, uint32_t player) {
    uint32_t machines = 0;
    bool seen = false;
    FOR_LOOP(i, game.max_clients) {
        if (!G_JassFrameHasMachine(game.clients + i)) continue;
        machines++;
        seen |= game.clients[i].ps.number == player;
    }
    if (!seen) return machines ? NULL : frame;
    if (machines == 1) return frame;
    jassFrameCopy_t *copy = G_JassFrameCopyOf(frame, player);
    if (copy) return &copy->frame;
    if (!(copy = gi.MemAlloc(sizeof(*copy)))) return NULL;
    *copy = (jassFrameCopy_t){ .next = frame->copies, .player = player, .frame = *frame };
    copy->frame.copies = NULL;
    frame->copies = copy;
    return &copy->frame;
}

jassFrame_t *G_JassFrameWritten(jassFrame_t *frame, jassFrame_t *last) {
    if (!frame || !frame->inuse) return NULL;
    if (currentplayer) return last ? NULL : G_JassFrameWrittenAlone(frame, PLAYER_NUM(currentplayer));
    if (!last) return frame;
    jassFrameCopy_t *const next = last == frame ? frame->copies
        : ((jassFrameCopy_t *)((uint8_t *)last - offsetof(jassFrameCopy_t, frame)))->next;
    return next ? &next->frame : NULL;
}

bool G_JassFrameIsSimple(jassFrame_t const *f) {
    return f->type == FT_SIMPLEFRAME || f->type == FT_SIMPLESTATUSBAR || f->type == FT_SIMPLEBUTTON ||
           f->type == FT_SIMPLECHECKBOX || f->type == FT_TEXTURE || f->type == FT_STRING;
}

bool G_JassFrameIsButton(jassFrame_t const *f) {
    switch (f->type) {
        case FT_BUTTON: case FT_TEXTBUTTON: case FT_GLUETEXTBUTTON: case FT_GLUEBUTTON: case FT_SIMPLEBUTTON:
        case FT_CHECKBOX: case FT_GLUECHECKBOX: case FT_SIMPLECHECKBOX: case FT_SLIDER:
        case FT_POPUPMENU: case FT_GLUEPOPUPMENU: return true;
        default: return false;
    }
}

bool G_JassFrameIsSlider(jassFrame_t const *f) { return f->type == FT_SLIDER || f->type == FT_SCROLLBAR; }

bool G_JassFrameIsEdit(jassFrame_t const *f) {
    return f->type == FT_EDITBOX || f->type == FT_GLUEEDITBOX || f->type == FT_SLASHCHATBOX;
}

jassFrame_t *G_JassFrameById(uint32_t id) {
    if (!id || id > MAX_JASS_FRAMES) return NULL;
    return g_jass_frames[id - 1].inuse ? &g_jass_frames[id - 1] : NULL;
}

jassFrame_t *G_JassFrameFromHandle(handle_t h) {
    jassFrame_t *f = (jassFrame_t *)h;
    if (!f || f < g_jass_frames || f >= g_jass_frames + MAX_JASS_FRAMES) return NULL;
    if ((uintptr_t)((uint8_t *)f - (uint8_t *)g_jass_frames) % sizeof(jassFrame_t) != 0) return NULL;
    return f->inuse ? f : NULL;
}

static bool G_FDFNames(cstring_t path, cstring_t name) {
    char quoted[sizeof(UINAME) + 3];
    uint32_t size = 0;
    char *const text = Game_ReadAsset(&gi, path, GAME_ASSET_READ, &size);
    size_t const length = (size_t)snprintf(quoted, sizeof(quoted), "\"%s\"", name);
    bool found = false;
    for (uint32_t i = 0; text && !found && i + length <= size; i++) found = !memcmp(text + i, quoted, length);
    if (text) gi.MemFree(text);
    return found;
}

/* Retail has every template of its own interface loaded, which are more than our pool holds; the file with a wanted
 * one is loaded when a map asks for it, by the list the game has of them. */
static frameDef_t const *G_JassFrameFindTemplate(cstring_t name) {
    static cstring_t const list = "UI\\FrameDef\\FrameDef.toc";
    static uint32_t depth; /* the file may inherit from yet another one */
    frameDef_t const *tpl = UI_FindFrame(name);
    FOR_LOOP(i, tpl ? 0 : MISSING_TEMPLATES) if (!strcmp(missing_templates[i], name)) return NULL;
    if (tpl || depth >= 4) return tpl;
    /* Noted before the search: a file that inherits the name without having it must not search again. */
    char *const missing = missing_templates[next_missing++ % MISSING_TEMPLATES];
    strlcpy(missing, name, sizeof(UINAME));
    depth++;
    uint32_t size = 0;
    char *const files = Game_ReadAsset(&gi, list, GAME_ASSET_READ, &size);
    for (uint32_t at = 0; files && !tpl && at < size;) {
        PATHSTR path;
        uint32_t length = 0;
        for (; at < size && files[at] != '\n' && files[at] != '\r'; at++) if (length + 1 < sizeof(path)) path[length++] = files[at];
        path[length] = '\0', at++;
        if (length && G_FDFNames(path, name) && UI_EnsureFDF(path)) tpl = UI_FindFrame(name);
    }
    if (files) gi.MemFree(files);
    depth--;
    if (tpl) missing[0] = '\0';
    return tpl;
}

static bool G_LoadInherited(cstring_t name) { return G_JassFrameFindTemplate(name) != NULL; }

bool G_LoadTOCFile(cstring_t toc_path) {
    uint32_t size = 0;
    char *raw;
    char *p;
    bool loaded_any = false, failed = false;

    if (!toc_path || !*toc_path) return false;
    UI_SetTemplateLoader(G_LoadInherited);
    last_template.count = 0, last_template.name[0] = '\0'; /* it may bring what was missing */
    memset(missing_templates, 0, sizeof(missing_templates));
    raw = Game_ReadAsset(&gi, toc_path, GAME_ASSET_READ, &size);
    if (!raw || !size) {
        if (raw) gi.MemFree(raw);
        return false;
    }
    {
        char *copy = gi.MemAlloc((long)(size + 1));
        memcpy(copy, raw, size);
        copy[size] = '\0';
        gi.MemFree(raw);
        p = copy;
        if (size >= 3 && (uint8_t)p[0] == 0xEF && (uint8_t)p[1] == 0xBB && (uint8_t)p[2] == 0xBF) p += 3;
        while (*p) {
            char *line = p;
            char *end;
            while (*p && *p != '\n' && *p != '\r') p++;
            end = p;
            while (*p == '\n' || *p == '\r') p++;
            while (line < end && (*line == ' ' || *line == '\t')) line++;
            while (end > line && (end[-1] == ' ' || end[-1] == '\t')) end--;
            *end = '\0';
            if (!*line || (line[0] == '/' && line[1] == '/')) continue;
            if (UI_EnsureFDF(line)) loaded_any = true;
            else failed = true;
        }
        gi.MemFree(copy);
    }
    return loaded_any && !failed;
}

jassFrame_t *G_JassFrameGetOrigin(int32_t origin_type, int32_t index) {
    jassFrame_t *f;
    if (origin_type < 0 || index < 0) return NULL;
    FOR_LOOP(i, g_jass_frame_high_water) {
        jassFrame_t *cand = &g_jass_frames[i];
        if (cand->inuse && cand->origin_type == origin_type && cand->origin_index == index) return cand;
    }
    f = G_JassFrameAlloc();
    if (!f) return NULL;
    f->origin_type = origin_type;
    f->origin_index = index;
    snprintf(f->name, sizeof(f->name), "OriginFrame_%d_%d", (int)origin_type, (int)index);
    strlcpy(f->type_name, "ORIGIN", sizeof(f->type_name));
    if (origin_type == 0 || origin_type == 17) { /* ORIGIN_FRAME_GAME_UI, ORIGIN_FRAME_WORLD_FRAME */
        f->width = 0.8f;
        f->height = 0.6f;
    }
    return f;
}

static void G_JassFrameSeed(jassFrame_t *f, frameDef_t const *tpl) {
    bool const names_a_part = UI_FindChildFrame((frameDef_t *)tpl, tpl->Text) != NULL; /* a button's ButtonText */
    if (tpl->Width > 0.0f) f->width = tpl->Width;
    if (tpl->Height > 0.0f) f->height = tpl->Height;
    if (tpl->Text && *tpl->Text && !f->text[0] && !names_a_part) strlcpy(f->text, tpl->Text, sizeof(f->text));
    if (f->type == FT_NONE) f->type = tpl->Type;
    f->visible = !tpl->hidden, f->enabled = !tpl->disabled;
    f->value = tpl->CheckBox.Checked ? 1.0f : tpl->Slider.InitialValue;
    if (tpl->Slider.MaxValue > tpl->Slider.MinValue)
        f->has_min_max = true, f->min_value = tpl->Slider.MinValue, f->max_value = tpl->Slider.MaxValue;
    f->step_size = tpl->Slider.StepSize;
    f->def = tpl;
}

/* The template's anchors to the frames made with it. An anchor to a frame outside it holds to the parent. */
static void G_JassFrameSeedLines(jassFrame_t *f, frameDef_t const *const *parts, uint32_t const *ids, uint32_t count) {
    FOR_LOOP(i, 2 * FPP_COUNT) {
        framePoint_t const *const from = i < FPP_COUNT ? f->def->Points.x + i : f->def->Points.y + i - FPP_COUNT;
        jassFrameLine_t *const line = i < FPP_COUNT ? f->x + i : f->y + i - FPP_COUNT;
        if (!from->used || from->targetPos >= FPP_COUNT) continue;
        *line = (jassFrameLine_t){ .at = from->targetPos, .relative_id = f->parent_id,
                                   .offset = from->offset };
        FOR_LOOP(k, count) if (from->relativeTo && parts[k] == from->relativeTo) line->relative_id = ids[k];
        jassFrame_t const *const to = line->relative_id == f->id ? NULL : G_JassFrameById(line->relative_id);
        line->used = to != NULL, line->relative_serial = to ? to->serial : 0;
    }
}

/* The FDF frame of that name and all within it, itself first. */
static frameDef_t const *G_JassFrameTemplate(cstring_t name) {
    if (!name || !*name) return NULL;
    if (!strcmp(last_template.name, name)) return last_template.count ? last_template.parts[0] : NULL;
    last_template.count = 0, last_template.name[0] = '\0';
    if (strlen(name) >= sizeof(last_template.name)) return NULL; /* no FDF name is that long */
    frameDef_t const *const tpl = G_JassFrameFindTemplate(name);
    strlcpy(last_template.name, name, sizeof(last_template.name));
    if (!tpl) return NULL;
    last_template.count = MIN(UI_CollectFrameTreeRecursiveEx(tpl, last_template.parts, JASS_FRAME_PARTS, true), JASS_FRAME_PARTS);
    return tpl;
}

static uint8_t G_JassFrameType(cstring_t name) {
    extern cstring_t FrameType[];
    if (!strcasecmp(name, "SCRIPTDIALOGBUTTON")) return FT_GLUETEXTBUTTON;
    if (!strcasecmp(name, "STATUSBAR")) return FT_SPRITE; /* a model whose animation the value winds on */
    for (uint32_t i = FT_BACKDROP; i <= FT_STRINGLIST && FrameType[i]; i++) if (!strcasecmp(FrameType[i], name)) return i;
    return FT_NONE;
}

jassFrame_t *G_JassFrameCreate(cstring_t type_name, cstring_t name, jassFrame_t *owner,
                               cstring_t inherits, int32_t priority, int32_t create_context) {
    jassFrame_t *f;
    if (!name || (!inherits && !*name)) return NULL; /* one made by its type needs no name */
    f = G_JassFrameAlloc();
    if (!f) return NULL;
    f->parent_id = owner ? owner->id : 0;
    f->priority = priority;
    f->create_context = create_context;
    strlcpy(f->name, name, sizeof(f->name));
    if (type_name && *type_name) strlcpy(f->type_name, type_name, sizeof(f->type_name)), f->type = G_JassFrameType(type_name);
    if (inherits && *inherits) strlcpy(f->inherits, inherits, sizeof(f->inherits));
    /* BlzCreateFrame names its template, the others name a frame of any name and what it inherits. */
    frameDef_t const *const tpl = G_JassFrameTemplate(inherits ? inherits : name);
    if (!inherits && tpl) f->type = FT_NONE;
    if (tpl) G_JassFrameSeed(f, tpl);
    return f;
}

jassFrame_t *G_JassFrameAddPart(jassFrame_t *parent, uint8_t type) {
    jassFrame_t *const f = G_JassFrameAlloc();
    if (f) f->type = type, f->parent_id = parent->id, f->create_context = parent->create_context;
    return f;
}

/* A frame made from an FDF template comes with the frames inside it, and a map finds those by their names or, a
 * button's backdrops, by their places. A layer only orders what is in it and is no frame. */
void G_JassFrameCreateParts(jassFrame_t *frame, cstring_t template_name) {
    uint32_t ids[JASS_FRAME_PARTS];
    frameDef_t const *const *const parts = last_template.parts;
    uint32_t const count = frame && G_JassFrameTemplate(template_name) ? last_template.count : 0;
    FOR_LOOP(i, count) {
        if (i && parts[i]->Type == FT_LAYER) {
            FOR_LOOP(k, i) if (parts[k] == parts[i]->Parent) ids[i] = ids[k];
            continue;
        }
        jassFrame_t *const part = i ? G_JassFrameAlloc() : frame;
        if (!part) return;
        ids[i] = part->id;
        if (!i) continue;
        FOR_LOOP(k, i) if (parts[k] == parts[i]->Parent) part->parent_id = ids[k];
        part->create_context = frame->create_context;
        part->embedded = UI_IsEmbeddedControlPart(parts[i]->Parent, parts[i]);
        strlcpy(part->name, parts[i]->Name, sizeof(part->name));
        G_JassFrameSeed(part, parts[i]);
    }
    FOR_LOOP(i, count) {
        jassFrame_t *const part = i && parts[i]->Type == FT_LAYER ? NULL : G_JassFrameById(ids[i]);
        if (part) G_JassFrameSeedLines(part, parts, ids, count);
    }
    FOR_LOOP(i, count) {
        jassFrame_t *const part = parts[i]->Type == FT_POPUPMENU || parts[i]->Type == FT_GLUEPOPUPMENU ? G_JassFrameById(ids[i]) : NULL;
        if (part) G_MakeFramePopup(part);
    }
}

/* The frames of the stock console, which every map finds by name. The HUD is not made of these records, so one of them
 * is a place to attach to; hud/script_console.c carries over what a script does to the larger parts. Maps make a
 * leaderboard and attach to its frame to draw outside the 4:3 screen; retail has that frame from then on, we always. */
static bool G_JassFrameIsStock(cstring_t name, int32_t context) {
    static struct { cstring_t name; int32_t contexts; } const stock[] = {
        { "ConsoleUI", 1 }, { "ConsoleUIBackdrop", 1 }, { "ConsoleTopBar", 1 }, { "ConsoleBottomBar", 1 },
        { "ConsoleBottomBarOverlay", 1 }, { "ResourceBarFrame", 1 }, { "UpperButtonBarFrame", 1 },
        { "UpperButtonBarQuestsButton", 1 }, { "UpperButtonBarMenuButton", 1 }, { "UpperButtonBarAlliesButton", 1 },
        { "UpperButtonBarChatButton", 1 }, { "MinimapSignalButton", 1 }, { "MiniMapTerrainButton", 1 },
        { "MiniMapAllyButton", 1 }, { "MiniMapCreepButton", 1 }, { "FormationButton", 1 }, { "SimpleInventoryCover", 1 },
        { "Leaderboard", 1 }, { "LeaderboardBackdrop", 1 }, { "LeaderboardTitle", 1 }, { "Multiboard", 1 },
        { "SimpleInfoPanelIconHeroText", 7 }, /* contexts; one per icon of the info panel, the hero's is 6 */
    };
    int slot = 0, end = 0;
    FOR_LOOP(i, sizeof(stock) / sizeof(*stock))
        if (!strcmp(name, stock[i].name)) return context >= 0 && context < stock[i].contexts;
    if (context) return false;
    if (sscanf(name, "CommandButton_%2d%n", &slot, &end) == 1 && !name[end]) return slot >= 0 && slot < 12; // buttons
    return sscanf(name, "InventoryButton_%1d%n", &slot, &end) == 1 && !name[end] && slot >= 0 && slot < 6; // slots
}

static jassFrame_t *G_JassFrameStock(cstring_t name, int32_t context) {
    FOR_LOOP(i, g_jass_frame_high_water) {
        jassFrame_t *const f = g_jass_frames + i;
        if (f->inuse && f->origin_type == JASS_FRAME_STOCK && f->create_context == context && !strcmp(f->name, name)) return f;
    }
    jassFrame_t *const f = G_JassFrameIsStock(name, context) ? G_JassFrameAlloc() : NULL;
    if (!f) return NULL;
    f->origin_type = JASS_FRAME_STOCK, f->create_context = context;
    if (strstr(name, "BarFrame")) { /* UpperButtonBarFrame and ResourceBarFrame, which scripts move */
        frameDef_t const *const bar = UI_FindFrame(name);
        if (bar) f->width = bar->Width, f->height = bar->Height;
    }
    strlcpy(f->name, name, sizeof(f->name));
    strlcpy(f->type_name, "ORIGIN", sizeof(f->type_name));
    return f;
}

jassFrame_t *G_JassFrameByName(cstring_t name, int32_t create_context) {
    if (!name || !*name) return NULL;
    for (uint32_t i = g_jass_frame_high_water; i > 0; --i) {
        jassFrame_t *f = &g_jass_frames[i - 1];
        if (f->inuse && f->origin_type < 0 && f->create_context == create_context &&
            !strcmp(f->name, name))
            return f;
    }
    return G_JassFrameStock(name, create_context);
}

void G_JassFrameDestroy(jassFrame_t *frame) {
    uint32_t id;
    if (!frame || !frame->inuse || frame->origin_type >= 0) return;
    id = frame->id;
    G_JassFrameFreeCopies(frame);
    frame->inuse = false;
    first_free = MIN(first_free, id - 1);
    G_JassFrameReordered();
    FOR_LOOP(i, g_jass_frame_high_water) {
        if (g_jass_frames[i].inuse && g_jass_frames[i].parent_id == id)
            G_JassFrameDestroy(&g_jass_frames[i]);
    }
}

static bool G_JassFrameIsStockChild(jassFrame_t const *f) { return f->origin_type == JASS_FRAME_STOCK && f->origin_index; }

/* Maps hide the console by its frames' places: child 5 of ConsoleUI, or child 0 of the game UI's child 5. The console's
 * own come first, then what the map attached. They end two levels down, so that a walk over all of them does. */
static uint32_t G_JassFrameStockChildren(jassFrame_t const *parent) {
    jassFrame_t const *const above = G_JassFrameById(parent->parent_id);
    if (parent->origin_type < 0 || (G_JassFrameIsStockChild(parent) && above && G_JassFrameIsStockChild(above))) return 0;
    return JASS_FRAME_STOCK_CHILDREN;
}

uint32_t G_JassFrameChildrenCount(jassFrame_t const *parent) {
    uint32_t count = 0;
    if (!parent || !parent->inuse) return 0;
    FOR_LOOP(i, g_jass_frame_high_water) {
        jassFrame_t const *const f = g_jass_frames + i;
        if (f->inuse && f->parent_id == parent->id && !G_JassFrameIsStockChild(f)) count++;
    }
    return count + G_JassFrameStockChildren(parent);
}

jassFrame_t *G_JassFrameGetChild(jassFrame_t const *parent, int32_t index) {
    if (!parent || !parent->inuse || index < 0) return NULL;
    int32_t const stock = (int32_t)G_JassFrameStockChildren(parent);
    int32_t seen = stock;
    FOR_LOOP(i, g_jass_frame_high_water) {
        jassFrame_t *const f = g_jass_frames + i;
        if (!f->inuse || f->parent_id != parent->id) continue;
        if (G_JassFrameIsStockChild(f) ? f->origin_index == index + 1 : seen++ == index) return f;
    }
    jassFrame_t *const f = index < stock ? G_JassFrameAlloc() : NULL;
    if (!f) return NULL;
    f->origin_type = JASS_FRAME_STOCK, f->origin_index = index + 1, f->parent_id = parent->id;
    strlcpy(f->type_name, "ORIGIN", sizeof(f->type_name));
    return f;
}

/* The text goes on in the frame that shows it: a button's label is a part of it. */
static jassFrame_t *G_JassFrameLabel(jassFrame_t const *button) {
    if (!G_JassFrameIsButton(button)) return NULL;
    FOR_LOOP(i, g_jass_frame_high_water) {
        jassFrame_t *const f = g_jass_frames + i;
        if (f->inuse && f->parent_id == button->id && f->embedded && f->type == FT_TEXT) return f;
    }
    return NULL;
}

void G_JassFrameSetText(jassFrame_t *frame, cstring_t text) {
    char cut[JASS_FRAME_TEXT];
    if (!frame || !frame->inuse) return;
    FOR_EACH_JASS_FRAME_WRITTEN(frame, f) {
        uint32_t const limit = f->text_size_limit;
        strlcpy(cut, text ? text : "", limit && limit < sizeof(cut) ? limit + 1 : sizeof(cut));
        if (!strcmp(f->text, cut)) continue;
        strlcpy(f->text, cut, sizeof(f->text));
        G_JassFrameTouch(f);
    }
    G_JassFrameSetText(G_JassFrameLabel(frame), text);
}

void G_JassFrameAddText(jassFrame_t *frame, cstring_t text) {
    char whole[JASS_FRAME_TEXT];
    if (!frame || !frame->inuse || !text || !*text) return;
    snprintf(whole, sizeof(whole), "%s%s", G_JassFrameRead(frame)->text, text);
    G_JassFrameSetText(frame, whole);
}

void G_JassFrameSetValue(jassFrame_t *frame, float value) {
    FOR_EACH_JASS_FRAME_WRITTEN(frame, f) {
        float const v = f->has_min_max ? MAX(f->min_value, MIN(value, f->max_value)) : value;
        if (f->value == v) continue;
        f->value = v;
        G_JassFrameTouch(f);
    }
    if (frame && frame->inuse && frame->popup_id == frame->id) G_ShowPopupItem(frame);
}

void G_JassFrameSetVisible(jassFrame_t *frame, bool visible) {
    FOR_EACH_JASS_FRAME_WRITTEN(frame, f) if (f->visible != visible) f->visible = visible, G_JassFrameMoved();
}

void G_JassFrameSetSize(jassFrame_t *frame, float width, float height) {
    FOR_EACH_JASS_FRAME_WRITTEN(frame, f) {
        if (f->width == width && f->height == height) continue;
        f->width = width, f->height = height;
        G_JassFrameMoved();
    }
}

/* The hierarchy is everybody's. A frame cannot go into what is inside it. */
void G_JassFrameSetParent(jassFrame_t *frame, jassFrame_t const *parent) {
    if (!frame || !parent || frame->origin_type >= 0 || frame->parent_id == parent->id) return;
    for (jassFrame_t const *up = parent; up; up = G_JassFrameById(up->parent_id)) if (up == frame) return;
    frame->parent_id = parent->id;
    for (jassFrameCopy_t *copy = frame->copies; copy; copy = copy->next) copy->frame.parent_id = parent->id;
    G_JassFrameReordered();
}

void G_JassFrameSetTooltip(jassFrame_t *frame, jassFrame_t *tooltip) {
    if (!frame || frame == tooltip) return;
    FOR_EACH_JASS_FRAME_WRITTEN(frame, f) f->tooltip_id = tooltip ? tooltip->id : 0;
    if (tooltip) FOR_EACH_JASS_FRAME_WRITTEN(tooltip, f) f->is_tooltip = true;
    G_JassFrameMoved();
}

static void G_JassFrameSetLines(jassFrame_t *frame, uint32_t point, jassFrameLine_t x, jassFrameLine_t y) {
    uint32_t const column = point % FPP_COUNT, row = point / FPP_COUNT;
    x.used = y.used = true;
    FOR_EACH_JASS_FRAME_WRITTEN(frame, f) {
        jassFrameLine_t const *const px = f->x + column, *const py = f->y + row;
        if (px->used && py->used && px->relative_serial == x.relative_serial && py->relative_serial == y.relative_serial &&
            px->at == x.at && py->at == y.at && px->offset == x.offset && py->offset == y.offset) continue;
        f->x[column] = x, f->y[row] = y;
        G_JassFrameMoved();
    }
}

void G_JassFrameSetAbsPoint(jassFrame_t *frame, uint32_t point, float x, float y) {
    if (!frame || !frame->inuse || point >= JASS_FRAME_POINTS) return;
    G_JassFrameSetLines(frame, point, (jassFrameLine_t){ .offset = x }, (jassFrameLine_t){ .offset = y });
}

void G_JassFrameSetPoint(jassFrame_t *frame, uint32_t point, jassFrame_t const *relative,
                         uint32_t relative_point, float x, float y) {
    if (!frame || !frame->inuse || !relative || !relative->inuse || frame == relative ||
        point >= JASS_FRAME_POINTS || relative_point >= JASS_FRAME_POINTS) return;
    G_JassFrameSetLines(frame, point,
        (jassFrameLine_t){ .relative_id = relative->id, .relative_serial = relative->serial,
                           .at = relative_point % FPP_COUNT, .offset = x },
        (jassFrameLine_t){ .relative_id = relative->id, .relative_serial = relative->serial,
                           .at = relative_point / FPP_COUNT, .offset = y });
}

void G_JassFrameSetAllPoints(jassFrame_t *frame, jassFrame_t const *relative) {
    if (!frame || !frame->inuse || !relative || !relative->inuse) return;
    G_JassFrameClearAllPoints(frame);
    G_JassFrameSetPoint(frame, 0, relative, 0, 0.0f, 0.0f); /* FRAMEPOINT_TOPLEFT of common.j, */
    G_JassFrameSetPoint(frame, 8, relative, 8, 0.0f, 0.0f); /* FRAMEPOINT_BOTTOMRIGHT: the FDF's numbers differ */
    if (relative->width > 0.0f) JASS_FRAME_SET(frame, width, relative->width);
    if (relative->height > 0.0f) JASS_FRAME_SET(frame, height, relative->height);
}

void G_JassFrameClearAllPoints(jassFrame_t *frame) {
    FOR_EACH_JASS_FRAME_WRITTEN(frame, f) {
        memset(f->x, 0, sizeof(f->x));
        memset(f->y, 0, sizeof(f->y));
        G_JassFrameMoved();
    }
}

void G_JassFramePoolRange(jassFrame_t const **out_frames, uint32_t *out_count) {
    if (out_frames) *out_frames = g_jass_frames;
    if (out_count) *out_count = g_jass_frame_high_water;
}
