#include <limits.h>
#include "units/script_order.h"
#include "script/group_members.h"

#define IS_UNIT(ent) (ent->svflags & SVF_MONSTER)
#define GROUP_ORDER_MAX 12u // units; 1.29.2's point and target group orders reach only the group's first 12 in its own order, a selection's worth; immediate orders reach every unit (#751)

static bool group_type_is_hero(uint32_t type) {
    uint8_t const first = (uint8_t)type; /* a rawcode's first letter, upper case for a Hero */
    return first >= 'A' && first <= 'Z';
}

/* Where 1.29.2's one add puts a unit (0x4EF7D0), whichever native calls it: before the first unit of its own type
 * with a higher id, so a type stays in id order whatever the script adds first. A type's highest goes to the end, a
 * Hero's to the front. */
static uint32_t group_place(ggroup_t const *group, edict_t const *ent) {
    FOR_LOOP(i, group->num_units) {
        edict_t const *member = group->units[i];
        if (member && member->class_id == ent->class_id && ent->group_id < member->group_id &&
            G_JassGroupCanVisitUnit(member)) return i;
    }
    return group_type_is_hero(ent->class_id) ? 0 : group->num_units;
}

bool group_add_entity(ggroup_t *group, edict_t *ent) {
    if (!G_JassGroupValid(group) || !ent || group->num_units == UINT32_MAX) return false;
    FOR_LOOP(i, group->num_units) if (group->units[i] == ent) return false;
    uint32_t const at = group_place(group, ent);
    if (!G_EnsureJassGroupMembers(group, group->num_units + 1)) return false;
    if (at < group->num_units)
        memmove(group->units + at + 1, group->units + at, (group->num_units - at) * sizeof(*group->units));
    group->units[at] = ent;
    group->num_units++;
    return true;
}

uint32_t CreateGroup(jass_t *j) {
    char chain[256] = {0};
    cstring_t creator = NULL;
    int32_t trigger_ordinal = -1;
    ggroup_t *group;
    bool const debug = G_JassGroupDebugEnabled();

    if (debug) {
        jassContext_t const *context = jass_getcontext(j);
        creator = jass_currentfunctionname(j);
        jass_formatcallchain(j, chain, sizeof(chain));
        if (context && context->trigger && context->trigger >= level.triggers &&
            context->trigger < level.triggers + level.num_triggers) {
            trigger_ordinal = (int32_t)(context->trigger - level.triggers);
        }
    }
    uint32_t script_id = G_AllocJassObjectId(j);
    group = G_AllocJassGroup();
    if (!group) {
        if (debug) G_DumpJassGroupDebug(creator, chain, trigger_ordinal);
        G_ReturnNewestJassObjectId(&script_id);
        jass_rterror(j, "CreateGroup: group allocation failed");
        return 0;
    }
    group->script_id = script_id;
    if (debug) G_SetJassGroupDebugContext(group, creator, chain, trigger_ordinal);
    return jass_pushlighthandle(j, group, "group");
}
uint32_t DestroyGroup(jass_t *j) {
    ggroup_t *whichGroup = jass_checkhandle(j, 1, "group");
    G_FreeJassGroup(whichGroup);
    return 0;
}
uint32_t GroupAddUnit(jass_t *j) {
    ggroup_t *whichGroup = jass_checkhandle(j, 1, "group");
    edict_t *whichUnit = jass_checkhandle(j, 2, "unit");
    return jass_pushboolean(j, group_add_entity(whichGroup, whichUnit));
}
uint32_t GroupRemoveUnit(jass_t *j) {
    ggroup_t *whichGroup = jass_checkhandle(j, 1, "group");
    edict_t *whichUnit = jass_checkhandle(j, 2, "unit");
    if (!G_JassGroupValid(whichGroup) || !whichUnit) {
        return 0;
    }
    FOR_LOOP(i, whichGroup->num_units) {
        if (whichGroup->units[i] == whichUnit) {
            for (uint32_t j = i; j < whichGroup->num_units - 1; j++) {
                whichGroup->units[j] = whichGroup->units[j + 1];
            }
            whichGroup->num_units--;
            return jass_pushboolean(j, true);
        }
    }
    return jass_pushboolean(j, false);
}
uint32_t GroupClear(jass_t *j) {
    ggroup_t *whichGroup = jass_checkhandle(j, 1, "group");
    if (G_JassGroupValid(whichGroup)) whichGroup->num_units = 0;
    return 0;
}
uint32_t BlzGroupAddGroupFast(jass_t *j) {
    ggroup_t *dst = jass_checkhandle(j, 1, "group");
    ggroup_t *src = jass_checkhandle(j, 2, "group");
    int32_t added = 0;
    if (!G_JassGroupValid(dst) || !G_JassGroupValid(src)) return jass_pushinteger(j, 0);
    FOR_LOOP(i, src->num_units) {
        if (group_add_entity(dst, src->units[i])) added++;
    }
    return jass_pushinteger(j, added);
}
uint32_t BlzGroupRemoveGroupFast(jass_t *j) {
    ggroup_t *dst = jass_checkhandle(j, 1, "group");
    ggroup_t *src = jass_checkhandle(j, 2, "group");
    int32_t removed = 0;
    if (!G_JassGroupValid(dst) || !G_JassGroupValid(src)) return jass_pushinteger(j, 0);
    FOR_LOOP(s, src->num_units) {
        edict_t *unit = src->units[s];
        if (!unit) continue;
        FOR_LOOP(i, dst->num_units) {
            if (dst->units[i] != unit) continue;
            for (uint32_t k = i; k + 1 < dst->num_units; k++) dst->units[k] = dst->units[k + 1];
            dst->num_units--;
            removed++;
            break;
        }
    }
    return jass_pushinteger(j, removed);
}
#include "api_group_enum.inc"

