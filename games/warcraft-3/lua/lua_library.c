/* lua_library.c: what a Lua map script finds beside the natives. The library itself without its ways out of the game
 * (vendor/lua/README.md), and the functions Warcraft III adds. */

#include "lua_local.h"
#include "vendor/lua/lualib.h"

#include <time.h>

/* =========================================================================
 * Warcraft III's own functions
 * ========================================================================= */

/* FourCC("hfoo"): the integer JASS writes as 'hfoo'. */
static int lua_fourcc(lua_State *L) {
    size_t length;
    uint8_t const *const text = (uint8_t const *)luaL_checklstring(L, 1, &length);
    lua_Integer value = 0;
    FOR_LOOP(i, MIN(length, (size_t)4)) value = value << 8 | text[i];
    lua_pushinteger(L, value);
    return 1;
}

static int lua_array_default(lua_State *L) {
    lua_pushvalue(L, lua_upvalueindex(1));
    return 1;
}

/* __jarray(default): a table that answers `default` where nothing was stored, as a JASS array does. */
int lua_new_array(lua_State *L) {
    lua_settop(L, 1);
    lua_newtable(L);
    if (lua_isnil(L, 1)) return 1;
    lua_createtable(L, 0, 1);
    lua_pushvalue(L, 1);
    lua_pushcclosure(L, lua_array_default, 1);
    lua_setfield(L, -2, "__index");
    lua_setmetatable(L, -2);
    return 1;
}

static int lua_log_line(lua_State *L) {
    fprintf(stderr, "Lua: %s\n", luaL_checkstring(L, 1));
    return 0;
}

/* =========================================================================
 * math.random
 * ========================================================================= */

/* splitmix64: every bit of the state counts, and any seed is a good one. The library's own used the C library's
 * rand(), which the engine shares and each platform makes in its own way. */
static uint64_t lua_random_next(luaVm_t *vm) {
    uint64_t z = vm->random += 0x9E3779B97F4A7C15ull; // golden ratio step of splitmix64
    z = (z ^ z >> 30) * 0xBF58476D1CE4E5B9ull;        // its two mixing factors
    z = (z ^ z >> 27) * 0x94D049BB133111EBull;
    return z ^ z >> 31;
}

/* The first use draws the seed from the game's own random numbers, which every machine has alike. */
static void lua_random_start(luaVm_t *vm, lua_State *L) {
    if (vm->random_seeded) return;
    vm->random_seeded = true;
    lua_getglobal(L, "GetRandomInt");
    if (!lua_isfunction(L, -1)) { lua_pop(L, 1); return; }
    lua_pushinteger(L, 0);
    lua_pushinteger(L, INT32_MAX);
    lua_call(L, 2, 1);
    vm->random = (uint64_t)lua_tointeger(L, -1);
    lua_pop(L, 1);
}

static int lua_random(lua_State *L) {
    luaVm_t *const vm = lua_vm(L);
    lua_Integer low = 1, high;
    int const args = lua_gettop(L);
    lua_random_start(vm, L);
    uint64_t const bits = lua_random_next(vm);
    if (!args) {
        lua_pushnumber(L, (lua_Number)(bits >> 11) * 0x1p-53); // the 53 bits a double holds, below 1
        return 1;
    }
    if (args > 2) return luaL_error(L, "wrong number of arguments");
    if (args == 2) low = luaL_checkinteger(L, 1);
    high = luaL_checkinteger(L, args);
    luaL_argcheck(L, low <= high, args, "interval is empty");
    uint64_t const span = (uint64_t)high - (uint64_t)low + 1;
    lua_pushinteger(L, (lua_Integer)((uint64_t)low + (span ? bits % span : bits)));
    return 1;
}

static int lua_random_seed(lua_State *L) {
    luaVm_t *const vm = lua_vm(L);
    int integral = 0;
    lua_Integer const seed = lua_tointegerx(L, 1, &integral);
    lua_Number const number = luaL_checknumber(L, 1);
    if (integral) vm->random = (uint64_t)seed;
    else memcpy(&vm->random, &number, sizeof(vm->random));
    vm->random_seeded = true;
    return 0;
}

/* =========================================================================
 * os: the clock only
 * ========================================================================= */

static int lua_os_clock(lua_State *L) {
    double const ms = jass_host.Clock ? jass_host.Clock() : jass_host.GetTime ? jass_host.GetTime() : 0;
    lua_pushnumber(L, ms / 1000.0);
    return 1;
}

static int lua_date_field(lua_State *L, cstring_t name, int fallback) {
    int integral = 0;
    lua_getfield(L, 1, name);
    lua_Integer const value = lua_tointegerx(L, -1, &integral);
    lua_pop(L, 1);
    if (!integral && fallback < 0) return luaL_error(L, "field '%s' missing in date table", name);
    return integral ? (int)MAX(MIN(value, 1000000), -1000000) : fallback; // far past any date mktime takes
}

