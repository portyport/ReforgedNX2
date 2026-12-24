/*
 * g_ally_plans.c — Ally Plans: a player sees what its allies are about to do while it is still a plan
 * (docs/games/warcraft-3/ally-plans.md). 1.29.2 shows nothing of it. Each player sees them from the start and turns off
 * what it does not want: the allies' pointers, their next orders and their selections, each with a box of its own on the
 * Options' Multiplayer page.
 *
 * Each machine has one plan: its pointer on the ground, the command it has armed (the button's icon and a spell's
 * area), the structure in its hand, the sites its builders have not reached yet and its selection. Only the pointer
 * comes from the client, and only while somebody watches it (CURSOR_INPUT_REPORT, BZ_INPUT_POINTER). The game knows the
 * rest and takes it where it writes the player's own pointer (G_PlanCursor), so an ally sees what that player sees.
 *
 * Who is shown to whom is worked out anew for every frame (G_PlansSeen), since a game may change alliances, sight and
 * players at any time: whoever wants to see plans is shown each player it is allied with both ways who shares its sight
 * and has not opted out of being seen. Being seen is on from the start, so nobody has to be asked first.
 * Every frame carries all that a machine is shown (G_WriteAllyPlans, common/peers.h), so a lost one costs nothing.
 *
 * The choices are preferences and a plan lives no longer than the pointer that makes it, so nothing here is saved: a
 * client sends its choices again before each begin.
 */
#include "g_local.h"
#include "g_minimap_markers.h"
#include "common/build_grid.h"
#include "common/cursor.h"
#include "common/peers.h"
#include "hud/hud_local.h"
#include "player/ally_plans.h"
#include "skills/s_skills.h"
#include "units/build_preview.h"

#define PLAN_REST_MSEC 4000 // ms; a pointer that rests this long points at nothing any more and starts to fade
#define PLAN_FADE_STEP 26 // of 255 a tick; gone within a second, slowly enough to be seen going
#define PLAN_LEAVE_STEP 85 // of 255 a tick; 0.3 s for one that left the world, so a slip over the HUD does not blink
#define PLAN_SILENT_MSEC 3000 // ms; a client tells even a pointer at rest once a second, and two lost packets are no end
#define PLAN_ORDER_TICKS 6 // ticks; the next five frames (0.5 s) show an order, however soon after its key it is given
#define PLAN_COMMAND_LEN 32 // bytes; a command word ("CmdAttackGround") or a rawcode

/* What a machine chose, a bit for each box of the Multiplayer page. With none it takes no part, as a computer player,
 * which has no client to say more. */
enum {
    PLANS_SHARE = 1 << 0,          /* its allies may see its plans */
    PLANS_SEE_CURSORS = 1 << 1,    /* it sees its allies' pointers */
    PLANS_SEE_ORDERS = 1 << 2,     /* what each is about to order: the icon, a spell's area, structures to be built */
    PLANS_SEE_SELECTIONS = 1 << 3, /* what each has selected */
    PLANS_SEE_POINTERS = PLANS_SEE_CURSORS | PLANS_SEE_ORDERS, /* both need the others' clients to tell their pointer */
    PLANS_SEE = PLANS_SEE_POINTERS | PLANS_SEE_SELECTIONS,
};

/* The boxes' cvars, as their clients tell them (common/options_controls.h, CVAR_USERINFO). */
static struct { cstring_t cvar; uint8_t bit; } const plan_options[] = {
    { "cl_share_plans", PLANS_SHARE },
    { "cl_ally_cursors", PLANS_SEE_CURSORS },
    { "cl_ally_orders", PLANS_SEE_ORDERS },
    { "cl_ally_selections", PLANS_SEE_SELECTIONS },
};

