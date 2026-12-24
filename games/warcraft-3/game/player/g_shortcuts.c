/*
 * g_shortcuts.c -- Warcraft III persistent Hero / idle-worker shortcuts.
 *
 * The roster is deliberately not polled every frame. Gameplay transitions
 * mark a player's shortcut layer dirty; the next frame rebuilds that layer
 * once. User activations may scan entities because they are discrete input
 * events rather than simulation hot paths.
 */
#include "g_local.h"
#include "g_tournament.h"
#include "player/player_state.h"
#include "player/shortcuts.h"
#include "skills/s_skills.h"
#include "units/corpse_decay.h"

#define WC3_HERO_BUTTON_DOUBLE_CLICK_MS 500 // milliseconds; matches the existing Hero shortcut double-activation window
#define WC3_IDLE_WORKER_CYCLE_MS 1000 // milliseconds; retail 1.29.2 cycles F8/HUD clicks within 1.0 s and resets at >= 1.0 s
#define WC3_HERO_DAMAGE_ALERT_MS 3000 // milliseconds; keeps a damaged Hero conspicuous through several red pulses without rebuilding on expiry
#define WC3_SHORTCUT_VITAL_SWEEP_INTERVAL_FRAMES 10u
#define WC3_SHORTCUT_VITAL_SWEEP_MAX_BYTES (3u + BZ_UI_ENTITY_STAT_BATCH * 5u) // bytes; opcode/header plus fixed-size entries

/* Runtime shortcut repeat tracker (entity edict number and game-time ms); cleared on map/load/test reset. */
typedef struct {
    uint32_t entity;
    uint32_t time;
} shortcutClick_t;

static shortcutClick_t hero_shortcut_clicks[MAX_CLIENTS];
/* Per-view idle-worker cycle state indexed by G_ClientViewBit slot so shared-seat co-op views cycle independently. */
static shortcutClick_t idle_worker_cycles[sizeof(uint32_t) * CHAR_BIT];

void G_ResetUnitShortcutClicks(void) {
    memset(hero_shortcut_clicks, 0, sizeof(hero_shortcut_clicks));
    memset(idle_worker_cycles, 0, sizeof(idle_worker_cycles));
}

static bool G_ShortcutIsControlledMonster(gameClient_t *client, edict_t const *ent) {
    return client && ent && ent->inuse && (ent->svflags & SVF_MONSTER) &&
        G_UnitCanControl(client, ent);
}

/* A worker is a unit classified Worker ("peon" in its type list, UNIT_TYPE_PEON), whatever it can build or harvest,
 * as 1.29.2's idle-worker button counts them: Hero Line Wars 9.3's Wisp, its build list and abilities cleared by the
 * map, is listed; Wintermaul DV 4's builder (a build list, classification cleared), a probe map's Peasant with its
 * classification cleared and a Ghoul (Harvest only) are not; a Footman classified Worker is. A build list or Ahar
 * made a worker here before. */
bool G_UnitIsWorker(edict_t const *ent) { return G_UnitHasClassification(ent, WC3_UNIT_TYPE_PEON); }

/* Hidden from the world, as by ShowUnit(false). Fix (#2990): invisibility shares RF_HIDDEN, so a Hero's button went as
 * he walked the wind or drank an Invisibility potion, and an invisible idle worker was not counted. 1.29.2 keeps both
 * (invisible-shortcuts.j). */
static bool shortcut_hidden(edict_t const *ent) {
    return (ent->s.renderfx & RF_HIDDEN) && !S_UnitUsesInvisibilityRenderFlag(ent);
}

/* A Hero has a button whatever becomes of him: hidden with ShowUnit, in a transport, trapped, split or dead
 * (#3047: the button of a hidden or split one went here and came back). So this asks whose he is, not whether he can
 * be controlled now. An ally's has one only with the advanced grant that also opens his resources: 1.29.2 shows none
 * for basic shared control (input-hero-buttons.j s11, s12). */
