/* Retail orders each axis independently. Storing both corners as supplied could leave an inverted rectangle. */
static void rect_order_corners(box2_t *rect) {
    if (rect->min.x > rect->max.x) {
        float const x = rect->min.x;
        rect->min.x = rect->max.x;
        rect->max.x = x;
    }
    if (rect->min.y > rect->max.y) {
        float const y = rect->min.y;
        rect->min.y = rect->max.y;
        rect->max.y = y;
    }
}

uint32_t Rect(jass_t *j) {
    API_ALLOC(box2_t, rect);
    rect->min.x = jass_checknumber(j, 1);
    rect->min.y = jass_checknumber(j, 2);
    rect->max.x = jass_checknumber(j, 3);
    rect->max.y = jass_checknumber(j, 4);
    rect_order_corners(rect);
    return 1;
}
uint32_t RectFromLoc(jass_t *j) {
    vec2_t const *min = jass_checkhandle(j, 1, "location");
    vec2_t const *max = jass_checkhandle(j, 2, "location");
    API_ALLOC(box2_t, rect);
    if (min) rect->min = *min;
    if (max) rect->max = *max;
    if (min && max) rect_order_corners(rect);
    return 1;
}
/* As RemoveLocation: every variable holding the rect holds a removed one, read as null (GetRectCenterX 0). It was a
 * no-op, so a removed rect still enumerated and moved. */
uint32_t RemoveRect(jass_t *j) {
    jass_destroyownedhandle(j, 1, "rect");
    return 0;
}
uint32_t SetRect(jass_t *j) {
    box2_t *whichRect = jass_checkhandle(j, 1, "rect");
    float minx = jass_checknumber(j, 2);
    float miny = jass_checknumber(j, 3);
    float maxx = jass_checknumber(j, 4);
    float maxy = jass_checknumber(j, 5);
    if (whichRect) {
        whichRect->min.x = minx;
        whichRect->min.y = miny;
        whichRect->max.x = maxx;
        whichRect->max.y = maxy;
        rect_order_corners(whichRect);
    }
    return 0;
}
uint32_t SetRectFromLoc(jass_t *j) {
    box2_t *whichRect = jass_checkhandle(j, 1, "rect");
    vec2_t const *min = jass_checkhandle(j, 2, "location");
    vec2_t const *max = jass_checkhandle(j, 3, "location");
    if (whichRect && min) whichRect->min = *min;
    if (whichRect && max) whichRect->max = *max;
    if (whichRect && min && max) rect_order_corners(whichRect);
    return 0;
}
uint32_t MoveRectTo(jass_t *j) {
    box2_t *whichRect = jass_checkhandle(j, 1, "rect");
    vec2_t newCenterLoc = {
        jass_checknumber(j, 2),
        jass_checknumber(j, 3),
    };
    if (whichRect) Box2_moveTo(whichRect, &newCenterLoc);
    return 0;
}
uint32_t MoveRectToLoc(jass_t *j) {
    box2_t *whichRect = jass_checkhandle(j, 1, "rect");
    vec2_t const *newCenterLoc = jass_checkhandle(j, 2, "location");
    if (whichRect && newCenterLoc) Box2_moveTo(whichRect, newCenterLoc);
    return 0;
}
uint32_t GetRectCenterX(jass_t *j) {
    box2_t const *whichRect = jass_checkhandle(j, 1, "rect");
    return jass_pushnumber(j, whichRect ? Box2_center(whichRect).x : 0);
}
uint32_t GetRectCenterY(jass_t *j) {
    box2_t const *whichRect = jass_checkhandle(j, 1, "rect");
    return jass_pushnumber(j, whichRect ? Box2_center(whichRect).y : 0);
}
uint32_t GetRectMinX(jass_t *j) {
    box2_t const *whichRect = jass_checkhandle(j, 1, "rect");
    return jass_pushnumber(j, whichRect ? whichRect->min.x : 0);
}
uint32_t GetRectMinY(jass_t *j) {
    box2_t const *whichRect = jass_checkhandle(j, 1, "rect");
    return jass_pushnumber(j, whichRect ? whichRect->min.y : 0);
}
uint32_t GetRectMaxX(jass_t *j) {
    box2_t const *whichRect = jass_checkhandle(j, 1, "rect");
    return jass_pushnumber(j, whichRect ? whichRect->max.x : 0);
}
uint32_t GetRectMaxY(jass_t *j) {
    box2_t const *whichRect = jass_checkhandle(j, 1, "rect");
    return jass_pushnumber(j, whichRect ? whichRect->max.y : 0);
}
uint32_t CreateRegion(jass_t *j) {
    uint32_t i;
    region_t *region;
    for (i = 0; i < MAX_REGIONS && (level.regions[i].inuse || level.regions[i].exhausted); i++) { }
    if (i == MAX_REGIONS) {
        fprintf(stderr, "WC3 CreateRegion: no reusable region slots (%u)\n", MAX_REGIONS);
        return jass_pushnullhandle(j, "region");
    }
    region = &level.regions[i];
    G_FreeRegionAreas(region);
    region->inuse = true;
    region->script_id = G_AllocJassObjectId(j);
    if (i >= level.num_regions) level.num_regions = i + 1;
    return jass_pushlighthandle(j, G_RegionHandle(i), "region");
}
uint32_t RemoveRegion(jass_t *j) {
    G_RemoveRegion(jass_checkhandle(j, 1, "region"));
    return 0;
}
static float region_cell_start(float coord) { return floorf(coord / REGION_CELL_SIZE) * REGION_CELL_SIZE; }

