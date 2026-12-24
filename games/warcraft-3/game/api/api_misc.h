#include "core/edition_rows.h"
#include "core/g_timer.h"
#include "hud/transmission_lifetime.h"
#include "hud/transmission_subtitles.h"
#include "games/warcraft-3/common/minimap.h"
#include "g_minimap_markers.h"
#include "script/game_cache.h"
#include "script/jass_ability_presentation.h"
#include "script/pawn_item_events.h"
#include "script/unit_state_death.h"
#include "player/shortcuts.h"
#include "units/item_ground.h"
#include "units/stock.h"
#include "units/unit_model.h"

extern player_t *currentplayer;

static bool TutorialTextDebugEnabledMisc(void) {
    return WC3_TUTORIAL_DEBUG_ENABLED();
}

static void TutorialTextDebugContextMisc(jass_t *j, int32_t *trigger_ordinal, cstring_t *caller) {
    jassContext_t const *context = jass_getcontext(j);
    if (trigger_ordinal)
        *trigger_ordinal = context && context->trigger ? (int32_t)(context->trigger - level.triggers) : -1L;
    if (caller)
        *caller = context && context->func ? jass_functionname(context->func) : NULL;
}

/* Converted enums are owned JASS handles; enum equality compares their uint32_t payload. */
static uint32_t JassPushEnumHandle(jass_t *j, cstring_t type, int32_t value) {
    int32_t *handle = jass_newhandle(j, sizeof(*handle), type);
    *handle = value;
    return 1;
}

static uint32_t JassPushRaceHandle(jass_t *j, int32_t value) {
    return JassPushEnumHandle(j, "race", value);
}

static uint32_t JassPushPlayerSlotStateHandle(jass_t *j, int32_t value) {
    return JassPushEnumHandle(j, "playerslotstate", value);
}

#define CONVERT_FUNC(NAME, TYPE) \
static uint32_t JassPush##NAME##Handle(jass_t *j, int32_t value) { return JassPushEnumHandle(j, #TYPE, value); } \
uint32_t Convert##NAME(jass_t *j) { \
    return JassPush##NAME##Handle(j, jass_checkinteger(j, 1)); \
}

#define MATH_FUNC(NAME, FUNC, INPUT, OUTPUT) \
uint32_t NAME(jass_t *j) { \
    return jass_push##OUTPUT(j, FUNC(jass_check##INPUT(j, 1))); \
}

uint32_t ConvertRace(jass_t *j) {
    return JassPushRaceHandle(j, jass_checkinteger(j, 1));
}
CONVERT_FUNC(AllianceType, alliancetype);
CONVERT_FUNC(RacePref, racepreference);
CONVERT_FUNC(IGameState, igamestate);
CONVERT_FUNC(FGameState, fgamestate);
CONVERT_FUNC(PlayerState, playerstate);
CONVERT_FUNC(PlayerGameResult, playergameresult);
CONVERT_FUNC(UnitState, unitstate);
CONVERT_FUNC(GameEvent, gameevent);
CONVERT_FUNC(PlayerEvent, playerevent);
/* The event enums use the numbering of common.j after the player mouse events were added. Older
 * data (1.27 War3x/War3Patch: EVENT_PLAYER_UNIT_SELL = 269) numbers the sell/owner/spell/pawn events
 * three lower, which silently bound those triggers to the wrong event. */
bool g_common_events_legacy;
static int32_t JassEventFromCommonJ(int32_t value) {
    if (g_common_events_legacy && ((value >= 269 && value <= 277) || (value >= 286 && value <= 294)))
        return value + 3;
    return value;
}
static uint32_t JassPushPlayerUnitEventHandle(jass_t *j, int32_t value) { return JassPushEnumHandle(j, "playerunitevent", value); }
uint32_t ConvertPlayerUnitEvent(jass_t *j) {
    return JassPushPlayerUnitEventHandle(j, JassEventFromCommonJ(jass_checkinteger(j, 1)));
}
CONVERT_FUNC(WidgetEvent, widgetevent);
CONVERT_FUNC(DialogEvent, dialogevent);
static uint32_t JassPushUnitEventHandle(jass_t *j, int32_t value) { return JassPushEnumHandle(j, "unitevent", value); }
uint32_t ConvertUnitEvent(jass_t *j) {
    return JassPushUnitEventHandle(j, JassEventFromCommonJ(jass_checkinteger(j, 1)));
}
CONVERT_FUNC(LimitOp, limitop);
CONVERT_FUNC(UnitType, unittype);
CONVERT_FUNC(GameSpeed, gamespeed);
CONVERT_FUNC(Placement, placement);
CONVERT_FUNC(StartLocPrio, startlocprio);
CONVERT_FUNC(GameDifficulty, gamedifficulty);
CONVERT_FUNC(GameType, gametype);
CONVERT_FUNC(MapFlag, mapflag);
CONVERT_FUNC(MapVisibility, mapvisibility);
CONVERT_FUNC(MapSetting, mapsetting);
CONVERT_FUNC(MapDensity, mapdensity);
CONVERT_FUNC(MapControl, mapcontrol);
CONVERT_FUNC(PlayerColor, playercolor);
uint32_t ConvertPlayerSlotState(jass_t *j) {
    return JassPushPlayerSlotStateHandle(j, jass_checkinteger(j, 1));
}
CONVERT_FUNC(VolumeGroup, volumegroup);
CONVERT_FUNC(CameraField, camerafield);
CONVERT_FUNC(BlendMode, blendmode);
CONVERT_FUNC(RarityControl, raritycontrol);
CONVERT_FUNC(TexMapFlags, texmapflags);
CONVERT_FUNC(FogState, fogstate);
CONVERT_FUNC(EffectType, effecttype);

MATH_FUNC(Deg2Rad, DEG2RAD, number, number);
MATH_FUNC(Rad2Deg, RAD2DEG, number, number);
/* Retail peaks stop one float short of unity. Host rounding to +/-1 changed integer projections. */
static float G_TrigPeak(float x) { return fabsf(x) == 1.0f ? copysignf(0x1.fffffep-1f, x) : x; }
uint32_t Sin(jass_t *j) { return jass_pushnumber(j, G_TrigPeak(sin(jass_checknumber(j, 1)))); }
uint32_t Cos(jass_t *j) { return jass_pushnumber(j, G_TrigPeak(cos(jass_checknumber(j, 1)))); }
MATH_FUNC(Tan, tan, number, number);
MATH_FUNC(Atan, atan, number, number);
MATH_FUNC(I2R, (float), integer, number);

/* Retail gives zero for domain and range errors. Check the double result before narrowing it to a JASS real. */
static uint32_t JassPushFiniteNumber(jass_t *j, double result) {
    return jass_pushnumber(j, fabs(result) <= FLT_MAX ? (float)result : 0.0f);
}

uint32_t Asin(jass_t *j) { return JassPushFiniteNumber(j, asin(jass_checknumber(j, 1))); }
uint32_t Acos(jass_t *j) { return JassPushFiniteNumber(j, acos(jass_checknumber(j, 1))); }
uint32_t SquareRoot(jass_t *j) { return JassPushFiniteNumber(j, sqrt(jass_checknumber(j, 1))); }

/* Negative bases keep their sign for nonnegative integer powers. Other powers use the base's magnitude. */
uint32_t Pow(jass_t *j) {
    float base = jass_checknumber(j, 1);
    float exponent = jass_checknumber(j, 2);
    if (base < 0 && (exponent < 0 || exponent != truncf(exponent)))
        base = -base;
    return JassPushFiniteNumber(j, pow(base, exponent));
}

/* A zero coordinate has no sign in retail's Atan2, including on the negative x-axis. */
uint32_t Atan2(jass_t *j) {
    float y = jass_checknumber(j, 1);
    float x = jass_checknumber(j, 2);
    return jass_pushnumber(j, atan2(y == 0 ? 0.0f : y, x == 0 ? 0.0f : x));
}

uint32_t OrderId(jass_t *j) {
    return jass_pushinteger(j, (int32_t)G_OrderId(jass_checkstring(j, 1)));
}
/* Only the order table, as retail: 'hfoo' gives a string-typed null (Blizzard.j's OrderId2StringBJ then asks
 * UnitId2String), and OrderId("footman") gives 0. */
uint32_t OrderId2String(jass_t *j) {
    cstring_t const name = G_OrderId2String((uint32_t)jass_checkinteger(j, 1));
    return name ? jass_pushstring(j, name) : jass_pushnullhandle(j, "string");
}
MATH_FUNC(UnitId, G_UnitIdByName, string, integer); /* "footman" -> 'hfoo', as GetPlayerTypedUnitCount reads it */
/* 1.29.2 knows no ability by a string (JassNoAbilityString's note, #2017): a rawcode, a name and an order all give 0,
 * and AbilityId2String gives null for every stock ability. Both used to convert the rawcode's letters. */
uint32_t AbilityId(jass_t *j) { return jass_pushinteger(j, 0); }
uint32_t AbilityId2String(jass_t *j) { return jass_pushnullhandle(j, "string"); }
/* 'hfoo' -> "footman". An id without a name gives a string-typed null, as retail does: Blizzard.j's
 * UnitId2StringBJ checks for it, it is not "", and it concatenates as nothing. */
uint32_t UnitId2String(jass_t *j) {
    cstring_t const name = G_UnitIdName((uint32_t)jass_checkinteger(j, 1));
    return name ? jass_pushstring(j, name) : jass_pushnullhandle(j, "string");
}
/* x as a float, truncated toward zero: every step of 1.29.2's S2R truncates. */
static double G_TruncFloat(double x) {
    float const f = (float)x;
    return fabs(f) > fabs(x) ? nextafterf(f, 0.0f) : f;
}
/* Build the scale separately. Multiplying the parsed digits by ten repeatedly lost
 * precision from the twelfth digit onward. The same powers yield all 38 measured tenths. */
static float G_DecimalScale(uint32_t n) {
    float scale = 1, power = 10;
    while (n) {
        if (n & 1) scale = jass_real_mul(scale, power);
        n >>= 1;
        if (n) power = jass_real_mul(power, power);
    }
    return scale;
}

/* A string as 1.29.2's S2R reads it, measured on tools/parity/probes/string-to-real.j (2026-12-13,
 * custom-map-script-contracts.md): an optional sign, digits and one '.', up to the first other character, with no
 * space before it ("  1.5" is 0, "2.5abc" 2.5, "1e3" and "1,5" 1). It keeps nine significant digits, a whole digit
 * past them multiplying by 10 and a decimal past them dropped, and scales the digits by its own tenth for the
 * decimals kept, each step truncated to float, so S2R("1.5") is 1.50000012 and S2R("0.1") differs from
 * S2R("0.10"). Past float's range, and past 37 decimals, it reads 0. This used atoi: S2R("1.5") was 1 (#973). */
static float G_StringToReal(cstring_t s) {
    bool const neg = *s == '-';
    bool point = false;
    uint32_t v = 0, sig = 0, decimals = 0, scale = 0;
    s += *s == '-' || *s == '+';
    for (; isdigit((unsigned char)*s) || (*s == '.' && !point); s++) {
        if (*s == '.')
            point = true;
        else if (sig == 9)
            scale += !point;
        else
            sig += v || *s != '0', v = v * 10 + (uint32_t)(*s - '0'), decimals += point;
    }
    if (decimals > 37 || scale > 30) return 0.0f;
    float x = (float)G_TruncFloat(v);
    if (decimals) x = jass_real_div(x, G_DecimalScale(decimals));
    if (scale) {
        float const factor = G_DecimalScale(scale);
        if ((double)x * factor > FLT_MAX) return 0.0f;
        x = jass_real_mul(x, factor);
    }
    return neg ? -x : x;
}
/* 1.29.2 clamps before narrowing. atoi could wrap and a direct real cast could overflow.
 * Double represents both integer bounds exactly, whereas float rounds INT32_MAX up to 2^31. */
static int32_t G_ClampJassInteger(double x) {
    return (int32_t)MIN(MAX(x, INT32_MIN), INT32_MAX);
}
uint32_t S2I(jass_t *j) {
    return jass_pushinteger(j, G_ClampJassInteger(strtol(jass_checkstring(j, 1), NULL, 10)));
}
MATH_FUNC(R2I, G_ClampJassInteger, number, integer);
MATH_FUNC(S2R, G_StringToReal, string, number);

uint32_t I2S(jass_t *j) {
    int32_t i = jass_checkinteger(j, 1);
    char buffer[64] = { 0 };
    snprintf(buffer, sizeof(buffer), "%d", i);
    return jass_pushstring(j, buffer);
}
/* A real as 1.29.2's R2S and R2SW print it, measured on probe r2s.w3m (2026-12-13, custom-map-script-contracts.md):
 * halves round away from zero (R2SW(2.5,0,0) is "3.0"), the decimals are counted in float (R2SW(1.2345678,0,9) is
 * "1.234567760"), at least one decimal is printed (R2SW(53,0,0) is "53.0"), and
 * width pads with spaces after the sign until the integer digits and the requested decimals fill it
 * (R2SW(53.25,8,2) is "    53.25", R2SW(-0.5,5,0) is "-    1.0"). printf's "%*.*f" did none of that. */
static void G_FormatReal(char *out, size_t size, float r, int32_t width, int32_t precision) {
    static uint32_t const scales[] = { 1, 10, 100, 1000, 10000, 100000, 1000000, 10000000, 100000000, 1000000000 };
    /* TODO: precisions past 9, infinities and NaN are not measured; 9 is the most decimals a uint32_t scale holds. */
    int32_t prec = precision < 0 ? 6 : MIN(precision, 9);
    char digits[48];
    if (!isfinite(r)) {
        snprintf(out, size, "%f", (double)r);
        return;
    }
    float const a = fabsf(r), ipart = floorf(a), scaled = (a - ipart) * (float)scales[prec];
    double whole = ipart;
    uint32_t frac = (uint32_t)(scaled + 0.5f);
    if (frac >= scales[prec]) whole += 1.0, frac -= scales[prec];
    /* Negative precision selects automatic decimals. Treating it as zero rounded 1.5 to 2.0. */
    if (precision < 0) {
        while (prec > 1 && frac % 10 == 0) {
            frac /= 10;
            prec--;
        }
    }
    /* Retail prints a signed-range integer followed by one zero per division.
     * Printing the complete binary float exposed different low decimal digits. */
    int zeros = 0;
    while (whole > INT32_MAX) {
        whole = jass_real_div((float)whole, 10.0f);
        zeros++;
    }
    int const n = snprintf(digits, sizeof(digits), "%.0f", whole) + zeros;
    memset(digits + n - zeros, '0', zeros);
    digits[n] = '\0';
    snprintf(out, size, "%s%*s%s.%0*u", r < 0 ? "-" : "", MAX(width - n - prec, 0), "", digits, MAX(prec, 1), frac);
}
uint32_t R2S(jass_t *j) {
    char buffer[64];
    G_FormatReal(buffer, sizeof(buffer), jass_checknumber(j, 1), 0, 3);
    return jass_pushstring(j, buffer);
}
uint32_t R2SW(jass_t *j) {
    char buffer[64];
    G_FormatReal(buffer, sizeof(buffer), jass_checknumber(j, 1), jass_checkinteger(j, 2), jass_checkinteger(j, 3));
    return jass_pushstring(j, buffer);
}
uint32_t SubString(jass_t *j) {
    cstring_t source = jass_checkstring(j, 1);
    int32_t start = jass_checkinteger(j, 2);
    int32_t end = jass_checkinteger(j, 3);
    int32_t len = (int32_t)strlen(source);
    /* A missing source or start past the string returns null. A valid zero-width slice is empty. */
    if (!len || start > len) return jass_pushnullhandle(j, "string");
    /* Retail returns the whole source for prefixes of 1023 bytes or more. Copying end bytes lost the tail. */
    if (start == 0 && end >= 1023) return jass_pushstring(j, source);
    if (start < 0) start = 0;
    if (end > len) end = len;
    /* Retail treats a nonnegative end before the start as an open-ended slice. */
    if (end >= 0 && end < start) end = len;
    if (start >= end) return jass_pushstring(j, "");
    int32_t n = end - start;
    char *buf = gi.MemAlloc(n + 1);
    memcpy(buf, source + start, (size_t)n);
    buf[n] = '\0';
    uint32_t result = jass_pushstring(j, buf);
    gi.MemFree(buf);
    return result;
}
/* Blizzard.j's melee texts (CRIPPLE_TIMER_HUMAN, GAMEOVER_*) are keys of the game's string table, the StringList
 * of GlobalStrings.fdf; the edition and locale archives decide which copy loads. A key the table lacks comes back
 * unchanged, as in retail, so a map may pass plain text through. */
uint32_t GetLocalizedString(jass_t *j) {
    static bool warned;
    cstring_t source = jass_checkstring(j, 1);
    if (!*source) return jass_pushnullhandle(j, "string");
    /* 3.0.1's StringIdentity, which the World Editor puts around a map's texts, is this call. */
    cstring_t const text = G_LevelString(source);
    if (text != source) return jass_pushstring(j, text);
    if (!UI_EnsureFDF("UI\\FrameDef\\GlobalStrings.fdf") && !warned)
        warned = true, fprintf(stderr, "GetLocalizedString: missing UI\\FrameDef\\GlobalStrings.fdf; keys stay raw\n");
    return jass_pushstring(j, UI_GetString(source));
}
/* Retail 1.29.2 resolves dialog button hotkeys from UI\MiscUI.txt [Hotkeys], e.g. GAMEOVER_QUIT_GAME='Q' -> 81. */
uint32_t GetLocalizedHotkey(jass_t *j) {
    cstring_t source = jass_checkstring(j, 1);
    cstring_t value = source && *source ? Stb_IniCacheFind(&game.config.misc, "Hotkeys", source) : NULL;
    if (!value) return jass_pushinteger(j, 0);
    while (*value == ' ' || *value == '\t') value++;
    if (value[0] == '\'' && value[1] && value[2] == '\'') return jass_pushinteger(j, (unsigned char)value[1]);
    if (value[0] && (!value[1] || value[1] == ' ' || value[1] == '\t' || value[1] == '/'))
        return jass_pushinteger(j, (unsigned char)value[0]);
    return jass_pushinteger(j, atoi(value));
}
/* Map-configuration natives run from config() before main(). They must mutate a
 * per-level setup snapshot initialized from war3map.w3i; level.mapinfo is
 * authoritative input and must not remain the writable runtime store. */
uint32_t SetMapName(jass_t *j) {
    strlcpy(level.setup.name, jass_checkstring(j, 1), sizeof(level.setup.name));
    return 0;
}
uint32_t SetMapDescription(jass_t *j) {
    strlcpy(level.setup.description, jass_checkstring(j, 1), sizeof(level.setup.description));
    return 0;
}
uint32_t SetTeams(jass_t *j) {
    level.setup.teams = MIN(MAX(0, jass_checkinteger(j, 1)), MAX_PLAYERS);
    return 0;
}
uint32_t SetPlayers(jass_t *j) {
    level.setup.players = MIN(MAX(0, jass_checkinteger(j, 1)), MAX_PLAYERS);
    return 0;
}
uint32_t DefineStartLocation(jass_t *j) {
    int32_t whichStartLoc = jass_checkinteger(j, 1);
    float x = jass_checknumber(j, 2);
    float y = jass_checknumber(j, 3);

    if (level.mapinfo && whichStartLoc >= 0 && whichStartLoc < MAX_PLAYERS) {
        ((mapInfo_t *)level.mapinfo)->players[whichStartLoc].startingPosition = (vec2_t){ x, y };
    }
    return 0;
}
uint32_t DefineStartLocationLoc(jass_t *j) {
    int32_t whichStartLoc = jass_checkinteger(j, 1);
    vec2_t const *whichLocation = jass_checkhandle(j, 2, "location");

    if (level.mapinfo && whichLocation &&
        whichStartLoc >= 0 && whichStartLoc < MAX_PLAYERS) {
        ((mapInfo_t *)level.mapinfo)->players[whichStartLoc].startingPosition = *whichLocation;
    }
    return 0;
}
static uint32_t JassSetStartPrioCount(jass_t *j, startLocationPriorities_t *locations) {
    int32_t loc = jass_checkinteger(j, 1), count = jass_checkinteger(j, 2);
    if (loc < 0 || loc >= MAX_PLAYERS) return 0;
    uint32_t size = MIN(MAX(0, count), MAX_START_PRIO);
    startLocationPriorities_t *list = &locations[loc];
    if (size > list->count)
        memset(list->slots + list->count, 0, (size - list->count) * sizeof(list->slots[0]));
    list->count = size;
    return 0;
}