bool G_UnitShowsHeroShortcut(gameClient_t *client, edict_t const *ent) {
    return client && ent && ent->inuse && (ent->svflags & SVF_MONSTER) &&
        (ent->s.player == client->ps.number || G_CanViewTeamResources(client->ps.number, ent->s.player)) &&
        ent->data.UnitBalance && ent->data.UnitUI && !G_UnitHasFlag(ent, UNIT_FLAG_TRAINING) &&
        !ent->data.UnitUI->hideHeroBar && !(ent->aiflags & AI_ILLUSION) &&
        G_UnitIsHero(ent) && !G_UnitIsHeroCorpse(ent);
}

bool G_UnitIsIdleWorker(edict_t const *ent) {
    if (!ent || !ent->inuse || !(ent->svflags & SVF_MONSTER) ||
        !ent->data.UnitBalance || G_UnitHasFlag(ent, UNIT_FLAG_TRAINING) || G_UnitIsStructure(ent) ||
        M_IsDead(ent) || shortcut_hidden(ent) ||
        S_GoldMineWorkerIsInside(ent) || (ent->orders && ent->orders->holding_position) ||
        !ent->currentmove || ent->currentmove->proc || !ent->currentmove->animation ||
        strcmp(ent->currentmove->animation, "stand")) {
        return false;
    }
    return G_UnitIsWorker(ent);
}

bool G_UnitShowsIdleWorkerShortcut(gameClient_t *client, edict_t const *ent) {
    return G_ShortcutIsControlledMonster(client, ent) && G_UnitIsIdleWorker(ent);
}

void G_InvalidateUnitShortcuts(gameClient_t *client) {
    if (client) client->shortcuts.dirty = true;
}

void G_InvalidateAllUnitShortcuts(void) {
    FOR_LOOP(i, game.max_clients) G_InvalidateUnitShortcuts(game.clients + i);
}

void G_InvalidateUnitShortcutsForUnit(edict_t *ent) {
    /* This hook is also called from generic entity destruction paths. Keep it
     * cheap for projectiles, effects, destructables, and ordinary units so
     * they cannot trigger an unnecessary full shortcut-roster rebuild. */
    if (!ent || !ent->inuse || !(ent->svflags & SVF_MONSTER)) return;
    if ((!ent->data.UnitBalance || !G_UnitIsHero(ent)) &&
        !G_UnitIsWorker(ent)) return;

    FOR_LOOP(i, game.max_clients) {
        gameClient_t *client = game.clients + i;
        if (G_PlayerCanControl(client->ps.number, ent->s.player)) G_InvalidateUnitShortcuts(client);
    }
}

/* Record one real-damage alert on an owned Hero and rebuild its shortcut once.
 * The client animates until this absolute deadline, so combat does not create per-frame layout traffic. */
void G_AlertHeroShortcutDamage(edict_t *ent) {
    gameClient_t *owner;

    if (!ent || !ent->inuse || !(ent->svflags & SVF_MONSTER) ||
        !ent->data.UnitBalance || !G_UnitIsHero(ent)) return;
    owner = G_GetPlayerClientByNumber(ent->s.player);
    if (!owner || owner->ps.number != ent->s.player || !G_UnitShowsHeroShortcut(owner, ent)) return;

    /* Damage used to leave the persistent Hero button visually unchanged; carry one expiry timestamp in its next layout instead. */
    ent->unit_state->shortcut_alert_until = G_Time() + WC3_HERO_DAMAGE_ALERT_MS;
    G_InvalidateUnitShortcuts(owner);
}

edict_t *G_GetNextIdleWorker(gameClient_t *client, uint32_t after) {
    uint32_t count = globals.num_edicts;

    if (!client || count <= 1) return NULL;
    if (after >= count) after = 0;

    for (uint32_t i = after + 1; i < count; i++) {
        edict_t *ent = &globals.edicts[i];
        if (G_UnitShowsIdleWorkerShortcut(client, ent)) return ent;
    }
    for (uint32_t i = 1; i <= after && i < count; i++) {
        edict_t *ent = &globals.edicts[i];
        if (G_UnitShowsIdleWorkerShortcut(client, ent)) return ent;
    }
    return NULL;
}

/* A place in creation order: the edict's serial, or a later number of the same counter once he changed hands. */
static uint32_t shortcut_hero_order(edict_t const *hero) {
    return hero->unit_state && hero->unit_state->hero_order ? hero->unit_state->hero_order : hero->serial;
}