/* What one machine shows the others. */
typedef struct {
    uint8_t choice; /* PLANS_* */
    uint8_t player; /* player number */
    bool named;     /* its name was asked for (look.name) */
    bool armed;     /* its next click gives an order: a command waits for its target, or an item it holds for its place */
    uint8_t hold;   /* ticks that order goes on being shown, also if it was given or taken back by now */
    struct {
        bool on;         /* over the world */
        uint8_t alpha;   /* 0 not shown */
        int16_t x, y;    /* world units; where it was last on */
        uint32_t rest;   /* ms it has not moved */
        uint32_t silent; /* ms its client has told nothing */
    } pointer;
    char pressed[PLAN_COMMAND_LEN]; /* the command that runs now; empty between commands */
    char command[PLAN_COMMAND_LEN]; /* the one that is armed; empty once its icon is looked up */
    bool by_item;                   /* an item armed it */
    struct { uint16_t image, radius; } area; /* what its own pointer carries now: CS_IMAGES, world units */
    peerPointer_t look; /* its pointer as the others are shown it, but for its place, its colour and its strength */
    struct {
        uint32_t id;            /* the structure in its hand; 0 none */
        uint16_t width, height; /* texels of its path texture */
        peerGhost_t ghost;      /* its look */
        bool placed;            /* the next two are this tick's */
        vec2_t at;              /* where the click would put it on the building grid */
        edict_t *under;         /* the structure there that it is built on; NULL none */
    } site;
} plan_t;

/* All that one machine is shown, on its way into a frame. */
typedef struct {
    gameClient_t *viewer;
    uint8_t choice;            /* PLANS_*, its own */
    uint8_t colors[MAX_PEERS]; /* the others' team colours as it sees them, by slot */
    peersHeader_t count;
    peerPointer_t pointers[MAX_PEERS];
    peerGhost_t ghosts[MAX_PEER_GHOSTS];
    uint16_t before[MAX_PEER_GHOSTS]; /* how many sites its player has before each ghost */
    uint16_t sites[MAX_PLAYERS];      /* how many each player has so far */
    peerMark_t marks[MAX_PEER_MARKS];
    uint32_t left_out;
} planView_t;

/* A machine's slot is its view's selection bit (G_ClientViewBit), which a co-op guest has of its own. */
static plan_t plans[MAX_PEERS];
static uint32_t plans_watched; /* the slots whose cursor or next order somebody sees now: their clients tell the pointer */

_Static_assert(MAX_PEERS == 8 * sizeof(((edict_t *)0)->selected), "a plan for each selection bit");

static uint32_t G_PlanSlot(gameClient_t const *client) { return (uint32_t)__builtin_ctz(G_ClientViewBit(client)); }

static plan_t *G_ClientPlan(gameClient_t const *client) { return plans + G_PlanSlot(client); }

/* The client that plays the plan's player in the game now; NULL when it takes no part, only watches, was taken out or
 * has left. */
static gameClient_t *G_PlanClient(plan_t const *plan) {
    gameClient_t *client = plan->choice ? G_GetPlayerClientByNumber(plan->player) : NULL;
    if (!client || client->ps.number != plan->player || !client->connected) return NULL;
    return client->ps.stats[PLAYERSTATE_OBSERVER] || client->jass.removed ? NULL : client;
}

/* Whether the viewer may see the other's plans: the other lets its allies, they are allies both ways, and the other
 * shares its sight, which its pointer would give away. Two machines of one player are allies in all of this. */
static bool G_PlanShared(plan_t const *viewer, plan_t const *shown) {
    return (shown->choice & PLANS_SHARE) && G_PlayerTreatsPlayerAsAlly(viewer->player, shown->player) &&
           G_PlayerTreatsPlayerAsAlly(shown->player, viewer->player) && G_FowPlayersShareVision(viewer->player, shown->player);
}

/* The slots whose plans the machine in this one may see now. A cinematic hides the player's own interface, so it hides
 * the others' too. */
static uint32_t G_PlansSeen(uint32_t slot) {
    plan_t const *plan = plans + slot;
    gameClient_t const *viewer = plan->choice & PLANS_SEE ? G_PlanClient(plan) : NULL;
    uint32_t seen = 0;
    if (!viewer || viewer->ps.client_ui_state != CLIENT_UI_GAME) return 0;
    FOR_LOOP(i, MAX_PEERS) if (i != slot && G_PlanClient(plans + i) && G_PlanShared(plan, plans + i)) seen |= 1u << i;
    return seen;
}

/* One of the four choices (G_UserinfoCommand), told before begin and whenever the player changes it. A client that has
 * not said yet that it shares does not, so one that opted out is never shown for a moment. */
