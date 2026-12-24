/*
 * g_views.c — each machine's own view of a client that several machines play (issue #1318).
 *
 * The co-op campaign seats a LAN guest on the host's campaign player (docs/games/warcraft-3/coop-campaign.md): one
 * game client, so one player, its units, its resources and what its script sees. What follows one machine's own
 * hands is that machine's: its camera, its selection, and the HUD that shows the selection (command card, info
 * panel, portrait, inventory, cursor). The server numbers each connection of a player (client_t.view) and names it
 * around the calls it makes for it (game_export.ClientView); this file keeps every view but the client's own (view 0)
 * aside and swaps the one acting into the client, so the rest of the game, which reads `client->camera` and selects
 * with `client`, needs no change. A client one machine plays never has another view and runs exactly as before.
 *
 * Selection: a unit's `selected` holds a bit per player (MAX_PLAYERS of 32); an extra view takes one of the bits above
 * them. What a script selects or asks for a player reaches every view of it (G_PlayerSelectionMask).
 *
 * Camera: the client's own view is the camera at rest, where scripts move it. A change made to it while no machine
 * acts in it (a script's pan, a cinematic's camera, a target controller) is copied to every other view; what a machine
 * does to its own view stays its own.
 */
#include "g_local.h"
#include "player/ally_plans.h"
#include "player/shortcuts.h"
#include "player/cinematic_skip.h"
#include "units/stock.h"

#define MAX_EXTRA_VIEWS (32 - MAX_PLAYERS) // views; one edict_t.selected bit each, above the players' bits

/* What one view holds of its client while another view is in place (G_ExchangeView swaps the two). */
typedef struct {
    clientCamera_t camera;
    uint8_t lens[offsetof(player_t, rdflags) - offsetof(player_t, viewangles)]; /* ps.viewangles..viewlocal */
    uint32_t selstats[UI_PLAYERSTAT_SELECTION_TIMED_STATUS - UI_PLAYERSTAT_SELECTION_HEALTH + 1];
    uint32_t cursorstats[UI_PLAYERSTAT_CURSOR_FLAGS - UI_PLAYERSTAT_CURSOR_INTERACTIONL + 1];
    menu_t menu;
    bool cursor_signal;
    uint32_t shop_patron_refresh_ms;
    infoPanelCache_t infopanel;
    uint32_t focus; /* the selection's focused unit (G_SelectionFocusSlot) */
} viewState_t;

/* One extra view: a connection numbered `view` (>= 1) of `client`. */
typedef struct {
    gameClient_t *client; /* NULL: free */
    uint32_t view;
    uint32_t hint;     /* G_Time() ms its machine's cinematic skip hint ends (player/g_cinematic_skip.c), 0 none */
    shopView_t shop;
    viewState_t state; /* the view's own fields while it is not in place */
} extraView_t;

/* Per client index: which view is in place (0 its own, else extra[n - 1]), whether a machine acts in it now, the dirty
 * flags a view pass hands every view, and the own view's camera as its machine last left it. */
typedef struct {
    uint8_t resident, home; /* home: the view in place before FOR_SELECTING_VIEWS, put back after it */
    bool acting, resync;    /* resync: a view not in place had its selection changed; the next view pass syncs all */
    bool commands, selection, presentation;
    clientCamera_t rest;
    shopView_t shop;
} clientViews_t;

static extraView_t extra[MAX_EXTRA_VIEWS];
static clientViews_t views[MAX_CLIENTS];

/* Camera groups compared on their own, so a script that only shakes the camera does not also move the others' views. */
static struct { size_t start, end; } const camera_groups[] = {
    { offsetof(clientCamera_t, state), offsetof(clientCamera_t, quick_position) },
    { offsetof(clientCamera_t, quick_position), offsetof(clientCamera_t, target_controller) },
    { offsetof(clientCamera_t, target_controller), offsetof(clientCamera_t, noise) },
    { offsetof(clientCamera_t, noise), sizeof(clientCamera_t) },
};

