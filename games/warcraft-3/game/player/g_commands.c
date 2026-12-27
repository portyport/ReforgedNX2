#include <stdarg.h>
#include <ctype.h>
#include <stdlib.h>

#include "hud/button_effect.h"
#include "core/camera_state.h"
#include "g_local.h"
#include "hud/command_card_refresh.h"
#include "hud/hud_menu_options.h"
#include "units/ability_ranks.h"
#include "units/bare_order.h"
#include "units/equipment.h"
#include "units/stock.h"
#include "g_minimap_markers.h"
#include "g_tournament.h"
#include "player/smart_tree.h"
#include "player/click_target.h"
#include "player/widget_selection.h"
#include "player/script_selection.h"
#include "player/selectable.h"
#include "skills/rally_click.h"
#include "skills/s_cargo_query.h"
#include "skills/s_skills.h"
#include "skills/train_group.h"
#include "jass/jass.h"
#include "player/cinematic_skip.h"
#include "player/player_state.h"
#include "player/upgrade_command.h"
#include "script/frame_events.h"
#include "script/script_keys.h"
#include "script/script_mouse.h"
#include "session/g_player_quit.h"

typedef struct {
    edict_t *const *previous;
    uint32_t previous_count;
    edict_t *const *repeat;
    uint32_t repeat_count;
} selectionDelta_t;

#define CLIENTCOMMAND(NAME) void CMD_##NAME(edict_t *clent, uint32_t argc, cstring_t argv[])
/* Server authority and HUD share the same WC3-only selection policy. Only the
 * classic 12 and the Reforged 24 have HUD layouts; anything else falls back to
 * 24 and is reported once per distinct value so the substitution is visible. */
uint32_t G_SelectionLimit(void) {
    static char warned[16];
    cstring_t value = gi.CvarString("wc3_selection_limit", "24");

    if (!strcmp(value, "12")) return 12u;
    if (strcmp(value, "24") && strncmp(value, warned, sizeof(warned) - 1)) {
        fprintf(stderr, "wc3_selection_limit \"%s\" is unsupported (12 or 24); using 24\n", value);
        strlcpy(warned, value, sizeof(warned));
    }
    return WC3_SELECTION_MAX;
}
#define WC3_ENEMIES_CLEAR_RADIUS 768.0f

typedef struct {
    cstring_t name;
    bool value;
} cheatToggleValue_t;

static cheatToggleValue_t const cheat_toggle_values[] = {
    { "on", true }, { "1", true }, { "off", false }, { "0", false },
};

/* Focus is presentation/input state within an existing selection, not a saved
 * gameplay relationship. Keep it out of GAMECLIENT so save compatibility does
 * not depend on which multiselect subgroup happened to own the HUD. */
static uint32_t selection_focus[MAX_CLIENTS];
/* The Tab subgroup one command's orders are narrowed to (the command ended in "subgroup"): set and cleared around
 * that dispatch in G_ClientCommand, so like the focus it is input state and never saved. */
typedef struct {
    gameClient_t const *client; /* the ordering player; NULL while no command narrows */
    uint32_t class_id;          /* the focused unit's type when the command came */
} orderSubgroup_t;
static orderSubgroup_t order_subgroup;
#ifdef BZ_TESTS
static uint32_t test_selection_checks;
void G_ResetTestSelectionChecks(void) { test_selection_checks = 0; }
uint32_t G_GetTestSelectionChecks(void) { return test_selection_checks; }
#define TEST_SELECTION_CHECK() test_selection_checks++
#else
#define TEST_SELECTION_CHECK() ((void)0)
#endif
static bool G_DebugIsNumber(cstring_t text);
static void G_PublishEndCinematicForHumans(edict_t *clent, bool debug_log);

uint32_t *G_SelectionFocusSlot(gameClient_t *client) {
    int32_t index;

    if (!client || !game.clients) return NULL;
    index = (int32_t)(client - game.clients);
    if (index < 0 || index >= MAX_CLIENTS) return NULL;
    return &selection_focus[index];
}

static int32_t G_SelectionPriority(edict_t const *ent) {
    UnitData_t const *data;

    if (!ent) return 0;
    data = ent->data.UnitData ? ent->data.UnitData : G_UnitData(ent->class_id);
    return data ? data->priority : 0;
}

static int32_t G_SelectionLevel(edict_t const *ent) {
    UnitBalance_t const *balance;

    if (!ent) return 0;
    balance = ent->data.UnitBalance ? ent->data.UnitBalance : G_UnitBalance(ent->class_id);
    return balance ? balance->level : 0;
}

/* Open Work Work's MAKEFOURCC stores the first character in the low byte, while
 * Warsmash's War3ID value stores it in the high byte.  Selection ordering uses
 * Warsmash's numeric War3ID tie-break, so compare a canonical byte-swapped
 * value rather than the native class_id integer. */
static uint32_t G_SelectionRawcodeValue(uint32_t class_id) {
    return ((class_id & 0x000000ffu) << 24) |
           ((class_id & 0x0000ff00u) << 8) |
           ((class_id & 0x00ff0000u) >> 8) |
           ((class_id & 0xff000000u) >> 24);
}

/* Return < 0 when lhs belongs before rhs in Warcraft selection presentation.
 * Warsmash sorts unit type priority, level, then War3ID descending. Equal
 * unit types compare equal so stable callers preserve authoritative entity
 * scan order for otherwise-identical entries. The multiselect panel and Hero
 * shortcuts intentionally share this comparator. */
int32_t G_CompareSelectionOrder(edict_t const *lhs, edict_t const *rhs) {
    int32_t left_value;
    int32_t right_value;
    uint32_t left_rawcode;
    uint32_t right_rawcode;

    left_value = G_SelectionPriority(lhs);
    right_value = G_SelectionPriority(rhs);
    if (left_value != right_value) return left_value > right_value ? -1 : 1;

    left_value = G_SelectionLevel(lhs);
    right_value = G_SelectionLevel(rhs);
    if (left_value != right_value) return left_value > right_value ? -1 : 1;

    left_rawcode = G_SelectionRawcodeValue(lhs ? lhs->class_id : 0);
    right_rawcode = G_SelectionRawcodeValue(rhs ? rhs->class_id : 0);
    if (left_rawcode != right_rawcode) return left_rawcode > right_rawcode ? -1 : 1;
    return 0;
}

uint32_t G_GetOrderedSelectedUnits(gameClient_t *client, edict_t * *out, uint32_t max_out) {
    uint32_t seen = 0;

    if (!client || !out || !max_out) return 0;

    FOR_SELECTED_UNITS(client, ent) {
        uint32_t insert;

        if (seen < max_out) {
            insert = seen;
            out[insert] = ent;
        } else if (G_CompareSelectionOrder(ent, out[max_out - 1]) < 0) {
            /* Keep the best max_out entries even if malformed/scripted state
             * ever exceeds the configured authoritative selection cap. */
            insert = max_out - 1;
            out[insert] = ent;
        } else {
            seen++;
            continue;
        }

        while (insert > 0 && G_CompareSelectionOrder(out[insert], out[insert - 1]) < 0) {
            edict_t *swap = out[insert - 1];
            out[insert - 1] = out[insert];
            out[insert] = swap;
            insert--;
        }
        seen++;
    }

    return MIN(seen, max_out);
}

static bool G_TargetModeActive(gameClient_t *client) {
    return client && (client->menu.on_entity_selected || client->menu.on_location_selected);
}

/* Whether an optional word ("queue", "box") follows the command's fixed arguments. */
static bool G_CommandHasToken(uint32_t argc, cstring_t argv[], uint32_t first_optional, cstring_t token) {
    for (uint32_t i = first_optional; i < argc; i++) {
        if (!strcmp(argv[i], token)) return true;
    }
    return false;
}

static bool G_CommandQueueRequested(uint32_t argc, cstring_t argv[], uint32_t first_optional) {
    return G_CommandHasToken(argc, argv, first_optional, "queue");
}

static bool G_SelectionListContains(edict_t *const *selection, uint32_t count, edict_t const *ent) {
    FOR_LOOP(i, count) {
        if (selection[i] == ent) return true;
    }
    return false;
}

static void G_PublishSelectionDelta(gameClient_t *client, selectionDelta_t const *delta) {
    if (!client) return;
    FOR_LOOP(i, delta->previous_count) {
        edict_t *ent = delta->previous[i];
        if (!G_IsEntitySelected(client, ent)) G_PublishSelectionEvent(client, ent, false);
    }
    FOR_SELECTED_UNITS(client, ent) {
        /* An additive same-type gather reselects its surviving hits, including the anchor.
         * Walking the final membership keeps the normal event order and visits every unit once. */
        if (!G_SelectionListContains(delta->previous, delta->previous_count, ent) ||
            (G_SelectionListContains(delta->repeat, delta->repeat_count, ent) &&
             (ent == delta->repeat[0] || G_UnitCanControl(client, ent))))
            G_PublishSelectionEvent(client, ent, true);
    }
}

static bool G_ParseEntityNumber(cstring_t text, uint32_t *number) {
    char *end = NULL;
    unsigned long value;

    if (!text || !*text || !number) return false;
    value = strtoul(text, &end, 10);
    if (!end || *end || value >= globals.num_edicts) return false;
    *number = (uint32_t)value;
    return true;
}

edict_t *G_GetMainSelectedUnit(gameClient_t *client) {
    uint32_t *focus = G_SelectionFocusSlot(client);
    edict_t *ordered[1];

    if (focus && *focus > 0 && *focus < globals.num_edicts) {
        edict_t *ent = &globals.edicts[*focus];
        if (G_IsEntitySelected(client, ent)) return ent;
    }
    if (G_GetOrderedSelectedUnits(client, ordered, sizeof(ordered) / sizeof(ordered[0]))) {
        if (focus) *focus = ordered[0]->s.number;
        return ordered[0];
    }
    if (focus) *focus = 0;
    return NULL;
}


void G_SyncClientSelection(gameClient_t *client) {
    edict_t *clent;
    uint32_t selected[WC3_SELECTION_MAX];
    uint32_t count = 0;
    uint32_t const limit = G_SelectionLimit();

    if (!client) return;
    /* A client several machines play, with none acting (a death, a script): each machine's selection is synced in the
     * frame's view pass (G_UpdateClientSelections), so no machine is sent another's. */
    if (G_ClientViewsAtRest(client)) {
        client->selection_dirty = true;
        return;
    }
    client->selection_dirty = false;
    FOR_SELECTED_UNITS(client, ent) {
        if (count >= limit) break;
        selected[count++] = ent->s.number;
    }

    if (!client->connected) {
        G_InvalidateCommands(client);
        return;
    }
    clent = G_GetPlayerEntityByNumber(client->ps.number);
    if (!clent || clent->client != client) {
        G_InvalidateCommands(client);
        return;
    }

    gi.Write(PF_BYTE, &(int32_t){svc_set_selection});
    gi.Write(PF_BYTE, &(int32_t){count});
    FOR_LOOP(i, count) gi.Write(PF_LONG, &(int32_t){selected[i]});
    gi.unicast(clent);

    Get_Portrait_f(clent);
    Get_Commands_f(clent);
}

bool G_FocusSelectedUnit(gameClient_t *client, edict_t *ent) {
    uint32_t *focus = G_SelectionFocusSlot(client);

    if (!focus || !G_IsEntitySelected(client, ent)) return false;
    *focus = ent->s.number;
    return true;
}

/* Whether the order in dispatch reaches this unit: every selected unit, unless the command ended in "subgroup" (Ctrl
 * with Subgroup order modifier key on), which narrows it to the focused unit's type, the Tab subgroup, as 1.29.2 does
 * (selection-rules.md#subgroup-orders). */
bool G_OrderSubgroupAdmits(gameClient_t const *client, edict_t const *ent) {
    return order_subgroup.client != client || ent->class_id == order_subgroup.class_id;
}

bool G_CycleSelectionSubgroup(gameClient_t *client) {
    edict_t *ordered[WC3_SELECTION_MAX];
    edict_t *main;
    uint32_t count;
    uint32_t main_index = 0;
    uint32_t next_index;

    if (!client) return false;
    count = G_GetOrderedSelectedUnits(client, ordered, WC3_SELECTION_MAX);
    if (count < 2) return false;

    main = G_GetMainSelectedUnit(client);
    if (!main) return false;
    while (main_index < count && ordered[main_index] != main) main_index++;
    if (main_index >= count) main_index = 0;

    /* Equal unit types are contiguous in the Warsmash-compatible selection
     * order. Tab advances to the first unit of the next type subgroup and
     * wraps from the final subgroup back to the first. */
    next_index = main_index + 1;
    while (next_index < count &&
           ordered[next_index]->class_id == ordered[main_index]->class_id) {
        next_index++;
    }
    if (next_index >= count) next_index = 0;

    /* A multiselection containing only one unit type has no other subgroup. */
    if (ordered[next_index]->class_id == ordered[main_index]->class_id) return false;
    return G_FocusSelectedUnit(client, ordered[next_index]);
}

bool G_CycleSelectionSubgroupBackward(gameClient_t *client) {
    edict_t *ordered[WC3_SELECTION_MAX];
    edict_t *main;
    uint32_t count;
    uint32_t main_index = 0;
    uint32_t previous_index, first_index;

    if (!client) return false;
    count = G_GetOrderedSelectedUnits(client, ordered, WC3_SELECTION_MAX);
    if (count < 2) return false;

    main = G_GetMainSelectedUnit(client);
    if (!main) return false;
    while (main_index < count && ordered[main_index] != main) main_index++;
    if (main_index >= count) main_index = 0;

    previous_index = main_index ? main_index - 1 : count - 1;
    while (previous_index != main_index &&
           ordered[previous_index]->class_id == ordered[main_index]->class_id)
        previous_index = previous_index ? previous_index - 1 : count - 1;
    if (ordered[previous_index]->class_id == ordered[main_index]->class_id) return false;

    /* Focus the first selected unit of the preceding subgroup, matching the
     * forward-cycle command's representative selection behavior. */
    first_index = previous_index;
    while (first_index > 0 &&
           ordered[first_index - 1]->class_id == ordered[previous_index]->class_id)
        first_index--;
    return G_FocusSelectedUnit(client, ordered[first_index]);
}

void G_ResetSelectionFocus(gameClient_t *client) {
    uint32_t *focus = G_SelectionFocusSlot(client);
    if (focus) *focus = 0;
}

edict_t *G_GetMainControllableUnit(gameClient_t *client) {
    edict_t *main = G_GetMainSelectedUnit(client);

    if (main && G_UnitCanControl(client, main)) return main;
    FOR_CONTROLLABLE_SELECTED_UNITS(client, ent) {
        return ent;
    }
    return NULL;
}

void G_SelectEntity(gameClient_t *client, edict_t *ent) {
    bool had_selection = false;
    uint32_t const *focus;

    /* Corpses remain networked while their death/decay presentation runs, but
     * they are no longer valid gameplay selection targets. */
    if (!client || !ent || !ent->inuse) return;
    if (M_IsDead(ent) || (ent->s.flags & EF_NOT_SELECTABLE)) return;
    uint32_t count = 0;
    uint32_t const limit = G_SelectionLimit();
    if (ent->selected & G_ClientViewBit(client)) return;
    FOR_SELECTED_UNITS(client, selected) {
        (void)selected;
        had_selection = true;
        if (++count >= limit) return;
    }
    ent->selected |= G_ClientViewBit(client); /* the selection of the machine acting (g_views.c) */
    /* The subgroup's lowest handle acts for it (casts a Unique Cast spell, shows its card), as in 1.29.2 whatever the
     * order of selection (measured, #743); unit handles are edict numbers. So a unit of the focused unit's type with
     * a lower number takes the focus; the first selected kept it. A click in the multiselect panel still picks one
     * exact unit (G_FocusSelectedUnit) until the selection grows. */
    if (!had_selection) G_DropSelectedWidget(client);
    focus = G_SelectionFocusSlot(client);
    if (!had_selection || (focus && *focus > ent->s.number && *focus < globals.num_edicts &&
                           globals.edicts[*focus].class_id == ent->class_id))
        G_FocusSelectedUnit(client, ent);
}

void G_DeselectEntity(gameClient_t *client, edict_t *ent) {
    uint32_t *focus;

    if (!client || !ent) return;
    focus = G_SelectionFocusSlot(client);
    if (focus && *focus == ent->s.number) *focus = 0;
    ent->selected &= ~G_ClientViewBit(client);
}

bool G_IsEntitySelected(gameClient_t *client, edict_t *ent) {
    TEST_SELECTION_CHECK();
    return client && ent && ent->inuse && (ent->selected & G_ClientViewBit(client)) && !M_IsDead(ent) &&
        !(ent->s.flags & EF_NOT_SELECTABLE) && !G_IsItem(ent) && !G_IsDestructable(ent) &&
        (!(ent->s.renderfx & RF_HIDDEN) ||
         G_SelectionLastsInside(client, ent) ||
         (S_UnitUsesInvisibilityRenderFlag(ent) &&
          !S_UnitIsInvisibleToPlayer(ent, client->ps.number)));
}

selectionRelation_t G_SelectionRelation(uint32_t viewer, edict_t const *ent) {
    uint32_t owner;
    uint32_t alliances;

    if (!ent) {
        return SELECT_RELATION_ENEMY;
    }
    owner = ent->s.player;
    if (owner == viewer) {
        return SELECT_RELATION_FRIEND;
    }
    if (viewer >= MAX_PLAYERS || owner >= MAX_PLAYERS) {
        return SELECT_RELATION_ENEMY;
    }
    /* Friend is the owner's grant to the viewer, as G_UnitCanControl reads it; this read the viewer's own grant and
     * turned an owner's units green for a player who only shared control with that owner. */
    alliances = level.alliances[owner][viewer];
    if (!G_PlayerTreatsPlayerAsAlly(viewer, owner)) {
        return SELECT_RELATION_ENEMY;
    }
    if (alliances & ((1u << ALLIANCE_SHARED_CONTROL) |
                     (1u << ALLIANCE_SHARED_ADVANCED_CONTROL))) {
        return SELECT_RELATION_FRIEND;
    }
    return SELECT_RELATION_NEUTRAL;
}

/* Test the grant independently of a unit so a resource change can exclude unrelated viewers before selection. */
bool G_PlayerCanControl(uint32_t viewer, uint32_t owner) {
    uint32_t alliances;
    if (owner == viewer) return true;
    if (owner >= MAX_PLAYERS || viewer >= MAX_PLAYERS) return false;
    /* SetPlayerAlliance(owner, viewer, ALLIANCE_SHARED_CONTROL) hands the owner's units to the viewer: 1.29.2's
     * control test (Warcraft III.exe 0x47f9f0, called as (owner, viewer) by the box filter 0x5fa130) reads the
     * owner's row. This read the viewer's row, so a one-way grant gave control to the granting player instead. */
    alliances = level.alliances[owner][viewer];
    return G_PlayerTreatsPlayerAsAlly(viewer, owner) &&
           (alliances & ((1u << ALLIANCE_SHARED_CONTROL) |
                         (1u << ALLIANCE_SHARED_ADVANCED_CONTROL))) != 0;
}

/* G_IsEntitySelected separately filters dead, hidden and unselectable units. Fog never revokes control. */
bool G_UnitCanControl(gameClient_t *client, edict_t const *ent) {
    return client && G_UnitIsWorldActive(ent) && G_PlayerCanControl(client->ps.number, ent->s.player);
}

/* The owner's advanced grant to the viewer. The lobby's Full Shared Unit Control (WC3_MAP_SHARED_ADVANCED_CONTROL)
 * makes every basic grant a full one: in 1.29.2 its Allies dialog still grants only ALLIANCE_SHARED_CONTROL (measured,
 * docs/games/warcraft-3/lobby-options.md), so the flag, not a second alliance bit, widens what that grant allows. */
static bool G_AdvancedControlGranted(uint32_t owner, uint32_t viewer) {
    uint32_t const full = (level.setup.map_flags & WC3_MAP_SHARED_ADVANCED_CONTROL) ? 1u << ALLIANCE_SHARED_CONTROL : 0;
    return level.alliances[owner][viewer] & ((1u << ALLIANCE_SHARED_ADVANCED_CONTROL) | full);
}

/* Full/advanced sharing is required to use another player's production,
 * upgrades and research. Orders to an allied army require only basic control.
 * Resource charges themselves remain owned by the producing unit's player. */
/* Team Resources exposes the economy of an allied player who granted the
 * viewer advanced control: the owner's row, owner -> viewer, as in
 * G_UnitCanControl (this read the viewer's own grant before).  A disconnected
 * owner remains eligible when its existing advanced permission is retained;
 * disconnects do not manufacture alliances and ordinary shared control does
 * not reveal resources. */
bool G_CanViewTeamResources(uint32_t viewer, uint32_t owner) {
    if (viewer >= MAX_PLAYERS || owner >= PLAYER_NEUTRAL_AGGRESSIVE ||
        viewer == owner)
        return false;
    return G_PlayerTreatsPlayerAsAlly(viewer, owner) && G_AdvancedControlGranted(owner, viewer);
}

bool G_UnitCanSpendResources(gameClient_t *client, edict_t const *ent) {
    uint32_t owner;

    if (!G_UnitCanControl(client, ent)) return false;
    owner = ent->s.player;
    if (owner == client->ps.number) return true;
    /* The owner's advanced grant to the viewer, the same row G_UnitCanControl reads. */
    return owner < MAX_PLAYERS && G_AdvancedControlGranted(owner, client->ps.number);
}

/* The selection bits set on any entity. */
static uint32_t G_SelectionBits(void) {
    uint32_t bits = 0;
    FILTER_EDICTS(ent, ent->selected) bits |= ent->selected;
    return bits;
}

