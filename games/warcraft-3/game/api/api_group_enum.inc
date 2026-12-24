/* The GroupEnumUnits* natives: which units a query takes and in which order it meets them
 * (docs/games/warcraft-3/group-member-order.md). Part of api_group.h, which adds the units. */

#define GROUP_AREA_CELL 256.0f // world units; the side of the cells 1.29.2 keeps units in, measured with group-cells.j
#define GROUP_ENUM_FEW 64 // units; a query with more allocates its list

/* The query of one GroupEnumUnits* native (owner: this file; consumers: group_enum and group_enum_matches). Retail
 * 1.29.2 runs the ten natives through four enumerators, range 0x00502460, rect 0x005024D0, owner 0x00502540 and
 * type 0x00502580, and GroupEnumUnitsSelected through its own walk of the player's selection; kind names which. */
typedef enum { GROUPENUM_RANGE, GROUPENUM_RECT, GROUPENUM_PLAYER, GROUPENUM_TYPE, GROUPENUM_SELECTED } groupEnumKind_t;

/* kind selects the fields that apply. limit is a Counted native's countLimit read as retail compares it, unsigned
 * against the adds that failed (so -1 never stops anything); 0, and every native without a limit, means none. */
typedef struct {
    groupEnumKind_t kind;
    vec2_t center;           /* GROUPENUM_RANGE: world units */
    float radius;            /* GROUPENUM_RANGE: world units, inclusive */
    box2_t const *rect;      /* GROUPENUM_RECT: the JASS rect, borrowed for the call */
    uint32_t player;         /* GROUPENUM_PLAYER, GROUPENUM_SELECTED: player number */
    uint32_t type;           /* GROUPENUM_TYPE: unit id */
    uint32_t limit;
} groupEnum_t;

/* Area enumerators used to admit Locust dummies. Retail skips them alongside hidden units before the filter.
 * Fix (#3158): an invisible ward, trap or unit is not hidden, though it wears the same flag: 1.29.2's rect query found
 * a Sentry Ward (summon-spots.j), ours left it out. */
static bool group_enum_area_unit(edict_t const *ent) {
    return (!(ent->s.renderfx & RF_HIDDEN) || S_UnitUsesInvisibilityRenderFlag(ent)) &&
        !G_ActorHasSkill(ent, "Aloc") && !G_IsDeferredFree(ent);
}

/* Owner and type queries still see a script-removed unit until frame retirement (#2436).
 * Area and selection queries continue to exclude all deferred frees. */
static bool group_enum_matches(groupEnum_t const *q, edict_t const *ent) {
    vec2_t const *pos = &ent->s.origin2;
    /* A queued trainee is only production progress. Owner and type queries exposed it to scripts
     * before TRAIN_FINISH, unlike an existing unit hidden with ShowUnit, which both must still list. */
    if (!IS_UNIT(ent) || G_UnitHasFlag(ent, UNIT_FLAG_TRAINING)) return false;
    switch (q->kind) {
        case GROUPENUM_RANGE:
            return Vector2_distance(pos, &q->center) <= q->radius && group_enum_area_unit(ent);
        case GROUPENUM_RECT:
            /* Box2_containsPoint admits the minimum edges. Retail requires a centre strictly inside all four. */
            return q->rect->min.x < pos->x && pos->x < q->rect->max.x &&
                   q->rect->min.y < pos->y && pos->y < q->rect->max.y && group_enum_area_unit(ent);
        case GROUPENUM_PLAYER: return ent->s.player == q->player && G_JassGroupCanVisitUnit(ent);
        case GROUPENUM_TYPE: return ent->class_id == q->type && G_JassGroupCanVisitUnit(ent);
        case GROUPENUM_SELECTED: return (ent->selected & G_PlayerSelectionMask(q->player)) && !G_IsDeferredFree(ent);
    }
    return false;
}

typedef struct {
    edict_t *unit;
    uint32_t serial;
    int32_t row, column; /* the area cell the query meets the unit in; 0 for the other kinds */
} groupEnumCandidate_t;