static uint32_t G_ClientIndex(gameClient_t const *c) { return (uint32_t)(c - game.clients); }
static bool G_ClientInRange(gameClient_t const *c) { return c && game.clients && c >= game.clients && G_ClientIndex(c) < MAX_CLIENTS; }

static void G_SwapBytes(void *a, void *b, size_t size) {
    uint8_t *x = a, *y = b;
    while (size--) { uint8_t t = *x; *x++ = *y; *y++ = t; }
}

/* Swap a view's fields with the client's: the one in place goes aside, the other comes in. */
static void G_ExchangeView(gameClient_t *c, viewState_t *v) {
    G_SwapBytes(&c->camera, &v->camera, sizeof(v->camera));
    G_SwapBytes(&c->ps.viewangles, v->lens, sizeof(v->lens));
    G_SwapBytes(&c->ps.stats[UI_PLAYERSTAT_SELECTION_HEALTH], v->selstats, sizeof(v->selstats));
    G_SwapBytes(&c->ps.stats[UI_PLAYERSTAT_CURSOR_INTERACTIONL], v->cursorstats, sizeof(v->cursorstats));
    G_SwapBytes(&c->menu, &v->menu, sizeof(v->menu));
    G_SwapBytes(&c->cursor_signal, &v->cursor_signal, sizeof(v->cursor_signal));
    G_SwapBytes(&c->shop_patron_refresh_ms, &v->shop_patron_refresh_ms, sizeof(v->shop_patron_refresh_ms));
    G_SwapBytes(&c->infopanel, &v->infopanel, sizeof(v->infopanel));
    G_SwapBytes(G_SelectionFocusSlot(c), &v->focus, sizeof(v->focus));
}

static bool G_HasExtraViews(gameClient_t const *c) {
    FOR_LOOP(i, MAX_EXTRA_VIEWS) if (extra[i].client == c) return true;
    return false;
}

static edict_t *G_ViewEdict(gameClient_t const *c) {
    FOR_LOOP(i, game.max_clients) if (g_edicts[i].client == c) return g_edicts + i;
    return NULL;
}

/* Put view `slot` (0 the client's own, else extra[slot - 1]) in place. */
static void G_PutView(gameClient_t *c, uint8_t slot) {
    clientViews_t *cv = &views[G_ClientIndex(c)];
    if (cv->resident == slot) return;
    if (cv->resident) G_ExchangeView(c, &extra[cv->resident - 1].state);
    if (slot) G_ExchangeView(c, &extra[slot - 1].state);
    cv->resident = slot;
}

/* Copy to every other view what changed in the own view's camera while no machine acted in it (a script). */
static void G_SpreadRestCamera(gameClient_t *c) {
    clientViews_t *cv = &views[G_ClientIndex(c)];
    if (cv->resident) return;
    FOR_LOOP(g, sizeof(camera_groups) / sizeof(camera_groups[0])) {
        size_t const start = camera_groups[g].start, size = camera_groups[g].end - start;
        uint8_t const *now = (uint8_t const *)&c->camera + start;
        if (!memcmp(now, (uint8_t const *)&cv->rest + start, size)) continue;
        FOR_LOOP(i, MAX_EXTRA_VIEWS) if (extra[i].client == c) memcpy((uint8_t *)&extra[i].state.camera + start, now, size);
    }
    cv->rest = c->camera;
}

/* The slot of the extra view a connection plays, 0 (the own view) when it has none. */
static uint8_t G_FindViewSlot(gameClient_t const *c, uint32_t view) {
    FOR_LOOP(i, MAX_EXTRA_VIEWS) if (view && extra[i].client == c && extra[i].view == view) return (uint8_t)(i + 1);
    return 0;
}

