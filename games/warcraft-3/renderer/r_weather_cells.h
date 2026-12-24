#ifndef wc3_r_weather_cells_h
#define wc3_r_weather_cells_h

#include "renderer/r_local.h"

/* Retail 1.29.2 tiles the terrain into 512-unit weather cells and gives each cell one emitter per weather category
 * (docs/games/warcraft-3/weather.md, Retail Weather Cells). */
#define WEATHER_CELL_SIZE 512.0f
#define WEATHER_CELL_CATEGORIES 4

typedef struct {
    int32_t x0, y0, x1, y1; /* inclusive cell indices */
} weatherCellRange_t;

/* One cell's emitter of one category (retail CWeatherEmitter, VA 0x00795670), filled by r_weather.c as it replays the
 * effects' changes: made by the first effect of the category to cover the cell, keyed on that effect's rawcode, and
 * cleared when the last reference a removal of that rawcode can drop is gone. */
typedef struct {
    uint32_t effect_id; /* the creator's rawcode: enabling and removing match it, not the handle */
    uint32_t handle;    /* the creator's handle, the particles' emitter id */
    uint32_t refs;      /* effects that joined the emitter, the creator included */
    bool enabled;
    float accum;        /* particles owed, carried between frames */
    struct w3WeatherArt_s const *art; /* the creator's Weather.slk row, alive until the next map */
    texture_t const *texture;
} weatherEmitter_t;

bool R_WeatherGrid(box2_t *grid);
void R_WeatherCellRange(box2_t const *grid, box2_t const *rect, weatherCellRange_t *range);
box2_t R_WeatherCellRect(box2_t const *grid, int32_t x, int32_t y);
uint32_t R_WeatherCategory(uint32_t effect_id);
float R_WeatherCellHeight(box2_t const *grid, int32_t x, int32_t y);
weatherEmitter_t *R_WeatherCellEmitters(box2_t const *grid, int32_t x, int32_t y);
bool R_WeatherCellsFit(box2_t const *grid);
void R_WeatherCellsReset(void);

#endif