void G_UpdateClientSelections(void) {
    uint32_t const selected = G_SelectionBits(); /* most slots select nothing: one look at the entities for all of them */
    FOR_LOOP(i, game.max_clients) FOR_CLIENT_VIEWS(game.clients + i) {
        gameClient_t *client = game.clients + i;
        bool changed = false;
        uint32_t bit = G_ClientViewBit(client);

        /* Inspect the raw bit here rather than FOR_SELECTED_UNITS.  The latter
         * deliberately hides dead/unselectable entities, while this pass must
         * clear stale selection bits after visibility/selectability changes. */
        uint32_t count = 0;
        uint32_t const limit = G_SelectionLimit();
        edict_t *widget = NULL, *gone = NULL;
        if (selected & bit) FILTER_EDICTS(ent, ent->selected & bit) {
            if (G_IsItem(ent) || G_IsDestructable(ent)) {
                widget = ent; /* a view has one at most */
            } else if (!G_UnitStaysSelected(client, ent)) {
                G_DeselectEntity(client, gone = ent);
                changed = true;
            } else {
                count++;
            }
        }
        if (gone && !count && !widget) G_SelectHolderOf(client, gone);
        /* An item goes when it is picked up or dies, a barrel when it breaks, and both when a script selects a unit. */
        if (widget && (count || !G_WidgetCanBeSelected(client, widget))) {
            G_DeselectEntity(client, widget);
            changed = true;
        }
        /* A lowered cap trims by Warcraft selection priority, not by edict
         * index, so the Hero survives a 24 -> 12 switch ahead of its escort. */
        if (count > limit) {
            edict_t *keep[WC3_SELECTION_MAX];
            uint32_t const kept = G_GetOrderedSelectedUnits(client, keep, limit);
            FOR_SELECTED_UNITS(client, ent) {
                bool retained = false;
                FOR_LOOP(k, kept) if (keep[k] == ent) { retained = true; break; }
                if (retained) continue;
                G_DeselectEntity(client, ent);
                G_PublishSelectionEvent(client, ent, false);
                changed = true;
            }
        }
        /* The player's own follow of a unit it does not control ends with its selection (#2201): it ran until released,
         * and ps.vieworigin carried the unit through the fog after the pass above had dropped it. */
        edict_t *const follow = client->camera.target_controller;
        if (follow && client->camera.target_mode == CAMERA_TARGET_SELECTION && !(follow->selected & bit) &&
            !G_UnitCanControl(client, follow))
            G_ClearCameraTarget(client, __func__);
        if (!changed && !client->selection_dirty) {
            continue;
        }
        G_SyncClientSelection(client);
    }
}

typedef struct unitResponse_s {
    struct unitResponse_s *next;
    uint32_t request, entity, spawn_time, owner, generation;
    int sound;
    int32_t view; /* the machine whose click or order queued it (G_ClientActingView), -1 the game's own: who hears it */
    bool accepted, started;
} unitResponse_t;

selectionSoundState_t selection_sound_state[MAX_PLAYERS];
static unitResponse_t *unit_responses;
static uint32_t response_serial, selection_serial;

void G_ResetSelectionSoundState(void) {
    while (unit_responses) {
        unitResponse_t *next = unit_responses->next;
        free(unit_responses); unit_responses = next;
    }
    FOR_LOOP(i, globals.num_edicts) if (globals.edicts && globals.edicts[i].sound) globals.edicts[i].sound->pending = 0;
    memset(selection_sound_state, 0, sizeof(selection_sound_state));
    /* Keep serials across maps/save-load so old reliable replies cannot match. */
}

int G_UnitResponseTalking(edict_t const *ent) {
    for (unitResponse_t *r = unit_responses; ent && r; r = r->next)
        if (r->entity == ent->s.number && r->spawn_time == ent->spawn_time &&
            r->owner == ent->s.player && r->started) return r->sound;
    return 0;
}

static void G_DirtyResponsePortrait(edict_t const *ent) {
    gameClient_t *client;
    if (!ent || !ent->selected || ent->s.player >= MAX_PLAYERS) return;
    client = G_GetPlayerClientByNumber(ent->s.player);
    if (client && G_GetMainControllableUnit(client) == ent) client->presentation_dirty = true;
}

void G_ClearUnitResponses(edict_t const *ent) {
    for (unitResponse_t **link = &unit_responses; *link;) {
        unitResponse_t *r = *link;
        if (r->entity != ent->s.number) { link = &r->next; continue; }
        *link = r->next; free(r);
    }
    G_DirtyResponsePortrait(ent);
}

uint32_t G_UnitResponseRequest(edict_t const *ent, int sound) {
    for (unitResponse_t *r = unit_responses; ent && r; r = r->next)
        if (r->entity == ent->s.number && r->spawn_time == ent->spawn_time &&
            !r->accepted && r->sound == sound) return r->request;
    return 0;
}

/* The view of the machine whose click or order asked for reply `request`, -1 when the game queued it itself. */
int32_t G_UnitResponseView(uint32_t request) {
    for (unitResponse_t *r = unit_responses; request && r; r = r->next) if (r->request == request) return r->view;
    return -1;
}

bool G_QueueUnitResponseSound(edict_t *ent, int sound) {
    if (!ent || !sound || ent->s.player >= MAX_PLAYERS || ent->s.number >= MAX_ENTITIES) return false;
    for (unitResponse_t *r = unit_responses; r; r = r->next)
        if (r->entity == ent->s.number && r->spawn_time == ent->spawn_time && !r->accepted) return false;
    unitResponse_t *r = calloc(1, sizeof(*r));
    if (!r) { fprintf(stderr, "G_QueueUnitResponseSound: out of memory\n"); return false; }
    if (!++response_serial) ++response_serial;
    *r = (unitResponse_t){ .next = unit_responses, .request = response_serial, .entity = ent->s.number,
        .spawn_time = ent->spawn_time, .owner = ent->s.player, .sound = sound,
        .view = G_ClientActingView(G_GetPlayerClientByNumber(ent->s.player)) };
    unit_responses = r;
    G_InitSounds(ent);
    ent->sound->pending = sound;
    return true;
}

void G_UpdateUnitResponsePresentation(void) {
    /* Disconnect, removal and ownership changes retire outstanding requests.
     * Admission/start/end timing never depends on simulation time or duration. */
    for (unitResponse_t **link = &unit_responses; *link;) {
        unitResponse_t *r = *link;
        edict_t *ent = g_edicts + r->entity;
        bool connected = false;
        for (uint32_t i = 0; !connected && i < game.max_clients; i++)
            connected = game.clients[i].connected && game.clients[i].ps.number == r->owner;
        if (ent->inuse && ent->spawn_time == r->spawn_time && ent->s.player == r->owner && connected) { link = &r->next; continue; }
        if (!r->accepted && ent->spawn_time == r->spawn_time && ent->sound && ent->sound->pending == r->sound) ent->sound->pending = 0;
        *link = r->next; free(r); G_DirtyResponsePortrait(ent);
    }
}

static void G_ResponseEvent(edict_t *player, uint32_t user, uint32_t request, uint32_t event) {
    if (!player || !player->client || !player->client->connected || user >= globals.num_edicts) return;
    for (unitResponse_t **link = &unit_responses; *link; link = &(*link)->next) {
        unitResponse_t *r = *link;
        edict_t *ent = g_edicts + user;
        if (r->request != request || r->entity != user) continue;
        if (r->owner != player->client->ps.number || !ent->inuse ||
            ent->spawn_time != r->spawn_time || ent->s.player != r->owner) return;
        if (!r->accepted && (event == SOUND_ACCEPTED || event == SOUND_REJECTED) && ent->sound && ent->sound->pending == r->sound)
            ent->sound->pending = 0;
        if (event == SOUND_ACCEPTED && !r->accepted) {
            r->accepted = true;
            selectionSoundState_t *state = selection_sound_state + r->owner;
            if (r->generation && state->generation == r->generation) state->selected_sound_count++;
            G_AcceptSoundVariant(r->sound, r->owner);
        } else if (event == SOUND_STARTED && r->accepted) {
            r->started = true; G_DirtyResponsePortrait(ent);
        } else if ((event == SOUND_REJECTED && !r->accepted) || (event == SOUND_ENDED && r->accepted)) {
            *link = r->next; free(r); G_DirtyResponsePortrait(ent);
        }
        return;
    }
}

CLIENTCOMMAND(SoundEvent) {
    uint32_t value[3];
    if (argc != 4) return;
    FOR_LOOP(i, 3) {
        char *end;
        if (!argv[i+1][0] || !isdigit((unsigned char)argv[i+1][0])) return;
        unsigned long n = strtoul(argv[i+1], &end, 10);
        if (*end || n > UINT32_MAX) return;
        value[i] = (uint32_t)n;
    }
    G_ResponseEvent(clent, value[0], value[1], value[2]);
}

static selectionSoundState_t *G_SelectionSoundState(edict_t *ent, bool reset) {
    if (!ent || ent->s.player >= MAX_PLAYERS) return NULL;
    selectionSoundState_t *state = selection_sound_state + ent->s.player;
    if (reset || !state->valid || state->entity != (int32_t)ent->s.number || state->spawn_time != ent->spawn_time) {
        if (!++selection_serial) ++selection_serial;
        *state = (selectionSoundState_t){ .entity = ent->s.number, .spawn_time = ent->spawn_time,
            .generation = selection_serial, .valid = true };
    }
    return state;
}

static void G_ResetSelectionResponseForUnit(edict_t *ent) {
    selectionSoundState_t *state = G_SelectionSoundState(ent, true);
    if (state) state->selected_sound_count = 0;
}

static int G_RandomResponseSound(edict_t const *ent, uint16_t const *sounds, uint32_t count) {
    int index = 0;
    if (count) for (int tries = 0; tries < 11; tries++) {
        index = sounds[G_Rand() % count];
        if (count == 1 || !G_SoundVariantIsLast(index, ent->s.player)) break;
    }
    return index;
}

/* Client commands arrive before G_RunEntities clears the previous snapshot's
 * event, so retain the chosen acknowledgement until that frame begins. Warsmash
 * uses three normal What responses before walking the Pissed bank in order. */
void G_QueueSelectionSound(edict_t *ent, bool reset_sequence) {
    selectionSoundState_t *state;
    cstring_t label;
    uint32_t pissed_count, pissed_index;
    int sound = 0;

    if (!ent || !(state = G_SelectionSoundState(ent, reset_sequence))) return;
    if (G_GetConstruction(ent)) {
        gameClient_t *client = G_GetPlayerClientByNumber(ent->s.player);
        cstring_t alias = client ? Theme_PlayerString(client, "ConstructingBuilding", NULL) : NULL;
        int sound_index = G_UISoundIndex(alias);
        if (sound_index) G_QueueUnitResponseSound(ent, sound_index);
        state->selected_sound_count = 0;
        return;
    }

    label = ent->data.UnitUI ? ent->data.UnitUI->soundLabel : NULL;
    pissed_count = G_UnitAckSoundVariantCount(label, "Pissed");
    if (state->selected_sound_count >= 3 && pissed_count) {
        pissed_index = state->selected_sound_count - 3;
        if (pissed_index >= pissed_count) {
            state->selected_sound_count = 0;
        } else {
            sound = G_UnitAckSoundVariantIndex(label, "Pissed", pissed_index);
        }
    }
    if (!sound && ent->sound && ent->sound->num_select)
        sound = G_RandomResponseSound(ent, ent->sound->select, ent->sound->num_select);
    if (sound && G_QueueUnitResponseSound(ent, sound))
        unit_responses->generation = state->generation;
}

void G_QueueAttackOrderSound(edict_t *ent) {
    cstring_t label;
    uint32_t count;
    int sound;

    if (!ent) return;
    G_ResetSelectionResponseForUnit(ent);
    label = ent->data.UnitUI ? ent->data.UnitUI->soundLabel : NULL;
    count = G_UnitAckSoundVariantCount(label, "YesAttack");
    sound = 0;
    if (count) for (int tries = 0; tries < 11; tries++) {
        sound = G_UnitAckSoundVariantIndex(label, "YesAttack", (uint32_t)(G_Rand() % count));
        if (count == 1 || !G_SoundVariantIsLast(sound, ent->s.player)) break;
    }
    if (!sound && ent->sound && ent->sound->num_yes) sound = G_RandomResponseSound(ent, ent->sound->yes, ent->sound->num_yes);
    if (sound) G_QueueUnitResponseSound(ent, sound);
}

static void G_QueueOrderSound(edict_t *ent) {
    int sound;
    if (!ent) return;
    if (ent->currentmove && ent->currentmove->proc == CAbilityAttack) {
        G_QueueAttackOrderSound(ent);
        return;
    }
    G_ResetSelectionResponseForUnit(ent);
    if (!ent->sound || !ent->sound->num_yes) return;
    sound = G_RandomResponseSound(ent, ent->sound->yes, ent->sound->num_yes);
    G_QueueUnitResponseSound(ent, sound);
}

/* select/point are left-click completion paths for targeted commands.  A
 * right-click Smart action cancels that mode instead of being interpreted as
 * a new order by the units that were selected when targeting began. */
bool G_CancelTargetMode(edict_t *clent) {
    gameClient_t *client = clent ? clent->client : NULL;

    if (!client || (!client->menu.on_entity_selected && !client->menu.on_location_selected))
        return false;
    S_AbilityTargetModeExit(clent);
    memset(&client->menu, 0, sizeof(client->menu));
    if (!S_SpellBookResumeFromTargetMode(clent)) Get_Commands_f(clent);
    return true;
}

static void G_PrepareUnitShortcut(edict_t *clent) {
    if (!clent || !clent->client) return;
    S_SpellBookClearClient(clent);
    G_CancelBuildPlacement(clent);
    G_CancelTargetMode(clent);
}

CLIENTCOMMAND(HeroButton) {
    if (argc < 2) return;
    /* G_ActivateHeroButton routes an active entity-target callback before its
     * normal select/camera shortcut. Only cancel placement/targeting for the
     * ordinary shortcut action. */
    if (!clent || !clent->client || !clent->client->menu.on_entity_selected)
        G_PrepareUnitShortcut(clent);
    G_ActivateHeroButton(clent, (uint32_t)atoi(argv[1]));
}

CLIENTCOMMAND(HeroKey) {
    if (argc < 2) return;
    G_PrepareUnitShortcut(clent);
    G_ActivateHeroKey(clent, (uint32_t)atoi(argv[1]));
}

CLIENTCOMMAND(IdleWorker) {
    uint32_t hinted_number = argc >= 2 ? (uint32_t)atoi(argv[1]) : 0;
    G_PrepareUnitShortcut(clent);
    G_ActivateIdleWorkerShortcut(clent, hinted_number, G_CommandQueueRequested(argc, argv, 1));
}

void CMD_CancelCommand(edict_t *ent) {
    edict_t *producer;
    if (ent && ent->client && (ent->client->no_control || ent->client->ps.client_ui_state == CLIENT_UI_CINEMATIC)) {
        /* Escape skips the cinematic before it can cancel unrelated gameplay work. On a co-op seat only the host's
         * does: a guest's skipped the scene the host was watching (#2137). */
        if (!G_CinematicSkipRefused(ent)) G_PublishEndCinematicForHumans(ent, false);
        return;
    }
    if (ent && ent->client && (producer = G_GetMainSelectedUnit(ent->client)) &&
        G_UnitCanSpendResources(ent->client, producer)) {
        /* In-place upgrades and spawned construction are both cancelled by
         * the selected structure itself. Keep them ahead of queue cancellation
         * so CmdCancelBuild cannot fall through to unrelated producer state. */
        if (G_CancelSelectedBuildingUpgrades(ent)) return;
        if (G_GetConstruction(producer) && G_CancelStructureConstruction(producer)) {
            if (ent->client->connected) {
                G_RefreshResourceBar(ent);
                Get_Portrait_f(ent);
                Get_Commands_f(ent);
            }
            return;
        }
        if (producer->build && G_HeroIsReviving(producer->build) &&
            G_CancelHeroRevive(producer, producer->build)) {
            Get_Commands_f(ent);
            return;
        }
        /* A training or researching structure's Cancel button drops the last item, as the Cancel order does (#1874). */
        if (G_UnitIsStructure(producer) && G_ProductionQueueCount(producer) && G_IssueCancelOrder(producer)) {
            if (ent->client->connected) {
                G_RefreshResourceBar(ent);
                Get_Portrait_f(ent);
            }
            Get_Commands_f(ent);
            return;
        }
    }
    if (!G_CancelBuildPlacement(ent) && !G_CancelTargetMode(ent)) {
        Get_Commands_f(ent);
    }
}

static bool G_SelectionMembershipUnchanged(gameClient_t *client, edict_t *const *old_selection, uint32_t old_count) {
    uint32_t current_count = 0;

    if (!client) return false;
    FOR_SELECTED_UNITS(client, selected) {
        bool found = false;
        current_count++;
        FOR_LOOP(i, old_count) {
            if (old_selection[i] == selected) { found = true; break; }
        }
        if (!found) return false;
    }
    return current_count == old_count;
}

