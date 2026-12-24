/* The held structure's rules for the client's ghost and squares. Included by world_w3.c. */
bool CL_GameBuildCursorBlocked(vec3_t const *origin) {
    float const min_dist_sq = WC3_GOLD_MINE_MIN_DISTANCE * WC3_GOLD_MINE_MIN_DISTANCE;
    if (!origin || !cl.cursorEntity || !(cl.cursorEntity->flags & EF_RESOURCE_RETURN)) return false;
    FOR_LOOP(i, cl.num_active) {
        uint32_t const number = cl.active_entities[i];
        entityState_t const *state;
        float dx, dy;
        if (!number || number >= MAX_CLIENT_ENTITIES) continue;
        state = &cl.ents[number].current;
        if (!(state->flags & EF_RESOURCE_SOURCE) || (state->flags & EF_NOT_SELECTABLE)) continue;
        dx = state->origin.x - origin->x;
        dy = state->origin.y - origin->y;
        if (dx * dx + dy * dy < min_dist_sq) return true;
    }
    return false;
}

/* The Haunted Gold Mine (UnitData isBuildOn) goes on a Gold Mine, the only stock structure with canBuildOn. The
 * snapshot marks a mine but not canBuildOn itself, so another structure a map gives it shows red squares; the server
 * still takes the click. */
bool CL_GameCursorFitsOn(entityState_t const *target) {
    return target && (target->flags & EF_RESOURCE_SOURCE) && !(target->flags & EF_NOT_SELECTABLE);
}

/* Fix (#1645): the server's snap (build_grid.h), toward zero; cl_view.c floored on its own copy of the rule, which
 * drew the ghost one grid step below where a structure at a negative coordinate is built. */
void CL_GameSnapBuildCursor(vec3_t *origin, uint32_t width, uint32_t height) {
    vec2_t at = { origin->x, origin->y };
    WC3_SnapBuildPoint(&at, width, height);
    origin->x = at.x, origin->y = at.y;
}