bool G_SetPlanOption(edict_t *clent, cstring_t cvar, bool on) {
    plan_t *plan = G_ClientPlan(clent->client);
    uint8_t bit = 0;
    FOR_LOOP(i, sizeof(plan_options) / sizeof(*plan_options)) if (!strcmp(cvar, plan_options[i].cvar)) bit = plan_options[i].bit;
    if (!bit) return false;
    plan->player = (uint8_t)clent->client->ps.number;
    plan->choice = (uint8_t)(on ? plan->choice | bit : plan->choice & ~bit);
    return true;
}

/* The client reports the same place again now and then, in case a report was lost: that is no move. The first report
 * names the pointer for good, after the person at a co-op guest's machine, whom the server knows once it plays, else
 * after the player: a map that counts kills in its players' names would fill the pool all items' names share. A pool that
 * is full already is not asked again, as it answers every time with a search and a line in the log. */
void G_PlanPointer(edict_t *clent, inputCmd_t const *cmd) {
    plan_t *plan = G_ClientPlan(clent->client);
    if (!plan->named) {
        cstring_t const guest = G_ClientViewName(clent);
        plan->look.name = G_NameConfigstring(guest ? guest : clent->client->ps.name), plan->named = true;
    }
    if (cmd->pointer.on) {
        if (!plan->pointer.on || plan->pointer.x != cmd->pointer.x || plan->pointer.y != cmd->pointer.y) plan->pointer.rest = 0;
        plan->pointer.x = cmd->pointer.x, plan->pointer.y = cmd->pointer.y;
    }
    plan->pointer.on = cmd->pointer.on, plan->pointer.silent = 0;
}

/* A command of the player's is about to run, or has (NULL). A spell's registry row serves every rawcode made from it,
 * each with an icon of its own; a command word has one. */
void G_PlanCommand(edict_t const *clent, ability_t const *ability) {
    bool const spell = ability && strlen(ability->classname) == 4;
    snprintf(G_ClientPlan(clent->client)->pressed, PLAN_COMMAND_LEN, "%s",
             !ability ? "" : spell ? GetClassName(clent->client->menu.ability_code) : ability->classname);
}

/* It waits for its target now. Only then is it the plan: a scroll read or an item a script uses while Attack is armed
 * leaves Attack armed. Kept whether or not somebody watches, as an ally may start to while it is armed. */
void G_PlanArmed(edict_t const *clent) {
    plan_t *plan = G_ClientPlan(clent->client);
    memcpy(plan->command, plan->pressed, sizeof(plan->command));
    plan->by_item = clent->client->menu.ability_item != NULL;
    plan->look.icon = 0;
}

void G_PlanArea(edict_t const *clent, int32_t image, float radius) {
    plan_t *plan = G_ClientPlan(clent->client);
    plan->area.image = (uint16_t)image, plan->area.radius = (uint16_t)MIN(radius, UINT16_MAX);
}

/* The icon the player clicked: the item's, else the command button's as the player's own card shows it. */
static uint16_t G_PlanIcon(gameClient_t *client, plan_t const *plan) {
    gameClient_t *const old = ui_current_client;
    edict_t *item = plan->by_item ? client->menu.ability_item : NULL, *unit = G_GetMainSelectedUnit(client);
    item_t const *rec = item ? G_GetItem(item) : NULL;
    gameInventoryItem_t slot;
    gameCommandButton_t button;
    cstring_t art = "";

    UI_SetCurrentClient(client);
    if (rec && G_BuildInventoryItem(rec->carrier, item, rec->inventory_slot, &slot)) art = slot.art;
    else if (unit && G_BuildCommandButton(unit, plan->command, false, 0, &button)) art = button.art;
    UI_SetCurrentClient(old);
    return *art ? (uint16_t)GI_ImageIndex(&gi, art) : 0;
}

/* The structure the open target mode places: a builder's, the Ancient itself or a Tiny item's; 0 for any other mode. */
static uint32_t G_PlacedStructure(gameClient_t *client) {
    uint32_t const code = client->menu.ability_code;
    edict_t *unit = G_GetMainSelectedUnit(client);
    if (!unit || !S_TargetModePlacesBuilding(client)) return 0;
    if (client->menu.on_location_selected == build_menu_send_builder) return client->menu.build_project;
    return S_AncientRootPlacing(client) ? unit->class_id : S_TinyStructureUnitId(unit, code, MAX(1u, S_SpellLevel(unit, code)));
}

