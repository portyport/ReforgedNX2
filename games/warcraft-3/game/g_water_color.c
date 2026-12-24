#include "g_local.h"

static uint8_t G_WaterColorComponent(int32_t value) {
    return (uint8_t)MAX(0, MIN(255, value));
}

/* 3.0.1's settings for the water of its Reforged graphics as the World Editor writes them: percent, but for the colour
 * (0..255), whether that colour replaces the picture's, and how far the waves lift the surface (world units). */
static int32_t const hd_water_defaults[HD_WATER_SETTINGS] = { 0, 0, 0, 0, 20, 0, 100, 10, 0, 10, 100, 100 };

/* Publish the authoritative render-only water tint through the generic scene contract. */
void G_WaterBaseColorPublish(void) {
    color32_t const color = level.water_base_color;
    char value[MAX_PATHLEN];
    size_t length;

    snprintf(value, sizeof(value), "%.9g %.9g %.9g %.9g",
             (double)color.r / 255.0, (double)color.g / 255.0,
             (double)color.b / 255.0, (double)color.a / 255.0);
    length = strlen(value);
    FOR_LOOP(i, HD_WATER_SETTINGS)
        length += (size_t)snprintf(value + length, sizeof(value) - length, " %d", (int)level.hd_water[i]);
    gi.configstring(CS_SCENE_WATER_COLOR, value);
}

void G_WaterBaseColorInitMap(void) {
    level.water_base_color = (color32_t){ 255, 255, 255, 255 };
    memcpy(level.hd_water, hd_water_defaults, sizeof(level.hd_water));
    G_WaterBaseColorPublish();
}

void G_WaterBaseColorSet(int32_t red, int32_t green, int32_t blue, int32_t alpha) {
    level.water_base_color = (color32_t){
        G_WaterColorComponent(red), G_WaterColorComponent(green),
        G_WaterColorComponent(blue), G_WaterColorComponent(alpha),
    };
    G_WaterBaseColorPublish();
}

void G_HdWaterSet(uint32_t first, uint32_t count, int32_t const *values) {
    FOR_LOOP(i, count) level.hd_water[first + i] = MAX(-10000, MIN(10000, values[i])); /* the text has room for these */
    G_WaterBaseColorPublish();
}