CLIENTCOMMAND(Select) {
    gameClient_t *client = clent->client;
    vec2_t click_point = { 0 };
    uint32_t entity_argc = argc;
    bool const have_click_point = G_ParseSelectClickPoint(argc, argv, &click_point, &entity_argc);
    if (client->menu.on_entity_selected) {
        uint32_t number;
        bool const queued = client->menu.supports_order_queue &&
                            G_CommandQueueRequested(entity_argc, argv, 2);
        bool accepted;
        edict_t *target;

        /* Fix (#2208): a target command took any entity number, seen or not; it takes what the player was sent. */
        if (entity_argc < 2 || !G_ParseEntityNumber(argv[1], &number) || !(target = G_ClickTarget(client, number))) return;
        client->menu.order_queued = queued;
        client->menu.ground_click = false;
        accepted = client->menu.on_entity_selected(clent, target);
        /* Retail 1.29.2 (#2797): a rejected entity click on a walkable bridge falls back to the traced deck point, and
         * one on what the command takes for ground (Move on a tree, #3004) to the ground under the cursor. */
        if (!accepted && have_click_point && client->menu.on_location_selected &&
            (client->menu.ground_click || G_DestructableIsWalkable(target)))
            accepted = client->menu.on_location_selected(clent, &click_point);
        client->menu.order_queued = false;
        /* Warsmash keeps a target command armed while Shift is held so the
         * player can click several waypoints/targets without reopening it. */
        if (accepted && !queued) S_SpellBookAfterTargetCast(clent);
    } else {
        if (S_SpellEntityTargetMode(clent)) {
            uint32_t number;
            if (argc < 2 || !G_ParseEntityNumber(argv[1], &number) || !G_ClickTarget(client, number))
                return;
            bool accepted = S_SpellEntityTarget(clent, &globals.edicts[number]);
            if (accepted) S_SpellBookAfterTargetCast(clent);
            return;
        }
        if (S_SpellPointTargetMode(clent)) {
            uint32_t number;
            /* Fix (#2208): a point spell aimed at the origin of any entity number, a unit in fog too. */
            if (argc < 2 || !G_ParseEntityNumber(argv[1], &number) || !G_ClickTarget(client, number))
                return;
            edict_t *target = &globals.edicts[number];
            bool accepted = S_SpellPointTargetEntity(clent, target);
            if (accepted) S_SpellBookAfterTargetCast(clent);
            return;
        }
#ifdef WC3_DEBUG_MINING
        if (client->menu.on_location_selected) {
            fprintf(stderr, "WC3_MINING select-while-building client=%ld building=%.4s callback=%p argc=%d",
                    (long)(clent - globals.edicts), (cstring_t)&clent->client->menu.build_project,
                    (void *)client->menu.on_location_selected, argc);
            if (argc >= 2) {
                uint32_t clicked;
                if (G_ParseEntityNumber(argv[1], &clicked) && clicked < globals.num_edicts)
                    fprintf(stderr, " clicked=%u id=%.4s building=%d player=%u", (unsigned)clicked,
                            (cstring_t)&globals.edicts[clicked].class_id,
                            G_UnitIsStructure(&globals.edicts[clicked]),
                            (unsigned)globals.edicts[clicked].s.player);
            }
            fputc('\n', stderr);
        }
#endif
        if (client->menu.on_location_selected == build_menu_send_builder && clent->client->menu.build_project && argc >= 2) {
            uint32_t number;
            if (G_ParseEntityNumber(argv[1], &number) && G_ClickTarget(client, number)) {
                edict_t *target = &globals.edicts[number];
                UnitData_t const *building_data = G_UnitData(clent->client->menu.build_project);
                if (building_data && building_data->isBuildOn && S_GoldMineIsMine(target)) {
                    bool const queued = client->menu.supports_order_queue &&
                                        G_CommandQueueRequested(argc, argv, 2);
                    bool accepted;
#ifdef WC3_DEBUG_MINING
                    fprintf(stderr, "WC3_MINING select-route-to-build client=%ld building=%.4s mine=%ld mine_id=%.4s point=(%.1f,%.1f)\n",
                            (long)(clent - globals.edicts), (cstring_t)&clent->client->menu.build_project,
                            (long)(target - globals.edicts), (cstring_t)&target->class_id,
                            target->s.origin2.x, target->s.origin2.y);
#endif
                    client->menu.order_queued = queued;
                    accepted = build_menu_send_builder(clent, &target->s.origin2);
                    client->menu.order_queued = false;
                    if (accepted && !queued) Get_Commands_f(clent);
                    return;
                }
            }
            /* Any ordinary selection click replaces building placement. Invalid
             * terrain placement is handled by Point and intentionally stays armed. */
            G_CancelBuildPlacement(clent);
        }
        bool const same_type = argc >= 3 && !strcmp(argv[2], "sametype");
        /* The client's marquee ends in "box" (a control-group recall does not); G_SelectRules narrows structures. */
        bool const box = G_CommandHasToken(argc, argv, 2, "box");
        edict_t *same_type_anchor = NULL;
        edict_t *voice = NULL, *widget = NULL;
        edict_t *old_selection[WC3_SELECTION_MAX] = { 0 };
        edict_t *cand[MAX_SELECTED_ENTITIES], *next[WC3_SELECTION_MAX];
        uint32_t old_count = 0, ncand = 0, nnext;
        uint32_t max_candidates = MAX_SELECTED_ENTITIES;

        FOR_SELECTED_UNITS(client, selected) {
            if (old_count >= WC3_SELECTION_MAX) break;
            old_selection[old_count++] = selected;
        }
        if (same_type) {
            uint32_t anchor_number;
            if (!G_ParseEntityNumber(argv[1], &anchor_number)) return;
            same_type_anchor = &globals.edicts[anchor_number];
            if (!G_UnitCanBeSelected(client, same_type_anchor) && !G_WidgetCanBeSelected(client, same_type_anchor))
                return;
            /* An inspection anchor is a single click even if its type has controllable units on screen. */
            if (!G_UnitCanControl(client, same_type_anchor)) max_candidates = 1;
        }
        for (uint32_t i = 1; i < entity_argc && ncand < max_candidates; i++) {
            uint32_t number;
            if (!G_ParseEntityNumber(argv[i], &number)) continue;
            edict_t *e = &globals.edicts[number];
            if (same_type && (e->class_id != same_type_anchor->class_id || e->s.player != same_type_anchor->s.player))
                continue;
            if (G_UnitCanBeSelected(client, e)) cand[ncand++] = e;
            else if (!widget && G_WidgetCanBeSelected(client, e)) widget = e;
        }
        /* Fix (#3068): a click on an item or a barrel selected nothing. Any unit in the box comes before them. */
        if (!ncand && widget && widget != G_SelectedWidget(client)) {
            FOR_SELECTED_UNITS(client, ent) G_DeselectEntity(client, ent);
            G_SelectWidget(client, widget);
            G_PublishSelectionDelta(client, &(selectionDelta_t){
                .previous = old_selection, .previous_count = old_count });
            G_SyncClientSelection(client);
        }
        /* A click or box that hit nothing selectable leaves the selection alone. Otherwise retail's rules decide
         * the new membership: before, a box over units the player does not control selected all of them. */
        if (ncand) {
            uint32_t const flags = (G_CommandQueueRequested(argc, argv, 2) ? SELECT_ADD : 0) |
                                   (box ? SELECT_BOX : 0) | (same_type ? SELECT_SAME_TYPE : 0);
            bool const repeat_group = same_type && (flags & SELECT_ADD);
            nnext = G_SelectRules(client, cand, ncand, flags, next);
            FOR_SELECTED_UNITS(client, ent) G_DeselectEntity(client, ent);
            FOR_LOOP(i, nnext) G_SelectEntity(client, next[i]);
            edict_t *ordered[1];

            /* Warsmash chooses the first unit after its priority/level/rawcode
             * sort as the primary selection.  Use the same unit for default
             * focus and the initial selection acknowledgement. */
            if (G_GetOrderedSelectedUnits(client, ordered, sizeof(ordered) / sizeof(ordered[0]))) {
                G_FocusSelectedUnit(client, ordered[0]);
                voice = ordered[0];
            } else {
                voice = NULL;
            }
            if (G_UnitCanControl(client, voice))
                G_QueueSelectionSound(voice, G_SelectionMembershipUnchanged(client, old_selection, old_count) ? false : true);
            else if (voice && voice->s.player == PLAYER_NEUTRAL_PASSIVE)
                G_PlayNeutralBuildingSelectSound(clent, voice);
            else if (voice)
                G_PlayUISoundForPlayer(clent, "InterfaceClick");
            /* Publish JASS selection events from the final authoritative delta
             * instead of while the list is temporarily cleared/rebuilt, which
             * would emit false deselect/select pairs for unchanged members. */
            G_PublishSelectionDelta(client, &(selectionDelta_t){
                .previous = old_selection, .previous_count = old_count,
                .repeat = cand, .repeat_count = repeat_group ? ncand : 0,
            });
            /* A click on a unit that was already selected selects it again on retail: X Hero Siege's "Double click
             * a hero" pick needs the second SELECTED event. A drag that resends the same members publishes nothing; a
             * drag over one unit is a click (0x5f9b40 hands one candidate to the click rule), "box" or not. */
            uint32_t number;
            edict_t *clicked = same_type ? same_type_anchor
                : argc == 2u + box && G_ParseEntityNumber(argv[1], &number) ? &globals.edicts[number] : NULL;
            if (!repeat_group && clicked && G_IsEntitySelected(client, clicked) &&
                G_SelectionListContains(old_selection, old_count, clicked))
                G_PublishSelectionEvent(client, clicked, true);

            /* Selection is authoritative game state. Mirror the accepted,
             * server-filtered membership back to the client cache as well as
             * rebuilding the HUD so the client cannot retain current-selection entries
             * that the server rejected. */
            G_SyncClientSelection(client);
        }
    }
}

void G_SendPointConfirmation(edict_t *clent, vec2_t const *point, bool attack) {
    if (!clent || !clent->client || !point) return;
    gi.Write(PF_BYTE, &(int32_t){ svc_temp_entity });
    gi.Write(PF_BYTE, &(int32_t){ attack ? TE_ATTACK_CONFIRMATION : TE_MOVE_CONFIRMATION });
    gi.Write(PF_POSITION, &(vec3_t){ point->x, point->y, M_GroundSupportHeight(point) });
    gi.unicast(clent);
}

CLIENTCOMMAND(CycleSubgroup) {
    gameClient_t *client = clent ? clent->client : NULL;

    if (!client || G_TargetModeActive(client)) return;
    if (!G_CycleSelectionSubgroup(client)) return;

    /* Match portrait-click focus changes: selection membership is unchanged,
     * but every focused-subgroup presentation consumer must move together. */
    Get_Portrait_f(clent);
    Get_Commands_f(clent);
    G_PlayUISoundForPlayer(clent, "SubGroupSelectionChange");
}

CLIENTCOMMAND(CycleSubgroupBack) {
    gameClient_t *client = clent ? clent->client : NULL;

    if (!client || G_TargetModeActive(client)) return;
    if (!G_CycleSelectionSubgroupBackward(client)) return;
    Get_Portrait_f(clent);
    Get_Commands_f(clent);
    G_PlayUISoundForPlayer(clent, "SubGroupSelectionChange");
}

CLIENTCOMMAND(Focus) {
    gameClient_t *client = clent ? clent->client : NULL;
    uint32_t number;
    edict_t *target;

    if (!client || argc < 2) return;
    number = (uint32_t)atoi(argv[1]);
    if (number >= globals.num_edicts) return;
    target = &globals.edicts[number];
    if (!G_IsEntitySelected(client, target)) return;

    /* Warsmash treats a multiselect portrait as the clicked unit while an
     * entity-target command is active. Do not silently change subgroup focus
     * instead of completing/cancelling that target interaction. */
    if (G_TargetModeActive(client)) {
        if (client->menu.on_entity_selected &&
            client->menu.on_entity_selected(clent, target)) {
            S_SpellBookAfterTargetCast(clent);
        }
        return;
    }

    /* Warsmash gives the already-focused multiselect portrait a second-click
     * meaning: collapse the authoritative selection to that exact unit. A
     * different portrait, including another unit in the same type subgroup,
     * only changes focus and leaves the full selection intact. */
    if (G_GetMainSelectedUnit(client) == target) {
        edict_t *old_selection[WC3_SELECTION_MAX] = { 0 };
        uint32_t old_count = 0;

        FOR_SELECTED_UNITS(client, selected) {
            if (old_count >= WC3_SELECTION_MAX) break;
            old_selection[old_count++] = selected;
        }
        if (old_count <= 1) return;

        FOR_LOOP(i, old_count) {
            if (old_selection[i] != target) G_DeselectEntity(client, old_selection[i]);
        }
        G_FocusSelectedUnit(client, target);

        if (G_UnitCanControl(client, target)) G_QueueSelectionSound(target, true);
        else if (target->s.player == PLAYER_NEUTRAL_PASSIVE) G_PlayNeutralBuildingSelectSound(clent, target);
        else G_PlayUISoundForPlayer(clent, "InterfaceClick");
        G_PublishSelectionDelta(client, &(selectionDelta_t){ .previous = old_selection, .previous_count = old_count });
        G_SyncClientSelection(client);
        return;
    }

    if (!G_FocusSelectedUnit(client, target)) return;

    /* Selection membership is unchanged. Rebuild the full focused-selection
     * presentation so the multiselect subgroup highlight, inventory, portrait
     * and command card all move together. */
    Get_Portrait_f(clent);
    Get_Commands_f(clent);
}

CLIENTCOMMAND(Point) {
    gameClient_t *client = clent->client;
    if (argc < 3) return;
    if (client->menu.on_location_selected) {
        bool const queued = client->menu.supports_order_queue &&
                            G_CommandQueueRequested(argc, argv, 3);
        vec2_t loc = { atoi(argv[1]), atoi(argv[2]) };
        bool accepted;

        client->menu.order_queued = queued;
        accepted = client->menu.on_location_selected(clent, &loc);
        client->menu.order_queued = false;
        if (accepted && !queued) S_SpellBookAfterTargetCast(clent);
    }
}

CLIENTCOMMAND(OrderQueueRelease) {
    gameClient_t *client = clent ? clent->client : NULL;

    (void)argc;
    (void)argv;
    if (!client || !client->menu.order_queue_chained) return;
    if (client->menu.on_location_selected == build_menu_send_builder) {
        G_CancelBuildPlacement(clent);
    }
}

CLIENTCOMMAND(SmartPoint);

CLIENTCOMMAND(Smart) {
    gameClient_t *client = clent->client;
    bool issued = false;
    bool targeted = false;
    bool rallied = false;
    bool queued;
    bool have_click_point = false;
    vec2_t click_point = { 0 };
    uint32_t number;
    edict_t *target;

    if (G_CancelBuildPlacement(clent) || G_CancelTargetMode(clent)) {
        return;
    }
    /* WC3 right-click cancels an active targeted command.  Do not also send
     * a Smart order through the still-selected server-side unit set: doing so
     * can make a click intended only to leave target mode retask that group. */
    if (G_TargetModeActive(client)) {
        Get_Commands_f(clent);
        return;
    }
    if (argc < 2 || !G_ParseEntityNumber(argv[1], &number)) {
        return;
    }
    queued = G_CommandQueueRequested(argc, argv, 2);
    if (argc >= 4 && strcmp(argv[2], "queue") && strcmp(argv[3], "queue")) {
        click_point = (vec2_t){ atoi(argv[2]), atoi(argv[3]) };
        have_click_point = true;
    }
    /* Fix (#2208): a right-click on any entity number followed it (or walked to it) and flashed its ring, a unit in
     * fog too. One the player was not sent is no target: the click's point is a right-click on the ground. */
    if (!(target = G_ClickTarget(client, number))) {
        if (have_click_point) CMD_SmartPoint(clent, argc - 1, argv + 1);
        return;
    }
    if (!have_click_point) click_point = target->s.origin2;
    pointOrderParams_t const walk = { .point = &click_point, .issuer_player = client->ps.number, .queue = queued };
    bool walked = false;
    FOR_CONTROLLABLE_SELECTED_UNITS(client, ent) {
        /* Walkable bridges are ground surfaces for player clicks: producers set a point rally
         * at the clicked deck point, and mobile units only target a bridge if Smart can attack it. */
        if (have_click_point && G_DestructableIsWalkable(target)) {
            if (G_UnitHasRally(ent)) {
                if (G_IssueUnitPointOrder(ent, "smart", &click_point, queued, client->ps.number, 0.0f))
                    rallied = walked = issued = true;
                continue;
            }
            if (queued && !G_DestructableAcceptsSmartAttack(ent, target)) continue;
        }
        /* Behind Shift nothing asks the order's target yet, so a tree waited as one for a unit that gathers no wood and
         * was dropped when its turn came: 1.29.2 walks to the click then too (#3004). */
        if (queued && target->targtype == TARG_TREE && !S_HarvestGathers(ent, RETURN_RESOURCE_LUMBER) &&
            G_SmartTreeWalk(ent, target, &walk)) {
            walked = issued = true;
            continue;
        }
        if (G_IssueSmartWidgetClick(ent, target, queued, client->ps.number, &targeted)) {
            if (G_UnitHasRally(ent)) rallied = true;
            issued = true;
        }
        else if (G_SmartTreeWalk(ent, target, &walk))
            walked = issued = true;
    }
    /* A live walkable destructable is also traversable ground. If its entity
     * Smart action was rejected, preserve the world point under the cursor and
     * run the normal formation-aware ground Smart path instead. Keep the
     * gameplay decision on destructable state rather than presentation flags. */
    if (!issued && have_click_point && G_DestructableIsWalkable(target)) {
        bool const old_queued = client->menu.order_queued;
        client->menu.order_queued = queued;
        issued = S_MoveSmartClick(clent, &click_point);
        client->menu.order_queued = old_queued;
    }
    if (issued) {
        /* Retail 1.29.2 (0x5fbb90 for units, 0x5fd53d for other widgets)
         * flashes the ring of whatever widget an accepted Smart order names:
         * unit, tree, destructable or item, and tints a destructable's model
         * gold while the ring is lit. This used to require SVF_MONSTER, so a
         * worker sent to a tree gave no feedback. The bridge ground fallback
         * names no widget and flashes nothing. Both are local to the issuing
         * player; the client's indicator event times the ring. */
        if (targeted) {
            S_FlashClickTarget(clent, target);
            S_AttackClickError(clent, target, false);
        } else if (walked)
            G_SendPointConfirmation(clent, &click_point, false);
        G_QueueOrderSound(G_GetMainControllableUnit(client));
        if (rallied) G_PlayUISoundForPlayer(clent, "RallyPointPlace");
        /* Preserve open Build/Hero Skills submenus on entity right-click, matching CMD_SmartPoint (#2789). */
        G_RefreshCommandCardPreservingMode(clent);
    }
}

CLIENTCOMMAND(SmartPoint) {
    gameClient_t *client = clent->client;
    vec2_t loc;
    bool rally = false;
    bool non_rally = false;
    bool issued = false;
    bool queued;

    if (G_CancelBuildPlacement(clent) || G_CancelTargetMode(clent)) {
        return;
    }
    /* A right-click while an ability is waiting for a target is cancellation,
     * not a move order.  In particular this clears Harvest's entity callback
     * before a later unit click can be consumed as a harvest target. */
    if (G_TargetModeActive(client)) {
        Get_Commands_f(clent);
        return;
    }
    if (argc < 3) {
        return;
    }
    loc = (vec2_t){ atoi(argv[1]), atoi(argv[2]) };
    queued = G_CommandQueueRequested(argc, argv, 3);
    FOR_CONTROLLABLE_SELECTED_UNITS(client, ent) {
        if (G_UnitHasRally(ent)) {
            if (G_IssueUnitPointOrder(ent, "smart", &loc, queued, client->ps.number, 0.0f))
                rally = true;
        } else {
            non_rally = true;
        }
    }
    /* Normal unit SmartPoint retains the existing formation-aware move path.
     * Selection rules normally keep production structures separate from mobile
     * units, so rally-capable selections do not enter this path. */
    if (non_rally) {
        bool const old_queued = client->menu.order_queued;
        client->menu.order_queued = queued;
        if (S_MoveSmartClick(clent, &loc)) issued = true;
        client->menu.order_queued = old_queued;
    }
    if (rally || issued) {
        G_QueueOrderSound(G_GetMainControllableUnit(client));
    }
    if (rally) {
        G_SendPointConfirmation(clent, &loc, false);
        G_PlayUISoundForPlayer(clent, "RallyPointPlace");
    }
}

CLIENTCOMMAND(Button) {
    char ability_name[5] = {0};
    cstring_t classname;
    gameClient_t *client = clent->client;
    ability_t const *ability;
    edict_t *producer;
    bool ability_off = false;
    bool queued;

    if (argc < 2) return;
    queued = G_CommandQueueRequested(argc, argv, 2);
    producer = G_GetMainSelectedUnit(client);
    classname = argv[1];
    G_ButtonClicked(producer, classname, false);
    /* Cancel is an engine command, not a unit ability. Route it before the
     * generic ability availability/ownership gate so it can always tear down
     * the client's active target mode (including rooted Ancient targeting). */
    if (!strcmp(classname, STR_CmdCancel) || !strcmp(classname, STR_CmdCancelBuild)) {
        CMD_CancelCommand(clent);
        return;
    }
    if (!strcmp(classname, SHOP_SELECT_USER_COMMAND)) {
        if (G_BeginShopSelectUser(clent, producer)) G_PlayUISoundForPlayer(clent, "InterfaceClick");
        return;
    }
    /* A neutral shop remains neutral selection state; buying from it must not
     * weaken G_UnitCanControl() for ordinary enemy/neutral units. Multi-selected
     * shops in the focused subgroup each sell one unit or item per click (#2758). */
    if (G_ShopButtonCommand(clent, producer, classname)) return;
    /* Awaken is bought at a building that is not the player's, like its merchandise, so it is routed before the
     * control gate; the Tavern checks the Hero, the customer and the price itself. */
    if (!strncmp(classname, "awaken:", 7)) {
        G_PlayUISoundForPlayer(clent, "InterfaceClick");
        if (G_AwakenHero(clent, producer, G_HeroReturnCommand(classname, NULL))) Get_Portrait_f(clent);
        Get_Commands_f(clent);
        return;
    }
    if (!G_UnitCanControl(client, producer)) return;
    if (!strncmp(classname, "revive:", 7)) {
        if (!G_UnitCanSpendResources(client, producer)) return;
        char *end = NULL;
        unsigned long const number = strtoul(classname + 7, &end, 10);
        if (!end || *end || number >= globals.num_edicts) return;
        G_QueueHeroRevive(producer, &globals.edicts[number]);
        return;
    }
    if (strlen(classname) == 8 && !strcmp(classname + 4, ":off")) {
        memcpy(ability_name, classname, 4);
        classname = ability_name;
        ability_off = true;
    }
    if (S_SpellBookDispatchCommand(clent, classname, ability_off, queued)) return;
    ability = FindAbilityForCommand(classname);
    if (S_AbilityHasCommand(ability)) {
        client->menu.ability_item = NULL;
        client->menu.ability_item_spawn_time = 0;
        bool const old_queued = client->menu.order_queued;
        /* Fix: the command word sits at any byte of the argument buffer; a uint32_t load through a cast was
         * misaligned there (UBSan, t_subgroup_orders.c). memcpy reads the same four bytes. */
        memcpy(&client->menu.ability_code, classname, sizeof(client->menu.ability_code));
        client->menu.ability_off = ability_off;
        client->menu.order_queued = queued;
        S_AbilityCommand(clent, ability);
        client->menu.order_queued = old_queued;
        client->menu.ability_off = false;
    } else if (client->menu.cmdbutton) {
        client->menu.cmdbutton(clent, *((uint32_t *)classname));
    } else {
        uint32_t class_id = 0;

        if (!G_UnitCanSpendResources(client, producer) || strlen(classname) != 4) return;
        memcpy(&class_id, classname, sizeof(class_id));
        G_TrainSelectedGroup(clent, producer, class_id);
    }
    if (!strcmp(argv[1], STR_CmdStop) || !strcmp(argv[1], STR_CmdHoldPos)) {
        /* These immediate state commands change which command button is
         * engaged. The button handler does not otherwise dirty or rebuild
         * the command card, so publish the new state before returning. */
        Get_Commands_f(clent);
    }
}

CLIENTCOMMAND(RepeatLastSpell) {
    gameClient_t *client = clent ? clent->client : NULL;
    uint32_t number;
    edict_t *caster, *main;
    abilityitem_t item;
    char entity_arg[16], code_arg[5];
    cstring_t select_argv[] = { "select", entity_arg };
    cstring_t button_argv[] = { "button", code_arg };

    if (!client || !client->last_spell_code) return;
    item = S_AbilityItem(client->last_spell_code);
    if (!S_AbilityHasCommand(item.ability)) return;

    /* A selected subgroup takes precedence over the caster recorded at the
     * previous cast. Command dispatch and the eventual target callback both
     * use the focused selection, so leave the complete selection untouched. */
    main = G_GetMainSelectedUnit(client);
    if (main) {
        if (!G_UnitCanControl(client, main) || !G_UnitAbilityLevel(main, item.code)) return;
    } else {
        if (!(number = client->last_spell_caster) || number >= globals.num_edicts) return;
        caster = &globals.edicts[number];
        if (!caster->inuse || caster->spawn_time != client->last_spell_caster_spawn_time ||
            !G_UnitCanControl(client, caster) || !G_UnitCanBeSelected(client, caster) ||
            !G_UnitAbilityLevel(caster, item.code)) return;
        /* With no current selection, fall back to the recorded caster. */
        G_PrepareUnitShortcut(clent);
        snprintf(entity_arg, sizeof(entity_arg), "%u", number);
        CMD_Select(clent, 2, select_argv);
    }
    memcpy(code_arg, &item.code, 4);
    code_arg[4] = '\0';
    CMD_Button(clent, 2, button_argv);
}

bool G_SelectedSubgroupAutocastAllOn(gameClient_t *client, edict_t *main, uint32_t code) {
    bool any = false;

    if (!client || !main || !code) return false;
    FOR_CONTROLLABLE_SELECTED_UNITS(client, ent) {
        if (ent->class_id != main->class_id) continue;
        /* Hero abilities live in the learned-rank table rather than
         * UnitAbilities, but autocast buttons still need to toggle them. */
        if (!G_UnitAbilityLevel(ent, code)) continue;
        any = true;
        if (!G_UnitAutocastIsOn(ent, code)) return false;
    }
    return any;
}