static int group_enum_visit_order(void const *a, void const *b) {
    groupEnumCandidate_t const *left = a, *right = b;
    if (left->row != right->row) return left->row < right->row ? -1 : 1;
    if (left->column != right->column) return left->column < right->column ? -1 : 1;
    return (left->serial < right->serial) - (left->serial > right->serial);
}

/* The order 1.29.2 meets units in, and calls the filter for them (#2035). Owner and type queries go from the newest
 * unit to the oldest. Area queries go through the map's 256-unit cells, the bottom row first and each row from the
 * left (0x8092A0); a unit counts in the first one its collision box touches. Within a cell 1.29.2 starts with the last
 * unit to come in, which is the newest here: a unit that walked in from another cell keeps its age. */
static groupEnumCandidate_t group_enum_candidate(groupEnum_t const *q, edict_t *ent) {
    groupEnumCandidate_t candidate = { .unit = ent, .serial = ent->serial };
    vec2_t min;
    if (q->kind == GROUPENUM_RANGE) min = (vec2_t){ q->center.x - q->radius, q->center.y - q->radius };
    else if (q->kind == GROUPENUM_RECT) min = q->rect->min;
    else return candidate;
    min.x = MAX(min.x, ent->s.origin2.x - ent->collision);
    min.y = MAX(min.y, ent->s.origin2.y - ent->collision);
    candidate.column = (int32_t)floorf(min.x / GROUP_AREA_CELL);
    candidate.row = (int32_t)floorf(min.y / GROUP_AREA_CELL);
    return candidate;
}

/* Edict indexes can be reused, so a visit checks the lifetime serial. A filter may read or edit the group before the
 * next visit, and a unit it makes waits for the next query. */
static void group_enum_visit(jass_t *j, ggroup_t *group, jassFunc_t const *filter, groupEnum_t const *q) {
    uint32_t const group_serial = group->serial;
    groupEnumCandidate_t few[GROUP_ENUM_FEW], *candidates = few;
    uint32_t count = 0, capacity = GROUP_ENUM_FEW, failed = 0;
    FILTER_EDICTS(ent, group_enum_matches(q, ent)) {
        if (count == capacity) {
            groupEnumCandidate_t *more = gi.MemAlloc((size_t)capacity * 2 * sizeof(*more));
            if (!more) {
                jass_rterror(j, "GroupEnumUnits: candidate allocation failed");
                break;
            }
            memcpy(more, candidates, count * sizeof(*more));
            if (candidates != few) gi.MemFree(candidates);
            candidates = more;
            capacity *= 2;
        }
        candidates[count++] = group_enum_candidate(q, ent);
    }
    if (q->kind != GROUPENUM_SELECTED) qsort(candidates, count, sizeof(*candidates), group_enum_visit_order);
    FOR_LOOP(i, count) {
        edict_t *ent = candidates[i].unit;
        if (ent->serial != candidates[i].serial || !group_enum_matches(q, ent))
            continue;
        bool const accepted = jass_evaluateboolexpr(j, filter, ent);
        if (!group->inuse || group->serial != group_serial) break;
        if (accepted && ent->inuse && ent->serial == candidates[i].serial)
            failed += !group_add_entity(group, ent);
        if (q->limit && failed >= q->limit) break;
    }
    if (candidates != few) gi.MemFree(candidates);
}

/* Every GroupEnumUnits* native: the group (argument 1) ends up holding exactly the live units the query and the
 * boolexpr (argument filter_arg, evaluated with each candidate as GetFilterUnit()) accept. Retail 1.29.2 clears the
 * group first (setup 0x00503310); this used to append. Its per-unit callback 0x005028E0 counts a unit against a
 * Counted limit only when adding it fails (0x005029AC: test eax,eax; jne past the increment), and the add fails only
 * for a unit already in the group, i.e. one the filter added itself; the limit then ends the enumeration. This used
 * to cap the units the filter accepted, which 1.29.2 never does. */
