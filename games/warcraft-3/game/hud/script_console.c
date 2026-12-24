/* What a map's script does to the stock console through its frames.
 *
 * The HUD is not made of the script's frame records. Maps with an interface of their own take the console away piece by
 * piece, each by its frame: Silverpine Sprint hides both bars, the clock, the minimap with its buttons, the portrait
 * and the hero bar, and moves the resource bar off the screen. This reads those records whenever one has changed and
 * says which parts are left. Many maps make a leaderboard only for its frame, which lets theirs lie beside the 4:3
 * screen, and hide its panel and its title. A layer whose frames are all gone goes as a whole, single command buttons go
 * from the card, single item slots stay (TODO). */
#include "script_console.h"
#include "hud_local.h"

enum { /* originframetype of common.j */
    ORIGIN_GAME_UI = 0,
    ORIGIN_COMMAND_BUTTON = 1,
    ORIGIN_HERO_BAR = 2,
    ORIGIN_ITEM_BUTTON = 7,
    ORIGIN_MINIMAP = 8,
    ORIGIN_MINIMAP_BUTTON = 9,
    ORIGIN_PORTRAIT = 16,
};
#define COMMAND_BUTTONS 12
#define ITEM_BUTTONS 6
#define MINIMAP_BUTTONS 5
#define MAX_STOCK_FRAMES 256u // frames of the console a script asked for; Silverpine Sprint, the most of ours, has some 60

static consoleLook_t looks[MAX_CLIENTS];
static uint32_t looked_at; /* the frames' revision the looks are of */

static struct { cstring_t name; uint32_t part; } const named_parts[] = {
    { "ConsoleTopBar", CONSOLE_PART_TOP },
    { "ConsoleBottomBar", CONSOLE_PART_BOTTOM },
    { "UpperButtonBarFrame", CONSOLE_PART_MENU_BUTTONS },
    { "ResourceBarFrame", CONSOLE_PART_RESOURCES },
    { "MinimapSignalButton", CONSOLE_PART_MINIMAP_BUTTON << 0 },
    { "MiniMapTerrainButton", CONSOLE_PART_MINIMAP_BUTTON << 1 },
    { "MiniMapAllyButton", CONSOLE_PART_MINIMAP_BUTTON << 2 },
    { "MiniMapCreepButton", CONSOLE_PART_MINIMAP_BUTTON << 3 },
    { "FormationButton", CONSOLE_PART_MINIMAP_BUTTON << 4 },
    { "SimpleInventoryCover", CONSOLE_PART_INVENTORY_COVER },
    { "LeaderboardBackdrop", CONSOLE_PART_BOARD_BACK },
    { "LeaderboardTitle", CONSOLE_PART_BOARD_TITLE },
};

/* Maps know the clock as child 0 of the game interface's child 5. */
static bool UI_IsClockFrame(jassFrame_t const *f) {
    jassFrame_t const *const bar = f->origin_index == 1 ? G_JassFrameById(f->parent_id) : NULL;
    jassFrame_t const *const root = bar && bar->origin_index == 6 ? G_JassFrameById(bar->parent_id) : NULL;
    return root && bar->origin_type == JASS_FRAME_STOCK && root->origin_type == ORIGIN_GAME_UI;
}

static consolePlace_t UI_ConsolePlace(jassFrame_t const *f) {
    consolePlace_t place = { 0 };
    bool across = false, down = false;
    FOR_LOOP(i, FPP_COUNT) across |= f->x[i].used, down |= f->y[i].used;
    place.moved = across && down;
    memcpy(place.x, f->x, sizeof(place.x));
    memcpy(place.y, f->y, sizeof(place.y));
    return place;
}

/* The stock frames among up to 4096, of which a map's own change many times a second. */
static uint32_t UI_StockFrames(jassFrame_t *const **list) {
    static jassFrame_t *found[MAX_STOCK_FRAMES];
    static uint32_t count, of;
    if (of != G_JassFrameOrderRevision()) {
        jassFrame_t const *pool;
        uint32_t range;
        G_JassFramePoolRange(&pool, &range);
        count = 0, of = G_JassFrameOrderRevision();
        FOR_LOOP(i, range)
            if (pool[i].inuse && pool[i].origin_type >= 0 && count < MAX_STOCK_FRAMES) found[count++] = (jassFrame_t *)pool + i;
    }
    *list = found;
    return count;
}