/* The extra view a connection plays, made when it first acts: it starts where the own view looks, nothing selected. */
static uint8_t G_ViewSlot(gameClient_t *c, uint32_t view) {
    static bool reported;
    uint32_t free_slot = MAX_EXTRA_VIEWS;
    uint8_t const found = G_FindViewSlot(c, view);
    if (!view || found) return found;
    FOR_LOOP(i, MAX_EXTRA_VIEWS) if (!extra[i].client) { free_slot = i; break; }
    if (free_slot == MAX_EXTRA_VIEWS) {
        if (!reported) fprintf(stderr, "G_ClientView: no selection bit left for view %u; it shares the player's own\n", (unsigned)view);
        reported = true;
        return 0;
    }
    G_PutView(c, 0);
    G_SpreadRestCamera(c);
    extraView_t *v = &extra[free_slot];
    *v = (extraView_t){ .client = c, .view = view };
    v->state.camera = c->camera;
    memcpy(v->state.lens, &c->ps.viewangles, sizeof(v->state.lens));
    v->state.infopanel = (infoPanelCache_t){ .entity = UINT32_MAX, .count = -2 }; /* the first refresh writes it */
    FOR_LOOP(e, globals.num_edicts) g_edicts[e].selected &= ~(1u << (MAX_PLAYERS + free_slot));
    return (uint8_t)(free_slot + 1);
}

uint32_t G_ClientViewBit(gameClient_t const *c) {
    uint8_t const slot = G_ClientInRange(c) ? views[G_ClientIndex(c)].resident : 0;
    return slot ? 1u << (MAX_PLAYERS + slot - 1) : 1u << c->ps.number;
}

shopView_t *G_ViewShop(gameClient_t const *c) {
    if (!G_ClientInRange(c)) return NULL;
    clientViews_t *cv = &views[G_ClientIndex(c)];
    return cv->resident ? &extra[cv->resident - 1].shop : &cv->shop;
}

/* A script can change a buyer's bags outside the view pass. Each machine refreshes its own shop on its next poll. */
void G_InvalidateShopInventory(edict_t const *unit) {
    FOR_LOOP(i, MAX_CLIENTS)
        if (views[i].shop.buyer == unit) views[i].shop.inventory_dirty = true;
    FOR_LOOP(i, MAX_EXTRA_VIEWS)
        if (extra[i].client && extra[i].shop.buyer == unit) extra[i].shop.inventory_dirty = true;
}

bool G_ViewOwnsShopArrow(edict_t const *arrow) {
    FOR_LOOP(i, MAX_CLIENTS) {
        shopView_t const *shop = &views[i].shop;
        if (shop->arrow == arrow && shop->arrow_spawn == arrow->spawn_time) return true;
    }
    FOR_LOOP(i, MAX_EXTRA_VIEWS) {
        shopView_t const *shop = &extra[i].shop;
        if (extra[i].client && shop->arrow == arrow && shop->arrow_spawn == arrow->spawn_time) return true;
    }
    return false;
}

/* Every view's selection bit of the client: what a unit selected by any of its machines has. */
uint32_t G_ClientSelectionMask(gameClient_t const *c) {
    uint32_t mask = 1u << c->ps.number;
    FOR_LOOP(i, MAX_EXTRA_VIEWS) if (extra[i].client == c) mask |= 1u << (MAX_PLAYERS + i);
    return mask;
}

uint32_t G_PlayerSelectionMask(uint32_t number) {
    gameClient_t const *c = number < MAX_PLAYERS ? G_GetPlayerClientByNumber(number) : NULL;
    return c && c->ps.number == number ? G_ClientSelectionMask(c) : number < MAX_PLAYERS ? 1u << number : 0;
}

/* Whether the client has machines of its own views but none acts now: what it writes then is no one machine's. */
bool G_ClientViewsAtRest(gameClient_t const *c) {
    return G_ClientInRange(c) && !views[G_ClientIndex(c)].acting && G_HasExtraViews(c);
}

/* A selection HUD layer written while no machine acts (a script, a death): its own view's machine gets it, and the
 * other views rebuild theirs in the frame's view pass. Returns whether it narrowed the unicast. */
