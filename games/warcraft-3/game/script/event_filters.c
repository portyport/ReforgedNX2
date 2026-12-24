#include "g_local.h"
#include "event_filters.h"
#include "jass/jass.h"

/* The boolexprs of TriggerRegisterPlayerUnitEvent, TriggerRegisterFilterUnitEvent and TriggerRegisterUnitInRange.
 * docs/games/warcraft-3/event-filters.md has the measurements. */

typedef enum {
    FILTER_EVENT_UNIT,  /* asked with the event's own unit */
    FILTER_OTHER_UNIT,  /* asked with the unit the event is about */
    FILTER_SHOP,        /* asked with the shop an item is pawned to */
    FILTER_IGNORED,     /* not asked: the trigger runs whatever the filter would answer */
    FILTER_NEVER        /* TriggerRegisterFilterUnitEvent takes it, but neither the filter nor the trigger ever runs */
} filterUse_t;

/* Every event that does not ask with its own unit, as 1.29.2 answered one by one (event-filter-kinds.j). */
static struct {
    EVENTTYPE type;
    filterUse_t use;
} const filter_uses[] = {
    { EVENT_PLAYER_UNIT_ATTACKED, FILTER_OTHER_UNIT },
    { EVENT_PLAYER_UNIT_DEATH, FILTER_IGNORED },
    { EVENT_PLAYER_UNIT_TRAIN_FINISH, FILTER_OTHER_UNIT },
    { EVENT_PLAYER_UNIT_RESEARCH_START, FILTER_IGNORED },
    { EVENT_PLAYER_UNIT_RESEARCH_CANCEL, FILTER_IGNORED },
    { EVENT_PLAYER_UNIT_RESEARCH_FINISH, FILTER_IGNORED },
    { EVENT_PLAYER_HERO_LEVEL, FILTER_IGNORED },
    { EVENT_PLAYER_HERO_SKILL, FILTER_IGNORED },
    { EVENT_PLAYER_HERO_REVIVABLE, FILTER_IGNORED },
    { EVENT_PLAYER_HERO_REVIVE_START, FILTER_IGNORED },
    { EVENT_PLAYER_HERO_REVIVE_CANCEL, FILTER_IGNORED },
    { EVENT_PLAYER_HERO_REVIVE_FINISH, FILTER_IGNORED },
    { EVENT_PLAYER_UNIT_DROP_ITEM, FILTER_IGNORED },
    { EVENT_PLAYER_UNIT_PICKUP_ITEM, FILTER_IGNORED },
    { EVENT_PLAYER_UNIT_USE_ITEM, FILTER_IGNORED },
    { EVENT_PLAYER_UNIT_STACK_ITEM, FILTER_IGNORED },
    { EVENT_PLAYER_UNIT_LOADED, FILTER_OTHER_UNIT },
    { EVENT_PLAYER_UNIT_RESCUED, FILTER_OTHER_UNIT },
    { EVENT_PLAYER_UNIT_CHANGE_OWNER, FILTER_IGNORED },
    { EVENT_PLAYER_UNIT_PAWN_ITEM, FILTER_SHOP },
    { EVENT_UNIT_DAMAGED, FILTER_NEVER },
    { EVENT_UNIT_DEATH, FILTER_NEVER },
    { EVENT_UNIT_DECAY, FILTER_NEVER },
    { EVENT_UNIT_SELECTED, FILTER_NEVER },
    { EVENT_UNIT_DESELECTED, FILTER_NEVER },
    { EVENT_UNIT_ACQUIRED_TARGET, FILTER_OTHER_UNIT },
    { EVENT_UNIT_TARGET_IN_RANGE, FILTER_OTHER_UNIT },
    { EVENT_UNIT_ATTACKED, FILTER_OTHER_UNIT },
    { EVENT_UNIT_TRAIN_START, FILTER_IGNORED },
    { EVENT_UNIT_TRAIN_CANCEL, FILTER_IGNORED },
    { EVENT_UNIT_TRAIN_FINISH, FILTER_OTHER_UNIT },
    { EVENT_UNIT_ISSUED_ORDER, FILTER_IGNORED },
    { EVENT_UNIT_ISSUED_POINT_ORDER, FILTER_IGNORED },
    { EVENT_UNIT_ISSUED_TARGET_ORDER, FILTER_IGNORED },
    { EVENT_UNIT_SUMMON, FILTER_OTHER_UNIT },
    { EVENT_UNIT_RESCUED, FILTER_OTHER_UNIT },
    { EVENT_UNIT_PAWN_ITEM, FILTER_SHOP },
};

static filterUse_t filter_use(EVENTTYPE type) {
    FOR_LOOP(i, sizeof(filter_uses) / sizeof(*filter_uses))
        if (filter_uses[i].type == type) return filter_uses[i].use;
    return FILTER_EVENT_UNIT;
}

bool G_FilterUnitEventRuns(EVENTTYPE type) { return filter_use(type) != FILTER_NEVER; }

/* Whether the event reaches the trigger of this registration. Called right before the trigger's condition. */
bool G_EventFilterPasses(event_t const *registration, gameEvent_t const *evt) {
    if (!registration->filter) return true;
    filterUse_t const use = filter_use(evt->type);
    if (use == FILTER_IGNORED) return true;
    return jass_evaluateeventfilter(level.vm, registration->filter, &MAKE(jassEventFilter_t,
        .unit = use == FILTER_OTHER_UNIT ? evt->source : use == FILTER_SHOP ? evt->sold_unit : evt->edict,
        .trigger_unit = evt->type == EVENT_UNIT_IN_RANGE ? evt->edict : NULL));
}