static consoleLook_t UI_LookAtConsole(uint32_t player) {
    consoleLook_t look = { 0 };
    uint32_t commands = 0, items = 0;
    jassFrame_t *const *stock;
    uint32_t const count = UI_StockFrames(&stock);
    FOR_LOOP(i, count) {
        jassFrame_t const *f = stock[i];
        int slot;
        bool const named = f->origin_type == JASS_FRAME_STOCK && *f->name;
        f = G_JassFrameFor(stock[i], player);
        bool const gone = !f->visible || !f->alpha;
        if (named && !strcmp(f->name, "UpperButtonBarFrame")) look.menu_buttons = UI_ConsolePlace(f);
        if (named && !strcmp(f->name, "ResourceBarFrame")) look.resources = UI_ConsolePlace(f);
        if (!gone) continue;
        if (named) {
            FOR_LOOP(k, sizeof(named_parts) / sizeof(*named_parts))
                if (!strcmp(f->name, named_parts[k].name)) look.hidden |= named_parts[k].part;
            if (!strcmp(f->name, "ConsoleUI")) look.hidden |= CONSOLE_PARTS_ALL;
            if (!strcmp(f->name, "Leaderboard")) look.layers |= 1u << WC3_LAYER_LEADERBOARD;
            if (!strcmp(f->name, "Multiboard")) look.layers |= 1u << WC3_LAYER_MULTIBOARD;
            if (sscanf(f->name, "CommandButton_%2d", &slot) == 1) commands |= 1u << slot;
            if (sscanf(f->name, "InventoryButton_%1d", &slot) == 1) items |= 1u << slot;
            continue;
        }
        uint32_t const place = (uint32_t)f->origin_index;
        switch (f->origin_type) {
            case ORIGIN_COMMAND_BUTTON: if (place < COMMAND_BUTTONS) commands |= 1u << place; break;
            case ORIGIN_ITEM_BUTTON: if (place < ITEM_BUTTONS) items |= 1u << place; break;
            case ORIGIN_HERO_BAR: look.layers |= 1u << LAYER_UNIT_SHORTCUTS; break;
            case ORIGIN_PORTRAIT: look.layers |= 1u << LAYER_PORTRAIT; break;
            case ORIGIN_MINIMAP: look.hidden |= CONSOLE_PART_MINIMAP; break;
            case ORIGIN_MINIMAP_BUTTON:
                if (place < MINIMAP_BUTTONS) look.hidden |= CONSOLE_PART_MINIMAP_BUTTON << place;
                break;
            case JASS_FRAME_STOCK: if (UI_IsClockFrame(f)) look.hidden |= CONSOLE_PART_CLOCK; break;
            default: break;
        }
    }
    look.commands = commands;
    if (commands == (1u << COMMAND_BUTTONS) - 1) look.layers |= 1u << LAYER_COMMANDBAR;
    if (items == (1u << ITEM_BUTTONS) - 1) look.layers |= 1u << LAYER_INVENTORY;
    if ((look.hidden & CONSOLE_PARTS_ALL) == CONSOLE_PARTS_ALL) look.layers |= 1u << LAYER_CONSOLE;
    /* The client's black behind a 4:3 console belongs to its bars. */
    if (look.hidden & CONSOLE_PART_BOTTOM) look.layers |= 1u << LAYER_BACKGROUND;
    return look;
}

consoleLook_t const *UI_ScriptConsole(gameClient_t const *client) {
    uint32_t const index = client ? (uint32_t)(client - game.clients) : MAX_CLIENTS;
    static consoleLook_t const stock;
    return index < MAX_CLIENTS ? looks + index : &stock;
}

bool UI_ConsoleShows(gameClient_t const *client, uint32_t part) { return !(UI_ScriptConsole(client)->hidden & part); }

void UI_FollowScriptConsole(void) {
    if (looked_at == G_JassFrameRevision()) return;
    looked_at = G_JassFrameRevision();
    FOR_LOOP(i, MIN(game.max_clients, MAX_CLIENTS)) {
        gameClient_t *const client = game.clients + i;
        if (!G_JassFrameHasMachine(client)) continue;
        consoleLook_t const look = UI_LookAtConsole(client->ps.number);
        if (!memcmp(looks + i, &look, sizeof(look))) continue;
        bool const cover = (looks[i].hidden ^ look.hidden) & CONSOLE_PART_INVENTORY_COVER;
        if ((looks[i].hidden ^ look.hidden) & (CONSOLE_PART_BOARD_BACK | CONSOLE_PART_BOARD_TITLE))
            level.leaderboard_dirty_clients |= 1u << i;
        bool const buttons = looks[i].commands != look.commands;
        looks[i] = look;
        client->resourcebar.gold = -1; /* writes the console anew */
        UI_RefreshHiddenLayers(client);
        if (buttons && client->connected) client->commands_dirty = true;
        if (cover && client->connected) G_RefreshInventoryLayer(G_GetPlayerEntityByNumber(client->ps.number));
    }
}