static uint32_t JassSetStartPrio(jass_t *j, startLocationPriorities_t *locations) {
    int32_t loc = jass_checkinteger(j, 1), slot = jass_checkinteger(j, 2), other = jass_checkinteger(j, 3);
    uint32_t *priority = jass_checkhandle(j, 4, "startlocprio");
    if (loc >= 0 && loc < MAX_PLAYERS && (uint32_t)slot < locations[loc].count && priority) {
        locations[loc].slots[slot].location = other;
        locations[loc].slots[slot].priority = *priority;
    }
    return 0;
}

uint32_t SetStartLocPrioCount(jass_t *j) { return JassSetStartPrioCount(j, level.setup.start_prio); }
uint32_t SetStartLocPrio(jass_t *j) { return JassSetStartPrio(j, level.setup.start_prio); }
uint32_t SetEnemyStartLocPrioCount(jass_t *j) { return JassSetStartPrioCount(j, level.setup.enemy_start_prio); }
uint32_t SetEnemyStartLocPrio(jass_t *j) { return JassSetStartPrio(j, level.setup.enemy_start_prio); }
uint32_t GetStartLocPrioSlot(jass_t *j) {
    int32_t loc = jass_checkinteger(j, 1), slot = jass_checkinteger(j, 2);
    int32_t value = loc >= 0 && loc < MAX_PLAYERS && slot >= 0 && slot < (int32_t)level.setup.start_prio[loc].count ?
        level.setup.start_prio[loc].slots[slot].location : 0;
    return jass_pushinteger(j, value);
}
uint32_t GetStartLocPrio(jass_t *j) {
    int32_t loc = jass_checkinteger(j, 1), slot = jass_checkinteger(j, 2);
    int32_t value = loc >= 0 && loc < MAX_PLAYERS && slot >= 0 && slot < (int32_t)level.setup.start_prio[loc].count ?
        level.setup.start_prio[loc].slots[slot].priority : 0;
    return JassPushStartLocPrioHandle(j, value);
}
uint32_t SetGameTypeSupported(jass_t *j) {
    uint32_t *type = jass_checkhandle(j, 1, "gametype");
    bool value = jass_checkboolean(j, 2);
    if (type) {
        SET_FLAG(level.setup.game_types, *type, value);
    }
    return 0;
}
uint32_t SetMapFlag(jass_t *j) {
    uint32_t *flag = jass_checkhandle(j, 1, "mapflag");
    bool value = jass_checkboolean(j, 2);
    if (flag) {
        SET_FLAG(level.setup.map_flags, *flag, value);
    }
    return 0;
}
uint32_t SetGamePlacement(jass_t *j) {
    uint32_t *value = jass_checkhandle(j, 1, "placement");
    if (value) level.setup.placement = *value;
    return 0;
}
uint32_t SetGameSpeed(jass_t *j) {
    uint32_t *value = jass_checkhandle(j, 1, "gamespeed");
    if (value) G_SetGameSpeed(*value, true);
    return 0;
}
uint32_t SetGameDifficulty(jass_t *j) {
    uint32_t *value = jass_checkhandle(j, 1, "gamedifficulty");
    if (value) level.setup.difficulty = *value;
    return 0;
}
uint32_t SetResourceDensity(jass_t *j) {
    uint32_t *value = jass_checkhandle(j, 1, "mapdensity");
    if (value) level.setup.resource_density = *value;
    return 0;
}
uint32_t SetCreatureDensity(jass_t *j) {
    uint32_t *value = jass_checkhandle(j, 1, "mapdensity");
    if (value) level.setup.creature_density = *value;
    return 0;
}
uint32_t GetTeams(jass_t *j) {
    return jass_pushinteger(j, level.setup.teams);
}
uint32_t GetPlayers(jass_t *j) {
    return jass_pushinteger(j, level.setup.players);
}
uint32_t IsGameTypeSupported(jass_t *j) {
    uint32_t *type = jass_checkhandle(j, 1, "gametype");
    return jass_pushboolean(j, type && (level.setup.game_types & *type));
}
uint32_t GetGameTypeSelected(jass_t *j) {
    return JassPushGameTypeHandle(j, level.setup.game_type);
}
uint32_t IsMapFlagSet(jass_t *j) {
    uint32_t *flag = jass_checkhandle(j, 1, "mapflag");
    return jass_pushboolean(j, flag && (level.setup.map_flags & *flag));
}
uint32_t GetGamePlacement(jass_t *j) {
    return JassPushPlacementHandle(j, level.setup.placement);
}
uint32_t GetGameSpeed(jass_t *j) {
    return JassPushGameSpeedHandle(j, level.setup.speed);
}
uint32_t GetGameDifficulty(jass_t *j) {
    return JassPushGameDifficultyHandle(j, level.setup.difficulty);
}
uint32_t GetResourceDensity(jass_t *j) {
    return JassPushMapDensityHandle(j, level.setup.resource_density);
}
uint32_t GetCreatureDensity(jass_t *j) {
    return JassPushMapDensityHandle(j, level.setup.creature_density);
}
uint32_t GetStartLocationX(jass_t *j) {
    int32_t whichStartLocation = jass_checkinteger(j, 1);

    if (!level.mapinfo || whichStartLocation < 0 || whichStartLocation >= MAX_PLAYERS) {
        return jass_pushnumber(j, 0);
    }
    return jass_pushnumber(j, level.mapinfo->players[whichStartLocation].startingPosition.x);
}
uint32_t GetStartLocationY(jass_t *j) {
    int32_t whichStartLocation = jass_checkinteger(j, 1);

    if (!level.mapinfo || whichStartLocation < 0 || whichStartLocation >= MAX_PLAYERS) {
        return jass_pushnumber(j, 0);
    }
    return jass_pushnumber(j, level.mapinfo->players[whichStartLocation].startingPosition.y);
}
uint32_t GetStartLocationLoc(jass_t *j) {
    int32_t whichStartLocation = jass_checkinteger(j, 1);
    API_ALLOC(vec2_t, location);

    if (level.mapinfo && whichStartLocation >= 0 && whichStartLocation < MAX_PLAYERS) {
        *location = level.mapinfo->players[whichStartLocation].startingPosition;
    }
    return 1;
}

uint32_t CreateTimer(jass_t *j) {
    uint32_t script_id = G_AllocJassObjectId(j);
    gtimer_t *timer = G_AllocJassTimer();
    if (!timer) {
        G_ReturnNewestJassObjectId(&script_id);
        jass_rterror(j, "CreateTimer: timer registry is full");
        return 0;
    }
    timer->script_id = script_id;
    return jass_pushlighthandle(j, timer, "timer");
}
uint32_t DestroyTimer(jass_t *j) {
    gtimer_t *whichTimer = jass_checkhandle(j, 1, "timer");
    G_TimerDestroy(whichTimer);
    return 0;
}
uint32_t TimerStart(jass_t *j) {
    gtimer_t *whichTimer = jass_checkhandle(j, 1, "timer");
    float timeout = jass_checknumber(j, 2);
    bool periodic = jass_checkboolean(j, 3);
    /* Warcraft accepts null to start/reset a timer without an expiration callback. */
    jassFunc_t const *handlerFunc = jass_toboolean(j, 4) ? jass_checkcode(j, 4) : NULL;
    if (whichTimer) {
        G_TimerStart(whichTimer, G_TimerTicks(timeout), periodic, handlerFunc);
        if (timeout < 0.0f) whichTimer->negative_timeout = timeout;
    }
    return 0;
}
uint32_t TimerGetElapsed(jass_t *j) {
    gtimer_t *whichTimer = jass_checkhandle(j, 1, "timer");
    return jass_pushnumber(j, G_TimerElapsed(whichTimer, jass_getcontext(j)->timer == whichTimer));
}
uint32_t TimerGetRemaining(jass_t *j) {
    gtimer_t *whichTimer = jass_checkhandle(j, 1, "timer");
    return jass_pushnumber(j, G_TimerSeconds(G_TimerRemaining(whichTimer)));
}
uint32_t TimerGetTimeout(jass_t *j) {
    gtimer_t *whichTimer = jass_checkhandle(j, 1, "timer");
    if (!whichTimer) return jass_pushnumber(j, 0.0f);
    return jass_pushnumber(j, whichTimer->duration ? G_TimerSeconds(whichTimer->duration) : whichTimer->negative_timeout);
}
uint32_t PauseTimer(jass_t *j) {
    G_TimerPause(jass_checkhandle(j, 1, "timer")); return 0;
}
uint32_t ResumeTimer(jass_t *j) {
    G_TimerResume(jass_checkhandle(j, 1, "timer")); return 0;
}
uint32_t GetExpiredTimer(jass_t *j) {
    return jass_pushlighthandle(j, jass_getcontext(j)->timer, "timer");
}
uint32_t CreateForce(jass_t *j) {
    API_ALLOC(uint32_t, force);
    (void)force;
    return 1;
}
uint32_t ForceAddPlayer(jass_t *j) {
    uint32_t *whichForce = jass_checkhandle(j, 1, "force");
    player_t *whichPlayer = jass_checkhandle(j, 2, "player");
    if (whichForce && whichPlayer) *whichForce |= 1 << PLAYER_NUM(whichPlayer);
    return 0;
}
uint32_t ForceRemovePlayer(jass_t *j) {
    uint32_t *whichForce = jass_checkhandle(j, 1, "force");
    player_t *whichPlayer = jass_checkhandle(j, 2, "player");
    if (whichForce && whichPlayer) *whichForce &= ~(1 << PLAYER_NUM(whichPlayer));
    return 0;
}
uint32_t ForceClear(jass_t *j) {
    uint32_t *whichForce = jass_checkhandle(j, 1, "force");
    if (whichForce) *whichForce = 0;
    return 0;
}
/* A destroyed force is dead for every variable holding it, as a removed location is: ForceAddPlayer and
 * IsPlayerInForce read it as null. Emptying it alone left a force that took players again. */
uint32_t DestroyForce(jass_t *j) {
    jass_destroyownedhandle(j, 1, "force");
    return 0;
}
/* PLAYER_SLOT_STATE_EMPTY, _PLAYING or _LEFT: humans, computers and the four built-in neutrals play.
 * 1.29.2's RemovePlayer (0x4bfe20) makes the slot LEFT only for a result other than PLAYER_GAME_RESULT_VICTORY (0):
 * a winner plays on. Every removal said LEFT before, so Footmen Frenzy 9.0's leave check took the winners out of
 * GetPlayersAll() and then declared every team, the defeated ones too, the winner. */
static int32_t G_PlayerSlotState(gameClient_t const *client) {
    if (client && ((client->jass.removed && client->ps.stats[PLAYERSTATE_GAME_RESULT]) || client->jass.left)) return 2;
    /* The lobby never seats the neutrals, so checking only the W3I type reported EMPTY for all four (#1089). */
    if (client && client->ps.number >= PLAYER_NEUTRAL_AGGRESSIVE) return 1;
    return client && client->mapplayer && (client->mapplayer->playerType == kPlayerTypeHuman ||
                                           client->mapplayer->playerType == kPlayerTypeComputer);
}
/* 1.29.2 ForceEnumPlayers (0x490840 -> 0x5019d0) walks players 0-23, never the neutrals, and skips a player whose slot
 * state (the player's +0x2d0, which GetPlayerSlotState at 0x494980 returns) is EMPTY; a player who left stays in.
 * GetPlayersAll() is that force. It took all sixteen players before, so Footmen Frenzy 5.4 gave the empty slots and
 * the neutrals spawning barracks, and 9.0's leave check killed Neutral Passive's taverns every five seconds. The walk
 * ends at the map's own players: a classic map's are 0-11, and its engine players 12-23 are no slot of it. */
static bool G_ForcePlayerExists(gameClient_t const *client) {
    return client->ps.number < MapInfo_NeutralSlot(level.mapinfo) && G_PlayerSlotState(client);
}
/* Force filters bind each candidate as GetFilterPlayer(); limits count accepted
 * players, matching group enumeration rather than limiting candidates tested. */
uint32_t ForceEnumPlayers(jass_t *j) {
    uint32_t *whichForce = jass_checkhandle(j, 1, "force");
    jassFunc_t const *filter = jass_checkhandle(j, 2, "boolexpr");
    if (!whichForce) return 0;
    FOR_LOOP(i, game.max_clients)
        if (G_ForcePlayerExists(game.clients + i) && jass_evaluateplayerexpr(j, filter, &game.clients[i].ps))
            *whichForce |= 1u << game.clients[i].ps.number;
    return 0;
}
uint32_t ForceEnumPlayersCounted(jass_t *j) {
    uint32_t *whichForce = jass_checkhandle(j, 1, "force");
    jassFunc_t const *filter = jass_checkhandle(j, 2, "boolexpr");
    int32_t countLimit = jass_checkinteger(j, 3);
    if (!whichForce || countLimit <= 0) return 0;
    FOR_LOOP(i, game.max_clients) {
        player_t *player = &game.clients[i].ps;
        if (G_ForcePlayerExists(game.clients + i) && jass_evaluateplayerexpr(j, filter, player))
            *whichForce |= 1u << player->number, countLimit--;
        if (!countLimit) break;
    }
    return 0;
}
uint32_t ForceEnumAllies(jass_t *j) {
    uint32_t *whichForce = jass_checkhandle(j, 1, "force");
    player_t *whichPlayer = jass_checkhandle(j, 2, "player");
    jassFunc_t const *filter = jass_checkhandle(j, 3, "boolexpr");
    if (!whichForce || !whichPlayer) return 0;
    /* Retail replaces the roster. OR alone kept enemies from a previous query. */
    *whichForce = 0;
    /* A player is its own ally (G_PlayerTreatsPlayerAsAlly, as IsPlayerAlly); the alliance table has no entry for a
     * player and itself, so GetPlayersAllies(Player(0)) left Player 0 out (Cube Defense's host got no gold).
     * 1.29.2 walks ForceEnumPlayers' players and runs the filter before the alliance test (probe
     * force-enum-empty-slots.j: both filters ran twice with two players in the game). Every player of the map was
     * walked, so BattleShips PRO counted its empty user slots as human allies and paid a lone captain 2 gold, not 5. */
    FOR_LOOP(i, game.max_clients) {
        player_t *player = &game.clients[i].ps;
        if (G_ForcePlayerExists(game.clients + i) && jass_evaluateplayerexpr(j, filter, player) &&
            G_PlayerTreatsPlayerAsAlly(whichPlayer->number, player->number))
            *whichForce |= 1u << player->number;
    }
    return 0;
}
uint32_t ForceEnumEnemies(jass_t *j) {
    uint32_t *whichForce = jass_checkhandle(j, 1, "force");
    player_t *whichPlayer = jass_checkhandle(j, 2, "player");
    jassFunc_t const *filter = jass_checkhandle(j, 3, "boolexpr");
    if (!whichForce || !whichPlayer) return 0;
    *whichForce = 0; /* As for allies, discard previous members before adding the matches. */
    FOR_LOOP(i, game.max_clients) { /* the walk of ForceEnumAllies: an empty slot or a neutral is no enemy either */
        player_t *player = &game.clients[i].ps;
        if (G_ForcePlayerExists(game.clients + i) && jass_evaluateplayerexpr(j, filter, player) &&
            !G_PlayerTreatsPlayerAsAlly(whichPlayer->number, player->number))
            *whichForce |= 1u << player->number;
    }
    return 0;
}
uint32_t ForForce(jass_t *j) {
    extern player_t *currentenumplayer;
    uint32_t *whichForce = jass_checkhandle(j, 1, "force");
    jassFunc_t const *callback = jass_checkcode(j, 2);
    player_t *previous = currentenumplayer;

    if (!whichForce || !callback) {
        return 0;
    }
    FOR_LOOP(i, MAX_PLAYERS) {
        if (!(*whichForce & (1 << i))) {
            continue;
        }
        currentenumplayer = G_GetPlayerByNumber(i);
        if (!currentenumplayer) {
            continue;
        }
        jass_pushfunction(j, callback);
        jass_call(j, 0);
    }
    currentenumplayer = previous;
    return 0;
}
uint32_t IsUnitInRegion(jass_t *j) {
    region_t const *whichRegion = G_RegionFromHandle(jass_checkhandle(j, 1, "region"));
    edict_t const *whichUnit = jass_checkhandle(j, 2, "unit");
    return jass_pushboolean(j, whichRegion && whichUnit && G_RegionContains(whichRegion, &whichUnit->s.origin2));
}
uint32_t IsPointInRegion(jass_t *j) {
    region_t const *whichRegion = G_RegionFromHandle(jass_checkhandle(j, 1, "region"));
    vec2_t point = { jass_checknumber(j, 2), jass_checknumber(j, 3) };
    return jass_pushboolean(j, whichRegion && G_RegionContains(whichRegion, &point));
}
uint32_t IsLocationInRegion(jass_t *j) {
    region_t const *whichRegion = G_RegionFromHandle(jass_checkhandle(j, 1, "region"));
    vec2_t const *whichLocation = jass_checkhandle(j, 2, "location");
    return jass_pushboolean(j, whichRegion && whichLocation && G_RegionContains(whichRegion, whichLocation));
}
/* Return the loaded terrain bounds so Blizzard.j's GetEntireMapRect can enumerate every map unit. */
uint32_t GetWorldBounds(jass_t *j) {
    API_ALLOC(box2_t, rect);
    *rect = CM_GetWorldBounds();
    return 1;
}
/* Null outside a filter, also in a trigger's condition and action (1.29.2, event-filters.j). It gave the trigger unit. */
uint32_t GetFilterUnit(jass_t *j) { return jass_pushlighthandle(j, jass_getcontext(j)->filter_unit, "unit"); }
uint32_t GetEnumUnit(jass_t *j) {
    extern edict_t *currentenumunit;
    return jass_pushlighthandle(j, currentenumunit, "unit");
}
uint32_t GetFilterDestructable(jass_t *j) {
    extern edict_t *currentdestructable;
    return jass_pushlighthandle(j, currentdestructable, "destructable");
}
uint32_t GetEnumDestructable(jass_t *j) {
    extern edict_t *currentdestructable;
    return jass_pushlighthandle(j, currentdestructable, "destructable");
}
uint32_t GetFilterPlayer(jass_t *j) {
    return jass_pushlighthandle(j, jass_getcontext(j)->playerState, "player");
}
uint32_t GetEnumPlayer(jass_t *j) {
    extern player_t *currentenumplayer;
    return jass_pushlighthandle(j, currentenumplayer, "player");
}
uint32_t ExecuteFunc(jass_t *j) {
    jassContext_t context = *jass_getcontext(j);
    context.func = jass_functionbyname(j, jass_checkstring(j, 1));
    /* Retail ignores a missing name and runs an exact match immediately, up to its first wait. */
    if (context.func)
        jass_resume(j, jass_startcoroutine(j, &context));
    return 0;
}
uint32_t newthread(jass_t *j) {
    jassFunc_t const *func = jass_checkcode(j, 1);
    jassContext_t context = *jass_getcontext(j);
    context.func = func;
    jass_startcoroutine(j, &context);
    return 0;
}
uint32_t And(jass_t *j) {
    return jass_pushboolexpr(j, jass_makeboolexpr('&', jass_checkhandle(j, 1, "boolexpr"), jass_checkhandle(j, 2, "boolexpr")), "boolexpr");
}
uint32_t Or(jass_t *j) {
    return jass_pushboolexpr(j, jass_makeboolexpr('|', jass_checkhandle(j, 1, "boolexpr"), jass_checkhandle(j, 2, "boolexpr")), "boolexpr");
}
uint32_t Not(jass_t *j) {
    return jass_pushboolexpr(j, jass_makeboolexpr('!', jass_checkhandle(j, 1, "boolexpr"), NULL), "boolexpr");
}
uint32_t Condition(jass_t *j) {
    jassFunc_t const *func = jass_checkcode(j, 1);
    return jass_pushboolexpr(j, func, "conditionfunc");
}
/* The function's next Condition() or Filter() is a new object with a new number. 1.29.2 gives the old one to another
 * object only when DestroyBoolExpr ended it (handle-reuse-when.j "bool-"). All three did nothing here. */