/* Its look and footprint as the player's own cursor has them; once for each structure, as this loads its path texture. */
static void G_PlanSiteLook(plan_t *plan, uint32_t id) {
    entityState_t look = { 0 };
    if (id) FillUnitData(&look, id, "stand");
    plan->site.id = id, plan->site.width = look.pathing_width, plan->site.height = look.pathing_height;
    plan->site.ghost = (peerGhost_t){ .model = (uint16_t)look.model, .scale = look.scale, .angle = look.angle, .frame = look.frame };
}

/* The player's own pointer was written (UI_UpdateCursorPresentation), after each of its commands and once a tick.
 *
 * An order that is given or taken back leaves the player's own pointer at once. The others see it a while longer
 * (PLAN_ORDER_TICKS): who knows the keys, or has Quick Cast click for them, is done with it before the next frame, and
 * it was in none. */
void G_PlanCursor(gameClient_t *client) {
    plan_t *plan = G_ClientPlan(client);
    uint32_t *stats = client->ps.stats;
    uint32_t site;

    plan->armed = client->menu.on_entity_selected || client->menu.on_location_selected;
    if (!plan->armed) *plan->command = '\0';
    if (!(plans_watched & G_ClientViewBit(client))) {
        plan->hold = 0; /* what nobody saw being aimed is over for whoever starts to watch */
        return;
    }
    stats[UI_PLAYERSTAT_CURSOR_FLAGS] |= CURSOR_INPUT_REPORT;
    site = plan->armed ? G_PlacedStructure(client) : 0;
    if (site != plan->site.id) G_PlanSiteLook(plan, site);
    if (site) plan->hold = 0; /* once placed it stands on as an ordered site */
    if (!plan->armed && plan->hold) return;
    plan->look.model = (uint16_t)stats[UI_PLAYERSTAT_CURSOR_INTERACTIONL];
    /* A ping about to be given is no plan of its own: the others get the ping. */
    plan->look.interaction = stats[UI_PLAYERSTAT_CURSOR_INTERACTION] == WC3_POINTER_SIGNALING ? WC3_POINTER_IDLE
                                                                                             : (uint8_t)stats[UI_PLAYERSTAT_CURSOR_INTERACTION];
    plan->look.area = plan->area.image, plan->look.area_radius = plan->area.radius;
    if (!plan->armed || site) plan->look.icon = 0;
    else if (plan->look.interaction == WC3_POINTER_HOLDING) plan->look.icon = (uint16_t)stats[UI_PLAYERSTAT_CURSOR_IMAGE];
    else if (*plan->command) plan->look.icon = G_PlanIcon(client, plan), plan->hold = PLAN_ORDER_TICKS;
    *plan->command = '\0';
}

/* How strongly the pointer is shown: at full strength while it moves or aims, then fading. A pause does not count as
 * rest, nor against an order just given: players stop the game to show each other something. The pointer of a client
 * that hangs, was killed or lost its line goes like one that left the world. What it was aiming hung there until the
 * server gave the client up, twenty seconds later. */
static void G_FadePlan(plan_t *plan, bool paused) {
    if (plan->hold && !paused) plan->hold--;
    if (plan->pointer.silent >= PLAN_SILENT_MSEC) plan->pointer.on = false;
    plan->pointer.silent += FRAMETIME;
    bool const shown = plan->pointer.on && (plan->armed || plan->hold || plan->pointer.rest < PLAN_REST_MSEC);
    uint8_t const step = plan->pointer.on ? PLAN_FADE_STEP : PLAN_LEAVE_STEP;
    plan->pointer.alpha = shown ? 255 : (uint8_t)(plan->pointer.alpha - MIN(plan->pointer.alpha, step));
    if (!paused) plan->pointer.rest += FRAMETIME;
}

/* Before the cursors of a tick are written, so a client is asked for its pointer in the tick somebody starts to watch.
 * A paused game writes none, so there a change writes them. */