/* Hero buttons and F1-F7 follow the order the Heroes came into play, as 1.29.2 does (measured 2026-12-13, #797): not
 * level, type or rawcode, and not the multiselect panel's order. A revived Hero keeps his edict and so his place. */
int32_t G_CompareHeroShortcutOrder(edict_t const *a, edict_t const *b) {
    uint32_t const first = shortcut_hero_order(a), second = shortcut_hero_order(b);
    if (first != second) return first < second ? -1 : 1;
    return a < b ? -1 : a > b;
}

/* 1.29.2 puts a Hero given with SetUnitOwner behind the new owner's others, also one taken away and given back
 * (input-hero-given.j); his spawn decided here. A trained Hero exists here from the order on, hidden, and counts from
 * when he comes out. TODO: some Heroes their giver made second land further up in 1.29.2; rule not found (#3147). */
void G_HeroShortcutJoins(edict_t *hero) {
    if (hero && hero->unit_state && hero->data.UnitBalance && G_UnitIsHero(hero))
        hero->unit_state->hero_order = ++level.edict_serial;
}

/* Sorts a Hero into the row; whoever is behind a full one gets no place. */
static void shortcut_place_hero(edict_t **row, edict_t *hero) {
    FOR_LOOP(i, WC3_HERO_BUTTONS) {
        edict_t *next = row[i];
        if (next && G_CompareHeroShortcutOrder(next, hero) < 0) continue;
        row[i] = hero;
        if (!(hero = next)) return;
    }
}

/* The player's own Heroes from the top, then his allies', who start behind the places reserved for his own: with two
 * own Heroes 1.29.2 leaves the third place empty (input-hero-shared.j). Every Hero had a button here, in one order (#3046). */
void G_HeroShortcutRoster(gameClient_t *client, edict_t *places[WC3_HERO_BUTTONS]) {
    edict_t *allied[WC3_HERO_BUTTONS] = { 0 };
    uint32_t place = client->shortcuts.reserved_heroes ? client->shortcuts.reserved_heroes - 1u
                                                       : WC3_RESERVED_HERO_BUTTONS;

    memset(places, 0, WC3_HERO_BUTTONS * sizeof(*places));
    FILTER_EDICTS(ent, G_UnitShowsHeroShortcut(client, ent))
        shortcut_place_hero(ent->s.player == client->ps.number ? places : allied, ent);
    while (place < WC3_HERO_BUTTONS && places[place]) place++;
    for (uint32_t i = 0; place < WC3_HERO_BUTTONS && allied[i]; i++, place++) places[place] = allied[i];
}

void G_SetReservedHeroButtons(int32_t player, int32_t places) {
    FOR_LOOP(i, game.max_clients) {
        gameClient_t *client = game.clients + i;
        if (player >= 0 && client->ps.number != (uint32_t)player) continue;
        client->shortcuts.reserved_heroes = 1 + MIN(MAX(places, 0), WC3_HERO_BUTTONS);
        G_InvalidateUnitShortcuts(client);
    }
}

/* Selects those of the units the player may select and control; additive toggles a single one. */
static bool G_SelectShortcutUnits(edict_t *clent, edict_t *const *units, uint32_t count, bool additive) {
    gameClient_t *client;
    edict_t *able[WC3_SELECTION_MAX], *next[WC3_SELECTION_MAX];
    uint32_t bit, nable = 0, nnext = 0;

    if (!clent || !(client = clent->client)) return false;
    FOR_LOOP(i, count) if (nable < WC3_SELECTION_MAX && G_UnitCanControl(client, units[i]) &&
                           G_UnitCanBeSelected(client, units[i])) able[nable++] = units[i];
    if (!nable) return false;

    bit = G_ClientViewBit(client); /* the selection of the machine that pressed it (g_views.c) */
    if (additive) nnext = G_SelectRules(client, able, nable, SELECT_ADD, next);
    else FOR_LOOP(i, nable) next[nnext++] = able[i];
    FILTER_EDICTS(ent, ent->inuse && (ent->selected & bit)) G_DeselectEntity(client, ent);
    FOR_LOOP(i, nnext) G_SelectEntity(client, next[i]);
    if (nnext) {
        edict_t *ordered[1];
        if (G_GetOrderedSelectedUnits(client, ordered, 1)) G_FocusSelectedUnit(client, ordered[0]);
        if (G_IsEntitySelected(client, able[0])) G_QueueSelectionSound(able[0], true);
    }
    G_SyncClientSelection(client);
    return true;
}