static int lua_os_time(lua_State *L) {
    if (lua_isnoneornil(L, 1)) { lua_pushinteger(L, (lua_Integer)time(NULL)); return 1; }
    luaL_checktype(L, 1, LUA_TTABLE);
    struct tm date = { 0 };
    date.tm_year = lua_date_field(L, "year", -1) - 1900;
    date.tm_mon = lua_date_field(L, "month", -1) - 1;
    date.tm_mday = lua_date_field(L, "day", -1);
    date.tm_hour = lua_date_field(L, "hour", 12); // noon, as os.time assumes
    date.tm_min = lua_date_field(L, "min", 0);
    date.tm_sec = lua_date_field(L, "sec", 0);
    date.tm_isdst = -1; // unknown
    lua_pushinteger(L, (lua_Integer)mktime(&date));
    return 1;
}

static void lua_set_date(lua_State *L, cstring_t name, int value) {
    lua_pushinteger(L, value);
    lua_setfield(L, -2, name);
}

/* os.date: strftime takes only conversions it knows, since others are undefined in C. */
static int lua_os_date(lua_State *L) {
    cstring_t format = luaL_optstring(L, 1, "%c");
    time_t const at = lua_isnoneornil(L, 2) ? time(NULL) : (time_t)luaL_checkinteger(L, 2);
    bool const utc = *format == '!';
    struct tm const *const date = utc ? gmtime(&at) : localtime(&at);
    if (!date) return luaL_error(L, "time result cannot be represented");
    if (utc) format++;
    if (!strncmp(format, "*t", 2)) {
        lua_createtable(L, 0, 9); // fields set below
        lua_set_date(L, "year", date->tm_year + 1900), lua_set_date(L, "month", date->tm_mon + 1);
        lua_set_date(L, "day", date->tm_mday), lua_set_date(L, "hour", date->tm_hour);
        lua_set_date(L, "min", date->tm_min), lua_set_date(L, "sec", date->tm_sec);
        lua_set_date(L, "yday", date->tm_yday + 1), lua_set_date(L, "wday", date->tm_wday + 1);
        lua_pushboolean(L, date->tm_isdst > 0);
        lua_setfield(L, -2, "isdst");
        return 1;
    }
    luaL_Buffer out;
    luaL_buffinit(L, &out);
    for (; *format; format++) {
        char text[128], conversion[3] = { '%', format[1], '\0' }; // bytes; the longest conversion is a full date
        if (*format != '%') { luaL_addchar(&out, *format); continue; }
        if (!format[1] || !strchr("aAbBcdHIjmMpSUwWxXyYZ%", format[1]))
            return luaL_error(L, "invalid conversion specifier '%s'", conversion);
        luaL_addlstring(&out, text, strftime(text, sizeof(text), conversion, date));
        format++;
    }
    luaL_pushresult(&out);
    return 1;
}

/* =========================================================================
 * The sandbox
 * ========================================================================= */

/* What `load` reads from a function, kept as it comes: a save needs the text. */
typedef struct { int pieces, count; } luaReader_t;

static char const *lua_read_piece(lua_State *L, void *data, size_t *size) {
    luaReader_t *const reader = data;
    luaL_checkstack(L, 3, "too many nested functions");
    lua_pushvalue(L, 1);
    lua_call(L, 0, 1);
    if (lua_isnil(L, -1)) { lua_pop(L, 1); *size = 0; return NULL; }
    if (!lua_isstring(L, -1)) luaL_error(L, "reader function must return a string");
    char const *const text = lua_tolstring(L, -1, size);
    lua_rawseti(L, reader->pieces, ++reader->count); /* which keeps it while the compiler reads */
    return text;
}

static void lua_join_pieces(lua_State *L, luaReader_t const *reader) {
    luaL_Buffer text;
    luaL_buffinit(L, &text);
    FOR_LOOP(i, reader->count) lua_rawgeti(L, reader->pieces, (int)i + 1), luaL_addvalue(&text);
    luaL_pushresult(&text);
}

/* load(text or function, name, mode, environment) with text only: a crafted binary chunk can make the interpreter
 * read and write anywhere. The functions it makes remember their text, from which a load of a save makes them again. */
static int lua_load_text(lua_State *L) {
    size_t length;
    char const *const text = lua_tolstring(L, 1, &length);
    char const *const name = luaL_optstring(L, 2, text ? text : "=(load)");
    bool const environment = !lua_isnone(L, 4);
    int status;
    if (!text) luaL_checktype(L, 1, LUA_TFUNCTION);
    lua_settop(L, 4);
    lua_newtable(L);
    luaReader_t reader = { .pieces = 5 };
    if (text) status = luaL_loadbufferx(L, text, length, name, "t");
    else status = lua_load(L, lua_read_piece, &reader, name, "t");
    if (status != LUA_OK) {
        lua_pushnil(L);
        lua_insert(L, -2);
        return 2;
    }
    if (environment) {
        lua_pushvalue(L, 4);
        if (!lua_setupvalue(L, -2, 1)) lua_pop(L, 1);
    }
    lua_createtable(L, 2, 0); /* its text and its name, as lua_image_load.c makes it too */
    if (text) lua_pushvalue(L, 1);
    else lua_join_pieces(L, &reader);
    lua_rawseti(L, -2, 1);
    lua_pushstring(L, name);
    lua_rawseti(L, -2, 2);
    lua_image_tag(L);
    return 1;
}