CLIENTCOMMAND(Autocast) {
    gameClient_t *client;
    edict_t *main;
    ability_t const *ability;
    cstring_t classname;
    bool enabled;
    bool changed = false;

    if (!clent || !clent->client || argc < 2) return;
    client = clent->client;
    classname = argv[1];
    if (!classname || strlen(classname) != 4) return;
    main = G_GetMainSelectedUnit(client);
    ability = FindAbilityForCommand(classname);
    if (!G_UnitCanControl(client, main) || S_ManaFlareActive(main) ||
        !G_UnitAbilityLevel(main, FS_SLKKey(classname)) ||
        !ability || !(ability->flags & AB_AUTOCAST)) {
#ifdef WC3_DEBUG_AUTOCAST
        if (G_AutocastDebugLevel() >= 1) {
            fprintf(stderr,
                    "WC3_AUTOCAST command_rejected unit=%ld code=%s control=%d has_skill=%d ability=%p set=%d state=%d\n",
                    main && g_edicts ? (long)(main - g_edicts) : -1L,
                    classname,
                    G_UnitCanControl(client, main) ? 1 : 0,
                    main && G_UnitAbilityLevel(main, FS_SLKKey(classname)) ? 1 : 0,
                    (void *)ability,
                    ability && (ability->flags & AB_AUTOCAST) ? 1 : 0,
                    ability && (ability->flags & AB_AUTOCAST) ? 1 : 0);
        }
#endif
        return;
    }

    enabled = !G_SelectedSubgroupAutocastAllOn(client, main, FS_SLKKey(classname));
    FOR_CONTROLLABLE_SELECTED_UNITS(client, ent) {
        /* Warcraft command-card autocast toggles belong to the focused unit-type
         * subgroup. Other selected types keep their own autocast state even if
         * custom object data gives them the same ability rawcode. */
        if (ent->class_id != main->class_id) continue;
        if (!G_UnitAbilityLevel(ent, FS_SLKKey(classname))) continue;
        uint32_t const code = FS_SLKKey(classname);
        if (G_SetUnitAutocast(ent, code, enabled)) {
            changed = true;
            /* The right-click issues the autocast's on or off order ("flamingarrows", "healoff"); it issued none
             * before (issue #480). */
            G_PublishAutocastOrder(ent, code, enabled);
            /* The toggle itself must not interrupt active work or movement, but
             * an already-idle worker should respond immediately rather than
             * waiting for the next staggered 300 ms acquisition slot. */
            if (enabled && G_UnitIsIdleWorker(ent)) {
#ifdef WC3_DEBUG_AUTOCAST
                bool const acquired = G_TryUnitAutocast(ent);
                if (G_AutocastDebugLevel() >= 1) {
                    fprintf(stderr,
                            "WC3_AUTOCAST toggle_acquire unit=%ld code=%s acquired=%d\n",
                            g_edicts ? (long)(ent - g_edicts) : -1L,
                            classname, acquired ? 1 : 0);
                }
#else
                G_TryUnitAutocast(ent);
#endif
            }
        }
    }
    if (!changed) return;

    Get_Commands_f(clent);
    G_PlayUISoundForPlayer(clent, "AutoCastButtonClick");
}

CLIENTCOMMAND(Research) {
    cstring_t classname = argc >= 2 ? argv[1] : NULL;
    gameClient_t *client = clent->client;
    edict_t *ent = G_GetMainSelectedUnit(client);
    uint32_t abilcode = 0;

    if (!G_UnitCanControl(client, ent) || !classname || strlen(classname) != 4) {
        return;
    }
    memcpy(&abilcode, classname, sizeof(abilcode));
    G_ButtonClicked(ent, classname, true);
    if (G_ProducerCanResearch(ent, abilcode)) {
        if (!G_UnitCanSpendResources(client, ent)) return;
        G_ResearchSelectedGroup(clent, ent, abilcode);
        Get_Commands_f(clent);
    } else {
        /* Hero skill points do not spend the owning player's gold/lumber. */
        S_SelectHeroSkill(clent, abilcode);
    }
}

CLIENTCOMMAND(Upgrade) {
    if (argc >= 2) G_ButtonClicked(G_GetMainSelectedUnit(clent->client), argv[1], false);
    G_ExecuteUpgradeCommand(clent, argc >= 2 ? argv[1] : NULL);
}

bool G_CheatsEnabled(void) {
    return atoi(gi.CvarString("sv_cheats", "0")) != 0;
}

static edict_t *G_GiveItem(edict_t *unit, uint32_t item_code) {
    edict_t *item = SP_SpawnAtLocation(item_code, unit->s.player, &unit->s.origin2);
    if (item && !G_GetItem(item)) { /* the code of something else */
        G_FreeEdict(item);
        return NULL;
    }
    if (!item || !G_PickupItem(unit, item)) {
        if (item) G_RemoveItem(item);
        return NULL;
    }
    return item;
}

static bool G_ParseGiveResourceAmount(cstring_t text, uint32_t *amount) {
    unsigned long value;

    if (!amount || !G_DebugIsNumber(text) || text[0] == '-') return false;
    value = strtoul(text, NULL, 10);
    *amount = (uint32_t)MIN(value, (unsigned long)RESOURCE_MAX);
    return true;
}

static void G_AddGiveResource(gameClient_t *client, uint32_t state, uint32_t amount) {
    if (!client || state >= MAX_STATS) return;
    G_AddResource(&client->ps, state, amount);
}

static bool G_GivePlayerResources(edict_t *clent, cstring_t target, cstring_t value) {
    gameClient_t *client = clent ? clent->client : NULL;
    uint32_t amount;
    bool const give_gold = !strcasecmp(target, "gold") || !strcasecmp(target, "res");
    bool const give_lumber = !strcasecmp(target, "lumber") || !strcasecmp(target, "res");

    if (!give_gold && !give_lumber) return false;
    if (!G_ParseGiveResourceAmount(value, &amount)) {
        G_CheatPrintf(clent, "WC3: resource amount must be a non-negative integer");
        return true;
    }
    if (!client) return true;
    if (give_gold) G_AddGiveResource(client, PLAYERSTATE_RESOURCE_GOLD, amount);
    if (give_lumber) G_AddGiveResource(client, PLAYERSTATE_RESOURCE_LUMBER, amount);
    G_InvalidateCommands(client);
    G_CheatPrintf(clent, "WC3: gave %u %s to player %u",
            (unsigned)amount,
            give_gold && give_lumber ? "gold and lumber" : give_gold ? "gold" : "lumber",
            (unsigned)client->ps.number);
    return true;
}

/* Returns false (leaving *out unchanged) if s is not exactly 4 bytes.
 * Uses memcpy to avoid undefined behaviour from unaligned pointer casts. */
bool G_ReadRawcode(cstring_t s, uint32_t *out) {
    if (!s || strlen(s) != 4) return false;
    memcpy(out, s, 4);
    return true;
}

CLIENTCOMMAND(Give) {
    gameClient_t *client = clent->client;
    edict_t *unit;
    uint32_t code = 0;

    if (!G_CheatsEnabled()) {
        G_CheatPrintf(clent, "WC3: cheats are disabled; set sv_cheats 1");
        return;
    }
    if (argc < 2) {
        G_CheatPrintf(clent,
            "WC3: cheats: give gold <amount> | lumber <amount> | res <amount> | "
            "unit <rawcode> [x y] | item <rawcode> | ability <rawcode> | xp <amount>");
        return;
    }
    if (!strcasecmp(argv[1], "unit")) {
        vec2_t location;
        edict_t *spawned, *selected;
        uint32_t first_ability;
        if (argc < 3 || !G_ReadRawcode(argv[2], &code)) {
            G_CheatPrintf(clent, "WC3: give unit <rawcode> [x y] [ability ...]");
            return;
        }
        first_ability = 3;
        if (argc >= 5 && G_DebugIsNumber(argv[3]) && G_DebugIsNumber(argv[4])) {
            location = (vec2_t){ atof(argv[3]), atof(argv[4]) };
            first_ability = 5;
        } else {
            selected = G_GetMainSelectedUnit(client);
            if (selected) { location = selected->s.origin2; location.x += selected->collision + 96.0f; }
            else location = (vec2_t){ client->ps.vieworigin.x, client->ps.vieworigin.y };
        }
        spawned = unit_create(client->ps.number, code, &location, 270.0f);
        if (!spawned) {
            G_CheatPrintf(clent, "WC3: could not spawn unit %.4s", argv[2]);
            return;
        }
        for (uint32_t i = first_ability; i < argc; i++) {
            uint32_t ac;
            if (G_ReadRawcode(argv[i], &ac)) unit_learnability(spawned, ac);
        }
        FOR_SELECTED_UNITS(client, ent) G_DeselectEntity(client, ent);
        G_SelectEntity(client, spawned);
        Get_Portrait_f(clent);
        Get_Commands_f(clent);
        G_CheatPrintf(clent, "WC3: spawned unit %.4s (entity %u) for player %u at (%.0f, %.0f)",
                      argv[2], spawned->s.number, client->ps.number, location.x, location.y);
        return;
    }
    if (argc < 3) {
        G_CheatPrintf(clent, "WC3: give requires a target and value");
        return;
    }
    if (G_GivePlayerResources(clent, argv[1], argv[2])) return;

    unit = G_GetMainSelectedUnit(client);
    if (!unit) {
        G_CheatPrintf(clent, "WC3: give %s requires a selected unit", argv[1]);
        return;
    }
    if (strcasecmp(argv[1], "xp") && !G_ReadRawcode(argv[2], &code)) {
        G_CheatPrintf(clent, "WC3: rawcode must contain four characters");
        return;
    }
    if (!strcasecmp(argv[1], "item")) {
        if (!G_GiveItem(unit, code)) {
            G_CheatPrintf(clent, "WC3: could not give item %.4s to selected unit", argv[2]);
            return;
        }
        G_CheatPrintf(clent, "WC3: gave item %.4s to selected unit", argv[2]);
    } else if (!strcasecmp(argv[1], "ability")) {
        unit_learnability(unit, code);
        G_CheatPrintf(clent, "WC3: gave ability %.4s to selected unit", argv[2]);
    } else if (!strcasecmp(argv[1], "xp")) {
        if (!G_UnitIsHero(unit)) {
            G_CheatPrintf(clent, "WC3: selected unit is not a hero");
            return;
        }
        G_HeroSetXP(unit, unit->unit_state->hero.xp + (uint32_t)strtoul(argv[2], NULL, 10));
        G_CheatPrintf(clent, "WC3: gave %s XP to selected hero", argv[2]);
    } else {
        G_CheatPrintf(clent, "WC3: unsupported give target '%s'", argv[1]);
        return;
    }
    G_RefreshCommandCardPreservingMode(clent);
    Get_Portrait_f(clent);
}

/* RTS controllers are not actors: unit cheats act on the primary controllable selection. */
CLIENTCOMMAND(God) {
    edict_t *unit = G_GetMainControllableUnit(clent->client);
    if (!G_CheatsEnabled()) {
        G_CheatPrintf(clent, "WC3: cheats are disabled; set sv_cheats 1");
        return;
    }
    /* `god all on|off` sets every unit the issuer owns now, so a scripted run keeps Heroes that come and go
     * alive by repeating it; there is no single current state to toggle. */
    if (argc >= 2 && !strcasecmp(argv[1], "all")) {
        bool const on = argc == 3 && !strcasecmp(argv[2], "on");
        uint32_t count = 0;
        if (argc != 3 || (!on && strcasecmp(argv[2], "off"))) {
            G_CheatPrintf(clent, "WC3: usage: god all on|off");
            return;
        }
        FILTER_EDICTS(ent, ent->inuse && ent->unit_state && !M_IsDead(ent) && !G_IsItem(ent) &&
                      !G_IsDestructable(ent) && ent->s.player == clent->client->ps.number) {
            G_SetUnitFlag(ent, UNIT_FLAG_INVULNERABLE, on);
            count++;
        }
        G_CheatPrintf(clent, "WC3: god %s for %u units of player %u", on ? "on" : "off", (unsigned)count,
                      (unsigned)clent->client->ps.number);
        return;
    }
    if (!unit) { G_CheatPrintf(clent, "WC3: god requires a selected controllable unit"); return; }
    /* The former controller flag could never protect the selected actor in T_Damage. */
    G_SetUnitFlag(unit, UNIT_FLAG_INVULNERABLE, !G_UnitHasFlag(unit, UNIT_FLAG_INVULNERABLE));
    G_CheatPrintf(clent, "WC3: god %s", G_UnitHasFlag(unit, UNIT_FLAG_INVULNERABLE) ? "on" : "off");
}

/* Suicide must execute the same death callback as combat, including food, selection and trigger cleanup. */
CLIENTCOMMAND(Kill) {
    edict_t *unit = G_GetMainControllableUnit(clent->client);
    if (!G_CheatsEnabled()) {
        G_CheatPrintf(clent, "WC3: cheats are disabled; set sv_cheats 1");
        return;
    }
    if (!unit) { G_CheatPrintf(clent, "WC3: kill requires a selected controllable unit"); return; }
    if (!unit->die) { G_CheatPrintf(clent, "WC3: selected unit %u has no death callback", unit->s.number); return; }
    /* Q2 clears godmode before suicide; setting controller health alone skipped every actor death effect. */
    G_SetUnitFlag(unit, UNIT_FLAG_INVULNERABLE, false);
    G_SetHealth(unit, 0);
    unit->die(unit, unit);
    G_CheatPrintf(clent, "WC3: selected unit killed");
}

/* Parse a non-negative current-stat amount. Callers clamp it to each unit's maximum. */
static bool G_ParseUnitStatAmount(cstring_t text, float *value) {
    unsigned long amount;

    if (!value || !text || !G_DebugIsNumber(text) || text[0] == '-') return false;
    amount = strtoul(text, NULL, 10);
    *value = (float)amount;
    return true;
}

/* Restore or set current health/mana across the selected controllable group. */
CLIENTCOMMAND(Unit) {
    gameClient_t *client = clent ? clent->client : NULL;
    float requested = 0.0f;
    uint32_t selected_count = 0;
    uint32_t changed_count = 0;
    bool const kill = argc >= 2 && !strcasecmp(argv[1], "kill");
    bool const health = argc >= 2 && !strcasecmp(argv[1], "health");
    bool const enemy = argc >= 2 && !strcasecmp(argv[1], "enemy");
    bool const own = argc >= 2 && !strcasecmp(argv[1], "own");
    bool const sleep = argc >= 2 && !strcasecmp(argv[1], "sleep");

    if (!G_CheatsEnabled()) {
        G_CheatPrintf(clent, "WC3: cheats are disabled; set sv_cheats 1");
        return;
    }
    if (enemy) {
        edict_t *unit = client ? G_GetMainSelectedUnit(client) : NULL;
        uint32_t player;
        if (argc != 2) {
            G_CheatPrintf(clent, "WC3: usage: unit enemy");
            return;
        }
        if (!client || !unit || !G_IsEntitySelected(client, unit) ||
                unit->s.player != client->ps.number || client->no_control) {
            G_CheatPrintf(clent, "WC3: unit enemy requires a selected unit owned by you");
            return;
        }
        /* Pick the first distinct regular player that the issuer treats as hostile. */
        for (player = 0; player < PLAYER_NEUTRAL_AGGRESSIVE; player++)
            if (player != client->ps.number &&
                    !G_PlayerTreatsPlayerAsAlly(client->ps.number, player)) break;
        if (player >= PLAYER_NEUTRAL_AGGRESSIVE) {
            G_CheatPrintf(clent, "WC3: no enemy player slot is available");
            return;
        }
        G_SetUnitPlayer(unit, player);
        G_SetUnitTeamColor(unit, game.clients[player].ps.color);
        G_CheatPrintf(clent, "WC3: unit %u transferred to enemy player %u",
                (unsigned)unit->s.number, (unsigned)player);
        return;
    }
    if (own) {
        edict_t *unit = client ? G_GetMainSelectedUnit(client) : NULL;
        if (argc != 2) {
            G_CheatPrintf(clent, "WC3: usage: unit own");
            return;
        }
        if (!client || !unit || !G_IsEntitySelected(client, unit) ||
                !(unit->svflags & SVF_MONSTER) ||
                G_SelectionRelation(client->ps.number, unit) != SELECT_RELATION_ENEMY) {
            G_CheatPrintf(clent, "WC3: unit own requires a selected visible enemy unit");
            return;
        }
        G_SetUnitPlayer(unit, client->ps.number);
        G_ClearUnitColorOverride(unit);
        G_SetUnitTeamColor(unit, client->ps.color);
        G_CheatPrintf(clent, "WC3: unit %u transferred to player %u",
                (unsigned)unit->s.number, (unsigned)client->ps.number);
        return;
    }
    if (sleep) {
        edict_t *unit = client ? G_GetMainSelectedUnit(client) : NULL;
        heroabilitystatus_t *status;
        if (argc != 2) {
            G_CheatPrintf(clent, "WC3: usage: unit sleep");
            return;
        }
        if (!client || !unit || !G_IsEntitySelected(client, unit) ||
                !(unit->svflags & SVF_MONSTER)) {
            G_CheatPrintf(clent, "WC3: unit sleep requires a selected visible unit");
            return;
        }
        status = S_SpellApplyTimedTargetStatus(unit, MAKEFOURCC('A','U','s','l'), 1, "BUsl", 3600.0f);
        if (!status) {
            G_CheatPrintf(clent, "WC3: could not put selected unit to sleep");
            return;
        }
        status->state_mask |= WC3_STATUS_STATE_STUNNED | WC3_STATUS_STATE_SLEEPING;
        G_SetUnitAnimation(unit, "sleep");
        G_CheatPrintf(clent, "WC3: unit %u put to sleep for 60 minutes",
                (unsigned)unit->s.number);
        return;
    }
    if (kill) {
        edict_t *selected[WC3_SELECTION_MAX];
        uint32_t const count = G_GetOrderedSelectedUnits(client, selected,
                sizeof(selected) / sizeof(selected[0]));
        uint32_t killed = 0, number;

        /* `unit kill N` names its unit: a `select N` before a plain `unit kill` is a target click while a command is
         * armed, and the plain form then kills what stayed selected (the completion check killed Tyrande so). */
        if (argc == 3) {
            bool const valid = G_ParseEntityNumber(argv[2], &number) && number < globals.num_edicts;
            edict_t *unit = valid ? &g_edicts[number] : NULL;
            if (!unit || !unit->inuse || !unit->die || (unit->svflags & SVF_DEADMONSTER)) {
                G_CheatPrintf(clent, "WC3: unit kill: %s is no living unit", argv[2]);
                return;
            }
            G_SetUnitFlag(unit, UNIT_FLAG_INVULNERABLE, false);
            G_SetHealth(unit, 0);
            unit->die(unit, unit);
            G_CheatPrintf(clent, "WC3: killed unit %u", (unsigned)number);
            return;
        }
        if (argc != 2) {
            G_CheatPrintf(clent, "WC3: usage: unit kill [unit number]");
            return;
        }
        FOR_LOOP(i, count) {
            edict_t *unit = selected[i];
            selected_count++;
            if (!unit->die) continue;
            G_SetUnitFlag(unit, UNIT_FLAG_INVULNERABLE, false);
            G_SetHealth(unit, 0);
            unit->die(unit, unit);
            killed++;
        }
        if (!selected_count) {
            G_CheatPrintf(clent, "WC3: unit kill requires selected units");
            return;
        }
        G_CheatPrintf(clent, "WC3: killed %u of %u selected unit(s)",
                (unsigned)killed, (unsigned)selected_count);
        return;
    }
    if (argc < 2 || argc > 3 ||
            (strcasecmp(argv[1], "health") && strcasecmp(argv[1], "mana"))) {
        G_CheatPrintf(clent, "WC3: usage: unit kill | unit health [amount] | unit mana [amount] | unit enemy | unit own | unit sleep");
        return;
    }
    if (argc == 3 && !G_ParseUnitStatAmount(argv[2], &requested)) {
        G_CheatPrintf(clent, "WC3: unit %s amount must be a non-negative integer",
                health ? "health" : "mana");
        return;
    }

    FOR_CONTROLLABLE_SELECTED_UNITS(client, unit) {
        float maximum;
        float value;

        selected_count++;
        if (health) {
            maximum = MAX(0.0f, unit->health.max_value);
            value = argc == 3 ? MIN(requested, maximum) : maximum;
            G_SetHealth(unit, value);
        } else {
            maximum = unit->mana.max_value;
            if (maximum <= 0.0f) continue;
            value = argc == 3 ? MIN(requested, maximum) : maximum;
            unit->mana.value = value;
        }
        G_InvalidateUnitInfoPanel(unit);
        changed_count++;
    }

    if (!selected_count) {
        G_CheatPrintf(clent, "WC3: unit cheat requires a selected controllable unit");
        return;
    }
    if (!changed_count) {
        G_CheatPrintf(clent, "WC3: selected controllable units have no mana");
        return;
    }
    G_CheatPrintf(clent, "WC3: %s updated for %u selected unit(s)",
            health ? "health" : "mana", (unsigned)changed_count);
}