/* Each group order issues one order id to its units, point and target orders to the first GROUP_ORDER_MAX only, and
 * returns whether any accepted it. The string natives resolve their string as the unit natives do (G_StringOrderId:
 * the order table, then a UnitUI name), so a group of barracks trains with "footman" and the ById natives run the
 * same per-unit order. */
static bool group_immediate_order(ggroup_t const *whichGroup, uint32_t order) {
    bool any = false;
    FOR_LOOP(i, G_JassGroupValid(whichGroup) ? whichGroup->num_units : 0) {
        edict_t *unit = whichGroup->units[i];
        if (unit && !G_IsDeferredFree(unit)) any |= G_ScriptImmediateOrder(unit, order);
    }
    return any;
}
/* A group's move stands it in 1.29.2's grid round the point rather than giving every unit the point (#682). Like a
 * target order it reaches the first GROUP_ORDER_MAX units only: 1.29.2 left the other 12 of a group of 24 standing,
 * where every unit used to walk (#751). */
static bool group_point_order(ggroup_t const *whichGroup, uint32_t order, vec2_t const *dest) {
    edict_t *units[GROUP_ORDER_MAX];
    uint32_t count = 0;
    bool any;
    if (!G_JassGroupValid(whichGroup) || !dest) return false;
    FOR_LOOP(i, MIN(whichGroup->num_units, GROUP_ORDER_MAX)) {
        edict_t *unit = whichGroup->units[i];
        if (unit && !G_IsDeferredFree(unit)) units[count++] = unit;
    }
    CM_BeginPathingBatch();
    any = G_ScriptGroupPointOrder(units, count, order, dest);
    CM_EndPathingBatch();
    return any;
}
static bool group_target_order(ggroup_t const *whichGroup, uint32_t order, edict_t *target) {
    return G_JassGroupValid(whichGroup) &&
        G_ScriptGroupTargetOrder(whichGroup->units, MIN(whichGroup->num_units, GROUP_ORDER_MAX), order, target);
}
uint32_t GroupImmediateOrder(jass_t *j) {
    ggroup_t *whichGroup = jass_checkhandle(j, 1, "group");
    return api_order_result(j, group_immediate_order(whichGroup, G_StringOrderId(jass_checkstring(j, 2))));
}
uint32_t GroupImmediateOrderById(jass_t *j) {
    ggroup_t *whichGroup = jass_checkhandle(j, 1, "group");
    return api_order_result(j, group_immediate_order(whichGroup, (uint32_t)jass_checkinteger(j, 2)));
}
uint32_t GroupPointOrder(jass_t *j) {
    ggroup_t *whichGroup = jass_checkhandle(j, 1, "group");
    uint32_t const order = G_StringOrderId(jass_checkstring(j, 2));
    vec2_t const dest = { jass_checknumber(j, 3), jass_checknumber(j, 4) };
    return api_order_result(j, group_point_order(whichGroup, order, &dest));
}
uint32_t GroupPointOrderLoc(jass_t *j) {
    ggroup_t *whichGroup = jass_checkhandle(j, 1, "group");
    uint32_t const order = G_StringOrderId(jass_checkstring(j, 2));
    return api_order_result(j, group_point_order(whichGroup, order, jass_checkhandle(j, 3, "location")));
}
uint32_t GroupPointOrderById(jass_t *j) {
    ggroup_t *whichGroup = jass_checkhandle(j, 1, "group");
    uint32_t const order = (uint32_t)jass_checkinteger(j, 2);
    vec2_t const dest = { jass_checknumber(j, 3), jass_checknumber(j, 4) };
    return api_order_result(j, group_point_order(whichGroup, order, &dest));
}
uint32_t GroupPointOrderByIdLoc(jass_t *j) {
    ggroup_t *whichGroup = jass_checkhandle(j, 1, "group");
    uint32_t const order = (uint32_t)jass_checkinteger(j, 2);
    return api_order_result(j, group_point_order(whichGroup, order, jass_checkhandle(j, 3, "location")));
}
uint32_t GroupTargetOrder(jass_t *j) {
    ggroup_t *whichGroup = jass_checkhandle(j, 1, "group");
    uint32_t const order = G_StringOrderId(jass_checkstring(j, 2));
    return api_order_result(j, group_target_order(whichGroup, order, jass_checkhandle(j, 3, "widget")));
}
uint32_t GroupTargetOrderById(jass_t *j) {
    ggroup_t *whichGroup = jass_checkhandle(j, 1, "group");
    uint32_t const order = (uint32_t)jass_checkinteger(j, 2);
    return api_order_result(j, group_target_order(whichGroup, order, jass_checkhandle(j, 3, "widget")));
}
/* Retail enumerates a retained snapshot, so callbacks may remove units or change the group. */
uint32_t ForGroup(jass_t *j) {
    extern edict_t *currentunit;
    extern edict_t *currentenumunit;
    ggroup_t *whichGroup = jass_checkhandle(j, 1, "group");
    jassFunc_t const *callback = jass_checkcode(j, 2);
    if (!G_JassGroupValid(whichGroup) || !callback) {
        return 0;
    }
    edict_t *previous = currentunit;
    edict_t *previous_enum = currentenumunit;
    struct { edict_t *unit; uint32_t serial; } *units;
    uint32_t const max_count = MIN((uintmax_t)UINT32_MAX,
                                  MIN((uintmax_t)SIZE_MAX, (uintmax_t)LONG_MAX) / sizeof(*units));
    uint32_t count = 0, index = 0;
    FOR_LOOP(i, whichGroup->num_units) if (whichGroup->units[i]) count++;
    if (!count || count > max_count) return 0;
    units = gi.MemAlloc((long)((size_t)count * sizeof(*units)));
    if (!units) return 0;
    /* A callback may edit the group or retire a pending unit before the snapshot reaches it. Null slots cannot
     * produce callbacks, even when there are more expired positions than live units. */
    FOR_LOOP(i, whichGroup->num_units) {
        edict_t *unit = whichGroup->units[i];
        if (!unit) continue;
        units[index].unit = unit;
        units[index++].serial = unit->serial;
    }
    FOR_LOOP(i, count) {
        edict_t *unit = units[i].unit;
        if (unit->serial != units[i].serial || !G_JassGroupCanVisitUnit(unit)) continue;
        currentunit = unit;
        currentenumunit = unit;
        jass_pushfunction(j, callback);
        jass_call(j, 0);
    }
    currentunit = previous;
    currentenumunit = previous_enum;
    gi.MemFree(units);
    return 0;
}
uint32_t FirstOfGroup(jass_t *j) {
    ggroup_t *whichGroup = jass_checkhandle(j, 1, "group");
    if (G_JassGroupValid(whichGroup) && whichGroup->num_units > 0) {
        return jass_pushlighthandle(j, whichGroup->units[0], "unit");
    }
    return jass_pushnullhandle(j, "unit");
}
uint32_t BlzGroupGetSize(jass_t *j) {
    ggroup_t *whichGroup = jass_checkhandle(j, 1, "group");
    return jass_pushinteger(j, G_JassGroupValid(whichGroup) ? (int32_t)whichGroup->num_units : 0);
}
uint32_t BlzGroupUnitAt(jass_t *j) {
    ggroup_t *whichGroup = jass_checkhandle(j, 1, "group");
    int32_t index = jass_checkinteger(j, 2);
    if (!G_JassGroupValid(whichGroup) || index < 0 || (uint32_t)index >= whichGroup->num_units)
        return jass_pushnullhandle(j, "unit");
    return jass_pushlighthandle(j, whichGroup->units[index], "unit");
}