void G_RunAllyPlans(bool paused) {
    uint32_t const watched = plans_watched;

    plans_watched = 0;
    FOR_LOOP(i, MAX_PEERS) if (plans[i].choice & PLANS_SEE_POINTERS) plans_watched |= G_PlansSeen(i);
    FOR_LOOP(i, MAX_PEERS) {
        plans[i].site.placed = false;
        if (plans_watched & 1u << i) G_FadePlan(plans + i, paused);
        else memset(&plans[i].pointer, 0, sizeof(plans[i].pointer)); /* its client stops telling, so the place grows old */
    }
    if (!paused || plans_watched == watched) return;
    FOR_LOOP(i, game.max_clients) if (game.clients[i].connected)
        FOR_CLIENT_VIEWS(game.clients + i) UI_UpdateCursorPresentation(game.clients + i);
}

/* Where the click would put the structure: on the building grid, or on the one it is built on (a Haunted Gold Mine on
 * its mine). That one is looked for once a tick, among all entities, and it moves the structure only for a viewer who
 * sees it as its builder does: a structure off the grid told of a mine that neither of them had found. */
static vec2_t G_PlanSitePoint(plan_t *plan, uint32_t viewer) {
    if (!plan->site.placed) {
        plan->site.at = (vec2_t){ plan->pointer.x, plan->pointer.y }, plan->site.placed = true;
        WC3_SnapBuildPoint(&plan->site.at, plan->site.width, plan->site.height);
        G_FindBuildOnTarget(plan->site.id, &plan->site.at, &plan->site.under);
    }
    edict_t const *under = plan->site.under;
    bool const known = under && G_SnapshotCanSeeEntity(plan->player, under) && G_SnapshotCanSeeEntity(viewer, under);
    return known ? under->s.origin2 : plan->site.at;
}

/* When the frame has no more room, the player with the most sites gives up the last one for another's: whoever queues a
 * whole base with Shift leaves the rest of the team theirs. What a player holds comes before all that it has ordered. */
static void G_ShowGhost(planView_t *view, peerGhost_t const *ghost, uint16_t before) {
    uint32_t at = view->count.ghosts;
    if (at < MAX_PEER_GHOSTS) view->count.ghosts++;
    else {
        view->left_out++, at = 0;
        FOR_LOOP(i, MAX_PEER_GHOSTS) if (view->before[i] > view->before[at]) at = i;
        if (view->before[at] <= before) return;
    }
    view->ghosts[at] = *ghost, view->before[at] = before;
}

/* A machine's pointer and, to whoever sees orders, what it is about to do there. Who sees orders but no cursors sees the
 * pointer only with one, as that is where the order will go. */
static void G_ShowPointer(planView_t *view, uint32_t slot) {
    plan_t *plan = plans + slot;
    bool const order = (plan->armed || plan->hold) && view->choice & PLANS_SEE_ORDERS;
    if (!plan->pointer.alpha || !(order || view->choice & PLANS_SEE_CURSORS)) return;
    peerPointer_t *pointer = &view->pointers[view->count.pointers++];
    *pointer = plan->look;
    pointer->id = (uint8_t)slot, pointer->color = view->colors[slot], pointer->alpha = plan->pointer.alpha;
    pointer->x = plan->pointer.x, pointer->y = plan->pointer.y;
    if (!order) pointer->icon = pointer->area = pointer->area_radius = 0;
    if (!order || !plan->site.id) return;
    pointer->model = 0; /* the structure in its hand stands for the pointer, as on the player's own screen */
    vec2_t const at = G_PlanSitePoint(plan, view->viewer->ps.number);
    peerGhost_t ghost = plan->site.ghost;
    ghost.x = peers_coord(at.x), ghost.y = peers_coord(at.y), ghost.color = pointer->color;
    ghost.alpha = (uint8_t)(WC3_BUILD_SITE_INDICATOR_ALPHA * pointer->alpha / 255);
    G_ShowGhost(view, &ghost, 0);
}

/* An ordered site stays its owner's private edict; the others get its look (server/sv_ents.c, SVF_OWNER_ONLY). */
static void G_ShowSite(planView_t *view, edict_t const *ent) {
    uint32_t const player = ent->s.player;
    uint8_t const color = (uint8_t)G_ViewedTeamColor(view->viewer, player, G_GetPlayerClientByNumber(player)->ps.color);
    G_ShowGhost(view, &(peerGhost_t){
        .x = peers_coord(ent->s.origin.x), .y = peers_coord(ent->s.origin.y), .model = (uint16_t)ent->s.model, .color = color,
        .alpha = ent->vertex_color.a, .scale = ent->s.scale, .angle = ent->s.angle, .frame = ent->s.frame }, view->sites[player]++);
}