static void G_CenterShortcutUnit(edict_t *clent, edict_t const *target) {
    if (!clent || !clent->client || !target || !target->inuse ||
        !G_UnitCanControl(clent->client, target)) return;
    G_ClientSetCameraPosition(clent, &target->s.origin2);
}

/* Who answers for a Hero's button in 1.29.2 (input-hero-buttons.j, input-hero-shared.j): the transport he is in, the
 * living elementals he split into, nobody for a dead or ShowUnit-hidden one, else himself. A dead or hidden Hero's
 * button moved the camera here, and one in a transport did nothing. */
static uint32_t shortcut_hero_units(edict_t *hero, edict_t *units[WC3_SELECTION_MAX]) {
    uint32_t count;

    if (M_IsDead(hero)) return 0;
    if ((units[0] = S_CargoTransportForUnit(hero))) return 1;
    if ((count = S_BrewmasterElementals(hero, units, WC3_SELECTION_MAX))) return count;
    if (shortcut_hidden(hero)) return 0;
    units[0] = hero;
    return 1;
}

static void G_ActivateHeroShortcut(edict_t *clent, edict_t *hero) {
    edict_t *units[WC3_SELECTION_MAX];
    int32_t client_index;
    shortcutClick_t *click;
    uint32_t number, count;
    uint32_t now;
    bool double_click;

    if (!clent || !clent->client || !hero || !G_UnitShowsHeroShortcut(clent->client, hero)) return;
    client_index = (int32_t)(clent->client - game.clients);
    if (client_index < 0 || client_index >= game.max_clients || client_index >= MAX_CLIENTS) return;
    if (!(count = shortcut_hero_units(hero, units))) return;

    number = (uint32_t)(hero - globals.edicts);
    click = &hero_shortcut_clicks[client_index];
    now = G_Time();
    double_click = click->entity == number && (uint32_t)(now - click->time) < WC3_HERO_BUTTON_DOUBLE_CLICK_MS;
    click->entity = number;
    click->time = now;

    /* Hero HUD buttons and F1-F7 share one same-Hero double-activation rule:
     * an isolated activation selects only; a second activation within 500 ms
     * centers the camera. Being already selected does not turn a later single
     * activation into an implicit camera jump. */
    if (double_click)
        G_CenterShortcutUnit(clent, units[0]);
    else
        G_SelectShortcutUnits(clent, units, count, false);
}

void G_ActivateHeroButton(edict_t *clent, uint32_t number) {
    gameClient_t *client = clent ? clent->client : NULL;

    if (!clent || !clent->client || number >= globals.num_edicts) return;
    if (client->menu.on_entity_selected) {
        int32_t const client_index = (int32_t)(client - game.clients);
        edict_t *hero = &globals.edicts[number];

        if (!G_UnitShowsHeroShortcut(client, hero) || M_IsDead(hero) || shortcut_hidden(hero)) return;
        /* A target click is not part of the select/double-click sequence. */
        if (client_index >= 0 && client_index < game.max_clients && client_index < MAX_CLIENTS)
            hero_shortcut_clicks[client_index] = (shortcutClick_t){0};
        if (client->menu.on_entity_selected(clent, hero)) Get_Commands_f(clent);
        return;
    }
    G_ActivateHeroShortcut(clent, &globals.edicts[number]);
}

void G_ActivateHeroKey(edict_t *clent, uint32_t slot) {
    edict_t *places[WC3_HERO_BUTTONS];

    if (!clent || !clent->client || slot >= WC3_HERO_BUTTONS) return;
    G_HeroShortcutRoster(clent->client, places);
    G_ActivateHeroShortcut(clent, places[slot]); /* an empty place (NULL) does nothing */
}