bool G_ViewRestLayer(edict_t *ent, uint32_t layer) {
    gameClient_t *c = ent ? ent->client : NULL;
    if (layer != LAYER_PORTRAIT && layer != LAYER_COMMANDBAR && layer != LAYER_INFOPANEL && layer != LAYER_INVENTORY &&
        layer != LAYER_WORLD_HOVER)
        return false;
    if (!G_ClientViewsAtRest(c)) return false;
    FOR_LOOP(i, MAX_EXTRA_VIEWS) if (extra[i].client == c) extra[i].state.infopanel = (infoPanelCache_t){ .entity = UINT32_MAX, .count = -2 };
    c->commands_dirty = true;
    gi.UnicastView(ent, 0);
    return true;
}

/* game_export.ClientView: the server's calls for one machine of ent's client, or that machine leaving. */
void G_ClientView(edict_t *ent, uint32_t view, clientViewEvent_t event) {
    gameClient_t *c = ent ? ent->client : NULL;
    if (!G_ClientInRange(c)) return;
    clientViews_t *cv = &views[G_ClientIndex(c)];
    switch (event) {
        case CLIENT_VIEW_ENTER:
            G_SpreadRestCamera(c);
            G_PutView(c, G_ViewSlot(c, view));
            cv->acting = true;
            gi.UnicastView(ent, (int32_t)view);
            break;
        case CLIENT_VIEW_EXIT:
            if (!cv->resident) cv->rest = c->camera; /* the own view's machine moved it: not a script's to copy */
            G_PutView(c, 0);
            cv->acting = false;
            gi.UnicastView(ent, -1);
            break;
        case CLIENT_VIEW_GONE: {
            uint8_t const slot = G_FindViewSlot(c, view);
            uint32_t const bit = slot ? 1u << (MAX_PLAYERS + slot - 1) : 1u << c->ps.number;
            G_PutView(c, 0);
            FOR_LOOP(e, globals.num_edicts) g_edicts[e].selected &= ~bit; /* its selection leaves with its machine */
            G_ClearShopView(slot ? &extra[slot - 1].shop : &cv->shop);
            G_ForgetPlan(bit);
            if (slot) extra[slot - 1].client = NULL;
            c->selection_dirty = true;
            break;
        }
    }
}

/* The person at the machine acting in ent's client now, when it is one of the extra views (a co-op guest): the name
 * its connection gave (game_import.ViewName). NULL for the client's own machine and for the game's own work, which
 * speak as the player, whose name a script may set. */
cstring_t G_ClientViewName(edict_t *ent) {
    int32_t const view = ent ? G_ClientActingView(ent->client) : -1;
    return view > 0 ? gi.ViewName(ent, view) : NULL;
}

/* The view a machine of a shared seat acts in for c now (what gi.UnicastView addresses), -1 while none does: the
 * game's own work, which reaches every machine. A client one machine plays never acts in a view. */
int32_t G_ClientActingView(gameClient_t const *c) {
    clientViews_t const *cv = G_ClientInRange(c) ? &views[G_ClientIndex(c)] : NULL;
    return !cv || !cv->acting ? -1 : cv->resident ? (int32_t)extra[cv->resident - 1].view : 0;
}

/* FOR_CLIENT_VIEWS: start the client's view pass in its own view; VIEW_PASS_DONE when it has no other. */
uint32_t G_FirstView(gameClient_t *c) {
    if (!G_ClientInRange(c) || !G_HasExtraViews(c)) return 0;
    clientViews_t *cv = &views[G_ClientIndex(c)];
    G_PutView(c, 0);
    G_SpreadRestCamera(c);
    cv->commands = c->commands_dirty, cv->selection = c->selection_dirty || cv->resync, cv->presentation = c->presentation_dirty;
    cv->resync = false;
    cv->acting = true;
    gi.UnicastView(G_ViewEdict(c), 0);
    return 0;
}