/* Apply the selected controllable Hero cheat without bypassing normal state ownership. */
CLIENTCOMMAND(Hero) {
    gameClient_t *client = clent ? clent->client : NULL;
    edict_t *hero;
    char hero_number[16];
    uint32_t max_level, expected_points;
    float value;

    if (!G_CheatsEnabled()) {
        G_CheatPrintf(clent, "WC3: cheats are disabled; set sv_cheats 1");
        return;
    }
    if (argc == 2 && !strcasecmp(argv[1], "select")) {
        if (!client) {
            G_CheatPrintf(clent, "WC3: hero select requires a player client");
            return;
        }
        FOR_LOOP(i, globals.num_edicts) {
            edict_t *candidate = &globals.edicts[i];
            if (!candidate->inuse || !(candidate->svflags & SVF_MONSTER) ||
                    candidate->s.player != client->ps.number || !G_UnitIsHero(candidate) ||
                    !G_UnitCanBeSelected(client, candidate) || !G_UnitCanControl(client, candidate)) continue;
            snprintf(hero_number, sizeof(hero_number), "%u", (unsigned)candidate->s.number);
            {
                cstring_t select[] = { "select", hero_number };
                G_PrepareUnitShortcut(clent);
                CMD_Select(clent, 2, select);
            }
            G_CheatPrintf(clent, "WC3: selected hero unit %u", (unsigned)candidate->s.number);
            return;
        }
        G_CheatPrintf(clent, "WC3: no controllable hero found for player %u", (unsigned)client->ps.number);
        return;
    }
    if (argc >= 2 && !strcasecmp(argv[1], "dump")) {
        char snap[512];
        hero = client ? G_GetMainSelectedUnit(client) : NULL;
        if (!hero || !G_UnitIsHero(hero)) {
            FOR_LOOP(i, globals.num_edicts) {
                edict_t *candidate = &globals.edicts[i];
                if (candidate->inuse && (candidate->svflags & SVF_MONSTER) && !M_IsDead(candidate) &&
                        G_UnitIsHero(candidate) && (!client || candidate->s.player == client->ps.number)) {
                    hero = candidate;
                    break;
                }
            }
        }
        G_FormatHeroSaveSnap(hero, snap, sizeof(snap));
        G_CheatPrintf(clent, "HERO_SAVELOAD snapshot=dump %s", snap);
        return;
    }
    if (argc >= 2 && !strcasecmp(argv[1], "walk")) {
        vec2_t dest;
        float dx = 80.0f, dy = 0.0f;
        hero = client ? G_GetMainSelectedUnit(client) : NULL;
        if (!hero || !G_UnitCanControl(client, hero) || !G_UnitIsHero(hero)) {
            G_CheatPrintf(clent, "WC3: hero walk requires a selected friendly hero");
            return;
        }
        if (argc == 4 && G_DebugIsNumber(argv[2]) && G_DebugIsNumber(argv[3])) {
            dx = (float)atoi(argv[2]);
            dy = (float)atoi(argv[3]);
        } else if (argc != 2) {
            G_CheatPrintf(clent, "WC3: usage: hero walk [dx dy]");
            return;
        }
        dest = (vec2_t){ hero->s.origin2.x + dx, hero->s.origin2.y + dy };
        if (!unit_issueorder(hero, "move", &dest)) {
            G_CheatPrintf(clent, "WC3: hero walk order rejected");
            return;
        }
        G_CheatPrintf(clent, "WC3: hero walk to %.0f %.0f", dest.x, dest.y);
        return;
    }
    if (argc < 2 || argc > 3 ||
            (strcasecmp(argv[1], "max") && strcasecmp(argv[1], "health") && strcasecmp(argv[1], "mana")) ||
            (!strcasecmp(argv[1], "max") && argc != 2)) {
        G_CheatPrintf(clent, "WC3: usage: hero select | hero dump | hero walk [dx dy] | hero max | hero health [amount] | hero mana [amount]");
        return;
    }
    hero = client ? G_GetMainSelectedUnit(client) : NULL;
    if (!hero || !G_UnitCanControl(client, hero) || !G_UnitIsHero(hero)) {
        G_CheatPrintf(clent, "WC3: hero cheat requires a selected friendly hero");
        return;
    }

    if (!strcasecmp(argv[1], "health")) {
        value = hero->health.max_value;
        if (argc == 3 && !G_ParseUnitStatAmount(argv[2], &value)) {
            G_CheatPrintf(clent, "WC3: hero health amount must be a non-negative integer");
            return;
        }
        G_SetHealth(hero, MIN(value, MAX(0.0f, hero->health.max_value)));
        G_CheatPrintf(clent, "WC3: selected hero health set to %.0f / %.0f",
                hero->health.value, hero->health.max_value);
        G_InvalidateUnitInfoPanel(hero);
        return;
    }

    if (!strcasecmp(argv[1], "mana")) {
        value = hero->mana.max_value;
        if (argc == 3 && !G_ParseUnitStatAmount(argv[2], &value)) {
            G_CheatPrintf(clent, "WC3: hero mana amount must be a non-negative integer");
            return;
        }
        hero->mana.value = MIN(value, MAX(0.0f, hero->mana.max_value));
        G_CheatPrintf(clent, "WC3: selected hero mana set to %.0f / %.0f",
                hero->mana.value, hero->mana.max_value);
        G_InvalidateUnitInfoPanel(hero);
        return;
    }

    max_level = G_MaxHeroLevel();
    G_HeroSetXP(hero, G_HeroXPForLevel(max_level));
    expected_points = max_level - MIN(max_level, G_HeroSpentPoints(hero));
    if (hero->unit_state->hero.skillpoints < expected_points) {
        G_HeroModifySkillPoints(hero, (int32_t)(expected_points - hero->unit_state->hero.skillpoints));
    }

    G_CheatPrintf(clent, "WC3: selected hero set to level %u with %u skill points",
            (unsigned)hero->unit_state->hero.level, (unsigned)hero->unit_state->hero.skillpoints);
    G_InvalidateCommands(client);
    G_InvalidateUnitInfoPanel(hero);
}

/* Keep the instant-build cheat scoped to the issuing player's live client state. */
bool G_PlayerInstantBuild(uint32_t player) {
    gameClient_t *client = G_GetPlayerClientByNumber(player);
    return client && client->ps.number == player && client->cheat_instant_build;
}

/* Keep one-hit damage scoped to the issuing player's live client state. */
bool G_PlayerInstantKill(uint32_t player) {
    gameClient_t *client = G_GetPlayerClientByNumber(player);
    return client && client->ps.number == player && client->cheat_instant_kill;
}

/* Parse the toggle spellings shared by developer cheats and their aliases. */
static bool G_ParseCheatToggle(cstring_t value, bool current, bool *out) {
    if (!out) return false;
    if (!value || !*value) {
        *out = !current;
        return true;
    }
    FOR_LOOP(i, sizeof(cheat_toggle_values) / sizeof(*cheat_toggle_values))
        if (!strcasecmp(value, cheat_toggle_values[i].name)) {
            *out = cheat_toggle_values[i].value;
            return true;
        }
    return false;
}

/* Parse and apply the issuing player's instant-build toggle. */
static bool G_CheatInstantBuild(edict_t *clent, cstring_t value, cstring_t usage) {
    gameClient_t *client = clent ? clent->client : NULL;
    bool enabled;

    if (!G_CheatsEnabled()) {
        G_CheatPrintf(clent, "WC3: cheats are disabled; set sv_cheats 1");
        return false;
    }
    if (!client) return false;
    if (!G_ParseCheatToggle(value, client->cheat_instant_build, &enabled)) {
        G_CheatPrintf(clent, "WC3: usage: %s [on|off]", usage);
        return false;
    }
    client->cheat_instant_build = enabled;
    G_CheatPrintf(clent, "WC3: instant build %s for player %u",
            enabled ? "on" : "off", (unsigned)client->ps.number);
    return true;
}

/* Parse and apply the issuing player's instant-kill toggle. */
static bool G_CheatInstantKill(edict_t *clent, cstring_t value) {
    gameClient_t *client = clent ? clent->client : NULL;
    bool enabled;

    if (!G_CheatsEnabled()) {
        G_CheatPrintf(clent, "WC3: cheats are disabled; set sv_cheats 1");
        return false;
    }
    if (!client) return false;
    if (!G_ParseCheatToggle(value, client->cheat_instant_kill, &enabled)) {
        G_CheatPrintf(clent, "WC3: usage: instant kill [on|off]");
        return false;
    }
    client->cheat_instant_kill = enabled;
    G_CheatPrintf(clent, "WC3: instant kill %s for player %u",
            enabled ? "on" : "off", (unsigned)client->ps.number);
    return true;
}

/* Warcraft-style single-token alias retained for instant build. */
CLIENTCOMMAND(InstantBuild) {
    if (argc > 2) {
        G_CheatPrintf(clent, "WC3: usage: warpten [on|off]");
        return;
    }
    G_CheatInstantBuild(clent, argc == 2 ? argv[1] : NULL, "warpten");
}

/* Dispatch the grouped instant cheats while keeping their player-local state independent. */
CLIENTCOMMAND(Instant) {
    gameClient_t *client = clent ? clent->client : NULL;
    bool enabled;

    if (!G_CheatsEnabled()) {
        G_CheatPrintf(clent, "WC3: cheats are disabled; set sv_cheats 1");
        return;
    }
    if (!client) return;
    if (argc < 2 || argc > 3) {
        G_CheatPrintf(clent, "WC3: usage: instant <build|kill|all> [on|off]");
        return;
    }
    if (!strcasecmp(argv[1], "build")) {
        G_CheatInstantBuild(clent, argc == 3 ? argv[2] : NULL, "instant build");
        return;
    }
    if (!strcasecmp(argv[1], "kill")) {
        G_CheatInstantKill(clent, argc == 3 ? argv[2] : NULL);
        return;
    }
    if (!strcasecmp(argv[1], "all")) {
        bool const all_enabled = client->cheat_instant_build && client->cheat_instant_kill;
        if (!G_ParseCheatToggle(argc == 3 ? argv[2] : NULL, all_enabled, &enabled)) {
            G_CheatPrintf(clent, "WC3: usage: instant all [on|off]");
            return;
        }
        client->cheat_instant_build = enabled;
        client->cheat_instant_kill = enabled;
        G_CheatPrintf(clent, "WC3: instant all %s for player %u",
                enabled ? "on" : "off", (unsigned)client->ps.number);
        return;
    }
    G_CheatPrintf(clent, "WC3: usage: instant <build|kill|all> [on|off]");
}

static void G_CheatGameResult(edict_t *clent, uint32_t game_result) {
    if (!G_CheatsEnabled()) {
        G_CheatPrintf(clent, "WC3: cheats are disabled; set sv_cheats 1");
        return;
    }
    if (!clent || !clent->client) return;
    G_CheatPrintf(clent, "WC3: %s cheat applied for player %u",
            game_result == 0 ? "win" : "lose", (unsigned)clent->client->ps.number);
    G_RemovePlayerWithResult(clent->client->ps.number, game_result);
}

CLIENTCOMMAND(Win) {
    (void)argc; (void)argv;
    G_CheatGameResult(clent, 0);
}

CLIENTCOMMAND(Lose) {
    (void)argc; (void)argv;
    G_CheatGameResult(clent, 1);
}

static float G_CheatTimeOfDayTarget(bool daytime) {
    float const day_hours = game.constants.gameDayHours;
    float const dawn = game.constants.dawnTimeGameHours;
    float const dusk = game.constants.duskTimeGameHours;
    float target;

    /* Normal Warcraft data is Dawn=6, Dusk=18, DayHours=24, yielding
     * 12:00 for day and 00:00 for night.  Use authored thresholds so custom
     * map Misc data still lands well inside the requested phase. */
    if (day_hours <= 0.0f || dawn < 0.0f || dusk <= dawn || dusk > day_hours)
        return daytime ? day_hours * 0.5f : 0.0f;

    if (daytime)
        return dawn + (dusk - dawn) * 0.5f;

    target = dusk + ((day_hours - dusk) + dawn) * 0.5f;
    if (target >= day_hours) target -= day_hours;
    return target;
}

static void G_CheatSetTimeOfDay(edict_t *clent, bool daytime) {
    if (!G_CheatsEnabled()) {
        G_CheatPrintf(clent, "WC3: cheats are disabled; set sv_cheats 1");
        return;
    }
    G_SetTimeOfDay(G_CheatTimeOfDayTarget(daytime));
    G_CheatPrintf(clent, "WC3: time of day set to %s", daytime ? "day" : "night");
}

CLIENTCOMMAND(Day) {
    (void)argc; (void)argv;
    G_CheatSetTimeOfDay(clent, true);
}

CLIENTCOMMAND(Night) {
    (void)argc; (void)argv;
    G_CheatSetTimeOfDay(clent, false);
}

static edict_t *G_GetInventoryInteractionUnit(gameClient_t *client) {
    edict_t *selected;

    if (!client) return NULL;
    selected = G_GetMainSelectedUnit(client);
    if (G_CanUseItemShop(client, selected)) return G_FindShopPatron(client, selected);
    return selected;
}

/* A click on a place of a unit that has a backpack or wears things (units/equipment.c). An item being dragged goes there.
 * Otherwise equipment goes on and off the body, the backpack opens and closes, and what else is in the bag comes to the
 * inventory, where it can be used. False when the click means what it does for any other unit. */
static bool G_PackClick(edict_t *clent, edict_t *unit, uint32_t slot) {
    edict_t *item = G_InventoryItem(unit, slot), *dragged = G_GetDraggedItem(clent->client);
    if (dragged && G_ItemState(dragged)->carrier == unit) {
        G_CancelTargetMode(clent);
        /* From the bag or the body onto a place it does not fit, or the other way round for what lay there. */
        if (!G_MoveItemInInventory(unit, dragged, slot)) return true;
        G_RunEventsNow();
        return true;
    }
    if (!item) return slot >= MAX_INVENTORY;
    if (slot >= FIRST_WORN && slot < FIRST_BAG) return G_UnequipItem(unit, item), true;
    if (G_EquipmentType(G_ItemRow(item)) != EQUIPMENT_NONE && G_CanWearItems(unit)) return G_EquipItem(unit, item), true;
    if (slot < MAX_INVENTORY) {
        if (!G_ItemGives(item, MAKEFOURCC('A','I','n','x'))) return false;
        UI_OpenPack(clent, unit, !UI_PackOpen(clent->client, unit));
        return true;
    }
    FOR_LOOP(i, G_InventoryCapacity(unit)) if (!G_InventoryItem(unit, i)) return G_MoveItemInInventory(unit, item, i), true;
    G_ShowInventoryFull(unit);
    return true;
}

CLIENTCOMMAND(Talent) {
    edict_t *unit = G_GetMainSelectedUnit(clent->client);
    if (argc < 3 || !G_UnitCanControl(clent->client, unit) || M_IsDead(unit)) return;
    G_TakeTalent(unit, (uint32_t)atoi(argv[1]), (uint32_t)atoi(argv[2]));
}

CLIENTCOMMAND(Inventory) {
    gameClient_t *client = clent->client;
    edict_t *ent;
    edict_t *item;
    int32_t slot;
    if (argc < 2) {
        return;
    }

    /* Beside a selected shop the customer's items are only shown (UI_SendInventoryLayer). The number pad's keys send
     * this command themselves, and in 1.29.2 they used nothing there either (#2961). */
    ent = G_GetMainSelectedUnit(client);
    if (G_CanUseItemShop(client, ent)) return;
    slot = atoi(argv[1]);
    if (!G_UnitCanControl(client, ent) || !G_InventoryCanUseItems(ent) ||
        slot < 0 || slot >= ITEM_PLACES || !G_HoldsPlace(ent, (uint32_t)slot)) {
        return;
    }
    if (G_PackClick(clent, ent, (uint32_t)slot)) return;

    item = G_InventoryItem(ent, slot);
    if (!item || !item->class_id) {
        return;
    }

    /* Keep HUD clicks and scripted item uses on the same cooldown, target
     * selection, event and charge-consumption path. */
    G_UseItemWithController(ent, (uint32_t)slot, clent);

    /* HUD serialization is only valid after ClientBegin; disconnected slots retain authoritative state only. */
    if (client->connected) {
        Get_Portrait_f(clent);
        /* Preserve both targeted item prompts and open Build/Hero Skills submenus (#2789). */
        G_RefreshCommandCardPreservingMode(clent);
    } else {
        G_InvalidateCommands(client);
    }
}

CLIENTCOMMAND(CargoUnload) {
    gameClient_t *client;
    edict_t *transport;
    int32_t slot;

    if (!clent || !(client = clent->client) || argc < 2) return;
    transport = G_GetMainSelectedUnit(client);
    cargo_t *hold = G_GetCargo(transport);
    slot = atoi(argv[1]);
    if (!G_UnitCanControl(client, transport) || slot < 0) return;
    if (!hold || (uint32_t)slot >= hold->count) return;
    S_CargoIconClicked(transport, (uint32_t)slot);
}

CLIENTCOMMAND(CancelTrain) {
    gameClient_t *client;
    edict_t *producer;
    char *end = NULL;
    unsigned long parsed;
    uint32_t index;

    if (!clent || !clent->client || argc < 2 || !argv[1] || !*argv[1]) return;
    parsed = strtoul(argv[1], &end, 10);
    if (!end || *end || parsed > UINT_MAX) return;
    client = clent->client;
    producer = G_GetMainSelectedUnit(client);
    if (!G_UnitCanSpendResources(client, producer) || !producer->build || !G_UnitHasFlag(producer->build, UNIT_FLAG_TRAINING)) return;
    index = (uint32_t)parsed;
    if (!G_CancelTrainingQueueItem(producer, index, true)) return;
    Get_Portrait_f(clent);
    Get_Commands_f(clent);
}
/* Keep an unsupported entity drop in target mode until the player cancels it. */
static bool G_ItemDragSelectEntity(edict_t *clent, edict_t *target) {
    gameClient_t *client = clent ? clent->client : NULL;
    edict_t *item = G_GetDraggedItem(client);
    item_t const *rec = G_ItemState(item);
    edict_t *carrier = rec ? rec->carrier : NULL;

    if (client && G_CanUseItemShop(client, target) && G_UnitCanControl(client, carrier) &&
        G_InventoryCanDropItems(carrier) && G_OrderPawnItem(carrier, item, target)) {
        G_RefreshResourceBar(clent);
        Get_Portrait_f(clent);
        return true;
    }
    /* Targeted item giving uses the same order as UnitDropItemTarget. An
     * inventory-capable allied building is a valid destination too. */
    return client && G_UnitCanControl(client, carrier) &&
           G_OrderGiveItemTarget(carrier, item, target);
}

/* Complete an inventory point drop using the exact item captured by the drag command. */
static bool G_ItemDragSelectLocation(edict_t *clent, vec2_t const *location) {
    gameClient_t *client = clent ? clent->client : NULL;
    edict_t *unit;
    edict_t *item;

    if (!client || !location) return false;
    item = G_GetDraggedItem(client);
    item_t *rec = G_ItemState(item);
    unit = rec ? rec->carrier : NULL;
    if (!G_UnitCanControl(client, unit) || !G_InventoryCanDropItems(unit) ||
        !rec || rec->carrier != unit)
        return false;
    if (!G_OrderDropItemAt(unit, item, location)) return false;
    G_SendPointConfirmation(clent, location, false);
    return true;
}

CLIENTCOMMAND(ItemDrag) {
    gameClient_t *client;
    edict_t *unit;
    edict_t *item;
    int32_t slot;

    if (!clent || !(client = clent->client) || argc < 2) return;
    unit = G_GetInventoryInteractionUnit(client);
    slot = atoi(argv[1]);
    if (G_UnitCanControl(client, unit) && S_MirrorImageHides(unit)) /* the text 1.29.2 showed (#3342) */
        G_ShowCommandErrorKey(clent, "Cantdropitem", NULL);
    if (!G_UnitCanControl(client, unit) || !G_InventoryCanDropItems(unit) ||
        slot < 0 || slot >= ITEM_PLACES || !G_HoldsPlace(unit, (uint32_t)slot)) return;
    item = G_InventoryItem(unit, slot);
    item_t *rec = G_ItemState(item);
    if (!rec || rec->carrier != unit || rec->in_world) return;

    /* Right-clicking an occupied inventory button enters the same server-owned
     * target-mode lifecycle used by WC3 point abilities. A following left-click
     * on terrain therefore submits a point drop; right-click/CmdCancel clears
     * it through the normal target-mode cancellation path. */
    UI_AddCancelButton(clent);
    memset(&client->menu, 0, sizeof(client->menu));
    client->menu.dragged_item = item;
    client->menu.dragged_item_spawn_time = item->spawn_time;
    client->menu.on_entity_selected = G_ItemDragSelectEntity;
    client->menu.on_location_selected = G_ItemDragSelectLocation;
}

CLIENTCOMMAND(DropItem) {
    edict_t *unit;
    int32_t slot;

    if (!clent || !clent->client || argc < 2) {
        return;
    }
    unit = G_GetInventoryInteractionUnit(clent->client);
    slot = atoi(argv[1]);
    if (!G_UnitCanControl(clent->client, unit) || !G_InventoryCanDropItems(unit) ||
        slot < 0 || slot >= ITEM_PLACES || !G_HoldsPlace(unit, (uint32_t)slot)) {
        return;
    }
    G_DropItem(unit, (uint32_t)slot);
}

static void G_PublishEndCinematicForHumans(edict_t *clent, bool debug_log) {
    if (!clent) return;
    if (debug_log) {
        fprintf(stderr,
                "Client cancel command: player=%u edict=%u time=%u\n",
                clent->client ? (unsigned)clent->client->ps.number : 999u,
                (unsigned)clent->s.number,
                (unsigned)G_Time());
    }
    G_PublishEvent(clent, EVENT_PLAYER_END_CINEMATIC);
    if (!level.mapinfo) return;

    FOR_LOOP(i, game.max_clients) {
        edict_t *ent = G_GetPlayerEntityByNumber(i);
        if (!ent || ent == clent || level.mapinfo->players[i].playerType != kPlayerTypeHuman)
            continue;
        if (debug_log) {
            fprintf(stderr,
                    "Client cancel command: also publishing for human player=%u edict=%u\n",
                    (unsigned)i,
                    (unsigned)ent->s.number);
        }
        G_PublishEvent(ent, EVENT_PLAYER_END_CINEMATIC);
    }
}