static uint32_t destroy_expression(jass_t *j, bool reuse) {
    jassNumber_t const number = jass_handlenumber(j, 1);
    uint32_t *const slot = jass_functionnumber(jass_checkhandle(j, 1, "boolexpr"));
    if (slot && *slot == number.id && jass_numbers.Life(number.id) == number.life) *slot = 0;
    if (reuse) jass_endhandlenumber(j, 1);
    return 0;
}
uint32_t DestroyCondition(jass_t *j) { return destroy_expression(j, false); }
uint32_t Filter(jass_t *j) {
    /* Like Condition(): wrap the code as a boolexpr handle so enumeration
     * natives (GroupEnumUnitsInRect, ForceEnum*, etc.) can evaluate it per
     * candidate via jass_evaluateboolexpr.  Was a stub returning null, which
     * made every Filter()-based enum match everything (e.g. GetUnitsInRectOf-
     * Player returned all players' units, polluting victory/kill-count groups). */
    jassFunc_t const *func = jass_checkcode(j, 1);
    return jass_pushboolexpr(j, func, "filterfunc");
}
uint32_t DestroyFilter(jass_t *j) { return destroy_expression(j, false); }
uint32_t DestroyBoolExpr(jass_t *j) { return destroy_expression(j, true); }
uint32_t GetEventGameState(jass_t *j) {
    return jass_pushnullhandle(j, "gamestate");
}
uint32_t GetWinningPlayer(jass_t *j) {
    return jass_pushnullhandle(j, "player");
}
/* An event's own unit getter answers the trigger unit only in its own events. 1.29.2 gives null from GetOrderedUnit,
 * GetDyingUnit and the other per-event getters in a trigger of another event; they all read the shared trigger unit
 * and returned it in any event, so a trigger shared by two events took the wrong branch on "GetXxxUnit() != null"
 * (#1736). eventRange_t is a family's player-unit range and unit range of common.j values, both inclusive. */
