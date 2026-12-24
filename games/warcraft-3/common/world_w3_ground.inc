/* world_w3.c: the ground of the map's corners, which a script changes while the game runs (SetTerrainType). */
bool CM_W3GroundCell(vec2_t const *point, uint32_t *x, uint32_t *y) {
    war3mapVertex_t const *const corner = CM_W3NearestGroundCorner(point);
    if (!corner) return false;
    uint32_t const index = (uint32_t)(corner - (war3mapVertex_t const *)world.map->vertices);
    *x = index % world.map->width, *y = index / world.map->width;
    return true;
}

int CM_W3GroundIndex(uint32_t type) {
    if (world.map && world.map->grounds)
        FOR_LOOP(i, world.map->num_grounds) if (world.map->grounds[i] == type) return (int)i;
    return -1;
}

bool CM_W3PaintGround(groundCell_t const *cell) {
    war3map_t const *const map = world.map;
    if (!map || !map->vertices || cell->x >= map->width || cell->y >= map->height) return false;
    war3mapVertex_t *const corner = (war3mapVertex_t *)map->vertices + (size_t)cell->y * map->width + cell->x;
    corner->ground = cell->ground, corner->groundVariation = cell->variation;
    return true;
}