CLIENTCOMMAND(Cancel) {
    if (G_CancelBuildPlacement(clent)) {
        return;
    }
    if (G_CancelTargetMode(clent)) {
        return;
    }
    if (UI_PackOpen(clent->client, G_GetMainSelectedUnit(clent->client))) return UI_OpenPack(clent, NULL, false);
    if (!G_CinematicSkipRefused(clent)) G_PublishEndCinematicForHumans(clent, true); /* the host's alone (#2137) */
}

void UI_ShowQuest(edict_t *ent, quest_t const *quest);

CLIENTCOMMAND(Quests) {
    UI_ShowQuests(clent);
}

/* Lists the living units, or those of one rawcode, one line each, so a scripted run (com_cmdfile) can find a unit's
 * number for `select` and `smart`. Read-only, but it reveals units in the fog, so it is a cheat. */
CLIENTCOMMAND(Units) {
    uint32_t code = 0, count = 0;
    if (!G_CheatsEnabled()) {
        G_CheatPrintf(clent, "WC3: cheats are disabled; set sv_cheats 1");
        return;
    }
    if (argc > 2 || (argc == 2 && !G_ReadRawcode(argv[1], &code))) {
        G_CheatPrintf(clent, "WC3: usage: units [rawcode]");
        return;
    }
    FILTER_EDICTS(ent, ent->inuse && ent->unit_state && !M_IsDead(ent) && !G_IsItem(ent) && !G_IsDestructable(ent) &&
                  (!code || ent->class_id == code)) {
        G_CheatPrintf(clent, "UNIT %u %.4s player=%u x=%.0f y=%.0f hp=%.0f/%.0f", (unsigned)ent->s.number,
                      (char const *)&ent->class_id, (unsigned)ent->s.player, ent->s.origin2.x, ent->s.origin2.y,
                      ent->health.value, ent->health.max_value);
        count++;
    }
    G_CheatPrintf(clent, "UNITS %u", (unsigned)count);
}

/* Lists every map player's gold, lumber and food, one line each, so a scripted run can check bounty, costs and
 * refunds. It reveals other players' resources, so it is a cheat. */
CLIENTCOMMAND(Players) {
    if (!G_CheatsEnabled()) {
        G_CheatPrintf(clent, "WC3: cheats are disabled; set sv_cheats 1");
        return;
    }
    FOR_LOOP(i, game.max_clients) {
        gameClient_t const *c = &game.clients[i];
        if (!c->mapplayer) continue;
        G_CheatPrintf(clent, "PLAYER %u gold=%u lumber=%u food=%u/%u", (unsigned)c->ps.number,
                      (unsigned)c->ps.stats[PLAYERSTATE_RESOURCE_GOLD], (unsigned)c->ps.stats[PLAYERSTATE_RESOURCE_LUMBER],
                      (unsigned)c->ps.stats[PLAYERSTATE_RESOURCE_FOOD_USED], (unsigned)c->ps.stats[PLAYERSTATE_RESOURCE_FOOD_CAP]);
    }
}

/* F12 and the Chat button: a single-player game's Message Log, a multiplayer game's Messaging dialog (1.29.2). */
CLIENTCOMMAND(Log) {
    if (G_IsSinglePlayer()) UI_ShowLog(clent);
    else UI_WriteChatDialog(clent, false);
}

CLIENTCOMMAND(HideGameResult) {
    uint32_t result = clent && clent->client ? clent->client->ps.stats[PLAYERSTATE_GAME_RESULT] : 3;
    BZ_WC3_SCORE_LOG("command hidegameresult ent=%u result=%u",
        clent ? (unsigned)clent->s.number : 0u, (unsigned)result);
    UI_HideGameResult(clent);
    if (result == 0 && G_IsSinglePlayer() && level.vm) {
        /* The fallback has no copy of Blizzard.j's bj_changeLevelMapName. Let
         * the stock continuation own EndGame vs ChangeLevel when available. */
        /* The stock dialog-button action runs even while CustomVictoryDialogBJ
         * has the single-player simulation paused.  Running this as a queued
         * coroutine would strand it behind that pause, so execute the Blizzard.j
         * continuation synchronously from the button command. */
        BZ_WC3_SCORE_LOG("command hidegameresult calling CustomVictoryOkBJ synchronously");
        jass_callbyname(level.vm, "CustomVictoryOkBJ", false);
    }
}

CLIENTCOMMAND(GameResultRestart) {
    (void)clent; (void)argc; (void)argv;
    BZ_WC3_SCORE_LOG("command gameresult_restart");
    G_RequestRestartGame(true);
}

/* The stock Blizzard.j reduction is Normal -> Easy or Hard -> Normal.
 * It changes current difficulty only; Patch 2's restart transition captures
 * the original default independently before the map is replaced. */
CLIENTCOMMAND(GameResultReduceDifficulty) {
    (void)argc; (void)argv;
    if (!clent || !clent->client || !G_IsSinglePlayer() ||
        clent->client->ps.stats[PLAYERSTATE_GAME_RESULT] != 1 ||
        G_HasPendingDifficultyTransition()) return;
    switch (level.setup.difficulty) {
    case 2:
        level.setup.difficulty = 1;
        break;
    case 1:
        level.setup.difficulty = 0;
        break;
    default:
        return; /* Easy cannot be reduced; Insane is unchanged by stock BJ. */
    }
    /* The authored BJ unpauses before calling RestartGame. */
    G_SetScriptPaused(false);
    G_RequestRestartGame(true);
}

CLIENTCOMMAND(GameResultLoad) {
    (void)clent; (void)argc; (void)argv;
    BZ_WC3_SCORE_LOG("command gameresult_load");
    G_RequestLoadGameMenu();
}

CLIENTCOMMAND(ScoreScreenContinue) {
    (void)argc; (void)argv;
    G_ScoreTransitionContinue(clent);
}

CLIENTCOMMAND(ScoreScreenTab) {
    char *end;
    unsigned long tab;
    if (!clent || argc != 2 || !argv[1] || !argv[1][0]) return;
    tab = strtoul(argv[1], &end, 10);
    if (*end || tab >= 4) return;
    G_ScoreTransitionSelectTab(clent, (uint32_t)tab);
}

CLIENTCOMMAND(ScoreScreenSort) {
    char *end;
    unsigned long column;
    if (!clent || argc != 2 || !argv[1] || !argv[1][0] || argv[1][0] == '-') return;
    column = strtoul(argv[1], &end, 10);
    if (*end || column >= 5) return;
    G_ScoreTransitionSort(clent, (uint32_t)column);
}

CLIENTCOMMAND(ScoreScreenTeams) {
    (void)argc; (void)argv;
    G_ScoreTransitionToggleTeams(clent);
}

CLIENTCOMMAND(ScoreScreenAllyColors) {
    (void)argc; (void)argv;
    G_ScoreTransitionToggleAllyColors(clent);
}

/* Alt-A and the Ally Color Mode button: player colours -> minimap ally colours -> minimap and world. */
CLIENTCOMMAND(MinimapAllyColors) {
    (void)argc; (void)argv;
    G_SetMinimapAllyColor(clent->client, (clent->client->ps.stats[WC3_PLAYERSTAT_MINIMAP_ALLY_COLOR] + 1) % 3);
    G_RefreshResourceBar(clent);
}

/* Alt-F and the Formation button: turn this player's formation movement off or on (g_formation.c). */
CLIENTCOMMAND(Formation) {
    (void)argc; (void)argv;
    G_SetFormationOn((int32_t)clent->client->ps.number, !G_FormationOn(clent->client->ps.number));
    G_RefreshResourceBar(clent);
}

/* Alt-R and the Creep Display button: show or hide this player's creep camps on the minimap. */
CLIENTCOMMAND(MinimapCreepCamps) {
    (void)argc; (void)argv;
    G_SetCreepCampMarkersShown((int32_t)clent->client->ps.number, !G_CreepCampMarkersShown(clent->client->ps.number));
    G_RefreshResourceBar(clent);
}

/* Alt-T and the Terrain button: show or hide the ground on this player's minimap. */
CLIENTCOMMAND(MinimapTerrain) {
    (void)argc; (void)argv;
    G_SetMinimapTerrainShown((int32_t)clent->client->ps.number, !G_MinimapTerrainShown(clent->client->ps.number));
    G_RefreshResourceBar(clent);
}

CLIENTCOMMAND(ScoreScreenScroll) {
    char *end;
    float pos;
    if (!clent || argc != 2 || !argv[1] || !argv[1][0]) return;
    pos = strtof(argv[1], &end);
    if (*end || !isfinite(pos) || pos < 0.0f || pos > 1.0f) return;
    G_ScoreTransitionScroll(clent, pos);
}

CLIENTCOMMAND(GameResultQuit) {
    (void)argc; (void)argv;
    BZ_WC3_SCORE_LOG("command gameresult_quit single_player=%u", (unsigned)G_IsSinglePlayer());
    if (G_IsSinglePlayer()) level.setup.difficulty = level.setup.default_difficulty;
    G_RequestPlayerQuit(clent, true);
}

/* F10 and the authored Menu button share this route. Submenu transitions
 * replace the same unique modal window, so the client keeps pause ownership
 * until the menu is actually closed. */
CLIENTCOMMAND(Menu) {
    (void)argc; (void)argv;
    UI_ShowMainMenu(clent);
}

CLIENTCOMMAND(MenuEndGame) {
    (void)argc; (void)argv;
    UI_ShowGameMenuEndGame(clent);
}

CLIENTCOMMAND(MenuRestart) {
    (void)clent; (void)argc; (void)argv;
    if (!G_IsSinglePlayer()) return;
    G_RequestRestartGame(false);
}

CLIENTCOMMAND(MenuQuitGame) {
    (void)argc; (void)argv;
    if (!G_IsSinglePlayer() && !gi.ClientIsLocal(clent)) G_RequestPlayerQuit(clent, false); else G_RequestQuitGame();
}

CLIENTCOMMAND(MenuConfirmExit) {
    (void)argc; (void)argv;
    UI_ShowGameMenuConfirmExit(clent);
}

CLIENTCOMMAND(MenuHelp) {
    (void)argc; (void)argv;
    UI_ShowGameMenuHelp(clent);
}

/* menu_tips [step]: the Game Menu's Tips page, `step` tips on from the last one seen (Next 1, Back -1). */
CLIENTCOMMAND(MenuTips) {
    UI_ShowGameMenuTips(clent, argc > 1 ? atoi(argv[1]) : 0);
}

CLIENTCOMMAND(WindowEscape) {
    if (argc > 1) UI_GameMenuEscape(clent, (uint32_t)strtoul(argv[1], NULL, 10));
}

CLIENTCOMMAND(MenuSaveGame) {
    (void)argc; (void)argv;
    UI_ShowGameMenuSave(clent);
}

CLIENTCOMMAND(MenuLoadGame) {
    (void)argc; (void)argv;
    UI_ShowGameMenuLoad(clent);
}

static bool MenuNormalizeSaveName(cstring_t input, string_t out, uint32_t out_size) {
    cstring_t begin, end;
    uint32_t len;

    if (!input || !out || out_size == 0) return false;
    out[0] = '\0';
    begin = input;
    while (*begin && isspace((unsigned char)*begin)) begin++;
    end = begin + strlen(begin);
    while (end > begin && isspace((unsigned char)end[-1])) end--;
    len = (uint32_t)(end - begin);
    if (!len || len >= out_size) return false;
    snprintf(out, out_size, "%.*s", (int)len, begin);

    len = (uint32_t)strlen(out);
    if (len >= 4 && !strcasecmp(out + len - 4, ".sav")) {
        out[len - 4] = '\0';
        len -= 4;
    }
    if (!len || !strcmp(out, ".") || !strcmp(out, "..") || out[len - 1] == '.')
        return false;
    for (uint32_t i = 0; out[i]; i++) {
        unsigned char ch = (unsigned char)out[i];
        if (ch < 0x20 || strchr("\\/:*?\"<>|", ch)) return false;
    }
    if (!strcasecmp(out, "Quick Save")) snprintf(out, out_size, "quick");
    return out[0] != '\0';
}

CLIENTCOMMAND(MenuSaveNamed) {
    char name[CMDARG_LEN] = { 0 };

    if (argc < 2 || !MenuNormalizeSaveName(argv[1], name, sizeof(name))) {
        fprintf(stderr, "WC3 menu: invalid save name\n");
        return;
    }
    if (!G_IsSinglePlayer()) G_MultiplayerSave(clent, name);
    else gi.RequestSession(SESSION_SAVE_NAMED, name);
}

CLIENTCOMMAND(MenuLoadNamed) {
    char name[CMDARG_LEN] = { 0 };

    (void)clent;
    if (!G_IsSinglePlayer() || argc < 2 ||
        !MenuNormalizeSaveName(argv[1], name, sizeof(name))) return;
    G_RequestLoadGameNamed(name);
}

CLIENTCOMMAND(MenuDeleteNamed) {
    char name[CMDARG_LEN] = { 0 };

    if (!G_IsSinglePlayer() || argc < 2 || !MenuNormalizeSaveName(argv[1], name, sizeof(name))) {
        fprintf(stderr, "WC3 menu: invalid save name for deletion\n");
        return;
    }
    if (!gi.EditStorage(GAME_STORAGE_SAVE, GAME_STORAGE_REMOVE, name, NULL)) {
        fprintf(stderr, "WC3 menu: failed to delete save %s\n", name);
        return;
    }
    /* Replacing the unique window refreshes its rows without releasing modal pause ownership. */
    UI_ShowGameMenuSave(clent);
}

CLIENTCOMMAND(MenuSaveQuick) {
    cstring_t args[] = { "menu_save_named", "Quick Save" };
    /* A multiplayer game saves only through its menu's panel: a quick save there was not measured in 1.29.2. */
    if (G_IsSinglePlayer()) CMD_MenuSaveNamed(clent, 2, args);
}

CLIENTCOMMAND(MenuLoadQuick) {
    (void)clent; (void)argc; (void)argv;
    if (!G_IsSinglePlayer()) return;
    /* Loading owns a full server/map rebuild. Reuse the established deferred
     * front-end bridge rather than invoking ReadGame inside a game callback. */
    G_RequestLoadGameMenu();
}

CLIENTCOMMAND(Resume) {
    (void)argc; (void)argv;
    G_SetClientModal(clent, WC3_MODAL_CLIENT, false);
}

CLIENTCOMMAND(Pause) {
    if (argc < 2) return;
    G_SetClientModal(clent, WC3_MODAL_CLIENT, atoi(argv[1]) != 0);
}

/* The multiplayer menu's Pause Game and Resume Game (g_pause.c); `pause` above is a modal window's own signal. */
CLIENTCOMMAND(MenuPauseGame) { (void)argc; (void)argv; G_PauseGame(clent); }
CLIENTCOMMAND(MenuResumeGame) { (void)argc; (void)argv; G_ResumeGame(clent); }

CLIENTCOMMAND(Allies) {
    (void)argc;
    (void)argv;
    UI_ShowAllies(clent);
}

CLIENTCOMMAND(AlliesToggle) {
    if (argc < 3 || !G_DebugIsNumber(argv[1]) || !G_DebugIsNumber(argv[2])) return;
    UI_AlliesToggle(clent, (uint32_t)atoi(argv[1]), (PLAYERALLIANCE)atoi(argv[2]));
}

CLIENTCOMMAND(AlliesToggleVictory) {
    (void)argc; (void)argv;
    UI_AlliesToggleVictory(clent);
}

CLIENTCOMMAND(AlliesTrade) {
    bool is_lumber, large;
    if (argc < 3 || !G_DebugIsNumber(argv[1])) return;
    is_lumber = !strcasecmp(argv[2], "lumber");
    if (!is_lumber && strcasecmp(argv[2], "gold")) return;
    large = argc >= 4 && !strcasecmp(argv[3], "large");
    UI_AlliesTrade(clent, (uint32_t)atoi(argv[1]), is_lumber, large);
}

CLIENTCOMMAND(AlliesAccept) {
    (void)argc; (void)argv;
    UI_AlliesAccept(clent);
}

CLIENTCOMMAND(AlliesCancel) {
    (void)argc; (void)argv;
    UI_AlliesCancel(clent);
}

void G_CheatPrintf(edict_t *clent, cstring_t fmt, ...) {
    char text[1024];
    va_list args;

    va_start(args, fmt);
    vsnprintf(text, sizeof(text), fmt, args);
    va_end(args);

    fprintf(stderr, "%s\n", text);
    /* In-engine tests and reserved player slots can issue commands before the
     * client transport is connected. Console feedback is presentation-only,
     * so defer the packet instead of writing into an uninitialized multicast
     * buffer; stderr still records the command result. */
    if (clent && clent->client && clent->client->connected) {
        int32_t opcode = svc_console_print;
        gi.Write(PF_BYTE, &opcode);
        gi.Write(PF_STRING, text);
        gi.unicast(clent);
    }
}

static quest_t *G_QuestByOrdinal(uint32_t ordinal) {
    FOR_EACH_QUEST(q) {
        if (ordinal == 0) return q;
        ordinal--;
    }
    return NULL;
}

static void G_CheatCompleteQuest(quest_t *quest) {
    if (!quest) return;
    FOR_EACH_QUESTITEM(quest, item) item->completed = true;
    quest->completed = true;
}

static void G_CheatListQuests(edict_t *clent) {
    uint32_t ordinal = 0;

    FOR_EACH_QUEST(q) {
        G_CheatPrintf(clent,
                "WC3: quest %u slot=%u completed=%u failed=%u discovered=%u enabled=%u required=%u title=%s",
                (unsigned)ordinal++,
                (unsigned)(q - level.quests),
                (unsigned)q->completed,
                (unsigned)q->failed,
                (unsigned)q->discovered,
                (unsigned)q->enabled,
                (unsigned)q->required,
                q->title && *q->title ? q->title : "(untitled)");
    }
    if (!ordinal) G_CheatPrintf(clent, "WC3: no quests are currently allocated");
}

static void G_CheatCompleteQuestCommand(edict_t *clent, uint32_t argc, cstring_t argv[]) {
    uint32_t index;
    uint32_t count = 0;

    if (argc < 3) {
        G_CheatPrintf(clent, "WC3: usage: quest complete <index|all>");
        return;
    }
    if (!strcasecmp(argv[2], "all")) {
        FOR_EACH_QUEST(q) {
            G_CheatCompleteQuest(q);
            count++;
        }
        G_CheatPrintf(clent, "WC3: completed %u quest%s and their objectives",
                (unsigned)count, count == 1 ? "" : "s");
        return;
    }
    if (!G_DebugIsNumber(argv[2]) || argv[2][0] == '-') {
        G_CheatPrintf(clent, "WC3: quest index must be a non-negative integer or 'all'");
        return;
    }
    index = (uint32_t)strtoul(argv[2], NULL, 10);
    quest_t *quest = G_QuestByOrdinal(index);
    if (!quest) {
        G_CheatPrintf(clent, "WC3: quest %u does not exist", (unsigned)index);
        return;
    }
    G_CheatCompleteQuest(quest);
    G_CheatPrintf(clent, "WC3: completed quest %u and its objectives", (unsigned)index);
}

CLIENTCOMMAND(Quest) {
    uint32_t index;

    if (argc < 2 || !argv[1] || !*argv[1]) return;
    if (!strcasecmp(argv[1], "list")) {
        if (!G_CheatsEnabled()) {
            G_CheatPrintf(clent, "WC3: cheats are disabled; set sv_cheats 1");
            return;
        }
        G_CheatListQuests(clent);
        return;
    }
    if (!strcasecmp(argv[1], "complete")) {
        if (!G_CheatsEnabled()) {
            G_CheatPrintf(clent, "WC3: cheats are disabled; set sv_cheats 1");
            return;
        }
        G_CheatCompleteQuestCommand(clent, argc, argv);
        return;
    }
    if (!G_DebugIsNumber(argv[1]) || argv[1][0] == '-') return;
    index = (uint32_t)strtoul(argv[1], NULL, 10);
    quest_t *quest = G_QuestByOrdinal(index);
    if (quest) UI_ShowQuest(clent, quest);
}

static bool G_TriggerFunctionMatches(cstring_t filter, struct jass_function const *func) {
    cstring_t name = jass_functionname(func);
    return !filter || !*filter || (name && strstr(name, filter));
}

static bool G_TriggerMatches(cstring_t filter, trigger_t *trigger) {
    if (!filter || !*filter) return true;
    FOR_EACH_LIST(gTriggerCondition_t, condition, trigger->conditions) {
        if (G_TriggerFunctionMatches(filter, condition->expr)) return true;
    }
    FOR_EACH_LIST(gTriggerAction_t, action, trigger->actions) {
        if (G_TriggerFunctionMatches(filter, action->func)) return true;
    }
    return false;
}

static void G_CheatPrintTriggerFunctions(edict_t *clent, trigger_t *trigger) {
    FOR_EACH_LIST(gTriggerCondition_t, condition, trigger->conditions) {
        cstring_t name = jass_functionname(condition->expr);
        G_CheatPrintf(clent, "    condition: %s", name ? name : "(anonymous)");
    }
    FOR_EACH_LIST(gTriggerAction_t, action, trigger->actions) {
        cstring_t name = jass_functionname(action->func);
        G_CheatPrintf(clent, "    action:    %s", name ? name : "(anonymous)");
    }
}