/* In Lua because the natives it calls are Lua functions by then. print: on screen for the local player, and in the
 * log. */
static char const lua_prelude[] =
    "local log = ...\n"
    "local concat, select, tostring = table.concat, select, tostring\n"
    "function print(...)\n"
    "  local parts = {...}\n"
    "  for i = 1, select('#', ...) do parts[i] = tostring(parts[i]) end\n"
    "  local text = concat(parts, '\\t')\n"
    "  log(text)\n"
    "  if DisplayTimedTextToPlayer and GetLocalPlayer then\n"
    "    DisplayTimedTextToPlayer(GetLocalPlayer(), 0, 0, 10, text)\n" /* seconds, as DisplayTextToPlayer shows text */
    "  end\n"
    "end\n";

static void lua_set_functions(lua_State *L, cstring_t table, luaL_Reg const *functions) {
    lua_getglobal(L, table);
    luaL_setfuncs(L, functions, 0);
    lua_pop(L, 1);
}

/* Every C function a script can come to hold, by the name a save has for it: the bridge's and the library's own first,
 * then what the library's tables hold now. */
static void lua_name_library(luaVm_t *vm, lua_State *L) {
    static cstring_t const tables[] = {
        "_G", LUA_COLIBNAME, LUA_TABLIBNAME, LUA_STRLIBNAME, LUA_MATHLIBNAME, LUA_UTF8LIBNAME, "os"
    };
    luaNamed_t const own[] = {
        { "native", lua_call_native, LUA_FORM_NATIVE }, { "array.default", lua_array_default, LUA_FORM_VALUE },
        { "print.log", lua_log_line, LUA_FORM_LIGHT }, { "jass.concat", lua_jass_concat, LUA_FORM_LIGHT },
        { "jass.divide", lua_jass_divide, LUA_FORM_LIGHT }
    };
    uint32_t room = sizeof(own) / sizeof(*own) + lua_vendor_library_count;
    FOR_LOOP(i, sizeof(tables) / sizeof(*tables)) {
        lua_getglobal(L, tables[i]);
        for (lua_pushnil(L); lua_next(L, -2); lua_pop(L, 1)) room++;
        lua_pop(L, 1);
    }
    if (!(vm->library = jass_alloc((long)(room * sizeof(*vm->library))))) luaL_error(L, "not enough memory");
    memset(vm->library, 0, room * sizeof(*vm->library));
    memcpy(vm->library, own, sizeof(own));
    memcpy(vm->library + sizeof(own) / sizeof(*own), lua_vendor_library, lua_vendor_library_count * sizeof(*vm->library));
    vm->num_library = sizeof(own) / sizeof(*own) + lua_vendor_library_count;
    FOR_LOOP(i, sizeof(tables) / sizeof(*tables)) {
        lua_getglobal(L, tables[i]);
        for (lua_pushnil(L); lua_next(L, -2); lua_pop(L, 1)) {
            if (!lua_iscfunction(L, -1)) continue;
            luaNamed_t *const named = vm->library + vm->num_library++;
            snprintf(named->name, sizeof(named->name), "%s.%s", tables[i], lua_tostring(L, -2));
            named->call = lua_tocfunction(L, -1);
        }
        lua_pop(L, 1);
    }
}

void lua_open_library(luaVm_t *vm, lua_State *L) {
    static luaL_Reg const libraries[] = {
        { "_G", luaopen_base }, { LUA_COLIBNAME, luaopen_coroutine }, { LUA_TABLIBNAME, luaopen_table },
        { LUA_STRLIBNAME, luaopen_string }, { LUA_MATHLIBNAME, luaopen_math }, { LUA_UTF8LIBNAME, luaopen_utf8 },
        { NULL, NULL }
    };
    static luaL_Reg const game[] = { { "FourCC", lua_fourcc }, { "__jarray", lua_new_array }, { NULL, NULL } };
    static luaL_Reg const random[] = { { "random", lua_random }, { "randomseed", lua_random_seed }, { NULL, NULL } };
    static luaL_Reg const clock[] = {
        { "clock", lua_os_clock }, { "date", lua_os_date }, { "time", lua_os_time }, { NULL, NULL }
    };
    for (luaL_Reg const *library = libraries; library->name; library++) {
        luaL_requiref(L, library->name, library->func, 1);
        lua_pop(L, 1);
    }
    lua_set_functions(L, "_G", game);
    lua_set_functions(L, "math", random);
    luaL_newlib(L, clock);
    lua_setglobal(L, "os");
    lua_pushnil(L), lua_setglobal(L, "dofile");
    lua_pushnil(L), lua_setglobal(L, "loadfile");
    lua_pushcfunction(L, lua_load_text), lua_setglobal(L, "load");
    lua_name_library(vm, L);
    if (vm->parent) return; /* a load brings print() with the script's other functions */
    luaSource_t const *const prelude = lua_add_source(vm, lua_prelude, "=print");
    if (!prelude) luaL_error(L, "not enough memory");
    lua_pushcfunction(L, lua_log_line);
    lua_run_source(vm, L, prelude, 1);
}
