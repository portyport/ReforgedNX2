/* Events that run inside the native that makes the change: a script's threshold on a player state
 * (TriggerRegisterPlayerStateEvent) or on one of its variables (TriggerRegisterVariableEvent), and a changed alliance
 * setting (TriggerRegisterPlayerAllianceChange). */
#include "g_local.h"
#include "jass/jass.h"
#include "player_state_events.h"
#include "player/player_state.h"

bool G_LimitMatches(uint32_t op, float value, float limit) {
    switch (op) {
        case WC3_LIMITOP_LESS_THAN: return value < limit;
        case WC3_LIMITOP_LESS_THAN_OR_EQUAL: return value <= limit;
        case WC3_LIMITOP_EQUAL: return value == limit;
        case WC3_LIMITOP_GREATER_THAN_OR_EQUAL: return value >= limit;
        case WC3_LIMITOP_GREATER_THAN: return value > limit;
        case WC3_LIMITOP_NOT_EQUAL: return value != limit;
        default: return false;
    }
}

typedef struct {
    uint32_t slot, generation, order;
} limitEventRef_t;

static int limit_event_order(void const *left, void const *right) {
    limitEventRef_t const *a = left, *b = right;
    return (a->order < b->order) - (a->order > b->order);
}

#define MAX_LIMIT_EVENT_DEPTH 16 // bound nested JASS stacks when callbacks write the watched value again

/* What just changed. A variable has its name and new value, the player events the player (number) and either a mask of
 * the states or the one alliance setting. */
typedef struct {
    cstring_t variable;
    float after;
    uint32_t player, states, setting;
} limitChange_t;

/* Whether `evt` waits for this change. Refreshes a player state's frame baseline on the way. */
static bool limit_event_matches(event_t *evt, EVENTTYPE type, limitChange_t const *change) {
    if (!evt->inuse || evt->type != type || !G_EventSubjectIsCurrent(evt)) return false;
    if (type == EVENT_GAME_VARIABLE_LIMIT)
        return evt->variable && !strcmp(evt->variable, change->variable) && G_LimitMatches(evt->limitop, change->after, evt->limitval);
    if (!evt->subject || !evt->subject->client || evt->subject->client->ps.number != change->player) return false;
    if (type == EVENT_PLAYER_ALLIANCE_CHANGED) return evt->state == change->setting;
    if (evt->state >= MAX_STATS || !(change->states & (UINT32_C(1) << evt->state))) return false;
    evt->limit_seen = G_PlayerStateValue(change->player, evt->state);
    return G_LimitMatches(evt->limitop, G_PlayerStateIsUpkeep(evt->state) ? 100.0f - evt->limit_seen : evt->limit_seen, evt->limitval);
}

/* Collect matches and refresh the frame baselines before calling JASS. Nested writes take their own snapshot,
 * and a callback can retire a subscription without running its replacement for the outer write. */
static void run_limit_events_now(gameEvent_t *event, limitChange_t const *change) {
    static uint32_t depth;
    uint32_t const high_water = G_EventRegistryHighWater();
    uint64_t const *mask = change->variable ? level.events.variable_event_mask : level.events.player_state_event_mask;
    limitEventRef_t local[16], *refs = local;
    uint32_t count = 0;

    if (!level.vm) return;
    for (uint32_t word = 0; word < (high_water + 63) / 64; word++) {
        for (uint64_t bits = mask[word]; bits; bits &= bits - 1) {
            uint32_t const slot = word * 64 + (uint32_t)__builtin_ctzll(bits);
            event_t *evt = &level.events.handlers[slot];
            if (!limit_event_matches(evt, event->type, change)) continue;
            if (count == sizeof(local) / sizeof(*local) && refs == local) {
                refs = gi.MemAlloc(high_water * sizeof(*refs));
                memcpy(refs, local, sizeof(local));
            }
            refs[count++] = MAKE(limitEventRef_t, slot, evt->handle_generation, evt->limit_order);
        }
    }
    if (count && depth == MAX_LIMIT_EVENT_DEPTH) {
        fprintf(stderr, "WC3: too many nested script limit events\n");
    } else if (count) {
        if (count > 1) qsort(refs, count, sizeof(*refs), limit_event_order);
        depth++;
        FOR_LOOP(i, count) {
            limitEventRef_t const ref = refs[i];
            event_t *evt = &level.events.handlers[ref.slot];
            if (!evt->inuse || evt->handle_generation != ref.generation || !G_EventSubjectIsCurrent(evt)) continue;
            event->value = (int32_t)evt->state;
            jass_calltriggerevent_now(level.vm, evt->trigger, event);
        }
        depth--;
    }
    if (refs != local) gi.MemFree(refs);
}

