#include "r_weather_cells.h"

/* Per-cell weather state, owned by this file and filled by r_weather.c. Retail builds one CWeatherArea per cell when
 * the map loads; here a cell holds one emitter per category, which outlive the effects that made them. */
typedef struct {
    weatherEmitter_t emitters[WEATHER_CELL_CATEGORIES];
    float height; /* mean terrain vertex height, valid when has_height */
    bool has_height;
} weatherCell_t;

/* Retail's category of a weather row (Warcraft III.exe 1.29.2, VA 0x0076ea70) from the first letter of its rawcode:
 * R rain, S snow, F and W fog/wind; every other letter (L rays of light, M Dalaran shield) shares the last slot. */
static struct { char letter; uint32_t category; } const weather_categories[] = {
    { 'R', 0 },
    { 'S', 1 },
    { 'F', 2 },
    { 'W', 2 },
};

static weatherCell_t *weather_cells;
static box2_t weather_cells_grid;
static int32_t weather_cells_nx, weather_cells_ny;

/* The terrain's corner vertices bound the cell grid, as retail reads them from the first and last W3E vertex. */
bool R_WeatherGrid(box2_t *grid) {
    if (!tr.world || !tr.world->width || !tr.world->height) return false;
    grid->min = tr.world->center;
    grid->max = (vec2_t){ tr.world->center.x + (tr.world->width - 1) * TILE_SIZE, tr.world->center.y + (tr.world->height - 1) * TILE_SIZE };
    return true;
}

/* Retail (VA 0x00763b6d, 0x00763cf0) clamps a weather rectangle into the grid, then covers every cell from the one
 * holding its minimum corner to the one holding its maximum corner, both inclusive. */
void R_WeatherCellRange(box2_t const *grid, box2_t const *rect, weatherCellRange_t *range) {
    float x0 = MIN(MAX(rect->min.x, grid->min.x), grid->max.x), y0 = MIN(MAX(rect->min.y, grid->min.y), grid->max.y);
    float x1 = MIN(MAX(rect->max.x, grid->min.x), grid->max.x), y1 = MIN(MAX(rect->max.y, grid->min.y), grid->max.y);

    *range = (weatherCellRange_t){
        .x0 = (int32_t)((x0 - grid->min.x) / WEATHER_CELL_SIZE), .y0 = (int32_t)((y0 - grid->min.y) / WEATHER_CELL_SIZE),
        .x1 = (int32_t)((x1 - grid->min.x) / WEATHER_CELL_SIZE), .y1 = (int32_t)((y1 - grid->min.y) / WEATHER_CELL_SIZE),
    };
}

box2_t R_WeatherCellRect(box2_t const *grid, int32_t x, int32_t y) {
    vec2_t min = { grid->min.x + x * WEATHER_CELL_SIZE, grid->min.y + y * WEATHER_CELL_SIZE };
    return (box2_t){ .min = min, .max = { min.x + WEATHER_CELL_SIZE, min.y + WEATHER_CELL_SIZE } };
}

uint32_t R_WeatherCategory(uint32_t effect_id) {
    FOR_LOOP(i, sizeof(weather_categories) / sizeof(*weather_categories))
        if ((char)(effect_id & 0xff) == weather_categories[i].letter) return weather_categories[i].category;
    return WEATHER_CELL_CATEGORIES - 1;
}

void R_WeatherCellsReset(void) {
    if (weather_cells) ri.MemFree(weather_cells);
    weather_cells = NULL;
    weather_cells_nx = weather_cells_ny = 0;
}

/* Fits the cells to the terrain's grid, reallocating them empty when it changed. False when the cells were rebuilt
 * (or could not be), so the caller knows every emitter it had made is gone. */
bool R_WeatherCellsFit(box2_t const *grid) {
    int32_t nx = (int32_t)((grid->max.x - grid->min.x) / WEATHER_CELL_SIZE) + 1;
    int32_t ny = (int32_t)((grid->max.y - grid->min.y) / WEATHER_CELL_SIZE) + 1;

    if (weather_cells && !memcmp(grid, &weather_cells_grid, sizeof(*grid))) return true;
    R_WeatherCellsReset();
    weather_cells = ri.MemAlloc(sizeof(weatherCell_t) * nx * ny);
    if (!weather_cells) {
        fprintf(stderr, "R_WeatherCellsFit: no memory for %dx%d weather cells; weather will not render\n", nx, ny);
        return false;
    }
    memset(weather_cells, 0, sizeof(weatherCell_t) * nx * ny);
    weather_cells_grid = *grid;
    weather_cells_nx = nx;
    weather_cells_ny = ny;
    return false;
}

/* The state of one cell of the grid R_WeatherCellsFit last fitted. */
static weatherCell_t *R_WeatherCell(box2_t const *grid, int32_t x, int32_t y) {
    if (!R_WeatherCellsFit(grid) && !weather_cells) return NULL;
    if (x < 0 || y < 0 || x >= weather_cells_nx || y >= weather_cells_ny) return NULL;
    return weather_cells + y * weather_cells_nx + x;
}

/* Retail places a cell's emitters at the mean height of the terrain vertices inside the cell, both edges included
 * (VA 0x00738d60), computed once when the cell is built; the row's height is added on top. */
float R_WeatherCellHeight(box2_t const *grid, int32_t x, int32_t y) {
    weatherCell_t *cell = R_WeatherCell(grid, x, y);
    box2_t rect = R_WeatherCellRect(grid, x, y);
    int32_t vx0, vy0, vx1, vy1, count = 0;
    float sum = 0.0f;

    if (!cell) return 0.0f;
    if (cell->has_height) return cell->height;
    vx0 = (int32_t)((rect.min.x - grid->min.x) / TILE_SIZE); vx1 = (int32_t)((rect.max.x - grid->min.x) / TILE_SIZE);
    vy0 = (int32_t)((rect.min.y - grid->min.y) / TILE_SIZE); vy1 = (int32_t)((rect.max.y - grid->min.y) / TILE_SIZE);
    vx1 = MIN(vx1, (int32_t)tr.world->width - 1); vy1 = MIN(vy1, (int32_t)tr.world->height - 1);
    for (int32_t vy = vy0; vy <= vy1; vy++)
        for (int32_t vx = vx0; vx <= vx1; vx++, count++)
            sum += R_GetHeightAtPoint(grid->min.x + vx * TILE_SIZE, grid->min.y + vy * TILE_SIZE);
    cell->height = count ? sum / count : 0.0f;
    cell->has_height = true;
    return cell->height;
}

/* A cell's emitters, one per category (R_WeatherCategory). */
weatherEmitter_t *R_WeatherCellEmitters(box2_t const *grid, int32_t x, int32_t y) {
    weatherCell_t *cell = R_WeatherCell(grid, x, y);
    return cell ? cell->emitters : NULL;
}
