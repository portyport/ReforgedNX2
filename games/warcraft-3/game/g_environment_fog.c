#include "g_local.h"
#include "common/stb_slk.h"

/* The fog a map starts in and ResetTerrainFog goes back to: UI\MiscData.txt's [TerrainZFog], black from 3000 to 5000
 * from the camera. Fix (#3131): this read [DefaultZFog], which 1.29.2 shows on no map. It leaves war3map.w3i's fog
 * fields unread as well, with and without their flag; World Editor writes them into the script as SetTerrainFogEx. */
static bool G_EnvironmentFogDefault(wc3EnvironmentFogState_t *fog) {
    static cstring_t const section = "TerrainZFog";
    static struct { cstring_t key; uint32_t count; } const rows[] = {
        { "Style", 1 },
        { "Start", 1 },
        { "End", 1 },
        { "Density", 1 },
        { "Color", 4 }, /* alpha, red, green, blue as 0..255 */
    };
    float value[sizeof(rows) / sizeof(*rows)][4];

    *fog = (wc3EnvironmentFogState_t){ .style = WC3_ENV_FOG_NONE };
    FOR_LOOP(i, sizeof(rows) / sizeof(*rows)) {
        cstring_t const text = Stb_IniCacheFind(&game.config.misc, section, rows[i].key);
        int const found = text ? sscanf(text, "%f , %f , %f , %f", value[i], value[i] + 1, value[i] + 2, value[i] + 3) : 0;
        if (found >= (int)rows[i].count) continue;
        fprintf(stderr, "WC3: %s.%s \"%s\" needs %u numbers; the map starts without terrain fog\n", section, rows[i].key,
                text ? text : "", (unsigned)rows[i].count);
        return false;
    }
    if (value[0][0] < -1.0f || value[0][0] > 2.0f) {
        fprintf(stderr, "WC3: %s.Style %g is invalid; the map starts without terrain fog\n", section, value[0][0]);
        return false;
    }
    *fog = (wc3EnvironmentFogState_t){
        .style = (int32_t)value[0][0] + 1, /* -1, 0, 1, 2 are none, linear and the two exponential curves */
        .start = value[1][0],
        .end = value[2][0],
        .density = value[3][0],
        .color = { value[4][1] / 255.0f, value[4][2] / 255.0f, value[4][3] / 255.0f },
    };
    return true;
}

/* Publish authoritative fog state through the generic scene-presentation contract. */
void G_EnvironmentFogPublish(void) {
    wc3EnvironmentFogState_t const *fog = &level.environment_fog.active;
    char value[MAX_PATHLEN];

    /* The style is the generic fogEquation_t + 1 (0 off), so the client draws each style's own curve. */
    snprintf(value, sizeof(value), "%d %.9g %.9g %.9g %.9g %.9g %.9g",
             fog->style,
             (double)fog->start, (double)fog->end, (double)fog->density,
             (double)fog->color.x, (double)fog->color.y, (double)fog->color.z);
    if (fog->style >= WC3_ENV_FOG_HEIGHT || fog->thin || fog->over_sky) {
        size_t const used = strlen(value);
        snprintf(value + used, sizeof(value) - used, " %.9g %.9g %.9g %.9g %.9g %d", (double)fog->height.x,
                 (double)fog->height.y, (double)fog->height.z, (double)fog->height.w, (double)fog->thin, fog->over_sky);
    }
    gi.configstring(CS_SCENE_FOG, value);
}

/* A map starts in its reset target. Fix (#3131): the scene started clear, so far ground never faded to black. */
void G_EnvironmentFogInitMap(void) {
    level.environment_fog.defaults_valid = G_EnvironmentFogDefault(&level.environment_fog.defaults);
    level.environment_fog.active = level.environment_fog.defaults;
    G_EnvironmentFogPublish();
}

/* Apply one script-authored terrain-fog update and publish it to connected clients. */
void G_EnvironmentFogSet(wc3EnvironmentFogParams_t const *params) {
    wc3EnvironmentFogState_t *fog = &level.environment_fog.active;

    if (!params) return;
    fog->start = params->start;
    fog->end = params->end;
    fog->density = params->density;
    fog->color = params->color;
    fog->height = params->height;
    bool const known = params->style >= -1 && params->style < WC3_ENV_FOG_STYLES - 1;
    if (!known)
        fprintf(stderr, "WC3: SetTerrainFogEx style %d is invalid; disabling scene fog\n", params->style);
    fog->style = known ? params->style + 1 : WC3_ENV_FOG_NONE;
    G_EnvironmentFogPublish();
}

/* Restore the fog the map started in, when its row was readable. */
void G_EnvironmentFogReset(void) {
    if (!level.environment_fog.defaults_valid) {
        fprintf(stderr, "WC3: ResetTerrainFog ignored because TerrainZFog is unavailable\n");
        return;
    }
    level.environment_fog.active = level.environment_fog.defaults;
    G_EnvironmentFogPublish();
}