static uint32_t group_enum(jass_t *j, int filter_arg, groupEnum_t const *q) {
    ggroup_t *group = jass_checkhandle(j, 1, "group");
    jassFunc_t const *filter = jass_checkhandle(j, filter_arg, "boolexpr");
    if (!G_JassGroupValid(group)) return 0;
    group->num_units = 0;
    group_enum_visit(j, group, filter, q);
    return 0;
}
/* The (x, y) and location forms share one range query; a null location returns before the clear, as in retail. */
static uint32_t group_enum_in_range(jass_t *j, uint32_t limit) {
    groupEnum_t const q = { .kind = GROUPENUM_RANGE, .center = { jass_checknumber(j, 2), jass_checknumber(j, 3) },
        .radius = jass_checknumber(j, 4), .limit = limit };
    return group_enum(j, 5, &q);
}
static uint32_t group_enum_in_range_of_loc(jass_t *j, uint32_t limit) {
    vec2_t const *at = jass_checkhandle(j, 2, "location");
    if (!at) return 0;
    groupEnum_t const q = { .kind = GROUPENUM_RANGE, .center = *at, .radius = jass_checknumber(j, 3), .limit = limit };
    return group_enum(j, 4, &q);
}
static uint32_t group_enum_in_rect(jass_t *j, uint32_t limit) {
    box2_t const *r = jass_checkhandle(j, 2, "rect");
    return r ? group_enum(j, 3, &MAKE(groupEnum_t, .kind = GROUPENUM_RECT, .rect = r, .limit = limit)) : 0;
}
/* GroupEnumUnitsOfType(Counted): units of the type a UnitUI name names ("marketplace" in Blizzard.j's stock
 * updates), whoever owns them. Retail looks the name up before the setup, so one no unit has leaves the group. */
static uint32_t group_enum_of_type(jass_t *j, uint32_t limit) {
    uint32_t const type = G_UnitIdByName(jass_checkstring(j, 2));
    return type ? group_enum(j, 3, &MAKE(groupEnum_t, .kind = GROUPENUM_TYPE, .type = type, .limit = limit)) : 0;
}
uint32_t GroupEnumUnitsOfType(jass_t *j) { return group_enum_of_type(j, 0); }
uint32_t GroupEnumUnitsOfTypeCounted(jass_t *j) { return group_enum_of_type(j, (uint32_t)jass_checkinteger(j, 4)); }
uint32_t GroupEnumUnitsOfPlayer(jass_t *j) {
    player_t *who = jass_checkhandle(j, 2, "player");
    return who ? group_enum(j, 3, &MAKE(groupEnum_t, .kind = GROUPENUM_PLAYER, .player = PLAYER_NUM(who))) : 0;
}
uint32_t GroupEnumUnitsInRect(jass_t *j) { return group_enum_in_rect(j, 0); }
uint32_t GroupEnumUnitsInRectCounted(jass_t *j) { return group_enum_in_rect(j, (uint32_t)jass_checkinteger(j, 4)); }
uint32_t GroupEnumUnitsInRange(jass_t *j) { return group_enum_in_range(j, 0); }
uint32_t GroupEnumUnitsInRangeOfLoc(jass_t *j) { return group_enum_in_range_of_loc(j, 0); }
uint32_t GroupEnumUnitsInRangeCounted(jass_t *j) { return group_enum_in_range(j, (uint32_t)jass_checkinteger(j, 6)); }
uint32_t GroupEnumUnitsInRangeOfLocCounted(jass_t *j) {
    return group_enum_in_range_of_loc(j, (uint32_t)jass_checkinteger(j, 5));
}
/* Retail clears through GroupClear's own method once the player resolves, then walks that player's selection. */
uint32_t GroupEnumUnitsSelected(jass_t *j) {
    player_t *who = jass_checkhandle(j, 2, "player");
    return who ? group_enum(j, 3, &MAKE(groupEnum_t, .kind = GROUPENUM_SELECTED, .player = PLAYER_NUM(who))) : 0;
}