void G_JassVariableChanged(cstring_t name, float before, float after) {
    gameEvent_t event = { .type = EVENT_GAME_VARIABLE_LIMIT };
    if (before != after) run_limit_events_now(&event, &MAKE(limitChange_t, .variable = name, .after = after));
}

/* Fix (#3073): the registration was refused and nothing raised the event. 1.29.2 runs the trigger inside
 * SetPlayerAlliance, for the player whose setting toward any other player really changes, and names no trigger player
 * (rescue-events.j). */
void G_RunAllianceEventsNow(uint32_t player, uint32_t setting) {
    gameEvent_t event = { .type = EVENT_PLAYER_ALLIANCE_CHANGED };
    run_limit_events_now(&event, &MAKE(limitChange_t, .player = player, .setting = setting));
}

/* Only states 0..15 have matching replicated slots. The HUD overwrote 16 and 25 on each frame.
 * The score already tracks gross lumber, including scripted writes, so income needs no second copy. */
uint32_t *G_PlayerStateSlot(gameClient_t *client, uint32_t state) {
    if (state <= PLAYERSTATE_GOLD_GATHERED) return &client->ps.stats[state];
    if (state == PLAYERSTATE_LUMBER_GATHERED) return &client->score.values[WC3_PLAYER_SCORE_LUMBER_TOTAL];
    if (state == WC3_PLAYERSTATE_NO_CREEP_SLEEP) return &client->jass.no_creep_sleep;
    return NULL;
}

/* Keep the saved event baseline in the same units as the stat, including the income side of upkeep. */
float G_PlayerStateValue(uint32_t player, uint32_t state) {
    gameClient_t *client = G_GetPlayerClientByNumber(player);
    uint32_t const *slot = client->ps.number == player ? G_PlayerStateSlot(client, state) : NULL;
    if (!slot) return 0.0f;
    bool const signed_state = state == PLAYERSTATE_RESOURCE_FOOD_USED || G_PlayerStateIsUpkeep(state);
    return signed_state ? (float)(int32_t)*slot : (float)*slot;
}

void G_RunPlayerStateEventsNow(uint32_t player, uint32_t states) {
    gameEvent_t event = { .type = EVENT_PLAYER_STATE_LIMIT, .player = player + 1 };
    if (states) run_limit_events_now(&event, &MAKE(limitChange_t, .player = player, .states = states));
}

/* Player states change in many places (income, purchases, training, food of every unit that is made or dies), so
 * G_RunFrame compares each subscription's state with what the previous frame saw, before the frame's events run. A
 * change that is undone within the same frame is not seen; retail's order inside a frame has not been measured. */
void G_CheckPlayerStateEvents(void) {
    uint32_t const high_water = G_EventRegistryHighWater();
    for (uint32_t word = 0; word < (high_water + 63) / 64; ++word) {
        for (uint64_t events = level.events.player_state_event_mask[word]; events; events &= events - 1) {
            event_t *evt = &level.events.handlers[word * 64 + (uint32_t)__builtin_ctzll(events)];
            edict_t const *pent = evt->subject;
            uint32_t const player = pent && pent->client ? pent->client->ps.number : MAX_PLAYERS;
            float const before = evt->limit_seen, after = G_PlayerStateValue(player, evt->state);
            bool const upkeep = G_PlayerStateIsUpkeep(evt->state);
            gameEvent_t *published;
            if (evt->type != EVENT_PLAYER_STATE_LIMIT) continue;
            evt->limit_seen = after;
            if (!evt->inuse || player >= MAX_PLAYERS ||
                G_LimitMatches(evt->limitop, upkeep ? 100.0f - before : before, evt->limitval) ||
                !G_LimitMatches(evt->limitop, upkeep ? 100.0f - after : after, evt->limitval))
                continue;
            if ((published = G_PublishEventWithValue(NULL, EVENT_PLAYER_STATE_LIMIT, NULL, (int32_t)evt->state)))
                published->responseTo = evt, published->player = player + 1;
        }
    }
}