/* The next view of the pass, its dirty flags as the pass began; VIEW_PASS_DONE after the last, the own view back. */
uint32_t G_NextView(gameClient_t *c, uint32_t slot) {
    if (!G_ClientInRange(c) || !G_HasExtraViews(c)) return VIEW_PASS_DONE;
    clientViews_t *cv = &views[G_ClientIndex(c)];
    if (!slot) cv->rest = c->camera; /* what the pass did to the own view is the own view's */
    for (uint32_t i = slot; i < MAX_EXTRA_VIEWS; i++) {
        if (extra[i].client != c) continue;
        c->commands_dirty = cv->commands, c->selection_dirty = cv->selection, c->presentation_dirty = cv->presentation;
        /* The hint's end rewrites this machine's presentation, in its own turn, so the layer leaves without it. */
        if (extra[i].hint && G_Time() >= extra[i].hint) extra[i].hint = 0, c->presentation_dirty = true;
        G_PutView(c, (uint8_t)(i + 1));
        gi.UnicastView(G_ViewEdict(c), (int32_t)extra[i].view);
        return i + 1;
    }
    G_PutView(c, 0);
    cv->acting = false;
    gi.UnicastView(G_ViewEdict(c), -1);
    return VIEW_PASS_DONE;
}

/* The selection bit of view `slot` (0 the client's own, else extra[slot - 1]), 0 when no machine plays it. */
static uint32_t G_SlotBit(gameClient_t const *c, uint32_t slot) {
    if (!slot) return 1u << c->ps.number;
    return extra[slot - 1].client == c ? 1u << (MAX_PLAYERS + slot - 1) : 0;
}

/* FOR_SELECTING_VIEWS: remember the view in place and start at the client's first view whose bit is in `mask`. */
uint32_t G_FirstSelectingView(gameClient_t *c, uint32_t mask) {
    if (!G_ClientInRange(c)) return VIEW_PASS_DONE;
    views[G_ClientIndex(c)].home = views[G_ClientIndex(c)].resident;
    return G_NextSelectingView(c, mask, 0);
}

/* The next view after `cursor` (the last one's slot + 1) whose selection bit is in `mask`, put in place; after the
 * last, the view that was in place before comes back. A swap made while a machine acts in a command syncs that
 * machine's selection at once; the views it changed besides are synced in the next frame's view pass. */
uint32_t G_NextSelectingView(gameClient_t *c, uint32_t mask, uint32_t cursor) {
    clientViews_t *cv = &views[G_ClientIndex(c)];
    for (uint32_t slot = cursor; slot <= MAX_EXTRA_VIEWS; slot++) {
        if (!(mask & G_SlotBit(c, slot))) continue;
        G_PutView(c, (uint8_t)slot);
        cv->resync |= slot != cv->home;
        return slot + 1;
    }
    G_PutView(c, cv->home);
    return VIEW_PASS_DONE;
}

/* The extra view acting now (a co-op guest's machine) shows the cinematic skip hint until `end`; its presentation is
 * written again (the next view pass hands every view the dirty flag), so the hint reaches that machine alone. */
void G_SetViewSkipHint(gameClient_t *c, uint32_t end) {
    clientViews_t const *cv = G_ClientInRange(c) ? &views[G_ClientIndex(c)] : NULL;
    if (!cv || !cv->acting || !cv->resident) return;
    extra[cv->resident - 1].hint = end, c->presentation_dirty = true;
}

bool G_ViewSkipHint(gameClient_t const *c) {
    clientViews_t const *cv = G_ClientInRange(c) ? &views[G_ClientIndex(c)] : NULL;
    return cv && cv->acting && cv->resident && G_Time() < extra[cv->resident - 1].hint;
}

/* A new map, a load: no machine has a view of the new clients until the server names one. */
void G_ResetClientViews(void) {
    memset(extra, 0, sizeof(extra));
    memset(views, 0, sizeof(views));
    G_ResetUnitShortcutClicks();
    G_ResetAllyPlans();
}