typedef struct { EVENTTYPE plo, phi, ulo, uhi; } eventRange_t;
#define UNIT_EVENTS(F, L) \
    ((eventRange_t){ EVENT_PLAYER_UNIT_##F, EVENT_PLAYER_UNIT_##L, EVENT_UNIT_##F, EVENT_UNIT_##L })
#define HERO_EVENTS(F, L) \
    ((eventRange_t){ EVENT_PLAYER_HERO_##F, EVENT_PLAYER_HERO_##L, EVENT_UNIT_HERO_##F, EVENT_UNIT_HERO_##L })
static bool G_EventIn(jass_t *j, eventRange_t r) {
    EVENTTYPE t = jass_getcontext(j)->eventType;
    return (t >= r.plo && t <= r.phi) || (t >= r.ulo && t <= r.uhi);
}
static uint32_t JassPushEventUnit(jass_t *j, bool own) {
    return jass_pushlighthandle(j, own ? jass_getcontext(j)->unit : NULL, "unit");
}
/* A widget is pushed as what it is, which decides what a hashtable entry of it loads as. */
static uint32_t JassPushWidget(jass_t *j, edict_t *widget) {
    cstring_t type = "widget";
    if (G_IsItem(widget)) type = "item";
    else if (G_IsDestructable(widget)) type = "destructable";
    else if (widget && widget->unit_state) type = "unit";
    return jass_pushlighthandle(j, widget, type);
}
uint32_t GetEnteringUnit(jass_t *j) {
    return JassPushEventUnit(j, jass_getcontext(j)->eventType == EVENT_GAME_ENTER_REGION);
}
uint32_t GetLeavingUnit(jass_t *j) {
    return JassPushEventUnit(j, jass_getcontext(j)->eventType == EVENT_GAME_LEAVE_REGION);
}
uint32_t GetTriggeringTrackable(jass_t *j) {
    return jass_pushnullhandle(j, "trackable");
}
uint32_t GetClickedButton(jass_t *j) {
    return jass_pushlighthandle(j, G_JassDialogButtonById(jass_getcontext(j)->dialog_button_id), "button");
}
uint32_t GetClickedDialog(jass_t *j) {
    return jass_pushlighthandle(j, G_JassDialogById(jass_getcontext(j)->dialog_id), "dialog");
}
uint32_t GetLevelingUnit(jass_t *j) { return JassPushEventUnit(j, G_EventIn(j, HERO_EVENTS(LEVEL, LEVEL))); }
uint32_t GetLearningUnit(jass_t *j) { return JassPushEventUnit(j, G_EventIn(j, HERO_EVENTS(SKILL, SKILL))); }
uint32_t GetLearnedSkill(jass_t *j) {
    return jass_pushinteger(j, jass_getcontext(j)->eventValue);
}
uint32_t GetLearnedSkillLevel(jass_t *j) {
    jassContext_t const *context = jass_getcontext(j);
    return jass_pushinteger(j, context->unit ? (int32_t)G_UnitAbilityLevel(context->unit, (uint32_t)context->eventValue) : 0);
}
uint32_t GetRevivableUnit(jass_t *j) { return JassPushEventUnit(j, G_EventIn(j, HERO_EVENTS(REVIVABLE, REVIVABLE))); }
uint32_t GetRevivingUnit(jass_t *j) {
    return JassPushEventUnit(j, G_EventIn(j, HERO_EVENTS(REVIVE_START, REVIVE_FINISH)));
}
uint32_t GetAttacker(jass_t *j) {
    return jass_pushlighthandle(j, jass_getcontext(j)->source, "unit");
}
uint32_t GetRescuer(jass_t *j) {
    bool const own = G_EventIn(j, UNIT_EVENTS(RESCUED, RESCUED));
    return jass_pushlighthandle(j, own ? jass_getcontext(j)->source : NULL, "unit");
}
uint32_t GetDyingUnit(jass_t *j) { return JassPushEventUnit(j, G_EventIn(j, UNIT_EVENTS(DEATH, DEATH))); }
uint32_t GetKillingUnit(jass_t *j) {
    return jass_pushlighthandle(j, jass_getcontext(j)->source, "unit");
}
uint32_t GetDecayingUnit(jass_t *j) { return JassPushEventUnit(j, G_EventIn(j, UNIT_EVENTS(DECAY, DECAY))); }
/* The three construction getters answer in any construction event; a unit's own events have no construct start. */
static uint32_t JassPushConstructUnit(jass_t *j) {
    eventRange_t r = { EVENT_PLAYER_UNIT_CONSTRUCT_START, EVENT_PLAYER_UNIT_CONSTRUCT_FINISH,
                       EVENT_UNIT_CONSTRUCT_CANCEL, EVENT_UNIT_CONSTRUCT_FINISH };
    return JassPushEventUnit(j, G_EventIn(j, r));
}
uint32_t GetConstructingStructure(jass_t *j) { return JassPushConstructUnit(j); }
uint32_t GetCancelledStructure(jass_t *j) { return JassPushConstructUnit(j); }
uint32_t GetConstructedStructure(jass_t *j) { return JassPushConstructUnit(j); }
uint32_t GetResearchingUnit(jass_t *j) {
    return JassPushEventUnit(j, G_EventIn(j, UNIT_EVENTS(RESEARCH_START, RESEARCH_FINISH)));
}
uint32_t GetResearched(jass_t *j) {
    return jass_pushinteger(j, jass_getcontext(j)->eventValue);
}
/* Train start and finish carry the trainee as the event source; a cancel has freed its trainee and carries the
 * rawcode as the event value (s_train.c). The triggering unit is the producer, never the trained type. */
uint32_t GetTrainedUnitType(jass_t *j) {
    jassContext_t const *context = jass_getcontext(j);
    return jass_pushinteger(j, context->source ? (int32_t)context->source->class_id : context->eventValue);
}
uint32_t GetTrainedUnit(jass_t *j) {
    /* Only FINISH exposes a unit in 1.29.2. START leaked the hidden queue entry to scripts
     * and CANCEL substituted the producer when there was no source. */
    bool const finished = G_EventIn(j, UNIT_EVENTS(TRAIN_FINISH, TRAIN_FINISH));
    return jass_pushlighthandle(j, finished ? jass_getcontext(j)->source : NULL, "unit");
}
uint32_t GetDetectedUnit(jass_t *j) { return JassPushEventUnit(j, G_EventIn(j, UNIT_EVENTS(DETECTED, DETECTED))); }
uint32_t GetSummoningUnit(jass_t *j) { return JassPushEventUnit(j, G_EventIn(j, UNIT_EVENTS(SUMMON, SUMMON))); }
uint32_t GetSummonedUnit(jass_t *j) {
    return jass_pushlighthandle(j, jass_getcontext(j)->source, "unit");
}
/* The loaded unit is the trigger unit and its holder the event's source (S_CargoPublishLoaded, #3073). */
uint32_t GetTransportUnit(jass_t *j) {
    bool const loaded = G_EventIn(j, UNIT_EVENTS(LOADED, LOADED));
    return jass_pushlighthandle(j, loaded ? jass_getcontext(j)->source : NULL, "unit");
}
uint32_t GetLoadedUnit(jass_t *j) { return JassPushEventUnit(j, G_EventIn(j, UNIT_EVENTS(LOADED, LOADED))); }
/* GetChangingUnit/GetChangingUnitPrevOwner read ownership-change event context.
 * eventValue carries prev_owner+1; zero means no change context.
 * GetChangingUnit is null in any other event, as in 1.29.2: it returned the trigger unit in a death event, so every
 * World Editor drop function ("GetChangingUnit() != null" -> previous owner must be Neutral Hostile) dropped
 * nothing (#1727). */
uint32_t GetChangingUnit(jass_t *j) {
    jassContext_t const *ctx = jass_getcontext(j);
    bool change = ctx->eventType == EVENT_UNIT_CHANGE_OWNER || ctx->eventType == EVENT_PLAYER_UNIT_CHANGE_OWNER;
    return jass_pushlighthandle(j, change ? ctx->unit : NULL, "unit");
}
uint32_t GetChangingUnitPrevOwner(jass_t *j) {
    int32_t val = jass_getcontext(j)->eventValue;
    player_t *player = val > 0 ? G_GetPlayerByNumber((uint32_t)(val - 1)) : NULL;
    return jass_pushlighthandle(j, player, "player");
}
uint32_t GetManipulatingUnit(jass_t *j) {
    bool own = G_EventIn(j, UNIT_EVENTS(DROP_ITEM, USE_ITEM)) || G_EventIn(j, UNIT_EVENTS(PAWN_ITEM, PAWN_ITEM));
    return JassPushEventUnit(j, own);
}
uint32_t GetOrderedUnit(jass_t *j) {
    return JassPushEventUnit(j, G_EventIn(j, UNIT_EVENTS(ISSUED_ORDER, ISSUED_TARGET_ORDER)));
}
uint32_t GetIssuedOrderId(jass_t *j) {
    return jass_pushinteger(j, jass_getcontext(j)->eventValue);
}
uint32_t GetOrderPointX(jass_t *j) {
    return jass_pushnumber(j, jass_getcontext(j)->point.x);
}
uint32_t GetOrderPointY(jass_t *j) {
    return jass_pushnumber(j, jass_getcontext(j)->point.y);
}
uint32_t GetOrderPointLoc(jass_t *j) {
    API_ALLOC(vec2_t, location);
    *location = jass_getcontext(j)->point;
    return 1;
}
uint32_t GetOrderTarget(jass_t *j) { return JassPushWidget(j, jass_getcontext(j)->source); }
uint32_t GetOrderTargetDestructable(jass_t *j) {
    edict_t *target = jass_getcontext(j)->source;
    return target && G_IsDestructable(target) ?
        jass_pushlighthandle(j, target, "destructable") : jass_pushnullhandle(j, "destructable");
}
uint32_t GetOrderTargetUnit(jass_t *j) {
    edict_t *target = jass_getcontext(j)->source;
    return target && (target->svflags & SVF_MONSTER) ?
        jass_pushlighthandle(j, target, "unit") : jass_pushnullhandle(j, "unit");
}

uint32_t GetSpellAbilityUnit(jass_t *j) {
    return JassPushEventUnit(j, G_EventIn(j, UNIT_EVENTS(SPELL_CHANNEL, SPELL_ENDCAST)));
}
uint32_t GetSpellAbilityId(jass_t *j) {
    return jass_pushinteger(j, jass_getcontext(j)->eventValue);
}
static uint32_t JassPushAbility(jass_t *j, edict_t const *owner, uint32_t code); /* api_abilityfield.h */
uint32_t GetSpellAbility(jass_t *j) {
    uint32_t const code = (uint32_t)jass_getcontext(j)->eventValue;
    return JassPushAbility(j, jass_getcontext(j)->unit, code);
}
uint32_t GetSpellTargetUnit(jass_t *j) {
    edict_t *target = jass_getcontext(j)->source;
    return target && (target->svflags & SVF_MONSTER) ?
        jass_pushlighthandle(j, target, "unit") : jass_pushnullhandle(j, "unit");
}
uint32_t GetSpellTargetDestructable(jass_t *j) {
    edict_t *target = jass_getcontext(j)->source;
    return target && G_IsDestructable(target) ?
        jass_pushlighthandle(j, target, "destructable") : jass_pushnullhandle(j, "destructable");
}
uint32_t GetSpellTargetItem(jass_t *j) {
    edict_t *target = jass_getcontext(j)->source;
    return target && G_IsItem(target) ?
        jass_pushlighthandle(j, target, "item") : jass_pushnullhandle(j, "item");
}
uint32_t GetSpellTargetX(jass_t *j) {
    jassContext_t const *ctx = jass_getcontext(j);
    return jass_pushnumber(j, ctx->hasPoint ? ctx->point.x : 0.0f);
}
uint32_t GetSpellTargetY(jass_t *j) {
    jassContext_t const *ctx = jass_getcontext(j);
    return jass_pushnumber(j, ctx->hasPoint ? ctx->point.y : 0.0f);
}
uint32_t GetSpellTargetLoc(jass_t *j) {
    jassContext_t const *ctx = jass_getcontext(j);
    API_ALLOC(vec2_t, location);
    *location = ctx->hasPoint ? ctx->point : (vec2_t){ 0.0f, 0.0f };
    return 1;
}
uint32_t GetEventPlayerState(jass_t *j) {
    jassContext_t const *ctx = jass_getcontext(j);
    return ctx->eventType == EVENT_PLAYER_STATE_LIMIT ? JassPushPlayerStateHandle(j, ctx->eventValue)
                                                      : jass_pushnullhandle(j, "playerstate");
}
/* Retail 1.29.2 retains each chat event's text and matched pattern per trigger context (even across
 * TriggerSleepAction) and returns null outside a chat event (#2760). */
uint32_t GetEventPlayerChatString(jass_t *j) {
    cstring_t text = jass_getcontext(j)->chatString;
    return text ? jass_pushstring(j, text) : jass_pushnullhandle(j, "string");
}
uint32_t GetEventPlayerChatStringMatched(jass_t *j) {
    cstring_t matched = jass_getcontext(j)->chatMatched;
    return matched ? jass_pushstring(j, matched) : jass_pushnullhandle(j, "string");
}
uint32_t GetEventUnitState(jass_t *j) {
    return jass_pushnullhandle(j, "unitstate");
}
uint32_t GetEventDamage(jass_t *j) {
    jassDamageEvent_t const *ev = G_CurrentDamageEvent();
    return jass_pushnumber(j, ev ? ev->damage : jass_getcontext(j)->eventAmount);
}
uint32_t GetEventDamageSource(jass_t *j) {
    jassDamageEvent_t const *ev = G_CurrentDamageEvent();
    return jass_pushlighthandle(j, ev ? ev->source : jass_getcontext(j)->source, "unit");
}
uint32_t BlzSetEventDamage(jass_t *j) {
    float const amount = jass_checknumber(j, 1);
    jassDamageEvent_t *ev = G_CurrentDamageEvent();
    if (ev) ev->damage = amount;
    return 0;
}
uint32_t BlzGetEventIsAttack(jass_t *j) {
    jassDamageEvent_t const *ev = G_CurrentDamageEvent();
    return jass_pushboolean(j, ev ? ev->is_attack : jass_getcontext(j)->eventIsAttack != 0);
}
uint32_t BlzGetEventDamageTarget(jass_t *j) {
    jassDamageEvent_t const *ev = G_CurrentDamageEvent();
    return jass_pushlighthandle(j, ev ? ev->target : jass_getcontext(j)->unit, "unit");
}
uint32_t BlzGetEventAttackType(jass_t *j) {
    jassDamageEvent_t const *ev = G_CurrentDamageEvent();
    return JassPushEnumHandle(j, "attacktype", ev ? (int32_t)ev->attack_type : 0);
}
uint32_t BlzGetEventDamageType(jass_t *j) {
    jassDamageEvent_t const *ev = G_CurrentDamageEvent();
    return JassPushEnumHandle(j, "damagetype", ev ? (int32_t)ev->damage_type : 0);
}
uint32_t BlzGetEventWeaponType(jass_t *j) {
    jassDamageEvent_t const *ev = G_CurrentDamageEvent();
    return JassPushEnumHandle(j, "weapontype", ev ? (int32_t)ev->weapon_type : 0);
}
uint32_t BlzSetEventAttackType(jass_t *j) {
    uint32_t const *val = jass_checkhandle(j, 1, "attacktype");
    jassDamageEvent_t *ev = G_CurrentDamageEvent();
    if (!ev || !val) return jass_pushboolean(j, false);
    ev->attack_type = *val;
    return jass_pushboolean(j, true);
}
uint32_t BlzSetEventDamageType(jass_t *j) {
    uint32_t const *val = jass_checkhandle(j, 1, "damagetype");
    jassDamageEvent_t *ev = G_CurrentDamageEvent();
    if (!ev || !val) return jass_pushboolean(j, false);
    ev->damage_type = *val;
    return jass_pushboolean(j, true);
}
uint32_t BlzSetEventWeaponType(jass_t *j) {
    uint32_t const *val = jass_checkhandle(j, 1, "weapontype");
    jassDamageEvent_t *ev = G_CurrentDamageEvent();
    if (!ev || !val) return jass_pushboolean(j, false);
    ev->weapon_type = *val;
    return jass_pushboolean(j, true);
}
/* Script names use the localized profile Name first for items and the first level name for upgrades. An ability of the
 * other edition keeps its text in the files, and 1.29.2 does not read it (#3054). */
uint32_t GetObjectName(jass_t *j) {
    uint32_t id = (uint32_t)jass_checkinteger(j, 1);
    cstring_t name = NULL;
    if (id && !G_EditionHides(id)) {
        name = G_UnitProfile(id)->name;
        if (!name || !*name) {
            name = G_DataConfigValue(GetClassName(id), "Name");
            if (!name || !*name)
                name = G_ItemData(id)->displayName;
            else if (G_UpgradeData(id)->id == id)
                name = G_StringForLevel(name, 1);
        }
    }
    return jass_pushstring(j, name && *name ? G_LevelString(name) : "Default string");
}
/* Sell, sell item and pawn item: the ranges stay one event wide, since change owner sits between sell and sell item. */
uint32_t GetSellingUnit(jass_t *j) {
    bool own = G_EventIn(j, UNIT_EVENTS(SELL, SELL)) || G_EventIn(j, UNIT_EVENTS(SELL_ITEM, SELL_ITEM));
    return JassPushEventUnit(j, own || G_EventIn(j, UNIT_EVENTS(PAWN_ITEM, PAWN_ITEM)));
}
uint32_t GetBuyingUnit(jass_t *j) {
    jassContext_t const *context = jass_getcontext(j);
    if (G_IsPawnItemEvent(context->eventType)) {
        edict_t *shop = context->soldUnit;
        return jass_pushlighthandle(j, shop && shop->inuse && !G_IsDeferredFree(shop) &&
            shop->spawn_time == context->soldUnitSpawnTime ? shop : NULL, "unit");
    }
    return jass_pushlighthandle(j, context->soldUnit && G_IsDropItemEvent(context->eventType) ? NULL : context->source, "unit");
}
uint32_t GetSoldUnit(jass_t *j) {
    jassContext_t const *context = jass_getcontext(j);
    edict_t *unit = context && !G_IsPawnItemEvent(context->eventType) && !G_IsDropItemEvent(context->eventType)
        ? context->soldUnit : NULL;
    return jass_pushlighthandle(j, unit && unit->inuse &&
        unit->spawn_time == context->soldUnitSpawnTime ? unit : NULL, "unit");
}
uint32_t GetSoldItem(jass_t *j) {
    jassContext_t const *context = jass_getcontext(j);
    if (G_IsPawnItemEvent(context->eventType))
        return jass_pushlighthandle(j, G_ShopItemBeingPawned(context->source) ? context->source : NULL, "item");
    if (context->soldUnit && G_IsDropItemEvent(context->eventType)) return jass_pushnullhandle(j, "item");
    return jass_pushlighthandle(j, eventsolditem, "item");
}
uint32_t StringLength(jass_t *j) {
    cstring_t s = jass_checkstring(j, 1);
    return jass_pushinteger(j, s ? (int32_t)strlen(s) : 0);
}
uint32_t StringCase(jass_t *j) {
    cstring_t source = jass_checknullablestring(j, 1);
    bool upper = jass_checkboolean(j, 2);
    char buf[1024];
    uint32_t i, n;
    if (!source) return jass_pushnullhandle(j, "string");
    n = (uint32_t)strlen(source);
    if (n >= sizeof(buf)) n = sizeof(buf) - 1;
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)source[i];
        buf[i] = (char)(upper ? toupper(c) : tolower(c));
    }
    buf[n] = '\0';
    return jass_pushstring(j, buf);
}
uint32_t GetEventDetectingPlayer(jass_t *j) {
    return jass_pushnullhandle(j, "player");
}
/* ACQUIRED_TARGET's and TARGET_IN_RANGE's target is the event source; it returned the triggering unit (#1216). */
uint32_t GetEventTargetUnit(jass_t *j) { return jass_pushlighthandle(j, jass_getcontext(j)->source, "unit"); }
uint32_t GetWidgetLife(jass_t *j) {
    edict_t *whichWidget = jass_checkhandle(j, 1, "widget");
    return jass_pushnumber(j, whichWidget ? whichWidget->health.value : 0);
}
uint32_t SetWidgetLife(jass_t *j) {
    edict_t *whichWidget = jass_checkhandle(j, 1, "widget");
    float newLife = jass_checknumber(j, 2);
    if (G_IsItem(whichWidget)) {
        G_SetItemLife(whichWidget, newLife);
    } else if (G_IsDestructable(whichWidget)) {
        /* As SetDestructableLife. It wrote the life alone, so a dead tree with 30 life stayed fallen (tree-restore.j). */
        G_SetDestructableLife(whichWidget, newLife);
        G_RunEventsNow();
    } else if (whichWidget) {
        G_JassSetUnitLife(whichWidget, newLife);
    }
    return 0;
}
uint32_t GetWidgetX(jass_t *j) {
    edict_t *whichWidget = jass_checkhandle(j, 1, "widget");
    return jass_pushnumber(j, whichWidget ? whichWidget->s.origin.x : 0);
}
uint32_t GetWidgetY(jass_t *j) {
    edict_t *whichWidget = jass_checkhandle(j, 1, "widget");
    return jass_pushnumber(j, whichWidget ? whichWidget->s.origin.y : 0);
}
uint32_t GetFoodMade(jass_t *j) {
    int32_t unitId = jass_checkinteger(j, 1);
    UnitBalance_t const *balance = G_UnitBalance((uint32_t)unitId);
    return jass_pushinteger(j, balance ? balance->foodMade : 0);
}
uint32_t GetFoodUsed(jass_t *j) {
    int32_t unitId = jass_checkinteger(j, 1);
    UnitBalance_t const *balance = G_UnitBalance((uint32_t)unitId);
    return jass_pushinteger(j, balance ? balance->foodUsed : 0);
}

uint32_t EndGame(jass_t *j) {
    bool doScoreScreen = jass_checkboolean(j, 1);
    G_RequestEndGame(doScoreScreen);
    return 0;
}
uint32_t ChangeLevel(jass_t *j) {
    cstring_t newLevel = jass_checkstring(j, 1);
    bool doScoreScreen = jass_checkboolean(j, 2);
    G_RequestChangeLevel(newLevel, doScoreScreen);
    return 0;
}
uint32_t RestartGame(jass_t *j) {
    bool doScoreScreen = jass_checkboolean(j, 1);
    G_RequestRestartGame(doScoreScreen);
    return 0;
}
uint32_t ReloadGame(jass_t *j) {
    return 0;
}
uint32_t DoNotSaveReplay(jass_t *j) { /* TODO: replay recording not yet implemented */ return 0; }
uint32_t SaveGame(jass_t *j) {
    cstring_t name = jass_checkstring(j, 1);
    if (!G_RequestScriptSaveGame(name))
        fprintf(stderr, "WC3 SaveGame: invalid, inaccessible, or already pending save\n");
    return 0;
}
uint32_t LoadGame(jass_t *j) {
    cstring_t name = jass_checkstring(j, 1);
    (void)jass_checkboolean(j, 2); /* doScoreScreen: not presented yet */
    if (!G_RequestScriptLoadGame(name))
        fprintf(stderr, "WC3 LoadGame: invalid, missing, or conflicting scripted save\n");
    return 0;
}
uint32_t SetCampaignMenuRace(jass_t *j) {
    int32_t const *race = jass_checkhandle(j, 1, "race");
    /* Only the four campaign races have a matching registered menu command. */
    int32_t value = 0;
    if (race) value = *race;
    if (race && value >= 1 && value <= 4) level.campaign_menu_race = value;
    return 0;
}
static void set_minimap_ally_color_state(uint16_t value) {
    if (currentplayer) {
        G_SetMinimapAllyColor(PLAYER_CLIENT(currentplayer), value);
        return;
    }
    FOR_LOOP(i, game.max_clients) G_SetMinimapAllyColor(&game.clients[i], value);
}

uint32_t GetAllyColorFilterState(jass_t *j) {
    API_EACH_PLAYER(GetAllyColorFilterState);
    return jass_pushinteger(j, currentplayer->stats[WC3_PLAYERSTAT_MINIMAP_ALLY_COLOR]);
}
uint32_t SetAllyColorFilterState(jass_t *j) {
    int32_t state = jass_checkinteger(j, 1);
    state = MAX(WC3_MINIMAP_ALLY_COLOR_PLAYERS, MIN(state, WC3_MINIMAP_ALLY_COLOR_WORLD));
    set_minimap_ally_color_state((uint16_t)state);
    return 0;
}
/* The minimap's creep-camp display, like the ally-colour filter, is each player's own: a currentplayer call sets
 * that player's, any other call every player's. */
uint32_t GetCreepCampFilterState(jass_t *j) {
    API_EACH_PLAYER(GetCreepCampFilterState);
    return jass_pushboolean(j, G_CreepCampMarkersShown(PLAYER_NUM(currentplayer)));
}
uint32_t SetCreepCampFilterState(jass_t *j) {
    bool const shown = jass_checkboolean(j, 1);
    G_SetCreepCampMarkersShown(currentplayer ? (int32_t)PLAYER_NUM(currentplayer) : -1, shown);
    return 0;
}
uint32_t EnableMinimapFilterButtons(jass_t *j) { (void)jass_checkboolean(j, 1); (void)jass_checkboolean(j, 2); return 0; }
uint32_t EnableDragSelect(jass_t *j) { (void)jass_checkboolean(j, 1); (void)jass_checkboolean(j, 2); return 0; }
uint32_t EnablePreSelect(jass_t *j) { (void)jass_checkboolean(j, 1); (void)jass_checkboolean(j, 2); return 0; }
uint32_t EnableSelect(jass_t *j) { (void)jass_checkboolean(j, 1); (void)jass_checkboolean(j, 2); return 0; }
/* Each player's own too. It did nothing here, so a map's allied Heroes always left three places free (#3046). */
uint32_t SetReservedLocalHeroButtons(jass_t *j) {
    G_SetReservedHeroButtons(currentplayer ? (int32_t)PLAYER_NUM(currentplayer) : -1, jass_checkinteger(j, 1));
    return 0;
}
uint32_t CopySaveGame(jass_t *j) {
    cstring_t source = jass_checkstring(j, 1);
    cstring_t target = jass_checkstring(j, 2);
    return jass_pushboolean(j, gi.EditStorage(GAME_STORAGE_SCRIPT_SAVE, GAME_STORAGE_COPY, source, target));
}
uint32_t GetSaveBasicFilename(jass_t *j) {
    return jass_pushstring(j, G_GetSaveBasicFilename());
}
uint32_t SaveGameExists(jass_t *j) {
    cstring_t name = jass_checkstring(j, 1);
    return jass_pushboolean(j, Game_StoragePath(&gi, GAME_STORAGE_SCRIPT_SAVE, GAME_STORAGE_PROBE, name, NULL, 0));
}
uint32_t RenameSaveDirectory(jass_t *j) {
    cstring_t source = jass_checkstring(j, 1);
    cstring_t target = jass_checkstring(j, 2);
    return jass_pushboolean(j, gi.EditStorage(GAME_STORAGE_SCRIPT_SAVE, GAME_STORAGE_RENAME, source, target));
}
uint32_t RemoveSaveDirectory(jass_t *j) {
    cstring_t name = jass_checkstring(j, 1);
    return jass_pushboolean(j, gi.EditStorage(GAME_STORAGE_SCRIPT_SAVE, GAME_STORAGE_REMOVE, name, NULL));
}
/* The loaded W3E supplies the palette rawcode and ground variation where these natives returned zero. */
uint32_t GetTerrainType(jass_t *j) {
    vec2_t const point = { jass_checknumber(j, 1), jass_checknumber(j, 2) };
    return jass_pushinteger(j, CM_W3GroundTypeAtPoint(&point));
}
uint32_t GetTerrainVariance(jass_t *j) {
    vec2_t const point = { jass_checknumber(j, 1), jass_checknumber(j, 2) };
    return jass_pushinteger(j, CM_W3GroundVariationAtPoint(&point));
}
uint32_t IsPointBlighted(jass_t *j) {
    vec2_t point = { jass_checknumber(j, 1), jass_checknumber(j, 2) };
    return jass_pushboolean(j, G_IsPointBlighted(&point));
}
/* PATHING_TYPE_* (common.j) to the war3map.wpm bit that forbids it, or 0 when there is none. ANY, PEONHARVESTPATHING,
 * BLIGHTPATHING and AMPHIBIOUSPATHING have no single bit; what retail reads for them has not been measured, so each is
 * reported once and answers "pathable" without changing anything. */
static uint8_t TerrainPathingBit(jass_t *j, int index) {
    static uint8_t const bits[] = { [1] = WC3_PATH_UNWALKABLE, [2] = WC3_PATH_UNFLYABLE, [3] = WC3_PATH_UNBUILDABLE,
                                    [6] = WC3_PATH_UNSWIMMABLE, [7] = 0 };
    static uint32_t reported;
    uint32_t const *type = jass_checkhandle(j, index, "pathingtype");
    if (!type) return 0;
    if (*type < sizeof(bits) && bits[*type]) return bits[*type];
    if (*type < 32 && !(reported & (1u << *type))) {
        reported |= 1u << *type;
        fprintf(stderr, "WC3 terrain pathing: pathing type %u is not supported\n", (unsigned)*type);
    }
    return 0;
}
/* Retail answers true where the type may NOT pass: DotA 6.78c's walkability helper returns the negation. The answer
 * reads the map's terrain pathing (war3map.wpm, its doodads, and the script's own edits), not units, buildings or
 * destructables. Nothing stands off the map. */
uint32_t IsTerrainPathable(jass_t *j) {
    vec2_t const at = { jass_checknumber(j, 1), jass_checknumber(j, 2) };
    uint8_t const bit = TerrainPathingBit(j, 3);
    uint8_t flags;
    if (!CM_GetTerrainPathingFlagsAt(&at, &flags)) return jass_pushboolean(j, true);
    return jass_pushboolean(j, flags & bit);
}
/* false blocks the type in the 32-unit pathing cell at (x, y) and true opens it; Castle Fight walls its lanes so. */
uint32_t SetTerrainPathable(jass_t *j) {
    vec2_t const at = { jass_checknumber(j, 1), jass_checknumber(j, 2) };
    uint8_t const bit = TerrainPathingBit(j, 3);
    bool const open = jass_checkboolean(j, 4);
    if (bit && !G_SetTerrainPathable(&at, bit, !open))
        fprintf(stderr, "WC3 SetTerrainPathable: (%.0f, %.0f) is off the map\n", at.x, at.y);
    return 0;
}
static uint32_t TerrainDeformEmit(jass_t *j, terrainDeform_t *deformation) {
    uint32_t id = G_SendTerrainDeformation(deformation);
    uint32_t *handle = jass_newhandle(j, sizeof(*handle), "terraindeformation");
    if (!handle) return 1;
    *handle = id;
    return 1;
}

uint32_t TerrainDeformCrater(jass_t *j) {
    return TerrainDeformEmit(j, &MAKE(terrainDeform_t, .type = TERRAIN_DEFORM_CRATER,
        .crater = { .origin = { jass_checknumber(j, 1), jass_checknumber(j, 2) },
                    .radius = jass_checknumber(j, 3), .depth = jass_checknumber(j, 4) },
        .duration_ms = MAX(0, jass_checkinteger(j, 5)),
        .flags = jass_checkboolean(j, 6) ? TERRAIN_DEFORM_PERMANENT : 0));
}
uint32_t TerrainDeformRipple(jass_t *j) {
    return TerrainDeformEmit(j, &MAKE(terrainDeform_t, .type = TERRAIN_DEFORM_RIPPLE,
        .ripple = { .origin = { jass_checknumber(j, 1), jass_checknumber(j, 2) },
                    .radius = jass_checknumber(j, 3), .depth = jass_checknumber(j, 4),
                    .space_waves = jass_checknumber(j, 7), .time_waves = jass_checknumber(j, 8),
                    .radius_start = jass_checknumber(j, 9) },
        .duration_ms = MAX(0, jass_checkinteger(j, 5)), .count = MAX(0, jass_checkinteger(j, 6)),
        .flags = jass_checkboolean(j, 10) ? TERRAIN_DEFORM_LIMIT_NEGATIVE : 0));
}
/* The native's integer trailTime is the wave's lifetime. */
uint32_t TerrainDeformWave(jass_t *j) {
    return TerrainDeformEmit(j, &MAKE(terrainDeform_t, .type = TERRAIN_DEFORM_WAVE,
        .wave = { .origin = { jass_checknumber(j, 1), jass_checknumber(j, 2) },
                  .dir = { jass_checknumber(j, 3), jass_checknumber(j, 4) },
                  .distance = jass_checknumber(j, 5), .speed = jass_checknumber(j, 6),
                  .radius = jass_checknumber(j, 7), .depth = jass_checknumber(j, 8) },
        .duration_ms = MAX(0, jass_checkinteger(j, 9)), .count = MAX(0, jass_checkinteger(j, 10))));
}
uint32_t TerrainDeformRandom(jass_t *j) {
    return TerrainDeformEmit(j, &MAKE(terrainDeform_t, .type = TERRAIN_DEFORM_RANDOM,
        .random = { .origin = { jass_checknumber(j, 1), jass_checknumber(j, 2) },
                    .radius = jass_checknumber(j, 3), .min_delta = jass_checknumber(j, 4),
                    .max_delta = jass_checknumber(j, 5) },
        .duration_ms = MAX(0, jass_checkinteger(j, 6)), .update_ms = MAX(0, jass_checkinteger(j, 7))));
}
uint32_t TerrainDeformStop(jass_t *j) {
    uint32_t *handle = jass_checkhandle(j, 1, "terraindeformation");
    int32_t fade_ms = MAX(0, jass_checkinteger(j, 2));
    if (handle) G_StopTerrainDeformation(*handle, (uint32_t)fade_ms);
    return 0;
}
uint32_t TerrainDeformStopAll(jass_t *j) {
    (void)j;
    G_StopAllTerrainDeformations();
    return 0;
}
uint32_t SetCampaignMenuRaceEx(jass_t *j) {
    //int32_t campaignIndex = jass_checkinteger(j, 1); /* TODO: wire to campaign UI */
    return 0;
}
uint32_t ForceCampaignSelectScreen(jass_t *j) {
    G_RequestCampaignSelect();
    return 0;
}
uint32_t SyncSelections(jass_t *j) {
    return 0;
}
/* TriggerSyncStart / TriggerSyncReady wait until every player's game reached the same point, before game-cache data
 * is synced. One authoritative script has nothing to wait for. */
uint32_t TriggerSyncStart(jass_t *j) { (void)j; return 0; }
uint32_t TriggerSyncReady(jass_t *j) { (void)j; return 0; }
uint32_t SetFloatGameState(jass_t *j) {
    uint32_t *whichFloatGameState = jass_checkhandle(j, 1, "fgamestate");
    float value = jass_checknumber(j, 2);
    if (whichFloatGameState && *whichFloatGameState == WC3_GAME_STATE_TIME_OF_DAY)
        G_SetScriptTimeOfDay(value);
    return 0;
}
uint32_t GetFloatGameState(jass_t *j) {
    uint32_t *whichFloatGameState = jass_checkhandle(j, 1, "fgamestate");
    if (whichFloatGameState && *whichFloatGameState == WC3_GAME_STATE_TIME_OF_DAY)
        return jass_pushnumber(j, G_GetTimeOfDay());
    return jass_pushnumber(j, 0);
}
uint32_t SetIntegerGameState(jass_t *j) {
    //handle_t whichIntegerGameState = jass_checkhandle(j, 1, "igamestate");
    //int32_t value = jass_checkinteger(j, 2);
    return 0;
}
uint32_t GetIntegerGameState(jass_t *j) {
    //handle_t whichIntegerGameState = jass_checkhandle(j, 1, "igamestate");
    return jass_pushinteger(j, 0);
}
uint32_t SetTutorialCleared(jass_t *j) {
    bool cleared = jass_checkboolean(j, 1);
    G_CampaignProgressSetTutorialCleared(cleared);
    return 0;
}
uint32_t SetMissionAvailable(jass_t *j) {
    int32_t campaignNumber = jass_checkinteger(j, 1);
    int32_t missionNumber = jass_checkinteger(j, 2);
    bool available = jass_checkboolean(j, 3);
    G_CampaignProgressSetMissionAvailable(campaignNumber, missionNumber, available);
    return 0;
}
uint32_t SetCampaignAvailable(jass_t *j) {
    int32_t campaignNumber = jass_checkinteger(j, 1);
    bool available = jass_checkboolean(j, 2);
    G_CampaignProgressSetCampaignAvailable(campaignNumber, available);
    return 0;
}
uint32_t SetCustomCampaignButtonVisible(jass_t *j) {
    int32_t whichButton = jass_checkinteger(j, 1);
    bool visible = jass_checkboolean(j, 2);
    G_CustomCampaignSetButtonVisible(whichButton, visible);
    return 0;
}
uint32_t GetCustomCampaignButtonVisible(jass_t *j) {
    return jass_pushboolean(j, G_CustomCampaignButtonVisible(jass_checkinteger(j, 1)));
}
uint32_t SetOpCinematicAvailable(jass_t *j) {
    //int32_t campaignNumber = jass_checkinteger(j, 1);
    //bool available = jass_checkboolean(j, 2);
    return 0;
}
uint32_t SetEdCinematicAvailable(jass_t *j) {
    //int32_t campaignNumber = jass_checkinteger(j, 1);
    //bool available = jass_checkboolean(j, 2);
    return 0;
}
uint32_t GetDefaultDifficulty(jass_t *j) {
    return JassPushGameDifficultyHandle(j, level.setup.default_difficulty);
}
uint32_t SetDefaultDifficulty(jass_t *j) {
    uint32_t *difficulty = jass_checkhandle(j, 1, "gamedifficulty");
    if (difficulty) level.setup.default_difficulty = MIN(*difficulty, 3);
    return 0;
}
uint32_t DialogCreate(jass_t *j) {
    return jass_pushlighthandle(j, G_JassDialogCreate(), "dialog");
}
uint32_t DialogDestroy(jass_t *j) {
    G_JassDialogDestroy(G_JassDialog(jass_checkhandle(j, 1, "dialog")));
    return 0;
}
uint32_t DialogSetAsync(jass_t *j) {
    /* Compatibility extension. Standard dialogs remain authoritative. */
    return 0;
}
uint32_t DialogClear(jass_t *j) {
    G_JassDialogClear(G_JassDialog(jass_checkhandle(j, 1, "dialog")));
    return 0;
}
uint32_t DialogSetMessage(jass_t *j) {
    jassDialog_t *dialog = G_JassDialog(jass_checkhandle(j, 1, "dialog"));
    cstring_t message = jass_checkstring(j, 2);
    G_JassDialogSetMessage(dialog, message);
    return 0;
}
uint32_t DialogAddButton(jass_t *j) {
    jassDialog_t *dialog = G_JassDialog(jass_checkhandle(j, 1, "dialog"));
    cstring_t text = jass_checkstring(j, 2);
    int32_t hotkey = jass_checkinteger(j, 3);
    jassDialogButtonOptions_t options = { .hotkey = hotkey };
    return jass_pushlighthandle(j, G_JassDialogAddButton(dialog, text, &options), "button");
}
uint32_t DialogAddQuitButton(jass_t *j) {
    jassDialog_t *dialog = G_JassDialog(jass_checkhandle(j, 1, "dialog"));
    bool score = jass_checkboolean(j, 2);
    cstring_t text = jass_checkstring(j, 3);
    int32_t hotkey = jass_checkinteger(j, 4);
    jassDialogButtonOptions_t options = { .hotkey = hotkey, .quit = true, .score_screen = score };
    return jass_pushlighthandle(j, G_JassDialogAddButton(dialog, text, &options), "button");
}
uint32_t DialogDisplay(jass_t *j) {
    player_t *player = jass_checkhandle(j, 1, "player");
    jassDialog_t *dialog = G_JassDialog(jass_checkhandle(j, 2, "dialog"));
    bool visible = jass_checkboolean(j, 3);
    G_JassDialogDisplay(player, dialog, visible);
    return 0;
}
uint32_t InitGameCache(jass_t *j) {
    API_ALLOC(ggamecache_t, gamecache);
    G_GameCacheInit(gamecache, jass_checkstring(j, 1));
    return 1;
}
uint32_t DisableRestartMission(jass_t *j) {
    (void)j;
    return 0;
}
uint32_t SaveGameCache(jass_t *j) {
    ggamecache_t *cache = jass_checkhandle(j, 1, "gamecache");
    return jass_pushboolean(j, G_GameCacheSave(cache));
}
/* A game-cache store made in one player's context (a GetLocalPlayer() branch, or a run per player for a per-player
 * argument) went into that machine's own cache in 1.29.2, and SyncStored* then gave every machine the host's value.
 * The server's one cache stands in for the host machine's, so such a store lands only from the host's context, the
 * player whose client is the server's own; a guest's store stays on the guest's machine. Every lane's store used to
 * land and the last, Player(27)'s, won: the GetHost idiom (store GetPlayerId(GetLocalPlayer()) + 1, sync, read) named
 * "Player 28" Troll And Elves' map chooser where retail named the host. A dedicated server has no host machine.
 * Preload's file is the host machine's too. */
static bool G_OnHostMachine(void) {
    edict_t *ent = currentplayer ? PLAYER_ENT(currentplayer) : NULL;
    return !currentplayer || (ent && gi.ClientIsLocal(ent));
}
uint32_t StoreInteger(jass_t *j) {
    ggamecache_t *cache = jass_checkhandle(j, 1, "gamecache");
    if (G_OnHostMachine()) G_GameCacheStoreInteger(cache, jass_checkstring(j, 2), jass_checkstring(j, 3), jass_checkinteger(j, 4));
    return 0;
}
uint32_t StoreReal(jass_t *j) {
    ggamecache_t *cache = jass_checkhandle(j, 1, "gamecache");
    if (G_OnHostMachine()) G_GameCacheStoreReal(cache, jass_checkstring(j, 2), jass_checkstring(j, 3), jass_checknumber(j, 4));
    return 0;
}
uint32_t StoreBoolean(jass_t *j) {
    ggamecache_t *cache = jass_checkhandle(j, 1, "gamecache");
    if (G_OnHostMachine()) G_GameCacheStoreBoolean(cache, jass_checkstring(j, 2), jass_checkstring(j, 3), jass_checkboolean(j, 4));
    return 0;
}
/* StoreUnit and StoreString answer whether the store succeeded; a guest's store succeeds on the guest's machine. */
uint32_t StoreUnit(jass_t *j) {
    ggamecache_t *cache = jass_checkhandle(j, 1, "gamecache");
    edict_t *unit = jass_checkhandle(j, 4, "unit");
    return jass_pushboolean(j, !G_OnHostMachine() || G_GameCacheStoreUnit(cache, jass_checkstring(j, 2), jass_checkstring(j, 3), unit));
}
uint32_t StoreString(jass_t *j) {
    ggamecache_t *cache = jass_checkhandle(j, 1, "gamecache");
    return jass_pushboolean(j, !G_OnHostMachine() || G_GameCacheStoreString(cache, jass_checkstring(j, 2), jass_checkstring(j, 3), jass_checkstring(j, 4)));
}
uint32_t SyncStoredInteger(jass_t *j) {
    (void)jass_checkhandle(j, 1, "gamecache");
    (void)jass_checkstring(j, 2);
    (void)jass_checkstring(j, 3);
    return 0;
}
uint32_t SyncStoredReal(jass_t *j) {
    (void)jass_checkhandle(j, 1, "gamecache");
    (void)jass_checkstring(j, 2);
    (void)jass_checkstring(j, 3);
    return 0;
}
uint32_t SyncStoredBoolean(jass_t *j) {
    (void)jass_checkhandle(j, 1, "gamecache");
    (void)jass_checkstring(j, 2);
    (void)jass_checkstring(j, 3);
    return 0;
}
uint32_t SyncStoredUnit(jass_t *j) {
    (void)jass_checkhandle(j, 1, "gamecache");
    (void)jass_checkstring(j, 2);
    (void)jass_checkstring(j, 3);
    return 0;
}
uint32_t SyncStoredString(jass_t *j) {
    (void)jass_checkhandle(j, 1, "gamecache");
    (void)jass_checkstring(j, 2);
    (void)jass_checkstring(j, 3);
    return 0;
}
uint32_t HaveStoredInteger(jass_t *j) {
    ggamecache_t *cache = jass_checkhandle(j, 1, "gamecache");
    return jass_pushboolean(j, G_GameCacheHave(cache, jass_checkstring(j, 2), jass_checkstring(j, 3), GAMECACHE_INTEGER));
}
uint32_t HaveStoredReal(jass_t *j) {
    ggamecache_t *cache = jass_checkhandle(j, 1, "gamecache");
    return jass_pushboolean(j, G_GameCacheHave(cache, jass_checkstring(j, 2), jass_checkstring(j, 3), GAMECACHE_REAL));
}
uint32_t HaveStoredBoolean(jass_t *j) {
    ggamecache_t *cache = jass_checkhandle(j, 1, "gamecache");
    return jass_pushboolean(j, G_GameCacheHave(cache, jass_checkstring(j, 2), jass_checkstring(j, 3), GAMECACHE_BOOLEAN));
}
uint32_t HaveStoredUnit(jass_t *j) {
    ggamecache_t *cache = jass_checkhandle(j, 1, "gamecache");
    return jass_pushboolean(j, G_GameCacheHave(cache, jass_checkstring(j, 2), jass_checkstring(j, 3), GAMECACHE_UNIT));
}
uint32_t HaveStoredString(jass_t *j) {
    ggamecache_t *cache = jass_checkhandle(j, 1, "gamecache");
    return jass_pushboolean(j, G_GameCacheHave(cache, jass_checkstring(j, 2), jass_checkstring(j, 3), GAMECACHE_STRING));
}
uint32_t FlushGameCache(jass_t *j) {
    G_GameCacheFlush(jass_checkhandle(j, 1, "gamecache"));
    jass_endhandlenumber(j, 1);
    return 0;
}
uint32_t FlushStoredMission(jass_t *j) {
    G_GameCacheFlushMission(jass_checkhandle(j, 1, "gamecache"), jass_checkstring(j, 2));
    return 0;
}
uint32_t FlushStoredInteger(jass_t *j) {
    G_GameCacheFlushEntry(jass_checkhandle(j, 1, "gamecache"), jass_checkstring(j, 2), jass_checkstring(j, 3), GAMECACHE_INTEGER);
    return 0;
}
uint32_t FlushStoredReal(jass_t *j) {
    G_GameCacheFlushEntry(jass_checkhandle(j, 1, "gamecache"), jass_checkstring(j, 2), jass_checkstring(j, 3), GAMECACHE_REAL);
    return 0;
}
uint32_t FlushStoredBoolean(jass_t *j) {
    G_GameCacheFlushEntry(jass_checkhandle(j, 1, "gamecache"), jass_checkstring(j, 2), jass_checkstring(j, 3), GAMECACHE_BOOLEAN);
    return 0;
}
uint32_t FlushStoredUnit(jass_t *j) {
    G_GameCacheFlushEntry(jass_checkhandle(j, 1, "gamecache"), jass_checkstring(j, 2), jass_checkstring(j, 3), GAMECACHE_UNIT);
    return 0;
}
uint32_t FlushStoredString(jass_t *j) {
    G_GameCacheFlushEntry(jass_checkhandle(j, 1, "gamecache"), jass_checkstring(j, 2), jass_checkstring(j, 3), GAMECACHE_STRING);
    return 0;
}
uint32_t GetStoredInteger(jass_t *j) {
    ggamecache_t *cache = jass_checkhandle(j, 1, "gamecache");
    return jass_pushinteger(j, G_GameCacheGetInteger(cache, jass_checkstring(j, 2), jass_checkstring(j, 3)));
}
uint32_t GetStoredReal(jass_t *j) {
    ggamecache_t *cache = jass_checkhandle(j, 1, "gamecache");
    return jass_pushnumber(j, G_GameCacheGetReal(cache, jass_checkstring(j, 2), jass_checkstring(j, 3)));
}
uint32_t GetStoredBoolean(jass_t *j) {
    ggamecache_t *cache = jass_checkhandle(j, 1, "gamecache");
    return jass_pushboolean(j, G_GameCacheGetBoolean(cache, jass_checkstring(j, 2), jass_checkstring(j, 3)));
}
uint32_t GetStoredString(jass_t *j) {
    ggamecache_t *cache = jass_checkhandle(j, 1, "gamecache");
    cstring_t text = G_GameCacheGetString(cache, jass_checkstring(j, 2), jass_checkstring(j, 3));
    return text ? jass_pushstring(j, text) : jass_pushnullhandle(j, "string");
}
uint32_t RestoreUnit(jass_t *j) {
    ggamecache_t *cache = jass_checkhandle(j, 1, "gamecache");
    cstring_t mission = jass_checkstring(j, 2);
    cstring_t key = jass_checkstring(j, 3);
    player_t *player = jass_checkhandle(j, 4, "player");
    vec2_t location = { jass_checknumber(j, 5), jass_checknumber(j, 6) };
    float facing = jass_checknumber(j, 7);
    edict_t *unit;

    if (!cache || !player) return jass_pushnullhandle(j, "unit");
    unit = G_GameCacheRestoreUnit(cache, mission, key, PLAYER_NUM(player), &location, facing);
    return unit ? jass_pushlighthandle(j, unit, "unit") : jass_pushnullhandle(j, "unit");
}
uint32_t GetRandomInt(jass_t *j) {
    int32_t lowBound = jass_checkinteger(j, 1);
    int32_t highBound = jass_checkinteger(j, 2);
    /* 1.29.2 (#1198): equal bounds draw nothing; reversed ones draw once, counting up from the low bound. Native used
     * to return the low bound for both without drawing, which shifted every later draw. */
    if (lowBound == highBound) return jass_pushinteger(j, lowBound);
    if (level.setup.direct_random) return jass_pushinteger(j, G_DirectInteger(lowBound, highBound));
    return jass_pushinteger(j, (int32_t)((uint32_t)lowBound + (uint32_t)(G_Rand() % G_RandomWidth(lowBound, highBound))));
}
uint32_t GetRandomReal(jass_t *j) {
    float lowBound = jass_checknumber(j, 1);
    float highBound = jass_checknumber(j, 2);
    /* As GetRandomInt: reversed bounds draw once and count up from the low bound by |high - low| (1.29.2, #1198). */
    if (lowBound == highBound) return jass_pushnumber(j, lowBound);
    if (level.setup.direct_random) {
        /* Real draws use the same word's low 23 mantissa bits. Retail truncates each real operation. */
        double const fraction = (G_DirectDraw() & 0x7fffffu) / 8388608.0;
        double const range = fabs(G_TruncFloat((double)highBound - lowBound));
        return jass_pushnumber(j, (float)G_TruncFloat(lowBound + G_TruncFloat(fraction * range)));
    }
    float t = (float)G_Rand() / (float)G_RAND_MAX;
    return jass_pushnumber(j, lowBound + t * fabsf(highBound - lowBound));
}
/* TODO: the pool stays empty and PlaceRandomUnit places nothing. It is a handle so that it takes its number. */
uint32_t CreateUnitPool(jass_t *j) {
    jass_newhandle(j, sizeof(uint32_t), "unitpool");
    return 1;
}
uint32_t DestroyUnitPool(jass_t *j) {
    jass_destroyownedhandle(j, 1, "unitpool");
    return 0;
}
uint32_t UnitPoolAddUnitType(jass_t *j) {
    //handle_t whichPool = jass_checkhandle(j, 1, "unitpool");
    //int32_t unitId = jass_checkinteger(j, 2);
    //float weight = jass_checknumber(j, 3);
    return 0;
}
uint32_t UnitPoolRemoveUnitType(jass_t *j) {
    //handle_t whichPool = jass_checkhandle(j, 1, "unitpool");
    //int32_t unitId = jass_checkinteger(j, 2);
    return 0;
}
uint32_t PlaceRandomUnit(jass_t *j) {
    //handle_t whichPool = jass_checkhandle(j, 1, "unitpool");
    //mapPlayer_t *forWhichPlayer = jass_checkhandle(j, 2, "player");
    //float x = jass_checknumber(j, 3);
    //float y = jass_checknumber(j, 4);
    //float facing = jass_checknumber(j, 5);
    return jass_pushnullhandle(j, "unit");
}
/* Item pools are JASS-owned handles. Keep entries inline so destroying a pool
 * or discarding the script VM cannot leak separately allocated entry buffers. */
#define WC3_ITEM_POOL_MAX_TYPES 256

typedef struct {
    uint32_t type_id;
    float weight;
} jassItemPoolEntry_t;

typedef struct {
    uint32_t count;
    jassItemPoolEntry_t entries[WC3_ITEM_POOL_MAX_TYPES];
} jassItemPool_t;

uint32_t CreateItemPool(jass_t *j) {
    jassItemPool_t *pool = jass_newhandle(j, sizeof(*pool), "itempool");
    if (!pool) return 1; /* jass_newhandle already pushed the handle */
    memset(pool, 0, sizeof(*pool));
    return 1;
}
uint32_t DestroyItemPool(jass_t *j) {
    jass_destroyownedhandle(j, 1, "itempool");
    return 0;
}
uint32_t ItemPoolAddItemType(jass_t *j) {
    jassItemPool_t *pool = jass_checkhandle(j, 1, "itempool");
    uint32_t type_id = (uint32_t)jass_checkinteger(j, 2);
    float weight = jass_checknumber(j, 3);
    uint32_t i;
    if (!pool || !type_id || !isfinite(weight) || weight <= 0)
        return 0;
    for (i = 0; i < pool->count; ++i) {
        if (pool->entries[i].type_id == type_id) {
            pool->entries[i].weight = weight;
            return 0;
        }
    }
    if (pool->count < WC3_ITEM_POOL_MAX_TYPES) {
        pool->entries[pool->count++] = (jassItemPoolEntry_t){ type_id, weight };
    }
    return 0;
}
uint32_t ItemPoolRemoveItemType(jass_t *j) {
    jassItemPool_t *pool = jass_checkhandle(j, 1, "itempool");
    uint32_t type_id = (uint32_t)jass_checkinteger(j, 2);
    uint32_t i;
    if (!pool) return 0;
    for (i = 0; i < pool->count; ++i) {
        if (pool->entries[i].type_id == type_id) {
            memmove(&pool->entries[i], &pool->entries[i + 1],
                (pool->count - i - 1) * sizeof(pool->entries[0]));
            --pool->count;
            return 0;
        }
    }
    return 0;
}
uint32_t PlaceRandomItem(jass_t *j) {
    jassItemPool_t *pool = jass_checkhandle(j, 1, "itempool");
    float x = jass_checknumber(j, 2);
    float y = jass_checknumber(j, 3);
    double total = 0, roll;
    uint32_t i, selected = 0;
    edict_t *item;
    if (!pool) return jass_pushnullhandle(j, "item");
    for (i = 0; i < pool->count; ++i) {
        /* Invalid types must not consume probability mass. */
        ItemData_t const *data = G_ItemData(pool->entries[i].type_id);
        if (data && data->file) total += pool->entries[i].weight;
    }
    if (total <= 0) return jass_pushnullhandle(j, "item");
    roll = ((double)G_Rand() / ((double)G_RAND_MAX + 1.0)) * total;
    for (i = 0; i < pool->count; ++i) {
        ItemData_t const *data = G_ItemData(pool->entries[i].type_id);
        if (!data || !data->file) continue;
        selected = pool->entries[i].type_id;
        roll -= pool->entries[i].weight;
        if (roll < 0) break;
    }
    if (!selected) return jass_pushnullhandle(j, "item");
    vec2_t const at = G_ItemGround(&MAKE(vec2_t, x, y));
    item = SP_SpawnAtLocation(selected, 0, &at);
    return item ? jass_pushlighthandle(j, item, "item") : jass_pushnullhandle(j, "item");
}
uint32_t ChooseRandomCreep(jass_t *j) {
    //int32_t level = jass_checkinteger(j, 1);
    return jass_pushinteger(j, 0);
}
uint32_t ChooseRandomNPBuilding(jass_t *j) {
    return jass_pushinteger(j, 0);
}

uint32_t SetAllItemTypeSlots(jass_t *j) {
    G_SetAllStockSlots(true, jass_checkinteger(j, 1));
    return 0;
}

uint32_t SetAllUnitTypeSlots(jass_t *j) {
    G_SetAllStockSlots(false, jass_checkinteger(j, 1));
    return 0;
}

uint32_t SetItemTypeSlots(jass_t *j) {
    G_SetStockSlots(jass_checkhandle(j, 1, "unit"), true, jass_checkinteger(j, 2));
    return 0;
}

uint32_t SetUnitTypeSlots(jass_t *j) {
    G_SetStockSlots(jass_checkhandle(j, 1, "unit"), false, jass_checkinteger(j, 2));
    return 0;
}

uint32_t AddItemToStock(jass_t *j) {
    G_AddItemStock(jass_checkhandle(j, 1, "unit"), (uint32_t)jass_checkinteger(j, 2),
                   jass_checkinteger(j, 3), jass_checkinteger(j, 4));
    return 0;
}

uint32_t AddItemToAllStock(jass_t *j) {
    G_AddItemStockAll((uint32_t)jass_checkinteger(j, 1), jass_checkinteger(j, 2), jass_checkinteger(j, 3));
    return 0;
}

uint32_t RemoveItemFromStock(jass_t *j) {
    G_RemoveItemStock(jass_checkhandle(j, 1, "unit"), (uint32_t)jass_checkinteger(j, 2));
    return 0;
}

uint32_t RemoveItemFromAllStock(jass_t *j) {
    G_RemoveItemStockAll((uint32_t)jass_checkinteger(j, 1));
    return 0;
}

uint32_t AddUnitToStock(jass_t *j) {
    G_AddUnitStock(jass_checkhandle(j, 1, "unit"), (uint32_t)jass_checkinteger(j, 2),
                   jass_checkinteger(j, 3), jass_checkinteger(j, 4));
    return 0;
}

uint32_t AddUnitToAllStock(jass_t *j) {
    G_AddUnitStockAll((uint32_t)jass_checkinteger(j, 1), jass_checkinteger(j, 2), jass_checkinteger(j, 3));
    return 0;
}

uint32_t RemoveUnitFromStock(jass_t *j) {
    G_RemoveUnitStock(jass_checkhandle(j, 1, "unit"), (uint32_t)jass_checkinteger(j, 2));
    return 0;
}

uint32_t RemoveUnitFromAllStock(jass_t *j) {
    G_RemoveUnitStockAll((uint32_t)jass_checkinteger(j, 1));
    return 0;
}

/* `old` is ChooseRandomItem, the Reign of Chaos native: any class, matched on oldLevel ("Level (Unclassified)"), the
 * levels 0 to 10 The Frozen Throne kept when it reclassified Level to 0 to 8; ChooseRandomItemEx matches Level and
 * class. Fix: ChooseRandomItem matched Level like the Ex native, so level 1 also drew the Level 1 permanents (clsd,
 * rag1, rin1, rst1) beside the four oldLevel 1 tomes, and levels 9 and 10 drew nothing. */
/* What a random item has to be. The last five are 3.0's; `filtered` is false for the natives that know nothing of them. */
#define ITEM_TYPE_ANY 8 // itemtype and up; 1.29.2's ITEM_TYPE_ANY, which is 9 since 3.0 put the type Equipment in at 7
typedef struct {
    int32_t level;
    uint32_t type;
    bool old; /* by ItemData's oldLevel */
    bool filtered, any_morph, any_random;
    uint32_t worn, tag;
} randomItem_t;

static bool JassRandomItemEligible(ItemData_t const *row, randomItem_t const *want) {
    if ((want->old ? row->oldLevel : row->level) != want->level || (!row->pickRandom && !want->any_random)) return false;
    if (want->filtered && ((!row->morph && !want->any_morph) ||
        (want->worn != EQUIPMENT_ANY && (uint32_t)G_EquipmentType(row) != want->worn) ||
        (want->tag != ITEM_TAG_ANY && G_ItemTag(row) != want->tag))) return false;
    return want->type >= ITEM_TYPE_ANY || G_ItemTypeFromClass(row->itemClass) == want->type;
}

static uint32_t JassChooseRandomItem(randomItem_t const *want) {
    uint32_t item_count, count = 0;
    ItemData_t const *items = G_ItemDataRows(&item_count);
    uint32_t selected_index;

    if (!items) {
        fprintf(stderr, "JassChooseRandomItem: Units\\ItemData.slk is not loaded\n");
        return 0;
    }

    /*
     * First pass counts candidates. This deliberately consumes no random
     * values so SetRandomSeed() remains predictable.
     */
    FOR_LOOP(i, item_count)
        if (JassRandomItemEligible(items + i, want)) count++;

    if (!count) return 0;

    selected_index = (uint32_t)(G_Rand() % count);

    /*
     * Second pass returns the selected candidate.
     */
    FOR_LOOP(i, item_count) {
        if (!JassRandomItemEligible(items + i, want)) continue;
        if (selected_index--) continue;
        return items[i].id;
    }

    fprintf(stderr, "JassChooseRandomItem: candidate count changed during selection\n");
    return 0;
}

uint32_t ChooseRandomItem(jass_t *j) {
    randomItem_t const want = { .level = jass_checkinteger(j, 1), .type = ITEM_TYPE_ANY, .old = true };
    uint32_t item_id = JassChooseRandomItem(&want);

    return jass_pushinteger(j, (int32_t)item_id);
}

uint32_t ChooseRandomItemEx(jass_t *j) {
    uint32_t *whichType = jass_checkhandle(j, 1, "itemtype");
    randomItem_t const want = { .level = jass_checkinteger(j, 2), .type = whichType ? *whichType : ITEM_TYPE_ANY };
    uint32_t item_id = JassChooseRandomItem(&want);

    return jass_pushinteger(j, (int32_t)item_id);
}

uint32_t SetRandomSeed(jass_t *j) {
    int32_t seed = jass_checkinteger(j, 1);
    G_SeedRandom((unsigned int)seed);
    if (level.setup.direct_random) {
        G_DirectSeed((uint32_t)seed);
        G_DirectDraw(); /* SetRandomSeed advances once before returning, unlike the initial map seed. */
    }
    return 0;
}
uint32_t SetTerrainFog(jass_t *j) {
    //float a = jass_checknumber(j, 1);
    //float b = jass_checknumber(j, 2);
    //float c = jass_checknumber(j, 3);
    //float d = jass_checknumber(j, 4);
    //float e = jass_checknumber(j, 5);
    return 0;
}
uint32_t ResetTerrainFog(jass_t *j) {
    G_EnvironmentFogReset();
    return 0;
}
uint32_t SetUnitFog(jass_t *j) {
    //float a = jass_checknumber(j, 1);
    //float b = jass_checknumber(j, 2);
    //float c = jass_checknumber(j, 3);
    //float d = jass_checknumber(j, 4);
    //float e = jass_checknumber(j, 5);
    return 0;
}
static uint32_t JassSetTerrainFog(jass_t *j, int color_arg) {
    int32_t style = jass_checkinteger(j, 1);
    float zstart = jass_checknumber(j, 2);
    float zend = jass_checknumber(j, 3);
    float density = jass_checknumber(j, 4);
    float red = jass_checknumber(j, color_arg);
    float green = jass_checknumber(j, color_arg + 1);
    float blue = jass_checknumber(j, color_arg + 2);

    wc3EnvironmentFogParams_t fog = { .style = style, .start = zstart, .end = zend, .density = density,
                                      .color = { red, green, blue } };

    /* The four height and distance controls stand before the colour in 3.0's common.j. */
    if (color_arg > 5) fog.height = (vec4_t){ jass_checknumber(j, 5), jass_checknumber(j, 6), jass_checknumber(j, 7),
                                              jass_checknumber(j, 8) };
    G_EnvironmentFogSet(&fog);
    return 0;
}
uint32_t SetTerrainFogEx(jass_t *j) {
    return JassSetTerrainFog(j, 5);
}
uint32_t SetTerrainFogExV(jass_t *j) {
    return JassSetTerrainFog(j, 9);
}
uint32_t BlzSetTerrainFogMaxLinearDensity(jass_t *j) {
    level.environment_fog.active.thin = 1.0f - MAX(0.0f, MIN(1.0f, (float)jass_checknumber(j, 1)));
    G_EnvironmentFogPublish();
    return 0;
}
uint32_t BlzSetTerrainFogDrawOverSky(jass_t *j) {
    level.environment_fog.active.over_sky = jass_checkboolean(j, 1);
    G_EnvironmentFogPublish();
    return 0;
}
uint32_t SetWaterBaseColor(jass_t *j) {
    int32_t red = jass_checkinteger(j, 1);
    int32_t green = jass_checkinteger(j, 2);
    int32_t blue = jass_checkinteger(j, 3);
    int32_t alpha = jass_checkinteger(j, 4);

    G_WaterBaseColorSet(red, green, blue, alpha);
    return 0;
}
/* The Reforged graphics' water: `count` settings from `first` on (hdWaterSetting_t). */
static uint32_t JassHdWater(jass_t *j, uint32_t first, uint32_t count) {
    int32_t value[HD_WATER_SETTINGS];
    FOR_LOOP(i, count)
        value[i] = first + i == HD_WATER_OVERRIDE ? jass_checkboolean(j, i + 1) : jass_checkinteger(j, i + 1);
    G_HdWaterSet(first, count, value);
    return 0;
}
uint32_t SetHDWaterParamsEx(jass_t *j) { return JassHdWater(j, 0, HD_WATER_SETTINGS); }
uint32_t SetWaterDeforms(jass_t *j) {
    //bool val = jass_checkboolean(j, 1);
    return 0;
}
/* The map script owns the DNC asset choice; G_StartScripts gives Lordaeron's to a script that never calls this. */
uint32_t SetDayNightModels(jass_t *j) {
    G_SetDayNightModels(jass_checkstring(j, 1), jass_checkstring(j, 2));
    return 0;
}
uint32_t SetSkyModel(jass_t *j) {
    cstring_t skyModelFile = jass_checkstring(j, 1);
    int sky_model = skyModelFile && *skyModelFile ? GI_ModelIndex(&gi, skyModelFile) : 0;
    char value[16];
    snprintf(value, sizeof(value), "%d", sky_model);
    gi.configstring(CS_SKY, value);
    return 0;
}
uint32_t EnableUserControl(jass_t *j) {
    API_EACH_PLAYER(EnableUserControl);
    /* Fast-forwarding must preserve the script's input lock; early edge scrolling overwrote its final camera snap. */
    PLAYER_CLIENT(currentplayer)->no_control = !jass_checkboolean(j, 1);
    return 0;
}
uint32_t EnableUserUI(jass_t *j) {
    API_EACH_PLAYER(EnableUserUI);
    /* Warcraft keeps this separate from EnableUserControl: it suppresses UI
     * affordances such as hover/tooltips, but does not make world selection or
     * gameplay orders inert.  Keep the state for the client presentation path;
     * command authorization must not key off it. */
    PLAYER_CLIENT(currentplayer)->no_ui = !jass_checkboolean(j, 1);
    return 0;
}
uint32_t SuspendTimeOfDay(jass_t *j) {
    G_SuspendTimeOfDay(jass_checkboolean(j, 1));
    return 0;
}
uint32_t SetFalseTimeOfDay(jass_t *j) {
    int32_t hour = jass_checkinteger(j, 1);
    int32_t minute = jass_checkinteger(j, 2);
    float duration = jass_checknumber(j, 3);
    G_SetFalseTimeOfDay(hour, minute, duration);
    return 0;
}
uint32_t SetTimeOfDayScale(jass_t *j) {
    G_SetTimeOfDayScale(jass_checknumber(j, 1));
    return 0;
}
uint32_t GetTimeOfDayScale(jass_t *j) {
    return jass_pushnumber(j, G_GetTimeOfDayScale());
}
uint32_t ShowInterface(jass_t *j) {
    API_EACH_PLAYER(ShowInterface);
    /* Fast-forwarding compresses time, but the script still owns the cinematic-to-game UI transition. */
    UI_ShowInterface(PLAYER_ENT(currentplayer), jass_checkboolean(j, 1), jass_checknumber(j, 2));
    return 0;
}
uint32_t PauseGame(jass_t *j) {
    bool flag = jass_checkboolean(j, 1);
    G_SetScriptPaused(flag);
    return 0;
}
uint32_t AddIndicator(jass_t *j) {
    edict_t *whichWidget = jass_checkhandle(j, 1, "widget");
    int32_t red = jass_checkinteger(j, 2);
    int32_t green = jass_checkinteger(j, 3);
    int32_t blue = jass_checkinteger(j, 4);
    int32_t alpha = jass_checkinteger(j, 5);
    color32_t color = MAKE(color32_t,
        (uint8_t)MAX(0, MIN(255, red)),
        (uint8_t)MAX(0, MIN(255, green)),
        (uint8_t)MAX(0, MIN(255, blue)),
        (uint8_t)MAX(0, MIN(255, alpha)));

    G_SendWidgetIndicator(whichWidget, color, currentplayer);
    return 0;
}
uint32_t PingMinimap(jass_t *j) {
    float x = jass_checknumber(j, 1);
    float y = jass_checknumber(j, 2);
    float duration = jass_checknumber(j, 3);
    vec2_t position = { x, y };

    color32_t const color = G_MinimapPingColor("PingColor"); /* 1.29.2's is green, not white (issue #574) */

    if (duration <= 0.0f) return 0;
    if (currentplayer) {
        G_SendMinimapPing(PLAYER_CLIENT(currentplayer), &position, duration, color, 0);
    } else {
        FOR_LOOP(i, game.max_clients)
            G_SendMinimapPing(&game.clients[i], &position, duration, color, 0);
    }
    return 0;
}
uint32_t PingMinimapEx(jass_t *j) {
    float x = jass_checknumber(j, 1);
    float y = jass_checknumber(j, 2);
    float duration = jass_checknumber(j, 3);
    int32_t red = jass_checkinteger(j, 4);
    int32_t green = jass_checkinteger(j, 5);
    int32_t blue = jass_checkinteger(j, 6);
    bool extraEffects = jass_checkboolean(j, 7);
    vec2_t position = { x, y };
    color32_t color = MAKE(color32_t,
        (uint8_t)MAX(0, MIN(255, red)),
        (uint8_t)MAX(0, MIN(255, green)),
        (uint8_t)MAX(0, MIN(255, blue)), 255);

    if (duration <= 0.0f) return 0;
    if (currentplayer) {
        G_SendMinimapPing(PLAYER_CLIENT(currentplayer), &position, duration, color,
                          extraEffects ? MINIMAP_PING_EXTRA_EFFECTS : 0);
    } else {
        FOR_LOOP(i, game.max_clients)
            G_SendMinimapPing(&game.clients[i], &position, duration, color,
                              extraEffects ? MINIMAP_PING_EXTRA_EFFECTS : 0);
    }
    return 0;
}
uint32_t SetAltMinimapIcon(jass_t *j) {
    G_SetAltMinimapIcon(jass_checkstring(j, 1));
    return 0;
}
uint32_t EnableOcclusion(jass_t *j) {
    //bool flag = jass_checkboolean(j, 1);
    return 0;
}
uint32_t SetIntroShotText(jass_t *j) {
    //cstring_t introText = jass_checkstring(j, 1);
    return 0;
}
uint32_t SetIntroShotModel(jass_t *j) {
    //cstring_t introModelPath = jass_checkstring(j, 1);
    return 0;
}
uint32_t PlayModelCinematic(jass_t *j) {
    cstring_t path = jass_checkstring(j, 1);
    if (path && *path) gi.RequestSession(SESSION_MODEL_CINEMATIC, path);
    return 0;
}
uint32_t PlayCinematic(jass_t *j) {
    cstring_t movieName = jass_checkstring(j, 1);
    PATHSTR path;

    if (!movieName || !*movieName) return 0;
    /* Retail campaign scripts pass logical names such as HumanOp/HumanEd.
     * Classic stores the pre-rendered AVI payloads under Movies\*.mpq. */
    snprintf(path, sizeof(path), "Movies\\%.*s.mpq",
             (int)(sizeof(path) - sizeof("Movies\\.mpq")),
             movieName);
    gi.RequestSession(SESSION_MOVIE, path);
    return 0;
}
uint32_t ForceUIKey(jass_t *j) {
    //cstring_t key = jass_checkstring(j, 1);
    return 0;
}
uint32_t ForceUICancel(jass_t *j) {
    return 0;
}
uint32_t DisplayLoadDialog(jass_t *j) {
    G_RequestLoadGameMenu();
    return 0;
}
/* TODO: nothing is drawn and nothing tracks the mouse. It is a handle so that it takes its number. */
uint32_t CreateTrackable(jass_t *j) {
    jass_newhandle(j, sizeof(uint32_t), "trackable");
    return 1;
}
uint32_t CreateTimerDialog(jass_t *j) {
    gtimer_t *timer = jass_checkhandle(j, 1, "timer");
    timerdialog_t *dialog = G_AllocTimerDialog(timer);
    if (!dialog) {
        jass_rterror(j, "CreateTimerDialog: timer-dialog registry is full");
        return jass_pushnullhandle(j, "timerdialog");
    }
    return jass_pushlighthandle(j, dialog, "timerdialog");
}
uint32_t DestroyTimerDialog(jass_t *j) {
    G_FreeTimerDialog(jass_checkhandle(j, 1, "timerdialog"));
    return 0;
}
uint32_t TimerDialogSetTitle(jass_t *j) {
    timerdialog_t *dialog = jass_checkhandle(j, 1, "timerdialog");
    cstring_t title = jass_checkstring(j, 2);
    if (!dialog || !dialog->inuse) return 0;
    strlcpy(dialog->title, G_LevelString(title ? title : ""), sizeof(dialog->title));
    dialog->title_set = true;
    G_MarkTimerDialogDirty(dialog);
    return 0;
}
uint32_t TimerDialogSetTitleColor(jass_t *j) {
    timerdialog_t *dialog = jass_checkhandle(j, 1, "timerdialog");
    int32_t red = jass_checkinteger(j, 2);
    int32_t green = jass_checkinteger(j, 3);
    int32_t blue = jass_checkinteger(j, 4);
    int32_t alpha = jass_checkinteger(j, 5);
    if (!dialog || !dialog->inuse) return 0;
    dialog->title_color = MAKE(color32_t,
        (uint8_t)MAX(0, MIN(255, red)), (uint8_t)MAX(0, MIN(255, green)),
        (uint8_t)MAX(0, MIN(255, blue)), (uint8_t)MAX(0, MIN(255, alpha)));
    dialog->title_color_set = true;
    G_MarkTimerDialogDirty(dialog);
    return 0;
}
uint32_t TimerDialogSetTimeColor(jass_t *j) {
    timerdialog_t *dialog = jass_checkhandle(j, 1, "timerdialog");
    int32_t red = jass_checkinteger(j, 2);
    int32_t green = jass_checkinteger(j, 3);
    int32_t blue = jass_checkinteger(j, 4);
    int32_t alpha = jass_checkinteger(j, 5);
    if (!dialog || !dialog->inuse) return 0;
    dialog->time_color = MAKE(color32_t,
        (uint8_t)MAX(0, MIN(255, red)), (uint8_t)MAX(0, MIN(255, green)),
        (uint8_t)MAX(0, MIN(255, blue)), (uint8_t)MAX(0, MIN(255, alpha)));
    dialog->time_color_set = true;
    G_MarkTimerDialogDirty(dialog);
    return 0;
}
uint32_t TimerDialogSetSpeed(jass_t *j) {
    /* Deliberately left unsupported until retail display-rate semantics are
     * pinned down.  Do not alter the authoritative gameplay timer here. */
    (void)jass_checkhandle(j, 1, "timerdialog");
    (void)jass_checknumber(j, 2);
    return 0;
}
uint32_t TimerDialogSetRealTimeRemaining(jass_t *j) {
    timerdialog_t *dialog = jass_checkhandle(j, 1, "timerdialog");
    G_SetTimerDialogRealTime(dialog, jass_checknumber(j, 2));
    return 0;
}
uint32_t TimerDialogDisplay(jass_t *j) {
    timerdialog_t *dialog = jass_checkhandle(j, 1, "timerdialog");
    bool display = jass_checkboolean(j, 2);
    if (G_RunningMapMain()) return 0; /* 1.29.2 shows no board displayed in main(); G_RunningMapMain */
    G_SetTimerDialogVisible(dialog, currentplayer, display);
    return 0;
}
uint32_t IsTimerDialogDisplayed(jass_t *j) {
    API_EACH_PLAYER(IsTimerDialogDisplayed);
    timerdialog_t *dialog = jass_checkhandle(j, 1, "timerdialog");
    return jass_pushboolean(j, G_IsTimerDialogVisible(dialog, currentplayer));
}
uint32_t SetCinematicScene(jass_t *j) {
    API_EACH_PLAYER(SetCinematicScene);
    int32_t portraitUnitId = jass_checkinteger(j, 1);
    uint32_t *color = jass_checkhandle(j, 2, "playercolor");
    cstring_t speakerTitle = jass_checkstring(j, 3);
    cstring_t text = jass_checkstring(j, 4);
    float sceneDuration = jass_checknumber(j, 5);
    float voiceoverDuration = jass_checknumber(j, 6);
    if (TutorialTextDebugEnabledMisc()) {
        int32_t trigger_ordinal;
        uint32_t now = G_Time();
        cstring_t caller;
        cstring_t resolved_speaker = G_LevelString(speakerTitle);
        cstring_t resolved_text = G_LevelString(text);
        TutorialTextDebugContextMisc(j, &trigger_ordinal, &caller);
        fprintf(stderr,
                "WC3_TUTORIAL_TEXT t=%02u:%02u:%02u.%03u native=SetCinematicScene trigger=%ld caller=\"%s\" player=%d portrait=%.4s scene=%.3f voice=%.3f speaker_raw=\"%s\" speaker=\"%s\" text_raw=\"%s\" text=\"%s\"\n",
                (unsigned)(now / 3600000u), (unsigned)((now / 60000u) % 60u),
                (unsigned)((now / 1000u) % 60u), (unsigned)(now % 1000u),
                (long)trigger_ordinal, caller ? caller : "(native/root)", (int)PLAYER_NUM(currentplayer),
                portraitUnitId ? (cstring_t)&portraitUnitId : "----", sceneDuration, voiceoverDuration,
                speakerTitle ? speakerTitle : "", resolved_speaker ? resolved_speaker : "",
                text ? text : "", resolved_text ? resolved_text : "");
    }
    if (G_SkipCutscene()) return 0;
    gameClient_t *gc = PLAYER_CLIENT(currentplayer);
    uint32_t now = G_Time();
    G_SetPlayerText(gc, PLAYERTEXT_SPEAKER, G_LevelString(speakerTitle));
    G_SetPlayerText(gc, PLAYERTEXT_DIALOGUE, G_LevelString(text));
    /* Only gameplay transmissions are tutorial prompts; cutscene dialogue
     * belongs to the cinematic presentation and must not enter F12 history. */
    if (gc && gc->ps.client_ui_state == CLIENT_UI_GAME)
        UI_ShowTransmissionText(PLAYER_ENT(currentplayer), sceneDuration);
    currentplayer->cinematic_portrait = 0;
    currentplayer->stats[UI_PLAYERSTAT_CINEMATIC_PORTRAIT_MODEL] = 0;
    /* The renderer currently owns 16 replaceable team-color textures.
     * Keep unsupported extended player colors deterministic instead of
     * allowing the renderer's bit mask to wrap them onto another color. */
    currentplayer->stats[UI_PLAYERSTAT_CINEMATIC_PORTRAIT_COLOR] =
        color && *color < MAX_PLAYERS ? *color : 0;
    if (portraitUnitId) {
        int const model_index = G_UnitModel(G_UnitUI((uint32_t)portraitUnitId));
        if (model_index > 0 && model_index < MAX_MODELS) {
            currentplayer->cinematic_portrait = 1;
            currentplayer->stats[UI_PLAYERSTAT_CINEMATIC_PORTRAIT_MODEL] = (uint16_t)model_index;
        }
    }
    if (gc) {
        gc->cinematic_end_time = sceneDuration > 0 ? now + (uint32_t)(sceneDuration * 1000.0f) : 0;
        gc->cinematic_voice_end_time = voiceoverDuration > 0 ? now + (uint32_t)(voiceoverDuration * 1000.0f) : 0;
    }
    UI_InvalidateDialoguePresentation(PLAYER_ENT(currentplayer));
    return 0;
}
uint32_t EndCinematicScene(jass_t *j) {
    API_EACH_PLAYER(EndCinematicScene);
    if (TutorialTextDebugEnabledMisc()) {
        int32_t trigger_ordinal;
        cstring_t caller;
        TutorialTextDebugContextMisc(j, &trigger_ordinal, &caller);
        fprintf(stderr,
                "WC3_TUTORIAL_TEXT native=EndCinematicScene trigger=%ld caller=\"%s\" player=%d\n",
                (long)trigger_ordinal, caller ? caller : "(native/root)", (int)PLAYER_NUM(currentplayer));
    }
    gameClient_t *gc = PLAYER_CLIENT(currentplayer);
    if (gc) UI_EndTransmission(gc);
    UI_InvalidateDialoguePresentation(PLAYER_ENT(currentplayer));
    return 0;
}
uint32_t ForceCinematicSubtitles(jass_t *j) {
    API_EACH_PLAYER(ForceCinematicSubtitles);
    UI_ForceSubtitles(PLAYER_NUM(currentplayer), jass_checkboolean(j, 1));
    return 0;
}
uint32_t NewSoundEnvironment(jass_t *j) {
    gi.configstring(CS_SOUND_ENVIRONMENT, jass_checkstring(j, 1));
    return 0;
}
uint32_t SetDoodadAnimation(jass_t *j) {
    float x = jass_checknumber(j, 1);
    float y = jass_checknumber(j, 2);
    float radius = jass_checknumber(j, 3);
    int32_t doodadID = jass_checkinteger(j, 4);
    bool nearestOnly = jass_checkboolean(j, 5);
    cstring_t animName = jass_checkstring(j, 6);
    bool animRandom = jass_checkboolean(j, 7);
    doodadAnimationRadiusParams_t const params = {
        .x = x, .y = y, .radius = radius, .doodad_id = (uint32_t)doodadID,
        .nearest_only = nearestOnly, .anim_name = animName, .random_animation = animRandom
    };

    G_SetDoodadAnimationRadius(&params);
    return 0;
}
uint32_t SetDoodadAnimationRect(jass_t *j) {
    box2_t const *r = jass_checkhandle(j, 1, "rect");
    int32_t doodadID = jass_checkinteger(j, 2);
    cstring_t animName = jass_checkstring(j, 3);
    bool animRandom = jass_checkboolean(j, 4);

    G_SetDoodadAnimationRect(r, (uint32_t)doodadID, animName, animRandom);
    return 0;
}
uint32_t Cheat(jass_t *j) {
    //cstring_t cheatStr = jass_checkstring(j, 1);
    return 0;
}
/* itvexesme and strengthandhonor typed into single-player chat (g_chat_cheats.c). */
uint32_t IsNoVictoryCheat(jass_t *j) { return jass_pushboolean(j, G_ChatCheatOn(CHAT_CHEAT_NO_VICTORY)); }
uint32_t IsNoDefeatCheat(jass_t *j) { return jass_pushboolean(j, G_ChatCheatOn(CHAT_CHEAT_NO_DEFEAT)); }
/* Native asset preloading is not modeled; the call is recorded for PreloadGenEnd (g_preload.c). */
uint32_t Preload(jass_t *j) {
    /* Every 1.29.2 machine writes its own Preload file, so the host's holds only the host's line of a per-player
     * string (#1402); the server's one record stands in for the host machine's, as the game cache does. A per-player
     * argument runs this once per lane, and every lane's line used to go into the record. */
    if (G_OnHostMachine())
        G_PreloadRecord(jass_checkstring(j, 1));
    return 0;
}
/* PreloadGen* in one player's context touch the record only from the host's too: a guest's save-code branch
 * (PreloadGenClear, Preload, PreloadGenEnd under GetLocalPlayer()) cleared the host's record and wrote the host's
 * file under the guest's name, without its lines. */
uint32_t PreloadGenClear(jass_t *j) {
    (void)j;
    if (G_OnHostMachine()) G_PreloadGenClear();
    return 0;
}
uint32_t PreloadGenStart(jass_t *j) {
    (void)j;
    if (G_OnHostMachine()) G_PreloadGenStart();
    return 0;
}
uint32_t PreloadGenEnd(jass_t *j) {
    if (G_OnHostMachine()) G_PreloadGenEnd(jass_checkstring(j, 1));
    return 0;
}
uint32_t PreloadRefresh(jass_t *j) {
    (void)j; /* Native asset preloading is not modeled; keep map-authored preload boundaries executable. */
    return 0;
}
uint32_t PreloadEndEx(jass_t *j) {
    (void)j; /* Native asset preloading is not modeled; keep map-authored preload boundaries executable. */
    return 0;
}
uint32_t Preloader(jass_t *j) {
    //cstring_t filename = jass_checkstring(j, 1);
    return 0;
}

// **************
// Reforged (1.31+) handle conversions
// **************

CONVERT_FUNC(AnimType, animtype);
CONVERT_FUNC(ArmorType, armortype);
CONVERT_FUNC(DefenseType, defensetype);
CONVERT_FUNC(FrameEventType, frameeventtype);
CONVERT_FUNC(FramePointType, framepointtype);
CONVERT_FUNC(HeroAttribute, heroattribute);
CONVERT_FUNC(MoveType, movetype);
CONVERT_FUNC(OriginFrameType, originframetype);
CONVERT_FUNC(OsKeyType, oskeytype);
CONVERT_FUNC(PathingFlag, pathingflag);
CONVERT_FUNC(RegenType, regentype);
CONVERT_FUNC(SubAnimType, subanimtype);
CONVERT_FUNC(TargetFlag, targetflag);
CONVERT_FUNC(TextAlignType, textaligntype);
CONVERT_FUNC(UnitCategory, unitcategory);
/* Field handles carry the field's rawcode; swap it to engine byte order like every other object id. */
#define CONVERT_RAWCODE_FUNC(NAME, TYPE) \
uint32_t Convert##NAME(jass_t *j) { \
    return JassPushEnumHandle(j, #TYPE, (int32_t)jass_rawcode_swap((uint32_t)jass_checkinteger(j, 1))); \
}
CONVERT_RAWCODE_FUNC(AbilityIntegerField, abilityintegerfield)
CONVERT_RAWCODE_FUNC(AbilityRealField, abilityrealfield)
CONVERT_RAWCODE_FUNC(AbilityBooleanField, abilitybooleanfield)
CONVERT_RAWCODE_FUNC(AbilityStringField, abilitystringfield)
CONVERT_RAWCODE_FUNC(AbilityIntegerLevelField, abilityintegerlevelfield)
CONVERT_RAWCODE_FUNC(AbilityRealLevelField, abilityreallevelfield)
CONVERT_RAWCODE_FUNC(AbilityBooleanLevelField, abilitybooleanlevelfield)
CONVERT_RAWCODE_FUNC(AbilityStringLevelField, abilitystringlevelfield)
CONVERT_RAWCODE_FUNC(AbilityIntegerLevelArrayField, abilityintegerlevelarrayfield)
CONVERT_RAWCODE_FUNC(AbilityRealLevelArrayField, abilityreallevelarrayfield)
CONVERT_RAWCODE_FUNC(AbilityBooleanLevelArrayField, abilitybooleanlevelarrayfield)
CONVERT_RAWCODE_FUNC(AbilityStringLevelArrayField, abilitystringlevelarrayfield)
CONVERT_RAWCODE_FUNC(UnitIntegerField, unitintegerfield)
CONVERT_RAWCODE_FUNC(UnitRealField, unitrealfield)
CONVERT_RAWCODE_FUNC(UnitBooleanField, unitbooleanfield)
CONVERT_RAWCODE_FUNC(UnitStringField, unitstringfield)
CONVERT_RAWCODE_FUNC(UnitWeaponIntegerField, unitweaponintegerfield)
CONVERT_RAWCODE_FUNC(UnitWeaponRealField, unitweaponrealfield)
CONVERT_RAWCODE_FUNC(UnitWeaponBooleanField, unitweaponbooleanfield)
CONVERT_RAWCODE_FUNC(UnitWeaponStringField, unitweaponstringfield)
CONVERT_RAWCODE_FUNC(ItemIntegerField, itemintegerfield)
CONVERT_RAWCODE_FUNC(ItemRealField, itemrealfield)
CONVERT_RAWCODE_FUNC(ItemBooleanField, itembooleanfield)
CONVERT_RAWCODE_FUNC(ItemStringField, itemstringfield)

static uint32_t JassSetAbilityTip(jass_t *j, abilityTextField_t field) {
    uint32_t const code = (uint32_t)jass_checkinteger(j, 1);
    cstring_t const text = jass_checkstring(j, 2);
    int32_t const rank = jass_checkinteger(j, 3);
    G_SetAbilityTextOverride(code, rank, field, text);
    return 0;
}
uint32_t BlzSetAbilityTooltip(jass_t *j) { return JassSetAbilityTip(j, ABILITY_TIP); }
uint32_t BlzSetAbilityExtendedTooltip(jass_t *j) { return JassSetAbilityTip(j, ABILITY_EXTENDED_TIP); }
uint32_t BlzSetAbilityActivatedTooltip(jass_t *j) { return JassSetAbilityTip(j, ABILITY_ACTIVE_TIP); }
uint32_t BlzSetAbilityActivatedExtendedTooltip(jass_t *j) { return JassSetAbilityTip(j, ABILITY_ACTIVE_EXTENDED_TIP); }
uint32_t BlzSetAbilityResearchTooltip(jass_t *j) { return JassSetAbilityTip(j, ABILITY_RESEARCH_TIP); }
uint32_t BlzSetAbilityResearchExtendedTooltip(jass_t *j) { return JassSetAbilityTip(j, ABILITY_RESEARCH_EXTENDED_TIP); }

/* BlzGetAbility[Activated|Research][Extended]Tooltip(abilCode, level): the ability's profile text under key, the
 * entry for the 1-based level the script names, or the last entry outside the list (0, -1, 4 of three), with its
 * <code,field> tags filled in, as 1.29.2 answers. The level used to be read as 0-based, a level past the list gave
 * the whole list, and the tags stayed raw (#1462). */
static uint32_t JassGetAbilityTip(jass_t *j, abilityTextField_t field, cstring_t missing) {
    uint32_t const code = (uint32_t)jass_checkinteger(j, 1);
    int32_t const rank = jass_checkinteger(j, 2);
    cstring_t const override = G_AbilityTextOverride(code, rank, field);
    if (override) return jass_pushstring(j, override);
    cstring_t const text = FindConfigValue(GetClassName(code), G_AbilityTextKey(field));
    if (!text) return missing ? jass_pushstring(j, missing) : jass_pushnullhandle(j, "string");
    uint32_t const count = G_StringLevelCount(text);
    return jass_pushstring(j, G_ScriptTooltipString(text, rank >= 1 && (uint32_t)rank <= count ? (uint32_t)rank : count));
}
uint32_t BlzGetAbilityTooltip(jass_t *j) { return JassGetAbilityTip(j, ABILITY_TIP, "Tool tip missing!"); }
uint32_t BlzGetAbilityExtendedTooltip(jass_t *j) { return JassGetAbilityTip(j, ABILITY_EXTENDED_TIP, ""); }
uint32_t BlzGetAbilityActivatedTooltip(jass_t *j) { return JassGetAbilityTip(j, ABILITY_ACTIVE_TIP, "Tool tip missing!"); }
uint32_t BlzGetAbilityActivatedExtendedTooltip(jass_t *j) { return JassGetAbilityTip(j, ABILITY_ACTIVE_EXTENDED_TIP, NULL); }
uint32_t BlzGetAbilityResearchTooltip(jass_t *j) { return JassGetAbilityTip(j, ABILITY_RESEARCH_TIP, "Tool tip missing!"); }
uint32_t BlzGetAbilityResearchExtendedTooltip(jass_t *j) { return JassGetAbilityTip(j, ABILITY_RESEARCH_EXTENDED_TIP, NULL); }

static cstring_t JassAbilityIconArt(uint32_t code, abilityTextField_t field) {
    cstring_t art = code ? G_StringForLevel(FindConfigValue(GetClassName(code), G_AbilityTextKey(field)), 1) : NULL;
    if ((!art || !*art) && code && field == ABILITY_ICON) {
        UnitProfile_t const *profile = G_UnitProfile(code);
        if (profile->art && *profile->art) art = G_StringForLevel(profile->art, 1);
    }
    return art;
}

static uint32_t JassGetAbilityIcon(jass_t *j, abilityTextField_t field) {
    uint32_t const code = (uint32_t)jass_checkinteger(j, 1);
    cstring_t art = G_AbilityTextOverride(code, 0, field);
    if (!art) art = JassAbilityIconArt(code, field);
    return jass_pushstring(j, art && *art ? art : "ReplaceableTextures\\CommandButtons\\BTNTemp.blp");
}

static uint32_t JassSetAbilityIcon(jass_t *j, abilityTextField_t field) {
    uint32_t const code = (uint32_t)jass_checkinteger(j, 1);
    cstring_t const art = jass_checkstring(j, 2);
    /* Ordinary Art resolves an object record. The activated icon accepts a key without a known object. */
    if (field == ABILITY_ACTIVE_ICON || (code && (G_ProfileKnows(GetClassName(code)) || G_ItemData(code)->id == code))) {
        G_SetAbilityTextOverride(code, 0, field, art);
    }
    return 0;
}
uint32_t BlzGetAbilityIcon(jass_t *j) { return JassGetAbilityIcon(j, ABILITY_ICON); }
uint32_t BlzGetAbilityActivatedIcon(jass_t *j) { return JassGetAbilityIcon(j, ABILITY_ACTIVE_ICON); }
uint32_t BlzSetAbilityIcon(jass_t *j) { return JassSetAbilityIcon(j, ABILITY_ICON); }
uint32_t BlzSetAbilityActivatedIcon(jass_t *j) { return JassSetAbilityIcon(j, ABILITY_ACTIVE_ICON); }
static uint32_t JassGetAbilityPos(jass_t *j, abilityPositionField_t field) {
    uint32_t const code = (uint32_t)jass_checkinteger(j, 1);
    int32_t const override = G_AbilityPositionOverride(code, field);
    if (override >= 0) return jass_pushinteger(j, override);
    cstring_t const key = field >= ABILITY_ACTIVE_POS_X ? STR_UNBUTTONPOS : STR_BUTTONPOS;
    cstring_t const pos = FindConfigValue(GetClassName(code), key);
    int x = 0, y = 0;
    if (pos) sscanf(pos, "%d,%d", &x, &y);
    return jass_pushinteger(j, field == ABILITY_POS_X || field == ABILITY_ACTIVE_POS_X ? x : y);
}
static uint32_t JassSetAbilityPos(jass_t *j, abilityPositionField_t field) {
    uint32_t const code = (uint32_t)jass_checkinteger(j, 1);
    G_SetAbilityPositionOverride(code, field, jass_checkinteger(j, 2));
    return 0;
}
uint32_t BlzGetAbilityPosX(jass_t *j) { return JassGetAbilityPos(j, ABILITY_POS_X); }
uint32_t BlzGetAbilityPosY(jass_t *j) { return JassGetAbilityPos(j, ABILITY_POS_Y); }
uint32_t BlzGetAbilityActivatedPosX(jass_t *j) { return JassGetAbilityPos(j, ABILITY_ACTIVE_POS_X); }
uint32_t BlzGetAbilityActivatedPosY(jass_t *j) { return JassGetAbilityPos(j, ABILITY_ACTIVE_POS_Y); }
uint32_t BlzSetAbilityPosX(jass_t *j) { return JassSetAbilityPos(j, ABILITY_POS_X); }
uint32_t BlzSetAbilityPosY(jass_t *j) { return JassSetAbilityPos(j, ABILITY_POS_Y); }
uint32_t BlzSetAbilityActivatedPosX(jass_t *j) { return JassSetAbilityPos(j, ABILITY_ACTIVE_POS_X); }
uint32_t BlzSetAbilityActivatedPosY(jass_t *j) { return JassSetAbilityPos(j, ABILITY_ACTIVE_POS_Y); }
uint32_t GetTerrainCliffLevel(jass_t *j) {
    /* The native changes level halfway across a tile. The direct CM query floored until the next corner. */
    vec2_t const at = { jass_checknumber(j, 1), jass_checknumber(j, 2) };
    return jass_pushinteger(j, G_NearestCliffLevel(&at));
}
uint32_t IsItemIdSellable(jass_t *j) {
    return jass_pushboolean(j, G_ItemData((uint32_t)jass_checkinteger(j, 1))->sellable);
}

// **************
// 1.29 additions
// **************

/* These name slots in the map's own layout, as 1.29.2 answered (t_classic_map_neutral_numbers.c): 12 players, neutrals
 * 12-15 and 16 slots for a map saved before 1.29's editor; 24, 24-27 and 28 for one saved by it. Since #899 they had
 * named 1.29's on every map, so a classic map's neutral constants met players 24-27 nothing else called neutral. */
uint32_t GetPlayerNeutralPassive(jass_t *j) { return jass_pushinteger(j, G_PlayerMapSlot(PLAYER_NEUTRAL_PASSIVE)); }
uint32_t GetPlayerNeutralAggressive(jass_t *j) { return jass_pushinteger(j, G_PlayerMapSlot(PLAYER_NEUTRAL_AGGRESSIVE)); }
uint32_t GetBJMaxPlayers(jass_t *j) { return jass_pushinteger(j, MapInfo_NeutralSlot(level.mapinfo)); }
uint32_t GetBJPlayerNeutralVictim(jass_t *j) { return jass_pushinteger(j, G_PlayerMapSlot(PLAYER_NEUTRAL_VICTIM)); }
uint32_t GetBJPlayerNeutralExtra(jass_t *j) { return jass_pushinteger(j, G_PlayerMapSlot(PLAYER_NEUTRAL_EXTRA)); }
uint32_t GetBJMaxPlayerSlots(jass_t *j) { return jass_pushinteger(j, G_PlayerMapSlot(MAX_PLAYERS - 1) + 1); }
uint32_t ConvertVersion(jass_t *j) {
    API_ALLOC(uint32_t, version);
    *version = jass_checkinteger(j, 1);
    return 1;
}
uint32_t ConvertItemType(jass_t *j) {
    API_ALLOC(uint32_t, itemtype);
    *itemtype = jass_checkinteger(j, 1);
    return 1;
}
uint32_t ConvertAttackType(jass_t *j) {
    API_ALLOC(uint32_t, attacktype);
    *attacktype = jass_checkinteger(j, 1);
    return 1;
}
uint32_t ConvertDamageType(jass_t *j) {
    API_ALLOC(uint32_t, damagetype);
    *damagetype = jass_checkinteger(j, 1);
    return 1;
}
uint32_t ConvertWeaponType(jass_t *j) {
    API_ALLOC(uint32_t, weapontype);
    *weapontype = jass_checkinteger(j, 1);
    return 1;
}
uint32_t ConvertSoundType(jass_t *j) {
    API_ALLOC(uint32_t, soundtype);
    *soundtype = jass_checkinteger(j, 1);
    return 1;
}
uint32_t ConvertPathingType(jass_t *j) {
    API_ALLOC(uint32_t, pathingtype);
    *pathingtype = jass_checkinteger(j, 1);
    return 1;
}
CONVERT_FUNC(MouseButtonType, mousebuttontype)
uint32_t ConvertAIDifficulty(jass_t *j) {
    API_ALLOC(uint32_t, aidifficulty);
    *aidifficulty = jass_checkinteger(j, 1);
    return 1;
}
uint32_t ConvertPlayerScore(jass_t *j) {
    API_ALLOC(uint32_t, playerscore);
    *playerscore = jass_checkinteger(j, 1);
    return 1;
}
/* Lightning handles are stable pointers into the same game-owned registry
 * used by ability presentation.  The client therefore renders JASS and spell
 * lightning through one endpoint/data-row path. */
typedef struct {
    uint32_t pool_id; /* first: GetHandleId reads this non-agent graphical pool ID outside 0x100000+ */
    vec3_t pos, size, origin;
    float color[4];
    bool shown, render, render_always;
    char file[128];
} jassImage_t;
typedef struct {
    uint32_t pool_id; /* first: GetHandleId reads this non-agent graphical pool ID outside 0x100000+ */
    vec2_t pos;
    float color[4];
    bool shown, render, render_always, finished;
    char name[64];
} jassUbersplat_t;

static uint32_t JassLightningCode(cstring_t code) {
    return code && strlen(code) >= 4 ? MAKEFOURCC(code[0], code[1], code[2], code[3]) : 0;
}

static uint8_t JassLightningByte(float value) {
    value = value < 0.0f ? 0.0f : value > 1.0f ? 1.0f : value;
    return (uint8_t)(value * 255.0f + 0.5f);
}

static uint32_t JassLightningCreate(jass_t *j, cstring_t code, bool check_visibility,
                                  vec3_t const *source, vec3_t const *target) {
    gLightning_t *bolt;
    (void)check_visibility; /* Visibility filtering is a client fog concern, not a global registry property. */
    bolt = G_LightningAdd(&(lightningAddParams_t){
        .effect_id = JassLightningCode(code), .source = source, .target = target,
        .color = COLOR32_WHITE,
    });
    return bolt ? jass_pushlighthandle(j, bolt, "lightning") : jass_pushnullhandle(j, "lightning");
}

uint32_t AddLightningEx(jass_t *j) {
    vec3_t source = MAKE(vec3_t, jass_checknumber(j, 3), jass_checknumber(j, 4), jass_checknumber(j, 5));
    vec3_t target = MAKE(vec3_t, jass_checknumber(j, 6), jass_checknumber(j, 7), jass_checknumber(j, 8));
    return JassLightningCreate(j, jass_checkstring(j, 1), jass_checkboolean(j, 2), &source, &target);
}
/* An end of a bolt given without a height. Fix (#3165): it lies on the ground (GetLocationZ). In 1.29.2 such a bolt hid
 * under an AddLightningEx one at that height on ground at 126 and at -90 (input-lightning-ground.j). AddLightning used
 * height 0, under or above most ground, and MoveLightning kept the height of where the bolt had been. */
static vec3_t jass_lightning_end(jass_t *j, int x) {
    vec2_t const at = { jass_checknumber(j, x), jass_checknumber(j, x + 1) };
    return MAKE(vec3_t, at.x, at.y, CM_W3LocationHeight(&at));
}
uint32_t AddLightning(jass_t *j) {
    vec3_t const source = jass_lightning_end(j, 3), target = jass_lightning_end(j, 5);
    return JassLightningCreate(j, jass_checkstring(j, 1), jass_checkboolean(j, 2), &source, &target);
}
uint32_t DestroyLightning(jass_t *j) {
    gLightning_t *bolt = jass_checkhandle(j, 1, "lightning");
    bool valid = G_LightningValid(bolt);
    if (valid) G_LightningRemove(bolt);
    return jass_pushboolean(j, valid);
}
uint32_t MoveLightningEx(jass_t *j) {
    gLightning_t *bolt = jass_checkhandle(j, 1, "lightning");
    vec3_t source, target;
    (void)jass_checkboolean(j, 2);
    source = MAKE(vec3_t, jass_checknumber(j, 3), jass_checknumber(j, 4), jass_checknumber(j, 5));
    target = MAKE(vec3_t, jass_checknumber(j, 6), jass_checknumber(j, 7), jass_checknumber(j, 8));
    if (!G_LightningValid(bolt)) return jass_pushboolean(j, 0);
    G_LightningMove(bolt, &source, &target);
    return jass_pushboolean(j, 1);
}
uint32_t MoveLightning(jass_t *j) {
    gLightning_t *bolt = jass_checkhandle(j, 1, "lightning");
    vec3_t const source = jass_lightning_end(j, 3), target = jass_lightning_end(j, 5);
    (void)jass_checkboolean(j, 2);
    if (!G_LightningValid(bolt)) return jass_pushboolean(j, 0);
    G_LightningMove(bolt, &source, &target);
    return jass_pushboolean(j, 1);
}
uint32_t SetLightningColor(jass_t *j) {
    gLightning_t *bolt = jass_checkhandle(j, 1, "lightning");
    float precise[4] = { jass_checknumber(j, 2), jass_checknumber(j, 3),
        jass_checknumber(j, 4), jass_checknumber(j, 5) };
    color32_t color = MAKE(color32_t, JassLightningByte(precise[0]), JassLightningByte(precise[1]),
        JassLightningByte(precise[2]), JassLightningByte(precise[3]));
    if (!G_LightningValid(bolt)) return jass_pushboolean(j, 0);
    G_LightningScriptColor(bolt, color, precise);
    return jass_pushboolean(j, 1);
}
/* Read the precise script colour while invalid handles retain JASS's zero result. */
static uint32_t JassGetLightningColor(jass_t *j, uint32_t channel) {
    gLightning_t *bolt = jass_checkhandle(j, 1, "lightning");
    return jass_pushnumber(j, G_LightningValid(bolt) ? bolt->script_color[channel] : 0);
}
uint32_t GetLightningColorR(jass_t *j) { return JassGetLightningColor(j, 0); }
uint32_t GetLightningColorG(jass_t *j) { return JassGetLightningColor(j, 1); }
uint32_t GetLightningColorB(jass_t *j) { return JassGetLightningColor(j, 2); }
uint32_t GetLightningColorA(jass_t *j) { return JassGetLightningColor(j, 3); }

uint32_t CreateImage(jass_t *j) {
    cstring_t file = jass_checkstring(j, 1);
    jassImage_t *img = jass_newhandle(j, sizeof(*img), "image");
    if (!img) return jass_pushnullhandle(j, "image");
    memset(img, 0, sizeof(*img));
    img->pool_id = ++level.next_image_id ? level.next_image_id : (level.next_image_id = 1);
    img->size = MAKE(vec3_t, jass_checknumber(j, 2), jass_checknumber(j, 3), jass_checknumber(j, 4));
    img->pos = MAKE(vec3_t, jass_checknumber(j, 5), jass_checknumber(j, 6), jass_checknumber(j, 7));
    img->origin = MAKE(vec3_t, jass_checknumber(j, 8), jass_checknumber(j, 9), jass_checknumber(j, 10));
    (void)jass_checkinteger(j, 11);
    img->color[0] = img->color[1] = img->color[2] = img->color[3] = 1.0f;
    img->shown = true;
    if (file) strlcpy(img->file, file, sizeof(img->file));
    return 1;
}
uint32_t DestroyImage(jass_t *j) { jassImage_t *img = jass_checkhandle(j, 1, "image"); if (img) img->shown = false; return 0; }
uint32_t ShowImage(jass_t *j) { jassImage_t *img = jass_checkhandle(j, 1, "image"); if (img) img->shown = jass_checkboolean(j, 2); return 0; }
uint32_t SetImagePosition(jass_t *j) {
    jassImage_t *img = jass_checkhandle(j, 1, "image");
    if (img) img->pos = MAKE(vec3_t, jass_checknumber(j, 2), jass_checknumber(j, 3), jass_checknumber(j, 4));
    return 0;
}
uint32_t SetImageColor(jass_t *j) {
    jassImage_t *img = jass_checkhandle(j, 1, "image");
    if (img) {
        img->color[0] = jass_checkinteger(j, 2) / 255.0f; img->color[1] = jass_checkinteger(j, 3) / 255.0f;
        img->color[2] = jass_checkinteger(j, 4) / 255.0f; img->color[3] = jass_checkinteger(j, 5) / 255.0f;
    }
    return 0;
}
uint32_t SetImageRender(jass_t *j) { jassImage_t *img = jass_checkhandle(j, 1, "image"); if (img) img->render = jass_checkboolean(j, 2); return 0; }
uint32_t SetImageRenderAlways(jass_t *j) { jassImage_t *img = jass_checkhandle(j, 1, "image"); if (img) img->render_always = jass_checkboolean(j, 2); return 0; }
uint32_t SetImageConstantHeight(jass_t *j) { (void)j; return 0; }
uint32_t SetImageAboveWater(jass_t *j) { (void)j; return 0; }
uint32_t SetImageType(jass_t *j) { (void)j; return 0; }

uint32_t CreateUbersplat(jass_t *j) {
    jassUbersplat_t *u = jass_newhandle(j, sizeof(*u), "ubersplat");
    cstring_t name = jass_checkstring(j, 3);
    if (!u) return jass_pushnullhandle(j, "ubersplat");
    memset(u, 0, sizeof(*u));
    u->pool_id = ++level.next_ubersplat_id ? level.next_ubersplat_id : (level.next_ubersplat_id = 1);
    u->pos = MAKE(vec2_t, jass_checknumber(j, 1), jass_checknumber(j, 2));
    u->color[0] = jass_checkinteger(j, 4) / 255.0f; u->color[1] = jass_checkinteger(j, 5) / 255.0f;
    u->color[2] = jass_checkinteger(j, 6) / 255.0f; u->color[3] = jass_checkinteger(j, 7) / 255.0f;
    (void)jass_checkboolean(j, 8); (void)jass_checkboolean(j, 9);
    u->shown = true;
    if (name) strlcpy(u->name, name, sizeof(u->name));
    return 1;
}
uint32_t DestroyUbersplat(jass_t *j) { jassUbersplat_t *u = jass_checkhandle(j, 1, "ubersplat"); if (u) u->shown = false; return 0; }
uint32_t ResetUbersplat(jass_t *j) { jassUbersplat_t *u = jass_checkhandle(j, 1, "ubersplat"); if (u) u->finished = false; return 0; }
uint32_t FinishUbersplat(jass_t *j) { jassUbersplat_t *u = jass_checkhandle(j, 1, "ubersplat"); if (u) u->finished = true; return 0; }
uint32_t ShowUbersplat(jass_t *j) { jassUbersplat_t *u = jass_checkhandle(j, 1, "ubersplat"); if (u) u->shown = jass_checkboolean(j, 2); return 0; }
uint32_t SetUbersplatRender(jass_t *j) { jassUbersplat_t *u = jass_checkhandle(j, 1, "ubersplat"); if (u) u->render = jass_checkboolean(j, 2); return 0; }
uint32_t SetUbersplatRenderAlways(jass_t *j) { jassUbersplat_t *u = jass_checkhandle(j, 1, "ubersplat"); if (u) u->render_always = jass_checkboolean(j, 2); return 0; }

/* The edition being played as common.j's version payload (VERSION_REIGN_OF_CHAOS = 0, VERSION_FROZEN_THRONE = 1):
 * fs_expansion, which -roc, -tft and the launcher set and the map's data set already follows. The three natives
 * answered 0 whatever was played, so The Frozen Throne's melee AI never picked a fourth hero (common.ai) and
 * Blizzard.j's `VersionGet() == VERSION_REIGN_OF_CHAOS` could not tell the editions apart. */
static uint32_t G_JassVersion(void) { return atoi(gi.CvarString("fs_expansion", "0")) != 0; }
uint32_t VersionGet(jass_t *j) {
    API_ALLOC(uint32_t, version);
    *version = G_JassVersion();
    return 1;
}
/* Version enums are typed handles from ConvertVersion, not integer arguments. A version at or below the one being
 * played is compatible. No retail script calls VersionSupported; with War3x's archives hidden in Reign of Chaos the
 * versions this run can play are the same set, so it answers alike. */
uint32_t VersionCompatible(jass_t *j) {
    uint32_t *version = jass_checkhandle(j, 1, "version");
    return jass_pushboolean(j, version && *version <= G_JassVersion());
}
uint32_t VersionSupported(jass_t *j) { return VersionCompatible(j); }
uint32_t ReloadGameCachesFromDisk(jass_t *j) {
    (void)j;
    return jass_pushboolean(j, true);
}
/* BlzChangeMinimapTerrainTex: swap the gameplay minimap background image
 * (e.g. maps that hold lobby artwork in war3mapMap.blp and switch to the real
 * terrain minimap at game start). Marks connected consoles dirty so FT_MINIMAP
 * resends with the new image configstring index. */
uint32_t BlzChangeMinimapTerrainTex(jass_t *j) {
    cstring_t path = jass_checkstring(j, 1);
    uint32_t const img = path && *path ? GI_ImageIndex(&gi, path) : 0;
    if (!path || !*path || !img) return jass_pushboolean(j, false);
    level.minimap_terrain_image = img;
    FOR_LOOP(i, game.max_clients)
        if (game.clients[i].connected) game.clients[i].resourcebar.gold = -1;
    return jass_pushboolean(j, true);
}