/* One mark for each machine in `by` that has the entity selected. */
static void G_ShowMarks(planView_t *view, edict_t const *ent, uint32_t by) {
    for (; by; by &= by - 1) {
        if (view->count.marks < MAX_PEER_MARKS)
            view->marks[view->count.marks++] = (peerMark_t){ .entity = (uint16_t)ent->s.number, .color = view->colors[__builtin_ctz(by)] };
        else view->left_out++;
    }
}

/* What finds no room is left out from the end: whose pointer it is and what it holds matter more than selections. */
static uint32_t G_FitPlans(planView_t *view, uint32_t size) {
    static bool reported;
    peersHeader_t *count = &view->count;
    for (; count->marks && sizeof(*count) + peers_size(count) > size; count->marks--) view->left_out++;
    for (; count->ghosts && sizeof(*count) + peers_size(count) > size; count->ghosts--) view->left_out++;
    if (sizeof(*count) + peers_size(count) > size) view->left_out += count->pointers, count->pointers = 0;
    if (view->left_out && !reported)
        fprintf(stderr, "G_WriteAllyPlans: a frame has %u bytes left; leaving out %u pointers, structures and selections\n",
                (unsigned)size, (unsigned)view->left_out);
    reported |= view->left_out != 0;
    return peers_size(count);
}

/* The BZ_GAME_DATAGRAM_PEERS section for one machine; 0 when nobody shows it anything. */
uint32_t G_WriteAllyPlans(edict_t const *clent, uint8_t *data, uint32_t size) {
    gameClient_t *viewer = clent ? clent->client : NULL;
    uint32_t const seen = viewer ? G_PlansSeen(G_PlanSlot(viewer)) : 0;
    uint32_t players = 0; /* whose ordered sites it sees */

    if (!seen) return 0;
    planView_t view = { .viewer = viewer, .choice = G_ClientPlan(viewer)->choice };
    FOR_LOOP(i, MAX_PEERS) if (seen & 1u << i) {
        uint32_t const player = plans[i].player;
        view.colors[i] = (uint8_t)G_ViewedTeamColor(viewer, player, G_GetPlayerClientByNumber(player)->ps.color);
        if (view.choice & PLANS_SEE_ORDERS) players |= 1u << player;
        G_ShowPointer(&view, i);
    }
    players &= ~(1u << viewer->ps.number); /* its own player's come with its snapshot */
    FILTER_EDICTS(ent, ent->inuse) {
        uint32_t const by = view.choice & PLANS_SEE_SELECTIONS ? ent->selected & seen : 0;
        if (G_IsBuildPreview(ent) && (players & 1u << ent->s.player)) G_ShowSite(&view, ent);
        /* A mark names its entity, so one in the fog would tell that it is there. */
        if (by && G_SnapshotCanSeeEntity(viewer->ps.number, ent)) G_ShowMarks(&view, ent, by);
    }
    if (size < sizeof(view.count) || !G_FitPlans(&view, size)) return 0;
    if (view.count.pointers)
        view.count.font = (uint16_t)GI_FontIndex(&gi, Theme_PlayerString(viewer, "MasterFont", "Fonts\\FRIZQT__.TTF"), HUD_FONT_SIZE);

    struct { void const *from; size_t size; } const parts[] = {
        { &view.count, sizeof(view.count) },
        { view.pointers, view.count.pointers * sizeof(*view.pointers) },
        { view.ghosts, view.count.ghosts * sizeof(*view.ghosts) },
        { view.marks, view.count.marks * sizeof(*view.marks) },
    };
    FOR_LOOP(i, sizeof(parts) / sizeof(*parts)) memcpy(data, parts[i].from, parts[i].size), data += parts[i].size;
    return sizeof(view.count) + peers_size(&view.count);
}

/* A co-op machine that left its player: its slot may go to another one. */
void G_ForgetPlan(uint32_t view_bit) { memset(plans + __builtin_ctz(view_bit), 0, sizeof(*plans)); }

void G_ResetAllyPlans(void) { memset(plans, 0, sizeof(plans)), plans_watched = 0; }