static void G_CheatListTriggers(edict_t *clent, cstring_t filter) {
    uint32_t shown = 0;

    if (!level.vm) {
        G_CheatPrintf(clent, "WC3: no active JASS VM");
        return;
    }
    FOR_LOOP(i, level.num_triggers) {
        trigger_t *trigger = &level.triggers[i];
        if (!G_TriggerMatches(filter, trigger)) continue;
        G_CheatPrintf(clent, "WC3: trigger %u %s",
                (unsigned)i, trigger->disabled ? "disabled" : "enabled");
        G_CheatPrintTriggerFunctions(clent, trigger);
        shown++;
    }
    if (!shown) {
        G_CheatPrintf(clent, "WC3: no triggers%s%s%s",
                filter && *filter ? " matching '" : " are allocated",
                filter && *filter ? filter : "",
                filter && *filter ? "'" : "");
    }
}

static bool G_CheatFireTrigger(edict_t *clent, uint32_t index, bool use_selected, cstring_t label) {
    edict_t *unit = NULL;

    if (!level.vm) {
        G_CheatPrintf(clent, "WC3: no active JASS VM");
        return false;
    }
    if (index >= level.num_triggers) {
        G_CheatPrintf(clent, "WC3: trigger %u does not exist", (unsigned)index);
        return false;
    }
    if (use_selected) {
        unit = clent && clent->client ? G_GetMainSelectedUnit(clent->client) : NULL;
        if (!unit) {
            G_CheatPrintf(clent, "WC3: %s %u selected requires a selected unit",
                    label ? label : "trigger fire", (unsigned)index);
            return false;
        }
    }

    G_CheatPrintf(clent, "WC3: %s trigger %u directly%s",
            label ? label : "firing",
            (unsigned)index,
            unit ? " with selected-unit event context" : "");
    /* This is deliberately TriggerExecute-style debug behavior: execute the
     * authored actions even if the trigger is disabled and without evaluating
     * its conditions. Campaign/cinematic debug commands need to reach authored
     * actions that may not yet be armed by normal map progression. */
    jass_executetrigger(level.vm, &level.triggers[index], unit);
    return true;
}

CLIENTCOMMAND(Trigger) {
    uint32_t index;
    bool use_selected = false;

    if (!G_CheatsEnabled()) {
        G_CheatPrintf(clent, "WC3: cheats are disabled; set sv_cheats 1");
        return;
    }
    if (argc < 2) {
        G_CheatPrintf(clent, "WC3: usage: trigger list [filter] | trigger fire <index> [selected]");
        return;
    }
    if (!strcasecmp(argv[1], "list")) {
        G_CheatListTriggers(clent, argc >= 3 ? argv[2] : NULL);
        return;
    }
    if (strcasecmp(argv[1], "fire")) {
        G_CheatPrintf(clent, "WC3: usage: trigger list [filter] | trigger fire <index> [selected]");
        return;
    }
    if (argc < 3 || !G_DebugIsNumber(argv[2]) || argv[2][0] == '-') {
        G_CheatPrintf(clent, "WC3: trigger fire requires a non-negative trigger index");
        return;
    }
    if (argc >= 4) {
        if (strcasecmp(argv[3], "selected")) {
            G_CheatPrintf(clent, "WC3: optional trigger context must be 'selected'");
            return;
        }
        use_selected = true;
    }
    index = (uint32_t)strtoul(argv[2], NULL, 10);
    G_CheatFireTrigger(clent, index, use_selected, "firing");
}

static bool G_StringContainsNoCase(cstring_t text, cstring_t needle) {
    size_t needle_len;

    if (!text || !needle || !*needle) return false;
    needle_len = strlen(needle);
    while (*text) {
        if (!strncasecmp(text, needle, needle_len)) return true;
        text++;
    }
    return false;
}

static bool G_FunctionNameContainsAny(cstring_t name, cstring_t const words[], uint32_t count) {
    if (!name) return false;
    FOR_LOOP(i, count) {
        if (G_StringContainsNoCase(name, words[i])) return true;
    }
    return false;
}

static bool G_CinematicFunctionName(cstring_t name) {
    static cstring_t const markers[] = {
        "cinematic", "cutscene", "intro", "outro", "ending", "interlude"
    };
    static cstring_t const helpers[] = {
        "skip", "time_stop", "timestop", "cheat"
    };

    if (!name || G_FunctionNameContainsAny(name, helpers, sizeof(helpers) / sizeof(helpers[0]))) {
        return false;
    }
    return G_FunctionNameContainsAny(name, markers, sizeof(markers) / sizeof(markers[0]));
}

static bool G_TriggerLooksCinematic(trigger_t *trigger) {
    /* Classify by action names. Generated condition/helper names frequently
     * inherit words such as Intro without actually starting a cutscene. */
    FOR_EACH_LIST(gTriggerAction_t, action, trigger->actions) {
        if (G_CinematicFunctionName(jass_functionname(action->func))) return true;
    }
    return false;
}

static void G_CheatListCinematics(edict_t *clent, cstring_t filter) {
    uint32_t shown = 0;

    if (!level.vm) {
        G_CheatPrintf(clent, "WC3: no active JASS VM");
        return;
    }
    FOR_LOOP(i, level.num_triggers) {
        trigger_t *trigger = &level.triggers[i];
        if (!G_TriggerLooksCinematic(trigger)) continue;
        if (filter && *filter && !G_TriggerMatches(filter, trigger)) continue;
        G_CheatPrintf(clent, "WC3: cinematic candidate trigger %u %s",
                (unsigned)i, trigger->disabled ? "disabled" : "enabled");
        G_CheatPrintTriggerFunctions(clent, trigger);
        shown++;
    }
    if (!shown) {
        G_CheatPrintf(clent,
                "WC3: no cinematic trigger candidates%s%s%s; use 'trigger list [filter]' to inspect all map triggers",
                filter && *filter ? " matching '" : "",
                filter && *filter ? filter : "",
                filter && *filter ? "'" : "");
    }
}

static bool G_ObjectiveFunctionName(cstring_t name) {
    static cstring_t const rejects[] = {
        "cheat", "defeat", "skip", "cinematic", "cutscene", "intro",
        "outro", "ending", "interlude", "time_stop", "timestop"
    };
    bool questish;
    bool completion;

    if (!name || G_FunctionNameContainsAny(name, rejects, sizeof(rejects) / sizeof(rejects[0]))) {
        return false;
    }
    if (G_StringContainsNoCase(name, "victory")) return true;

    questish = G_StringContainsNoCase(name, "quest") || G_StringContainsNoCase(name, "objective");
    completion = G_StringContainsNoCase(name, "complete") ||
                 G_StringContainsNoCase(name, "finish") ||
                 G_StringContainsNoCase(name, "done");
    return questish && completion;
}

static bool G_TriggerLooksObjective(trigger_t *trigger) {
    FOR_EACH_LIST(gTriggerAction_t, action, trigger->actions) {
        if (G_ObjectiveFunctionName(jass_functionname(action->func))) return true;
    }
    return false;
}

static void G_CheatListObjectives(edict_t *clent, cstring_t filter) {
    uint32_t shown = 0;

    if (!level.vm) {
        G_CheatPrintf(clent, "WC3: no active JASS VM");
        return;
    }
    FOR_LOOP(i, level.num_triggers) {
        trigger_t *trigger = &level.triggers[i];
        if (!G_TriggerLooksObjective(trigger)) continue;
        if (filter && *filter && !G_TriggerMatches(filter, trigger)) continue;
        G_CheatPrintf(clent, "WC3: objective completion candidate trigger %u %s",
                (unsigned)i, trigger->disabled ? "disabled" : "enabled");
        G_CheatPrintTriggerFunctions(clent, trigger);
        shown++;
    }
    if (!shown) {
        G_CheatPrintf(clent,
                "WC3: no objective completion trigger candidates%s%s%s; use 'trigger list [filter]' to inspect all map triggers",
                filter && *filter ? " matching '" : "",
                filter && *filter ? filter : "",
                filter && *filter ? "'" : "");
    }
}

CLIENTCOMMAND(Objective) {
    uint32_t index;
    bool use_selected = false;

    if (!G_CheatsEnabled()) {
        G_CheatPrintf(clent, "WC3: cheats are disabled; set sv_cheats 1");
        return;
    }
    if (argc < 2) {
        G_CheatPrintf(clent, "WC3: usage: objective list [filter] | objective complete <trigger-index> [selected]");
        return;
    }
    if (!strcasecmp(argv[1], "list")) {
        G_CheatListObjectives(clent, argc >= 3 ? argv[2] : NULL);
        return;
    }
    if (strcasecmp(argv[1], "complete")) {
        G_CheatPrintf(clent, "WC3: usage: objective list [filter] | objective complete <trigger-index> [selected]");
        return;
    }
    if (argc < 3 || !G_DebugIsNumber(argv[2]) || argv[2][0] == '-') {
        G_CheatPrintf(clent, "WC3: objective complete requires a non-negative trigger index");
        return;
    }
    if (argc >= 4) {
        if (strcasecmp(argv[3], "selected")) {
            G_CheatPrintf(clent, "WC3: optional objective context must be 'selected'");
            return;
        }
        use_selected = true;
    }
    index = (uint32_t)strtoul(argv[2], NULL, 10);
    G_CheatFireTrigger(clent, index, use_selected, "completing objective via");
}

/* Short alias for the common campaign progression action:
 *   objc <trigger-index> [selected]
 * is exactly `objective complete <trigger-index> [selected]`. */
CLIENTCOMMAND(Objc) {
    cstring_t objective_argv[4] = { "objective", "complete", NULL, NULL };
    uint32_t objective_argc = MIN(argc + 1, (uint32_t)4);

    if (argc >= 2) objective_argv[2] = argv[1];
    if (argc >= 3) objective_argv[3] = argv[2];
    CMD_Objective(clent, objective_argc, objective_argv);
}

CLIENTCOMMAND(Cinematic) {
    uint32_t index;
    bool use_selected = false;

    if (!G_CheatsEnabled()) {
        G_CheatPrintf(clent, "WC3: cheats are disabled; set sv_cheats 1");
        return;
    }
    if (argc < 2) {
        G_CheatPrintf(clent,
                "WC3: usage: cinematic list [filter] | cinematic play <trigger-index> [selected] | cinematic stop");
        return;
    }
    if (!strcasecmp(argv[1], "list")) {
        G_CheatListCinematics(clent, argc >= 3 ? argv[2] : NULL);
        return;
    }
    if (!strcasecmp(argv[1], "stop")) {
        /* Match Escape instead of forcing presentation state back to gameplay.
         * The map-authored EVENT_PLAYER_END_CINEMATIC handler owns skip flags,
         * camera/unit cleanup, control restoration, and coroutine termination. */
        G_PublishEndCinematicForHumans(clent, false);
        G_CheatPrintf(clent, "WC3: published end-cinematic event for human players");
        return;
    }
    if (strcasecmp(argv[1], "play")) {
        G_CheatPrintf(clent,
                "WC3: usage: cinematic list [filter] | cinematic play <trigger-index> [selected] | cinematic stop");
        return;
    }
    if (argc < 3 || !G_DebugIsNumber(argv[2]) || argv[2][0] == '-') {
        G_CheatPrintf(clent, "WC3: cinematic play requires a non-negative trigger index");
        return;
    }
    if (argc >= 4) {
        if (strcasecmp(argv[3], "selected")) {
            G_CheatPrintf(clent, "WC3: optional cinematic context must be 'selected'");
            return;
        }
        use_selected = true;
    }
    index = (uint32_t)strtoul(argv[2], NULL, 10);
    G_CheatFireTrigger(clent, index, use_selected, "playing cinematic candidate");
}

CLIENTCOMMAND(Jass) {
    if (!G_CheatsEnabled()) {
        G_CheatPrintf(clent, "WC3: cheats are disabled; set sv_cheats 1");
        return;
    }
    if (!level.vm) {
        G_CheatPrintf(clent, "WC3: no active JASS VM");
        return;
    }
    if (argc != 2 || !argv[1] || !*argv[1]) {
        G_CheatPrintf(clent, "WC3: usage: jass <zero-argument-function-name>");
        return;
    }
    G_CheatPrintf(clent, "WC3: starting JASS function %s as a coroutine", argv[1]);
    jass_callbyname(level.vm, argv[1], true);
}

static bool G_DebugIsNumber(cstring_t text) {
    if (!text || !*text) {
        return false;
    }
    if (*text == '-' || *text == '+') {
        text++;
    }
    if (!*text) {
        return false;
    }
    while (*text) {
        if (!isdigit((unsigned char)*text)) {
            return false;
        }
        text++;
    }
    return true;
}

static edict_t *G_PortraitCameraUnit(edict_t *clent, uint32_t argc, cstring_t argv[]) {
    uint32_t number;
    edict_t *target;
    if (!clent || !clent->client || argc < 2 || !G_DebugIsNumber(argv[1])) return NULL;
    number = (uint32_t)atoi(argv[1]);
    if (number >= globals.num_edicts) return NULL;
    target = &globals.edicts[number];
    if (!target->inuse || G_GetMainSelectedUnit(clent->client) != target || !G_IsEntitySelected(clent->client, target)) return NULL;
    return target;
}

static void CMD_PortraitCameraDown(edict_t *clent, uint32_t argc, cstring_t argv[]) {
    edict_t *target = G_PortraitCameraUnit(clent, argc, argv);
    if (!target || clent->client->no_control || clent->client->camera.target_controller) return;
    G_ClientSetCameraPosition(clent, &target->s.origin2);
    clent->client->camera.target_controller = target;
    clent->client->camera.target_offset = (vec2_t){ 0, 0 };
    clent->client->camera.target_mode = CAMERA_TARGET_SELECTION;
}

/* Gamepad shortcuts are server commands, not client-side selection/order hacks.
 * This keeps shared-control, visibility, and rally permissions authoritative. */
CLIENTCOMMAND(GamepadRally) {
    gameClient_t *client = clent ? clent->client : NULL;
    vec2_t destination;
    bool issued = false;
    if (!client || argc != 3 || !G_DebugIsNumber(argv[1]) || !G_DebugIsNumber(argv[2]) ||
        client->no_control) return;
    destination = (vec2_t){ (float)atoi(argv[1]), (float)atoi(argv[2]) };
    destination = G_ClampCameraPosition(client, &destination);
    FOR_LOOP(i, globals.num_edicts) {
        edict_t *producer = &globals.edicts[i];
        if (!producer->inuse || !G_UnitCanControl(client, producer) ||
            !G_UnitHasRally(producer) || !G_UnitIsStructure(producer)) continue;
        if (G_IssueUnitPointOrder(producer, "setrally", &destination, false, client->ps.number, 0.0f))
            issued = true;
    }
    if (issued) {
        G_SendPointConfirmation(clent, &destination, false);
        G_PlayUISoundForPlayer(clent, "RallyPointPlace");
    }
}

/* TownHall is authored as UnitData.buffType across all WC3 races. Follow its
 * upgrade chain rather than assuming Human rawcodes or a fixed three-tier set. */
static bool gamepad_is_town_hall(uint32_t code) {
    UnitData_t const *data = G_UnitData(code);
    return data && data->id == code && data->buffType &&
        !strcasecmp(data->buffType, "townhall");
}

static uint32_t gamepad_town_hall_remaining(uint32_t code, uint32_t depth) {
    uint32_t remaining = 0;
    cstring_t upgrades;
    UnitProfile_t const *profile = code ? G_UnitProfile(code) : NULL;
    if (!profile || depth >= 8 || !(upgrades = profile->upgrade) || !*upgrades) return 0;
    PARSE_LIST(upgrades, token, parse_segment) {
        uint32_t next = FS_SLKKey(token);
        if (gamepad_is_town_hall(next))
            remaining = MAX(remaining, 1u + gamepad_town_hall_remaining(next, depth + 1));
    }
    return remaining;
}

typedef struct {
    edict_t *unit;
    uint32_t tier_remaining;
} gamepadHall_t;

/* Higher town halls first, then longest-lived. The tie breaker is the entity
 * number so two halls created in one tick cycle deterministically. */
static bool gamepad_hall_before(gamepadHall_t a, gamepadHall_t b) {
    if (a.tier_remaining != b.tier_remaining) return a.tier_remaining < b.tier_remaining;
    if (a.unit->spawn_time != b.unit->spawn_time) return a.unit->spawn_time < b.unit->spawn_time;
    return a.unit->s.number < b.unit->s.number;
}

static uint32_t gamepad_hall_cycle[MAX_CLIENTS];
CLIENTCOMMAND(GamepadBase) {
    gameClient_t *client = clent ? clent->client : NULL;
    gamepadHall_t halls[64];
    size_t const hall_capacity = sizeof(halls) / sizeof(halls[0]);
    uint32_t count = 0;
    uint32_t index;
    (void)argc; (void)argv;
    if (!client || client->no_control) return;
    FOR_LOOP(i, globals.num_edicts) {
        edict_t *ent = &globals.edicts[i];
        if (!ent->inuse || !G_UnitCanControl(client, ent) ||
            !G_UnitIsStructure(ent) || !gamepad_is_town_hall(ent->class_id) ||
            M_IsDead(ent) || count >= hall_capacity) continue;
        gamepadHall_t item = { ent, gamepad_town_hall_remaining(ent->class_id, 0) };
        uint32_t pos = count++;
        while (pos && gamepad_hall_before(item, halls[pos - 1])) {
            halls[pos] = halls[pos - 1];
            pos--;
        }
        halls[pos] = item;
    }
    if (!count) return;
    index = client->ps.number % MAX_CLIENTS;
    uint32_t slot = gamepad_hall_cycle[index]++ % count;
    G_ClientSetCameraPosition(clent, &halls[slot].unit->s.origin2);
}

/* Active combat groups are clustered by proximity and visited in stable
 * entity order. No full-world per-frame scanning is required. */
static uint32_t gamepad_army_cycle[MAX_CLIENTS];
CLIENTCOMMAND(GamepadArmy) {
    gameClient_t *client = clent ? clent->client : NULL;
    enum { MAX_GROUPS = 32 };
    struct { vec2_t center; uint32_t count; } groups[MAX_GROUPS] = {0};
    uint32_t count = 0, index;
    (void)argc; (void)argv;
    if (!client || client->no_control) return;
    FOR_LOOP(i, globals.num_edicts) {
        edict_t *ent = &globals.edicts[i];
        uint32_t group;
        if (!ent->inuse || !G_UnitCanControl(client, ent) || M_IsDead(ent) ||
            G_UnitIsStructure(ent) || !ent->unit_state ||
            !ent->unit_state->attack_target_spawn_time) continue;
        for (group = 0; group < count; ++group) {
            float dx = groups[group].center.x - ent->s.origin2.x;
            float dy = groups[group].center.y - ent->s.origin2.y;
            if (dx * dx + dy * dy <= 650.0f * 650.0f) break;
        }
        if (group == count) {
            if (count >= MAX_GROUPS) continue;
            groups[count++].center = ent->s.origin2;
        } else {
            uint32_t n = groups[group].count;
            groups[group].center.x = (groups[group].center.x * n + ent->s.origin2.x) / (n + 1);
            groups[group].center.y = (groups[group].center.y * n + ent->s.origin2.y) / (n + 1);
        }
        groups[group].count++;
    }
    if (!count) return;
    index = client->ps.number % MAX_CLIENTS;
    G_ClientSetCameraPosition(clent, &groups[gamepad_army_cycle[index]++ % count].center);
}

static void CMD_QuickCamera(edict_t *clent, uint32_t argc, cstring_t argv[]) {
    (void)argc;
    (void)argv;
    gameClient_t *client = clent ? clent->client : NULL;
    if (!client) return;
    uint32_t const start = (uint32_t)client->ps.start_location;
    if (client->camera.quick_position_set)
        G_ClientSetCameraPosition(clent, &client->camera.quick_position);
    else if (client->mapplayer && level.mapinfo && start < MAX_PLAYERS)
        G_ClientSetCameraPosition(clent, &level.mapinfo->players[start].startingPosition);
}

static void CMD_PortraitCameraUp(edict_t *clent, uint32_t argc, cstring_t argv[]) {
    uint32_t number;
    if (!clent || !clent->client || argc < 2 || !G_DebugIsNumber(argv[1])) return;
    number = (uint32_t)atoi(argv[1]);
    if (number >= globals.num_edicts || clent->client->camera.target_controller != &globals.edicts[number]) return;
    G_ClearCameraTarget(clent->client, "CMD_PortraitCameraUp");
}

/* Camera diagnostics use one command family so the in-game console stays
 * compact: `camera move <x> <y>` and `camera selected`.  The client owns
 * `camera edge <0|1>` because edge scrolling is local input state. */
CLIENTCOMMAND(Camera) {
    gameClient_t *client = clent ? clent->client : NULL;

    if (!client || argc < 2) {
        fprintf(stderr, "usage: camera <move <x> <y>|selected|key <dir> <1|0>>\n");
        return;
    }
    if (!strcasecmp(argv[1], "key")) {
        G_CameraKeyCommand(clent, argc, argv);
        return;
    }
    if (!strcasecmp(argv[1], "move")) {
        vec2_t point;
        if (argc != 4 || !G_DebugIsNumber(argv[2]) || !G_DebugIsNumber(argv[3])) {
            fprintf(stderr, "usage: camera move <x> <y>\n");
            return;
        }
        point = (vec2_t){ (float)atoi(argv[2]), (float)atoi(argv[3]) };
        G_ClientSetCameraPosition(clent, &point);
        return;
    }
    if (!strcasecmp(argv[1], "selected")) {
        edict_t *target;
        if (argc != 2 || client->no_control || !(target = G_GetMainSelectedUnit(client))) {
            return;
        }
        G_ClientSetCameraPosition(clent, &target->s.origin2);
        client->camera.target_controller = target;
        client->camera.target_offset = (vec2_t){ 0, 0 };
        client->camera.target_mode = CAMERA_TARGET_SELECTION;
        return;
    }
    fprintf(stderr, "usage: camera <move <x> <y>|selected|key <dir> <1|0>>\n");
}

/* Remove nearby non-building enemy units around the selected friendly unit so
 * deterministic movement tests are not changed by campaign combat/crowding. */