/* Retail adds or clears both endpoint cells, even when the maximum starts a cell. Store their span as a half-open
 * box for G_RegionContains. The old exact box left out the fringe of every partially covered cell. */
static void region_area(jass_t *j, box2_t const *box, bool clear) {
    region_t *whichRegion = G_RegionFromHandle(jass_checkhandle(j, 1, "region"));
    box2_t cells;
    if (!whichRegion || !box || !(box->min.x <= box->max.x && box->min.y <= box->max.y)) return;
    cells.min = (vec2_t){ region_cell_start(box->min.x), region_cell_start(box->min.y) };
    cells.max = (vec2_t){ region_cell_start(box->max.x) + REGION_CELL_SIZE,
                          region_cell_start(box->max.y) + REGION_CELL_SIZE };
    G_RegionAddArea(whichRegion, &cells, clear);
}
static void region_cell(jass_t *j, vec2_t const *point, bool clear) {
    region_area(j, &MAKE(box2_t, .min = *point, .max = *point), clear);
}
static void region_cell_at_loc(jass_t *j, bool clear) {
    vec2_t const *where = jass_checkhandle(j, 2, "location");
    if (where) region_cell(j, where, clear);
}
uint32_t RegionAddRect(jass_t *j) { region_area(j, jass_checkhandle(j, 2, "rect"), false); return 0; }
uint32_t RegionClearRect(jass_t *j) { region_area(j, jass_checkhandle(j, 2, "rect"), true); return 0; }
uint32_t RegionAddCell(jass_t *j) { region_cell(j, &MAKE(vec2_t, jass_checknumber(j, 2), jass_checknumber(j, 3)), false); return 0; }
uint32_t RegionClearCell(jass_t *j) { region_cell(j, &MAKE(vec2_t, jass_checknumber(j, 2), jass_checknumber(j, 3)), true); return 0; }
uint32_t RegionAddCellAtLoc(jass_t *j) { region_cell_at_loc(j, false); return 0; }
uint32_t RegionClearCellAtLoc(jass_t *j) { region_cell_at_loc(j, true); return 0; }
uint32_t Location(jass_t *j) {
    API_ALLOC(vec2_t, location);
    location->x = jass_checknumber(j, 1);
    location->y = jass_checknumber(j, 2);
    return 1;
}
uint32_t RemoveLocation(jass_t *j) {
    jass_destroyownedhandle(j, 1, "location");
    return 0;
}
uint32_t MoveLocation(jass_t *j) {
    vec2_t *whichLocation = jass_checkhandle(j, 1, "location");
    if (whichLocation) { whichLocation->x = jass_checknumber(j, 2); whichLocation->y = jass_checknumber(j, 3); }
    return 0;
}
uint32_t GetLocationX(jass_t *j) {
    vec2_t const *whichLocation = jass_checkhandle(j, 1, "location");
    return jass_pushnumber(j, whichLocation ? whichLocation->x : 0); // null location reads as 0, like GetRectCenterX
}
uint32_t GetLocationY(jass_t *j) {
    vec2_t const *whichLocation = jass_checkhandle(j, 1, "location");
    return jass_pushnumber(j, whichLocation ? whichLocation->y : 0); // null location reads as 0, like GetRectCenterX
}
uint32_t GetLocationZ(jass_t *j) {
    vec2_t const *whichLocation = jass_checkhandle(j, 1, "location");
    return jass_pushnumber(j, whichLocation ? CM_W3LocationHeight(whichLocation) : 0);
}