/* F8 and the HUD button share one 1000 ms cycle window in 1.29.2 (#2762): activating again within
 * WC3_IDLE_WORKER_CYCLE_MS advances from the previous worker in roster order, while >= 1000 ms resets to the first
 * eligible worker (which is why #2006's 1.2 s probe stayed on W1). Previously this always restarted from 0. */
void G_ActivateIdleWorkerShortcut(edict_t *clent, uint32_t hinted_number, bool additive) {
    gameClient_t *client;
    if (!clent || !(client = clent->client)) return;
    (void)hinted_number;

    uint32_t const view = (uint32_t)__builtin_ctz(G_ClientViewBit(client));
    shortcutClick_t *cycle = &idle_worker_cycles[view];
    uint32_t const now = G_Time();
    bool const snaps = G_PlayerSnapsOnDoubleClick(client); /* "Centre on a worker on double click" */
    /* The second of a quick pair centres the worker the first selected. It then counts as already past the double
     * click, so the next press goes on to the next worker. */
    if (snaps && cycle->entity && cycle->time <= now && now - cycle->time < WC3_HERO_BUTTON_DOUBLE_CLICK_MS) {
        G_CenterShortcutUnit(clent, &globals.edicts[cycle->entity]);
        cycle->time = now - WC3_HERO_BUTTON_DOUBLE_CLICK_MS;
        return;
    }
    uint32_t const after = cycle->entity && cycle->time <= now &&
        (uint32_t)(now - cycle->time) < WC3_IDLE_WORKER_CYCLE_MS ? cycle->entity : 0;
    edict_t *worker = G_GetNextIdleWorker(client, after);
    if (!worker) {
        *cycle = (shortcutClick_t){0};
        client->shortcuts.last_idle_worker = 0;
        G_InvalidateUnitShortcuts(client);
        return;
    }

    if (!G_SelectShortcutUnits(clent, &worker, 1, additive)) return;
    if (!snaps) G_CenterShortcutUnit(clent, worker);
    *cycle = (shortcutClick_t){ .entity = (uint32_t)(worker - globals.edicts), .time = now };
    client->shortcuts.last_idle_worker = cycle->entity;
    G_InvalidateUnitShortcuts(client);
}

/* The roster cache is runtime-only; clearing it on disconnect, load and
 * rebuild prevents a recycled edict from inheriting another Hero's vitals. */
void G_ClearUnitShortcutVitals(gameClient_t *client) {
    if (!client) return;
    if (client->shortcuts.vitals) gi.MemFree(client->shortcuts.vitals);
    client->shortcuts.vitals = NULL;
    client->shortcuts.vital_count = 0;
    client->shortcuts.vital_sweep_cursor = 0;
    client->shortcuts.vital_sweep_frame = 0;
}

/* Each unicast contains only authorized, normalized HUD stats: never world
 * position, model or vision. Batch changed values instead of serializing the
 * entire Hero layout for every health/mana regeneration tick. */
static void G_WriteShortcutVitalBatch(edict_t *clent, unitShortcutVital_t const *items, uint32_t count, bool clear) {
    gi.Write(PF_BYTE, &(int32_t){svc_ui_entity_stats});
    gi.Write(PF_BYTE, &(int32_t){clear});
    gi.Write(PF_BYTE, &(int32_t){count});
    FOR_LOOP(i, count) {
        gi.Write(PF_SHORT, &(int32_t){items[i].entity});
        gi.Write(PF_BYTE, &(int32_t){items[i].hp});
        gi.Write(PF_BYTE, &(int32_t){items[i].mana});
        gi.Write(PF_BYTE, &(int32_t){items[i].has_mana});
    }
    gi.unicast(clent);
}

/* Only O(shortcut-roster Heroes) work per client per tick. This path is
 * independent of world snapshot admission, including shared control without
 * shared vision. Validate the whole roster before emitting any HUD values. */