CLIENTCOMMAND(EnemiesClear) {
    gameClient_t *client = clent ? clent->client : NULL;
    edict_t *center;
    vec2_t origin;
    float radius = WC3_ENEMIES_CLEAR_RADIUS;
    float radius_sq;
    uint32_t removed = 0;

    if (!G_CheatsEnabled()) {
        G_CheatPrintf(clent, "WC3: cheats are disabled; set sv_cheats 1");
        return;
    }
    if (argc > 2 || (argc == 2 && (!G_DebugIsNumber(argv[1]) || argv[1][0] == '-'))) {
        G_CheatPrintf(clent, "WC3: usage: enemiesclear [radius]");
        return;
    }
    if (argc == 2) radius = (float)atof(argv[1]);
    if (radius <= 0.0f) {
        G_CheatPrintf(clent, "WC3: enemiesclear radius must be positive");
        return;
    }
    center = client ? G_GetMainSelectedUnit(client) : NULL;
    if (!center || !G_UnitCanControl(client, center)) {
        G_CheatPrintf(clent, "WC3: enemiesclear requires a selected friendly unit");
        return;
    }

    origin = center->s.origin2;
    radius_sq = radius * radius;
    FOR_LOOP(i, globals.num_edicts) {
        edict_t *ent = &globals.edicts[i];
        float dx, dy;

        if (!ent->inuse || ent == center || !(ent->svflags & SVF_MONSTER) || !ent->data.UnitData ||
            G_UnitIsStructure(ent) ||
            G_SelectionRelation(client->ps.number, ent) != SELECT_RELATION_ENEMY)
            continue;
        dx = ent->s.origin2.x - origin.x;
        dy = ent->s.origin2.y - origin.y;
        if (dx * dx + dy * dy > radius_sq) continue;
        G_FreeEdict(ent);
        removed++;
    }
    G_CheatPrintf(clent, "WC3: enemiesclear removed %u enemy unit%s around selected unit %u within %.0f",
                  (unsigned)removed, removed == 1 ? "" : "s",
                  (unsigned)(center - globals.edicts), radius);
}

CLIENTCOMMAND(DebugSpawn) {
    gameClient_t *client = clent->client;
    uint32_t class_id;
    vec2_t location;
    edict_t *spawned;
    uint32_t first_ability = 2;

    if (!G_CheatsEnabled()) {
        G_CheatPrintf(clent, "WC3: cheats are disabled; set sv_cheats 1");
        return;
    }
    if (argc < 2 || strlen(argv[1]) < 4) {
        G_CheatPrintf(clent, "WC3: usage: debugspawn <rawcode> [x y] [ability ...]");
        return;
    }

    class_id = *((uint32_t const *)argv[1]);
    location = (vec2_t){ client->ps.vieworigin.x, client->ps.vieworigin.y };
    if (argc >= 4 && G_DebugIsNumber(argv[2]) && G_DebugIsNumber(argv[3])) {
        location.x = atoi(argv[2]);
        location.y = atoi(argv[3]);
        first_ability = 4;
    } else {
        edict_t *selected = G_GetMainSelectedUnit(client);
        if (selected) {
            location = selected->s.origin2;
            location.x += selected->collision + 96.0f;
        }
    }

    spawned = SP_SpawnAtLocation(class_id, client->ps.number, &location);
    if (!spawned) {
        G_CheatPrintf(clent, "WC3: could not spawn unit %.4s", argv[1]);
        return;
    }
    G_ActivateUnitFood(spawned);

    for (uint32_t i = first_ability; i < argc; i++) {
        if (strlen(argv[i]) >= 4) {
            unit_learnability(spawned, *((uint32_t const *)argv[i]));
        }
    }

    FOR_SELECTED_UNITS(client, ent) {
        G_DeselectEntity(client, ent);
    }
    G_SelectEntity(client, spawned);
    Get_Portrait_f(clent);
    Get_Commands_f(clent);
    G_CheatPrintf(clent, "WC3: spawned unit %.4s (entity %u) for player %u at (%.0f, %.0f)",
                  argv[1], spawned->s.number, client->ps.number, location.x, location.y);
}

typedef struct {
    cstring_t name;
    void (*func)(edict_t *ent, uint32_t argc, cstring_t argv[]);
} clientCommand_t;

static void CMD_MusicFinished(edict_t *ent, uint32_t argc, cstring_t argv[]) {
    uint32_t session_id;
    wc3MusicSource_t source;

    if (!ent || !ent->client || argc < 2) return;
    session_id = (uint32_t)strtoul(argv[1], NULL, 10);
    if (!G_MusicAcceptFinished(ent->client, session_id)) return;
    source = ent->client->music.current_source;
    if (source == WC3_MUSIC_SOURCE_MAP) G_MusicMapTransitionFinished(ent->client);
    else if (source == WC3_MUSIC_SOURCE_EXPLICIT) G_MusicExplicitFinished(ent->client);
    else if (source == WC3_MUSIC_SOURCE_THEMATIC) G_MusicThematicFinished(ent->client);
}

static void CMD_MusicSelected(edict_t *ent, uint32_t argc, cstring_t argv[]) {
    uint32_t session_id, played_mask;
    int32_t index, position_ms;

    if (!ent || !ent->client || argc < 5) return;
    session_id = (uint32_t)strtoul(argv[1], NULL, 10);
    index = (int32_t)strtol(argv[2], NULL, 10);
    position_ms = (int32_t)strtol(argv[3], NULL, 10);
    played_mask = (uint32_t)strtoul(argv[4], NULL, 10);
    G_MusicTrackSelected(ent->client, session_id, index, position_ms, played_mask);
}

static void CMD_MusicSnapshot(edict_t *ent, uint32_t argc, cstring_t argv[]) {
    uint32_t thematic_session_id, restore_session_id, played_mask;
    int32_t index, position_ms;

    if (!ent || !ent->client || argc < 6) return;
    thematic_session_id = (uint32_t)strtoul(argv[1], NULL, 10);
    restore_session_id = (uint32_t)strtoul(argv[2], NULL, 10);
    index = (int32_t)strtol(argv[3], NULL, 10);
    position_ms = (int32_t)strtol(argv[4], NULL, 10);
    played_mask = (uint32_t)strtoul(argv[5], NULL, 10);
    G_MusicThematicSnapshot(ent->client, thematic_session_id, restore_session_id,
                            index, position_ms, played_mask);
}

/* Modern full-width HUD toggle reported by the client (docs/architecture/ui-canvas.md).
 * Runtime-only in hud_t so the serialized gameClient_t and save version remain unchanged. */
static void CMD_UIHud(edict_t *ent, uint32_t argc, cstring_t argv[]) {
    char *end = NULL;
    long value = argc > 1 && argv[1][0] ? strtol(argv[1], &end, 10) : -1;
    if ((value != 0 && value != 1) || (end && *end)) {
        fprintf(stderr, "ui_hud: rejected mode \"%s\"\n", argc > 1 ? argv[1] : "");
        return;
    }
    if (UI_SetClientModernHud(ent->client, value != 0)) {
        ent->client->resourcebar.gold = -1;
        ent->client->commands_dirty = true;
        ent->client->presentation_dirty = true;
        ent->client->infopanel.entity = UINT32_MAX;
        ent->client->infopanel.count = -2;
        /* The multiboard and leaderboard follow the resource bar to the 4:3 HUD's edge or the screen's. */
        level.multiboard_dirty_clients |= 1u << (uint32_t)(ent->client - game.clients);
        level.leaderboard_dirty_clients |= 1u << (uint32_t)(ent->client - game.clients);
        if (ent->client->connected) G_RefreshInventoryLayer(ent);
    }
}

/* MultiboardMinimizeButton's click folds the board the clicker sees to its title strip, or unfolds it, for that player
 * only (the button is local UI); the state is the one MultiboardMinimize sets. With no map board it folds Team
 * Resources. */
static void CMD_MultiboardMinimize(edict_t *ent, uint32_t argc, cstring_t argv[]) {
    uint32_t client_index, bit;
    multiboard_t *board;
    (void)argc;
    (void)argv;
    if (!ent || !ent->client || !game.clients) return;
    client_index = (uint32_t)(ent->client - game.clients);
    if (client_index >= (uint32_t)game.max_clients || client_index >= MAX_CLIENTS ||
        G_IsMultiboardSuppressed(&ent->client->ps)) return;
    bit = 1u << client_index;
    if ((board = G_VisibleMultiboard(client_index))) {
        G_SetMultiboardMinimized(board, &ent->client->ps, !G_IsMultiboardMinimized(board, &ent->client->ps));
        return;
    }
    level.team_resources_collapsed_clients ^= bit;
    level.multiboard_dirty_clients |= bit;
}

/* The client sends opaque generation-tagged IDs; G_JassDialogClick validates slot, generation and ownership. */
static void CMD_JassDialogChoice(edict_t *ent, uint32_t argc, cstring_t argv[]) {
    char *end_dialog, *end_button;
    unsigned long dialog, button;
    if (!ent || !ent->client || argc != 3) return;
    dialog = strtoul(argv[1], &end_dialog, 10);
    button = strtoul(argv[2], &end_button, 10);
    if (!argv[1][0] || *end_dialog || !argv[2][0] || *end_button ||
        dialog > UINT32_MAX || button > UINT32_MAX) return;
    G_JassDialogClick(ent, (uint32_t)dialog, (uint32_t)button);
}

/* say (Enter, the client's messagemode) chats to the player's target, say_all (Shift+Enter, messagemode2) to everyone. */
static void G_SayCommand(edict_t *ent, uint32_t argc, cstring_t argv[], bool all) {
    char text[256] = "";
    for (uint32_t i = 1; i < argc; i++) {
        if (i > 1) strlcat(text, " ", sizeof(text));
        strlcat(text, argv[i], sizeof(text));
    }
    G_PlayerChat(ent, text, all);
}
static void CMD_Say(edict_t *ent, uint32_t argc, cstring_t argv[]) { G_SayCommand(ent, argc, argv, false); }
static void CMD_SayAll(edict_t *ent, uint32_t argc, cstring_t argv[]) { G_SayCommand(ent, argc, argv, true); }

clientCommand_t clientCommands[] = {
    { "say", CMD_Say },
    { "say_all", CMD_SayAll },
    { "chatto", G_ChatToCommand },
    { "tournament", G_TournamentCommand },
    { "give", CMD_Give },
    { "god", CMD_God },
    { "kill", CMD_Kill },
    { "unit", CMD_Unit },
    { "hero", CMD_Hero },
    { "win", CMD_Win },
    { "lose", CMD_Lose },
    { "day", CMD_Day },
    { "night", CMD_Night },
    { "instant", CMD_Instant },
    { "warpten", CMD_InstantBuild },
    { "button", CMD_Button },
    { "key", CMD_ScriptKey },
    { "mouse", CMD_ScriptMouse },
    { "mousebutton", CMD_ScriptMouseButton },
    { "frame_click", CMD_FrameClick },
    { "frame_hover", CMD_FrameHover },
    { "frame_value", CMD_FrameValue },
    { "frame_text", CMD_FrameText },
    { "frame_enter", CMD_FrameEnter },
    { "frame_focus", CMD_FrameFocus },
    { "frame_mouse", CMD_FrameMouse },
    { "repeatlastspell", CMD_RepeatLastSpell },
    { "autocast", CMD_Autocast },
    { "research", CMD_Research },
    { "upgrade", CMD_Upgrade },
    { "inventory", CMD_Inventory },
    { "itemdrag", CMD_ItemDrag },
    { "talent", CMD_Talent },
    { "cargounload", CMD_CargoUnload },
    { "dropitem", CMD_DropItem },
    { "select", CMD_Select },
    { "focus", CMD_Focus },
    { "cyclesubgroup", CMD_CycleSubgroup },
    { "cyclesubgroupback", CMD_CycleSubgroupBack },
    { "+portraitcamera", CMD_PortraitCameraDown },
    { "-portraitcamera", CMD_PortraitCameraUp },
    { "quickcamera", CMD_QuickCamera },
    { "gamepadrally", CMD_GamepadRally },
    { "gamepadbase", CMD_GamepadBase },
    { "gamepadarmy", CMD_GamepadArmy },
    { "herobutton", CMD_HeroButton },
    { "herokey", CMD_HeroKey },
    { "idleworker", CMD_IdleWorker },
    { "point", CMD_Point },
    { "quickcast", CMD_QuickCast },
    { "-quickcast", CMD_QuickCastRelease },
    { "orderqueuerelease", CMD_OrderQueueRelease },
    { "smart", CMD_Smart },
    { "smartpoint", CMD_SmartPoint },
    { "cancel", CMD_Cancel },
    { "canceltrain", CMD_CancelTrain },
    { "quests", CMD_Quests },
    { "quest", CMD_Quest },
    { "trigger", CMD_Trigger },
    { "objective", CMD_Objective },
    { "objc", CMD_Objc },
    { "cinematic", CMD_Cinematic },
    { "jass", CMD_Jass },
    { "units", CMD_Units },
    { "players", CMD_Players },
    { "status", CMD_Status },
    { "roster", CMD_Roster },
    { "fog", CMD_Fog },
    { "log", CMD_Log },
    { "hidegameresult", CMD_HideGameResult },
    { "music_finished", CMD_MusicFinished },
    { "music_selected", CMD_MusicSelected },
    { "music_snapshot", CMD_MusicSnapshot },
    { "gameresult_restart", CMD_GameResultRestart },
    { "gameresult_reduce_difficulty", CMD_GameResultReduceDifficulty },
    { "gameresult_load", CMD_GameResultLoad },
    { "gameresult_quit", CMD_GameResultQuit },
    { "scorescreen_continue", CMD_ScoreScreenContinue },
    { "scorescreen_tab", CMD_ScoreScreenTab },
    { "scorescreen_scroll", CMD_ScoreScreenScroll },
    { "scorescreen_sort", CMD_ScoreScreenSort },
    { "scorescreen_teams", CMD_ScoreScreenTeams },
    { "scorescreen_allycolors", CMD_ScoreScreenAllyColors },
    { "scorescreen_replay", CMD_ScoreScreenReplay },
    { "scorescreen_replay_save", CMD_ScoreScreenReplaySave },
    { "scorescreen_replay_delete", CMD_ScoreScreenReplayDelete },
    { "allycolors", CMD_MinimapAllyColors },
    { "creepcamps", CMD_MinimapCreepCamps },
    { "minimapterrain", CMD_MinimapTerrain },
    { "formation", CMD_Formation },
    { "jassdialog", CMD_JassDialogChoice },
    { "debugspawn", CMD_DebugSpawn },
    { "enemiesclear", CMD_EnemiesClear },
    { "eclear", CMD_EnemiesClear },
    { "sound_event", CMD_SoundEvent },
    { "camera", CMD_Camera },
    { "menu", CMD_Menu },
    { "wc3_menu_options", UI_GameMenuOptionsCommand },
    { "wc3_menu_options_gameplay", UI_GameMenuOptionsCommand },
    { "wc3_menu_options_interface", UI_GameMenuOptionsCommand },
    { "wc3_menu_options_controller", UI_GameMenuOptionsCommand },
    { "wc3_menu_options_multiplayer", UI_GameMenuOptionsCommand },
    { "wc3_menu_options_video", UI_GameMenuOptionsCommand },
    { "wc3_menu_options_quality", UI_GameMenuOptionsCommand },
    { "wc3_menu_options_sound", UI_GameMenuOptionsCommand },
    { MENU_CHEATS_COMMAND, UI_GameMenuCheatsCommand },
    { "wc3_game_speed", CMD_GameSpeed },
    { "menu_endgame", CMD_MenuEndGame },
    { "menu_restart", CMD_MenuRestart },
    { "menu_quit_game", CMD_MenuQuitGame },
    { "menu_confirm_exit", CMD_MenuConfirmExit },
    { "menu_help", CMD_MenuHelp },
    { "menu_tips", CMD_MenuTips },
    { UI_WINDOW_ESCAPE_COMMAND, CMD_WindowEscape },
    { "menu_save_game", CMD_MenuSaveGame },
    { "menu_load_game", CMD_MenuLoadGame },
    { "menu_save_named", CMD_MenuSaveNamed },
    { "menu_load_named", CMD_MenuLoadNamed },
    { "menu_delete_named", CMD_MenuDeleteNamed },
    { "menu_save_quick", CMD_MenuSaveQuick },
    { "menu_load_quick", CMD_MenuLoadQuick },
    { "resume", CMD_Resume },
    { "pause", CMD_Pause },
    { "menu_pause_game", CMD_MenuPauseGame },
    { "menu_resume_game", CMD_MenuResumeGame },
    { "ui_hud", CMD_UIHud },
    { "userinfo", G_UserinfoCommand },
    { "multiboard_minimize", CMD_MultiboardMinimize },
    { "allies", CMD_Allies },
    { "allies_toggle", CMD_AlliesToggle },
    { "allies_toggle_victory", CMD_AlliesToggleVictory },
    { "allies_trade", CMD_AlliesTrade },
    { "allies_accept", CMD_AlliesAccept },
    { "allies_cancel", CMD_AlliesCancel },
    { NULL }
};

static void G_DispatchClientCommand(edict_t *ent, uint32_t argc, cstring_t argv[]);

/* The client ends an order in "subgroup" when Ctrl is held and its Subgroup order modifier key option is on
 * (cl_subgroup_order), and before that in "formation" when Alt is held and its Formation toggle option is on
 * (cl_formation_toggle). The handlers never see the words: they see the narrowed selection through
 * FOR_CONTROLLABLE_SELECTED_UNITS and the flipped formation through G_OrderKeepsFormation, for this one command. */
void G_ClientCommand(edict_t *ent, uint32_t argc, cstring_t argv[]) {
    /* Chat commands carry arbitrary player text; never strip trailing "subgroup" or "formation" words (#2760). */
    bool const chat = argc > 0 && argv && argv[0] && (!strcmp(argv[0], "say") || !strcmp(argv[0], "say_all"));
    bool const narrow = !chat && argc > 1 && argv && argv[argc - 1] && !strcmp(argv[argc - 1], "subgroup");
    uint32_t const rest = narrow ? argc - 1 : argc;
    bool const flip = !chat && rest > 1 && argv[rest - 1] && !strcmp(argv[rest - 1], "formation");
    edict_t *main = narrow && ent && ent->client ? G_GetMainSelectedUnit(ent->client) : NULL;
    orderSubgroup_t const outer = order_subgroup; /* a command a command runs keeps the outer one's narrowing */
    gameClient_t const *outer_flip = G_SetFormationFlip(flip && ent ? ent->client : NULL);

    if (main) order_subgroup.client = ent->client, order_subgroup.class_id = main->class_id;
    G_DispatchClientCommand(ent, flip ? rest - 1 : rest, argv);
    order_subgroup = outer;
    G_SetFormationFlip(outer_flip);
}

static void G_DispatchClientCommand(edict_t *ent, uint32_t argc, cstring_t argv[]) {
    /* Completed single-player gameplay has no valid simulation commands.
     * Leave score-window interactions on the normal validated game-owned
     * dispatcher; never pass the command through the minimap signal overlay.
     * The read-only `status` stays: a scripted driver must see the score screen to pass it. */
    if (G_ScoreTransitionTerminal() &&
        (!argc || !argv || !argv[0] ||
         (strncmp(argv[0], "scorescreen_", strlen("scorescreen_")) && strcmp(argv[0], "status")))) return;
    /* A pause takes no order and no selection, as 1.29.2's took no click into the world (g_pause.c). */
    if (G_PauseRefuses(ent, argc, argv)) return;
    if (G_ControlRefuses(ent, argc, argv)) return;
    /* Victory/defeat buttons can execute synchronous Blizzard.j after the
     * server has already paused, with no further G_RunFrame to flush scores.
     * Remember the entry state: the authored callback may unpause itself. */
    bool const was_paused = level.script_paused || level.modal_paused;
    if (G_SignalCommand(ent, argc, argv)) {
        UI_UpdateCursorPresentation(ent->client);
        if (was_paused || level.script_paused || level.modal_paused)
            G_FlushPausedScoreTransition();
        return;
    }
    for (clientCommand_t const *cmd = clientCommands; cmd->name; cmd++) {
        if (!strcmp(cmd->name, argv[0])) {
            uint32_t const player = ent && ent->client ? ent->client->ps.number : MAX_PLAYERS;
            if (player < MAX_PLAYERS) G_TournamentAction(ent->client, cmd->name);
            cmd->func(ent, argc, argv);
            /* Load/leave commands may replace client storage; resolve the live
             * player again before publishing derived presentation. */
            gameClient_t *client = game.clients && player < MAX_PLAYERS ? G_GetPlayerClientByNumber(player) : NULL;
            if (client) UI_UpdateCursorPresentation(client);
            if (was_paused || level.script_paused || level.modal_paused)
                G_FlushPausedScoreTransition();
            G_PauseFlushMessages();
            return;
        }
    }
}

void G_ClientSetCameraPosition(edict_t *ent, vec2_t const *position) {
    vec2_t clamped;

    if (ent->client->no_control || G_CameraLocked(ent->client))
        return;
    clamped = G_ClampCameraPosition(ent->client, position);
    G_ClearCameraTarget(ent->client, "G_ClientSetCameraPosition");
    G_ClearCameraPan(ent->client);
    /* TODO: the player's own scroll ends SetCameraRotateMode's held turn as a scripted pan does (#414), else the turn
     * would keep the camera where it left it; 1.29.2 was not captured scrolling under a turn. */
    ent->client->camera.rotate.active = false;
    ent->client->camera.target_height = ent->client->ps.vieworigin.z;
    ent->client->camera.old_state = ent->client->camera.state;
    ent->client->camera.state.position = clamped;
    G_StartCameraClock(&ent->client->camera, G_Time(), 0);
}