void G_SendUnitShortcutVitals(edict_t *clent, bool clear) {
    gameClient_t *client = clent ? clent->client : NULL;
    unitShortcutState_t *shortcuts;
    unitShortcutVital_t batch[BZ_UI_ENTITY_STAT_BATCH];
    uint32_t count = 0;

    if (!client || !client->connected) return;
    shortcuts = &client->shortcuts;
    if (clear) {
        shortcuts->vital_sweep_cursor = 0;
        shortcuts->vital_sweep_frame = 0;
    }
    FOR_LOOP(i, shortcuts->vital_count) {
        unitShortcutVital_t const *entry = shortcuts->vitals + i;
        if (entry->entity >= globals.num_edicts ||
            !G_UnitShowsHeroShortcut(client, globals.edicts + entry->entity) ||
            globals.edicts[entry->entity].spawn_time != entry->spawn_time) {
            /* Free, owner change or eligibility changes invalidate both the
             * shortcuts and their authorized vital channel. Clear immediately
             * so the client cannot display stale data until the next rebuild. */
            G_WriteShortcutVitalBatch(clent, NULL, 0, true);
            shortcuts->vital_sweep_cursor = 0;
            shortcuts->vital_sweep_frame = 0;
            G_InvalidateUnitShortcuts(client);
            return;
        }
    }
    FOR_LOOP(i, shortcuts->vital_count) {
        unitShortcutVital_t *entry = shortcuts->vitals + i;
        edict_t const *hero = globals.edicts + entry->entity;
        uint8_t const hp = compress_stat(&hero->health);
        uint8_t const mana = compress_stat(&hero->mana);
        uint8_t const pool = hero->mana.max_value > 0.0f;
        if (!clear && hp == entry->hp && mana == entry->mana && pool == entry->has_mana) continue;
        entry->hp = hp;
        entry->mana = mana;
        entry->has_mana = pool;
        batch[count++] = *entry;
        if (count == BZ_UI_ENTITY_STAT_BATCH) {
            G_WriteShortcutVitalBatch(clent, batch, count, clear);
            count = 0;
            clear = false;
        }
    }
    if (count || clear) G_WriteShortcutVitalBatch(clent, batch, count, clear);
}

/* A changed-only update can be lost after its cached value advances. Periodic
 * bounded full-value bands make the recipient mirror converge; changed rows
 * are always sent first by G_SendUnitShortcutVitals(). */
static void G_SendUnitShortcutVitalSweep(edict_t *clent) {
    gameClient_t *client = clent ? clent->client : NULL;
    unitShortcutState_t *shortcuts;
    unitShortcutVital_t batch[BZ_UI_ENTITY_STAT_BATCH];
    uint32_t const max_entries = (WC3_SHORTCUT_VITAL_SWEEP_MAX_BYTES - 3u) / 5u;
    uint32_t count;

    if (!client || !client->connected) return;
    shortcuts = &client->shortcuts;
    if (!shortcuts->vital_count) return;
    if (++shortcuts->vital_sweep_frame < WC3_SHORTCUT_VITAL_SWEEP_INTERVAL_FRAMES) return;
    shortcuts->vital_sweep_frame = 0;
    if (shortcuts->vital_sweep_cursor >= shortcuts->vital_count) shortcuts->vital_sweep_cursor = 0;
    count = MIN(max_entries, shortcuts->vital_count - shortcuts->vital_sweep_cursor);
    FOR_LOOP(i, count) batch[i] = shortcuts->vitals[shortcuts->vital_sweep_cursor + i];
    shortcuts->vital_sweep_cursor += count;
    if (shortcuts->vital_sweep_cursor >= shortcuts->vital_count) shortcuts->vital_sweep_cursor = 0;
    G_WriteShortcutVitalBatch(clent, batch, count, false);
}

void G_UpdateClientUnitShortcuts(void) {
    G_TournamentFrame();
    FOR_LOOP(i, game.max_clients) {
        gameClient_t *client = game.clients + i;
        edict_t *clent;

        if (!client->connected) continue;
        clent = G_GetPlayerEntityByNumber(client->ps.number);
        if (!clent || clent->client != client) continue;
        if (client->shortcuts.dirty) {
            client->shortcuts.dirty = false;
            UI_WriteUnitShortcutLayer(clent);
            G_SendUnitShortcutVitals(clent, true);
        } else {
            G_SendUnitShortcutVitals(clent, false);
            G_SendUnitShortcutVitalSweep(clent);
        }
    }
}
