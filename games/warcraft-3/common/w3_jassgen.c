/*
 * w3_jassgen.c - the parts of war3map.j World Editor 1.29.2 writes from war3map.w3i (w3_jassgen.h,
 * docs/editor/map-script.md), and the rewrite that puts every generated part into a script. Each part here is a
 * function of the map's players, forces, ally priorities,
 * upgrades, techs, camera bounds and environment, written in World Editor's text: four-space indents, "Player(N)",
 * reals with one decimal, fog values with three. The forms were read off the 187 1.29.2 maps' scripts; maptool -jassgen
 * measures them against every one.
 */
#include "games/warcraft-3/common/w3_jassgen_local.h"
#include "games/warcraft-3/common/w3_props.h"
#include "common/mapinfo.h"
#include <stdarg.h>

#define W3_JASS_GROW 4096     // bytes a text grows by at least, so a part does not reallocate per line
#define W3_WEATHER_SPAN 128.0f // world units per terrain tile: the weather area spans the terrain's vertices

/* Where a part sits in a script and which lines World Editor writes in it; a part holding another line is not its
 * form and is left alone. A section is its header comment and everything up to the next section's. */
typedef struct {
    cstring_t name;           /* the function, or the section's header word */
    bool section;             /* a section: inserted before the next section the script has when it is new */
    bool optional;            /* absent when it has nothing to say */
    bool nested;              /* its statements nest (if, loop): any indent of four spaces a level */
    cstring_t const *lines;   /* the statements it may hold, by their start after the indent; NULL ends */
} w3JassForm_t;

static cstring_t const w3_lines_config[] = {
    "call SetMapName(", "call SetMapDescription(", "call SetPlayers(", "call SetTeams(", "call SetGamePlacement(",
    "call DefineStartLocation(", "// Player setup", "call InitCustomPlayerSlots(", "call SetPlayerSlotAvailable(",
    "call InitGenericPlayerSlots(", "call InitCustomTeams(", "call InitAllyPriorities(", NULL };
static cstring_t const w3_lines_slots[] = {
    "// Player ", "call SetPlayerStartLocation(", "call ForcePlayerStartLocation(", "call SetPlayerColor(",
    "call SetPlayerRacePreference(", "call SetPlayerRaceSelectable(", "call SetPlayerController(", NULL };
static cstring_t const w3_lines_teams[] = {
    "// Force: ", "call SetPlayerTeam(", "call SetPlayerState(", "//   ", "call SetPlayerAllianceState",
    "call SetPlayerAlliance(", NULL };
static cstring_t const w3_lines_allypri[] = { "call SetStartLocPrioCount(", "call SetStartLocPrio(", NULL };
static cstring_t const w3_lines_upgrades[] = {
    "call SetPlayerTechResearched(", "call SetPlayerTechMaxAllowed(", "call InitUpgrades_Player", NULL };
static cstring_t const w3_lines_techtree[] = {
    "call SetPlayerTechMaxAllowed(", "call SetPlayerAbilityAvailable(", "call InitTechTree_Player", NULL };
/* main's lines in World Editor's order: the environment from war3map.w3i, then its calls of the sections' functions */
static cstring_t const w3_lines_main[] = {
    "local weathereffect we", "call SetCameraBounds(", "call SetDayNightModels(", "call SetTerrainFogEx(",
    "call SetWaterBaseColor(", "set we = AddWeatherEffect( Rect(", "call EnableWeatherEffect( we, true )",
    "call NewSoundEnvironment(", "call SetAmbientDaySound(", "call SetAmbientNightSound(", "call SetMapMusic(",
    "call InitSounds(  )", "call CreateRegions(  )", "call CreateCameras(  )", "call InitUpgrades(  )",
    "call InitTechTree(  )", "call CreateAllDestructables(  )", "call CreateAllItems(  )", "call InitRandomGroups(  )",
    "call CreateAllUnits(  )", "call InitBlizzard(  )", "call InitGlobals(  )", "call InitCustomTriggers(  )",
    "call RunInitializationTriggers(  )", NULL };
static cstring_t const w3_lines_globals[] = {
    "// Generated", "rect ", "camerasetup ", "sound ", "string ", "trigger ", "unit ", "destructable ",
    "// Random Groups", "integer array gg_rg_", NULL };
static cstring_t const w3_lines_drops[] = {
    "local widget  trigWidget = null", "local unit    trigUnit   = null", "local integer itemID     = 0",
    "local boolean canDrop    = true", "set trigWidget = bj_lastDyingWidget", "if (trigWidget == null) then",
    "set trigUnit = GetTriggerUnit()", "endif", "if (trigUnit != null) then", "set canDrop = ", "if (canDrop",
    "// Item set ", "call RandomDistReset(  )", "call RandomDistAddItem( ", "set itemID = RandomDistChoose(  )",
    "call UnitDropItem( trigUnit, itemID )", "else", "call WidgetDropItem( trigWidget, itemID )",
    "set bj_lastDyingWidget = null", "call DestroyTrigger(GetTriggeringTrigger())", NULL };
static cstring_t const w3_lines_groups[] = {
    "local integer curset", "// Group ", "call RandomDistReset(  )", "call RandomDistAddItem( ",
    "set curset = RandomDistChoose(  )", "if (curset == ", "elseif (curset == ", "else", "endif", "set gg_rg_", NULL };
static cstring_t const w3_lines_sounds[] = {
    "set gg_snd_", "call SetSoundParamsFromLabel( ", "call SetSoundDuration( ", "call SetSoundChannel( ",
    "call SetSoundVolume( ", "call SetSoundPitch( ", "call SetSoundDistances( ", "call SetSoundDistanceCutoff( ",
    "call SetSoundConeAngles( ", "call SetSoundConeOrientation( ", NULL };
static cstring_t const w3_lines_dests[] = {
    "local destructable d", "local trigger t", "local real life", "set gg_dest_", "set life = GetDestructableLife( ",
    "call SetDestructableLife( ", NULL };
static cstring_t const w3_lines_items[] = {
    "local integer itemID", "call CreateItem( ", "set itemID = ChooseRandomItemEx( ", "if (itemID != -1) then", "endif",
    NULL };
static cstring_t const w3_lines_units[] = {
    "local player p = Player(", "local unit u", "local integer unitID", "local trigger t", "local real life",
    "set u = CreateUnit( p, ", "set gg_unit_", "set life = GetUnitState( ", "call SetUnitState( ", "call SetUnitColor( ",
    "call SetResourceAmount( ", "call SetHeroLevel( ", "call SetHeroStr( ", "call SetHeroAgi( ", "call SetHeroInt( ",
    "call SelectHeroSkill( ", "call IssueImmediateOrder( ", "call SetUnitAcquireRange( ", "call UnitAddItemToSlotById( ",
    "call WaygateSetDestination( ", "call WaygateActivate( ", "set t = CreateTrigger(  )",
    "call TriggerRegisterUnitEvent( t, ", "call TriggerAddAction( t, function ", "set unitID = ", "if (unitID != -1) then",
    "endif", "call RandomDistReset(  )", "call RandomDistAddItem( '", "call Create", NULL };
static cstring_t const w3_lines_regions[] = {
    "local weathereffect we", "set gg_rct_", "set we = AddWeatherEffect( gg_rct_", "call EnableWeatherEffect( we, true )",
    "call SetSoundPosition( gg_snd_", "call RegisterStackedSound( gg_snd_", NULL };
static cstring_t const w3_lines_cameras[] = {
    "set gg_cam_", "call CameraSetupSetField( gg_cam_", "call CameraSetupSetDestPosition( gg_cam_", NULL };

static w3JassForm_t const w3_jass_forms[JG_COUNT] = {
    [JG_CONFIG] = { "config", false, false, false, w3_lines_config },
    [JG_SLOTS] = { "InitCustomPlayerSlots", false, false, false, w3_lines_slots },
    [JG_TEAMS] = { "InitCustomTeams", false, false, false, w3_lines_teams },
    [JG_ALLYPRI] = { "InitAllyPriorities", false, true, false, w3_lines_allypri },
    [JG_UPGRADES] = { "Upgrades", true, true, false, w3_lines_upgrades },
    [JG_TECHTREE] = { "TechTree", true, true, false, w3_lines_techtree },
    [JG_MAIN] = { "main", false, false, false, w3_lines_main },
    [JG_GLOBALS] = { "globals", false, false, false, w3_lines_globals },
    [JG_DROPS] = { "Unit Item Tables", true, true, true, w3_lines_drops },
    [JG_SOUNDS] = { "Sounds", true, true, false, w3_lines_sounds },
    [JG_DESTS] = { "Destructable Objects", true, true, false, w3_lines_dests },
    [JG_ITEMS] = { "Items", true, true, true, w3_lines_items },
    [JG_UNITS] = { "Unit Creation", true, true, true, w3_lines_units },
    [JG_REGIONS] = { "Regions", true, true, false, w3_lines_regions },
    [JG_CAMERAS] = { "Cameras", true, true, false, w3_lines_cameras },
    [JG_GROUPS] = { "Random Groups", true, true, true, w3_lines_groups },
    [JG_TABLES] = { "Map Item Tables", true, true, true, w3_lines_drops },
};

/* The sections of a script in World Editor's order (read off the 1.29.2 maps' scripts): a new section goes before
 * the first of those after it that the script has. Custom Script Code and Triggers (from war3map.wct and war3map.wtg)
 * are not rewritten; they stay as they are. */
static cstring_t const w3_sections[] = {
    "Global Variables", "Random Groups", "Map Item Tables", "Unit Item Tables", "Sounds", "Destructable Objects", "Items",
    "Unit Creation", "Regions", "Cameras", "Custom Script Code", "Triggers", "Upgrades", "TechTree", "Players",
    "Main Initialization", "Map Configuration",
};

/* The parts in the order a script holds them: a rewrite goes through them so, which keeps new sections in order. */
static w3JassPart_t const w3_part_order[JG_COUNT] = {
    JG_GLOBALS, JG_GROUPS, JG_TABLES, JG_DROPS, JG_SOUNDS, JG_DESTS, JG_ITEMS, JG_UNITS, JG_REGIONS, JG_CAMERAS, JG_UPGRADES, JG_TECHTREE,
    JG_SLOTS, JG_TEAMS, JG_ALLYPRI, JG_MAIN, JG_CONFIG,
};

/* war3map.w3i's player types and races as World Editor names them in the script (common.j's MAP_CONTROL_ and
 * RACE_PREF_): a type or race past the table is written as the first, logged. */
static cstring_t const w3_controls[] = { "USER", "USER", "COMPUTER", "NEUTRAL", "RESCUABLE" };
static cstring_t const w3_races[] = { "RANDOM", "HUMAN", "ORC", "UNDEAD", "NIGHTELF" };

/* The force flags whose players World Editor joins pairwise, with the comment and the Blizzard.j call it writes.
 * TODO: no 1.29.2 map shares units or advanced unit control; their comments are not read off a map. */
static struct {
    uint32_t flag;
    cstring_t comment, call;
} const w3_alliances[] = {
    { allied_force_1, "Allied", "SetPlayerAllianceStateAllyBJ" },
    { share_vision, "Shared Vision", "SetPlayerAllianceStateVisionBJ" },
    { share_unit_control, "Shared Units", "SetPlayerAllianceStateControlBJ" },
    { share_advanced_unit_control, "Advanced Unit Control", "SetPlayerAllianceStateFullControlBJ" },
};

cstring_t const w3_rule = "//***************************************************************************";

cstring_t const w3_jass_parts[JG_COUNT] = {
    "config", "InitCustomPlayerSlots", "InitCustomTeams", "InitAllyPriorities", "Upgrades", "TechTree", "main",
    "globals", "Unit Item Tables", "Sounds", "Destructable Objects", "Items", "Unit Creation", "Regions", "Cameras",
    "Random Groups", "Map Item Tables",
};

void W3_TextFree(w3Text_t *t) { free(t->text), *t = (w3Text_t){ 0 }; }

void W3_Append(w3Text_t *t, char const *text, uint32_t len) {
    if (t->len + len + 1 > t->cap)
        t->cap = MAX(t->cap * 2, t->len + len + 1 + W3_JASS_GROW), t->text = realloc(t->text, t->cap);
    memcpy(t->text + t->len, text, len), t->len += len, t->text[t->len] = '\0';
}

void W3_Line(w3Text_t *t, cstring_t eol, int indent, cstring_t fmt, ...) {
    char line[W3_JASS_LINE];
    va_list args;
    va_start(args, fmt);
    int const n = vsnprintf(line, sizeof(line), fmt, args);
    va_end(args);
    if (n >= (int)sizeof(line)) fprintf(stderr, "w3_jassgen: a line is longer than %d bytes, cut\n", W3_JASS_LINE);
    FOR_LOOP(i, indent) W3_Append(t, "    ", 4);
    W3_Append(t, line, (uint32_t)MIN(MAX(n, 0), (int)sizeof(line) - 1));
    W3_Append(t, eol, (uint32_t)strlen(eol));
}

void W3_Quote(cstring_t in, char *out, size_t size) {
    size_t n = 0;
    for (; in && *in && n + 2 < size; in++) {
        if (*in == '\\' || *in == '"') out[n++] = '\\';
        out[n++] = *in;
    }
    out[n] = '\0';
}

static cstring_t W3_Pick(cstring_t const *names, uint32_t count, uint32_t value, cstring_t what) {
    if (value < count) return names[value];
    fprintf(stderr, "w3_jassgen: war3map.w3i %s %u has no script name, written as %s\n", what, value, names[0]);
    return names[0];
}

/* Start locations a player has a priority for, counted over the w3i players its masks name, itself too as World
 * Editor counts it; with p NULL, whether any player has one: without, World Editor writes no InitAllyPriorities. */
static uint32_t W3_AllyPriCount(w3iFile_t const *w, w3iPlayer_t const *p) {
    uint32_t count = 0;
    if (!p) {
        FOR_EACH_ARRAY(w3iPlayer_t, q, w->playerList) count += W3_AllyPriCount(w, q);
        return count;
    }
    FOR_EACH_ARRAY(w3iPlayer_t, o, w->playerList) count += ((p->allyHigh | p->allyLow) >> o->number) & 1;
    return count;
}

static void W3_Config(w3JassIn_t const *in, cstring_t eol, w3Text_t *t) {
    w3iFile_t const *w = in->w3i;
    uint32_t const players = ARRAY_COUNT(w->playerList);
    W3_Line(t, eol, 0, "function config takes nothing returns nothing");
    W3_Line(t, eol, 1, "call SetMapName( \"%s\" )", w->name ? w->name : "");
    W3_Line(t, eol, 1, "call SetMapDescription( \"%s\" )", w->desc ? w->desc : "");
    W3_Line(t, eol, 1, "call SetPlayers( %u )", players);
    W3_Line(t, eol, 1, "call SetTeams( %u )", players);
    W3_Line(t, eol, 1, "call SetGamePlacement( MAP_PLACEMENT_TEAMS_TOGETHER )");
    W3_Line(t, eol, 0, "");
    FOR_LOOP(i, players)
        W3_Line(t, eol, 1, "call DefineStartLocation( %u, %.1f, %.1f )", i, w->playerList[i].start[0],
                w->playerList[i].start[1]);
    W3_Line(t, eol, 0, "");
    W3_Line(t, eol, 1, "// Player setup");
    W3_Line(t, eol, 1, "call InitCustomPlayerSlots(  )");
    if (w->flags & use_custom_forces)
        W3_Line(t, eol, 1, "call InitCustomTeams(  )");
    else {
        FOR_EACH_ARRAY(w3iPlayer_t, p, w->playerList)
            if (p->type == kPlayerTypeHuman) W3_Line(t, eol, 1, "call SetPlayerSlotAvailable( Player(%u), MAP_CONTROL_USER )", p->number);
        W3_Line(t, eol, 1, "call InitGenericPlayerSlots(  )");
    }
    if (W3_AllyPriCount(w, NULL)) W3_Line(t, eol, 1, "call InitAllyPriorities(  )");
    W3_Line(t, eol, 0, "endfunction");
}

static void W3_Slots(w3JassIn_t const *in, cstring_t eol, w3Text_t *t) {
    w3iFile_t const *w = in->w3i;
    W3_Line(t, eol, 0, "function InitCustomPlayerSlots takes nothing returns nothing");
    FOR_LOOP(i, ARRAY_COUNT(w->playerList)) {
        w3iPlayer_t const *p = &w->playerList[i];
        uint32_t const n = p->number;
        W3_Line(t, eol, 0, "");
        W3_Line(t, eol, 1, "// Player %u", n);
        W3_Line(t, eol, 1, "call SetPlayerStartLocation( Player(%u), %u )", n, i);
        if (p->flags & fixed_start_position) W3_Line(t, eol, 1, "call ForcePlayerStartLocation( Player(%u), %u )", n, i);
        W3_Line(t, eol, 1, "call SetPlayerColor( Player(%u), ConvertPlayerColor(%u) )", n, n);
        W3_Line(t, eol, 1, "call SetPlayerRacePreference( Player(%u), RACE_PREF_%s )", n,
                W3_Pick(w3_races, sizeof(w3_races) / sizeof(*w3_races), p->race, "race"));
        W3_Line(t, eol, 1, "call SetPlayerRaceSelectable( Player(%u), %s )", n,
                !(w->flags & fixed_player_setting_for_custom_forces) || p->flags & race_selectable ? "true" : "false");
        W3_Line(t, eol, 1, "call SetPlayerController( Player(%u), MAP_CONTROL_%s )", n,
                W3_Pick(w3_controls, sizeof(w3_controls) / sizeof(*w3_controls), p->type, "player type"));
    }
    W3_Line(t, eol, 0, "");
    W3_Line(t, eol, 0, "endfunction");
}

/* Each pair of a force's players, both ways, in the players' order: one call per flag the force has; a force of one
 * player has no pairs and then no block. */
static void W3_Pairs(w3iFile_t const *w, w3iForce_t const *f, uint32_t members, cstring_t eol, w3Text_t *t) {
    FOR_LOOP(k, sizeof(w3_alliances) / sizeof(*w3_alliances)) {
        if (!(f->flags & w3_alliances[k].flag) || members < 2) continue;
        W3_Line(t, eol, 1, "//   %s", w3_alliances[k].comment);
        FOR_EACH_ARRAY(w3iPlayer_t, a, w->playerList) FOR_EACH_ARRAY(w3iPlayer_t, b, w->playerList)
            if (a != b && f->players & (1u << a->number) && f->players & (1u << b->number))
                W3_Line(t, eol, 1, "call %s( Player(%u), Player(%u), true )", w3_alliances[k].call, a->number, b->number);
        W3_Line(t, eol, 0, "");
    }
}

static void W3_Teams(w3JassIn_t const *in, cstring_t eol, w3Text_t *t) {
    w3iFile_t const *w = in->w3i;
    W3_Line(t, eol, 0, "function InitCustomTeams takes nothing returns nothing");
    FOR_LOOP(i, ARRAY_COUNT(w->forces)) {
        w3iForce_t const *f = &w->forces[i];
        uint32_t members = 0;
        FOR_EACH_ARRAY(w3iPlayer_t, p, w->playerList) members += (f->players >> p->number) & 1;
        if (!members) continue; /* a force of none of the map's players is not written */
        W3_Line(t, eol, 1, "// Force: %s", f->name ? f->name : "");
        FOR_EACH_ARRAY(w3iPlayer_t, p, w->playerList) {
            if (!(f->players & (1u << p->number))) continue;
            W3_Line(t, eol, 1, "call SetPlayerTeam( Player(%u), %u )", p->number, i);
            if (f->flags & allied_victory)
                W3_Line(t, eol, 1, "call SetPlayerState( Player(%u), PLAYER_STATE_ALLIED_VICTORY, 1 )", p->number);
        }
        W3_Line(t, eol, 0, "");
        W3_Pairs(w, f, members, eol, t);
    }
    W3_Line(t, eol, 0, "endfunction");
}

/* Each player's ally priorities: the other start locations in the players' order, low where the low mask names one
 * (a player in both masks is low), high otherwise; nothing when no player has any. */
static void W3_AllyPri(w3JassIn_t const *in, cstring_t eol, w3Text_t *t) {
    w3iFile_t const *w = in->w3i;
    if (!W3_AllyPriCount(w, NULL)) return;
    W3_Line(t, eol, 0, "function InitAllyPriorities takes nothing returns nothing");
    FOR_LOOP(i, ARRAY_COUNT(w->playerList)) {
        w3iPlayer_t const *p = &w->playerList[i];
        uint32_t const count = W3_AllyPriCount(w, p);
        uint32_t slot = 0;
        if (!count) continue;
        W3_Line(t, eol, 0, "");
        W3_Line(t, eol, 1, "call SetStartLocPrioCount( %u, %u )", i, count);
        FOR_LOOP(j, ARRAY_COUNT(w->playerList)) {
            uint32_t const bit = 1u << w->playerList[j].number;
            if (j == i || !((p->allyHigh | p->allyLow) & bit)) continue;
            W3_Line(t, eol, 1, "call SetStartLocPrio( %u, %u, %u, MAP_LOC_PRIO_%s )", i, slot++, j,
                    p->allyLow & bit ? "LOW" : "HIGH");
        }
    }
    W3_Line(t, eol, 0, "endfunction");
    W3_Line(t, eol, 0, "");
}

void W3_Header(cstring_t word, cstring_t eol, w3Text_t *t) {
    W3_Line(t, eol, 0, "%s", w3_rule);
    W3_Line(t, eol, 0, "//*");
    W3_Line(t, eol, 0, "//*  %s", word);
    W3_Line(t, eol, 0, "//*");
    W3_Line(t, eol, 0, "%s", w3_rule);
    W3_Line(t, eol, 0, "");
}

/* Whether another entry researches the same upgrade for the player to a higher level: World Editor writes only the
 * highest (AzureTowerDefense's 'Redt' 1 and 2 are one line, 2). */
static bool W3_Outresearched(w3iFile_t const *w, w3iUpgrade_t const *u, uint32_t n) {
    FOR_EACH_ARRAY(w3iUpgrade_t, v, w->upgrades)
        if (v->id == u->id && v->avail == upgrade_researched && v->level > u->level && v->players & (1u << n)) return true;
    return false;
}

/* A player's lines of the Upgrades section: researched levels and unavailable ones, in war3map.w3i's order. */
static uint32_t W3_UpgradeLines(w3JassIn_t const *in, uint32_t n, cstring_t eol, w3Text_t *t) {
    uint32_t lines = 0;
    FOR_EACH_ARRAY(w3iUpgrade_t, u, in->w3i->upgrades) {
        if (!(u->players & (1u << n)) || u->avail == upgrade_available) continue;
        if (u->avail == upgrade_researched && W3_Outresearched(in->w3i, u, n)) continue;
        if (t && u->avail == upgrade_researched)
            W3_Line(t, eol, 1, "call SetPlayerTechResearched( Player(%u), '%.4s', %u )", n, (char const *)&u->id, u->level + 1);
        else if (t)
            W3_Line(t, eol, 1, "call SetPlayerTechMaxAllowed( Player(%u), '%.4s', %u )", n, (char const *)&u->id, u->level);
        lines++;
    }
    return lines;
}

static uint32_t W3_TechLines(w3JassIn_t const *in, uint32_t n, cstring_t eol, w3Text_t *t) {
    uint32_t lines = 0;
    FOR_EACH_ARRAY(w3iTech_t, u, in->w3i->techs) {
        if (!(u->players & (1u << n))) continue;
        if (t && in->ability(u->id))
            W3_Line(t, eol, 1, "call SetPlayerAbilityAvailable( Player(%u), '%.4s', false )", n, (char const *)&u->id);
        else if (t)
            W3_Line(t, eol, 1, "call SetPlayerTechMaxAllowed( Player(%u), '%.4s', 0 )", n, (char const *)&u->id);
        lines++;
    }
    return lines;
}

/* The Upgrades or TechTree section: a function per player with lines, then the one calling them; empty when no
 * player has any, and then the script has no section. */
static void W3_Section(w3JassIn_t const *in, bool tech, cstring_t eol, w3Text_t *t) {
    w3iFile_t const *w = in->w3i;
    uint32_t (*const lines)(w3JassIn_t const *, uint32_t, cstring_t, w3Text_t *) = tech ? W3_TechLines : W3_UpgradeLines;
    cstring_t const name = tech ? "InitTechTree" : "InitUpgrades";
    bool any = false;
    FOR_EACH_ARRAY(w3iPlayer_t, p, w->playerList) any |= lines(in, p->number, eol, NULL) > 0;
    if (!any) return;
    W3_Header(tech ? "TechTree" : "Upgrades", eol, t);
    FOR_EACH_ARRAY(w3iPlayer_t, p, w->playerList) {
        if (!lines(in, p->number, eol, NULL)) continue;
        W3_Line(t, eol, 0, "function %s_Player%u takes nothing returns nothing", name, p->number);
        lines(in, p->number, eol, t);
        W3_Line(t, eol, 0, "endfunction");
        W3_Line(t, eol, 0, "");
    }
    W3_Line(t, eol, 0, "function %s takes nothing returns nothing", name);
    FOR_EACH_ARRAY(w3iPlayer_t, p, w->playerList)
        if (lines(in, p->number, eol, NULL)) W3_Line(t, eol, 1, "call %s_Player%u(  )", name, p->number);
    W3_Line(t, eol, 0, "endfunction");
    W3_Line(t, eol, 0, "");
}

/* main's environment lines, in World Editor's order. */
static void W3_MainEnv(w3JassIn_t const *in, cstring_t eol, w3Text_t *t) {
    w3iFile_t const *w = in->w3i;
    w3eFile_t const *e = in->w3e;
    float c[8];
    char a[MAX_PATHLEN], b[MAX_PATHLEN];
    bool const tft = w->format >= 25;
    W3_PlayableEdges(w, e, c);
    if (tft && w->weather) W3_Line(t, eol, 1, "local weathereffect we");
    W3_Line(t, eol, 1, "call SetCameraBounds( %.1f + GetCameraMargin(CAMERA_MARGIN_LEFT), %.1f + GetCameraMargin(CAMERA_MARGIN_BOTTOM), "
            "%.1f - GetCameraMargin(CAMERA_MARGIN_RIGHT), %.1f - GetCameraMargin(CAMERA_MARGIN_TOP), "
            "%.1f + GetCameraMargin(CAMERA_MARGIN_LEFT), %.1f - GetCameraMargin(CAMERA_MARGIN_TOP), "
            "%.1f - GetCameraMargin(CAMERA_MARGIN_RIGHT), %.1f + GetCameraMargin(CAMERA_MARGIN_BOTTOM) )",
            c[0], c[1], c[2], c[3], c[4], c[5], c[6], c[7]);
    W3_Quote(in->env.terrainLight, a, sizeof(a)), W3_Quote(in->env.unitLight, b, sizeof(b));
    W3_Line(t, eol, 1, "call SetDayNightModels( \"%s\", \"%s\" )", a, b);
    if (tft && w->flags & W3I_TERRAIN_FOG)
        W3_Line(t, eol, 1, "call SetTerrainFogEx( %u, %.1f, %.1f, %.3f, %.3f, %.3f, %.3f )", w->fogStyle, w->fogStart,
                w->fogEnd, w->fogDense, w->fogColor[2] / 255.0f, w->fogColor[1] / 255.0f, w->fogColor[0] / 255.0f);
    if (tft && w->flags & W3I_WATER_TINT)
        W3_Line(t, eol, 1, "call SetWaterBaseColor( %u, %u, %u, %u )", w->water[2], w->water[1], w->water[0], w->water[3]);
    if (tft && w->weather && e) {
        float const x = e->center[0], y = e->center[1];
        W3_Line(t, eol, 1, "set we = AddWeatherEffect( Rect(%.1f,%.1f,%.1f,%.1f), '%.4s' )", x, y,
                x + (float)(e->width - 1) * W3_WEATHER_SPAN, y + (float)(e->height - 1) * W3_WEATHER_SPAN,
                (char const *)&w->weather);
        W3_Line(t, eol, 1, "call EnableWeatherEffect( we, true )");
    }
    cstring_t const sound = tft && w->soundEnv && *w->soundEnv ? w->soundEnv : in->env.sound;
    W3_Line(t, eol, 1, "call NewSoundEnvironment( \"%s\" )", sound ? sound : "");
    W3_Line(t, eol, 1, "call SetAmbientDaySound( \"%s\" )", in->env.day ? in->env.day : "");
    W3_Line(t, eol, 1, "call SetAmbientNightSound( \"%s\" )", in->env.night ? in->env.night : "");
    W3_Line(t, eol, 1, "call SetMapMusic( \"Music\", true, 0 )");
}

/* Whether a part has anything to say for the map: main calls only the functions the script holds. */
static bool W3_Has(w3JassIn_t const *in, w3JassPart_t part) {
    w3Text_t t = { 0 };
    W3_JassPart(in, part, "\n", &t);
    bool const has = t.len > 0;
    return W3_TextFree(&t), has;
}

/* main's body: the environment, then the sections' functions in World Editor's order, each only when its section is
 * there, and the blank line before its end. */
static void W3_Main(w3JassIn_t const *in, cstring_t eol, w3Text_t *t) {
    struct { cstring_t name; bool has; } const calls[] = {
        { "InitSounds", in->w3s && ARRAY_COUNT(in->w3s->sounds) },
        { "CreateRegions", in->w3r && ARRAY_COUNT(in->w3r->regions) },
        { "CreateCameras", in->w3c && ARRAY_COUNT(in->w3c->cameras) },
        { "InitUpgrades", W3_Has(in, JG_UPGRADES) },
        { "InitTechTree", W3_Has(in, JG_TECHTREE) },
        { "CreateAllDestructables", W3_HasDests(in) },
        { "CreateAllItems", W3_HasItems(in) },
        { "InitRandomGroups", ARRAY_COUNT(in->w3i->unitTables) > 0 },
        { "CreateAllUnits", W3_Has(in, JG_UNITS) },
        { "InitBlizzard", true },
        { "InitGlobals", true },
        { "InitCustomTriggers", true },
        { "RunInitializationTriggers", in->refs.runinit },
    };
    W3_MainEnv(in, eol, t);
    FOR_LOOP(i, sizeof(calls) / sizeof(*calls)) if (calls[i].has) W3_Line(t, eol, 1, "call %s(  )", calls[i].name);
    W3_Line(t, eol, 0, "");
}

void W3_JassEnv(stbIniCache_t const *wedata, w3iFile_t const *w3i, w3JassEnv_t *env) {
    char const ground[2] = { (char)w3i->ground, 0 };
    char const light[2] = { (char)(w3i->format >= 25 && w3i->light ? w3i->light : w3i->ground), 0 };
    *env = (w3JassEnv_t){
        .terrainLight = Stb_IniCacheFind(wedata, "TerrainLights", light),
        .unitLight = Stb_IniCacheFind(wedata, "UnitLights", light),
        .day = Stb_IniCacheFind(wedata, "DayAmbience", ground),
        .night = Stb_IniCacheFind(wedata, "NightAmbience", ground),
        .sound = Stb_IniCacheFind(wedata, "SoundEnvironment", ground),
    };
    if (!env->terrainLight || !env->unitLight || !env->day || !env->night || !env->sound)
        fprintf(stderr, "w3_jassgen: UI\\WorldEditData.txt lacks tileset %s's lights, ambience or sound environment\n",
                ground);
}

void W3_JassPart(w3JassIn_t const *in, w3JassPart_t part, cstring_t eol, w3Text_t *out) {
    switch (part) {
    case JG_CONFIG: W3_Config(in, eol, out); break;
    case JG_SLOTS: W3_Slots(in, eol, out); break;
    case JG_TEAMS: W3_Teams(in, eol, out); break;
    case JG_ALLYPRI: W3_AllyPri(in, eol, out); break;
    case JG_UPGRADES: W3_Section(in, false, eol, out); break;
    case JG_TECHTREE: W3_Section(in, true, eol, out); break;
    case JG_MAIN: W3_Main(in, eol, out); break;
    case JG_GLOBALS: W3_JassGlobals(in, eol, out); break;
    case JG_DROPS: W3_JassUnitTables(in, eol, out); break;
    case JG_SOUNDS: W3_JassSounds(in, eol, out); break;
    case JG_DESTS: W3_JassDests(in, eol, out); break;
    case JG_ITEMS: W3_JassItems(in, eol, out); break;
    case JG_UNITS: W3_JassUnits(in, eol, out); break;
    case JG_REGIONS: W3_JassRegions(in, eol, out); break;
    case JG_CAMERAS: W3_JassCameras(in, eol, out); break;
    case JG_GROUPS: W3_JassGroups(in, eol, out); break;
    case JG_TABLES: W3_JassItemTables(in, eol, out); break;
    default: break;
    }
}

/* The line at p: its end without the line end; *next is where the next line starts. */
static uint32_t W3_LineEnd(char const *s, uint32_t size, uint32_t p, uint32_t *next) {
    uint32_t e = p;
    while (e < size && s[e] != '\n') e++;
    *next = e < size ? e + 1 : e;
    return e > p && s[e - 1] == '\r' ? e - 1 : e;
}

/* The line at p without its indent: its text in [*l, return). */
static uint32_t W3_Trim(char const *s, uint32_t size, uint32_t p, uint32_t *l, uint32_t *next) {
    uint32_t const e = W3_LineEnd(s, size, p, next);
    for (*l = p; *l < e && s[*l] == ' '; (*l)++) {}
    return e;
}

static bool W3_Starts(char const *s, uint32_t l, uint32_t e, cstring_t text) {
    size_t const n = strlen(text);
    return e - l >= n && !memcmp(s + l, text, n);
}

/* The first line from p on whose text (after its indent) is text, or starts with it when prefix; size if none. */
static uint32_t W3_FindLine(char const *s, uint32_t size, uint32_t p, cstring_t text, bool prefix) {
    for (uint32_t l, next, e; p < size; p = next)
        if (e = W3_Trim(s, size, p, &l, &next), W3_Starts(s, l, e, text) && (prefix || e - l == strlen(text))) return p;
    return size;
}

/* Past the line at p. */
static uint32_t W3_Next(char const *s, uint32_t size, uint32_t p) {
    uint32_t next;
    return p < size ? (W3_LineEnd(s, size, p, &next), next) : size;
}

/* The start of the line before p. */
static uint32_t W3_Prev(char const *s, uint32_t p) {
    for (p = p ? p - 1 : 0; p && s[p - 1] != '\n'; p--) {}
    return p;
}

static bool W3_Blank(char const *s, uint32_t size, uint32_t p) {
    uint32_t next;
    return p < size && W3_LineEnd(s, size, p, &next) == p;
}

/* A section's start: the rule line two lines above the line naming it; size when the script has none. */
static uint32_t W3_SectionAt(char const *s, uint32_t size, cstring_t word) {
    char head[W3_JASS_LINE];
    snprintf(head, sizeof(head), "//*  %s", word);
    uint32_t const h = W3_FindLine(s, size, 0, head, false);
    return h < size ? W3_Prev(s, W3_Prev(s, h)) : size;
}

/* Where a section that starts at s ends: the next section's rule line, past its own header's two. */
static uint32_t W3_SectionEnd(char const *s, uint32_t size, uint32_t at) {
    FOR_LOOP(i, 5) at = W3_Next(s, size, at); // the header's five lines: rule, comment, name, comment, rule
    return W3_FindLine(s, size, at, w3_rule, false);
}

/* Where a new section goes: the start of the first section after it, in World Editor's order, that the script has. */
static uint32_t W3_SectionSlot(char const *s, uint32_t size, cstring_t word) {
    uint32_t i = 0, at = size;
    while (i < sizeof(w3_sections) / sizeof(*w3_sections) && strcmp(w3_sections[i], word)) i++;
    for (i++; at == size && i < sizeof(w3_sections) / sizeof(*w3_sections); i++) at = W3_SectionAt(s, size, w3_sections[i]);
    return at;
}

bool W3_JassFind(char const *script, uint32_t size, w3JassPart_t part, uint32_t *start, uint32_t *end) {
    char head[W3_JASS_LINE];
    w3JassForm_t const *form = &w3_jass_forms[part];
    if (form->section) {
        uint32_t const s = W3_SectionAt(script, size, form->name);
        return s < size ? (*start = s, *end = W3_SectionEnd(script, size, s), true) : false;
    }
    if (part == JG_GLOBALS) { /* from the Generated comment to the end of the globals */
        uint32_t const g = W3_FindLine(script, size, 0, "globals", false);
        uint32_t const e = W3_FindLine(script, size, g, "endglobals", false);
        uint32_t const s = W3_FindLine(script, e, g, w3_lines_globals[0], false);
        return s < e && e < size ? (*start = s, *end = e, true) : false;
    }
    snprintf(head, sizeof(head), "function %s takes nothing returns nothing", form->name);
    uint32_t const f = W3_FindLine(script, size, 0, head, false);
    if (f == size) return false;
    uint32_t const last = W3_FindLine(script, size, f, "endfunction", false);
    if (part == JG_MAIN) return *start = W3_Next(script, size, f), *end = last, true; /* its body */
    uint32_t e = W3_Next(script, size, last);
    if (form->optional && W3_Blank(script, size, e)) e = W3_Next(script, size, e); /* the blank after */
    return *start = f, *end = e, true;
}

void W3_JassRefs(char const *script, uint32_t size, w3JassRefs_t *refs) {
    static cstring_t const named[] = { "trigger ", "unit ", "destructable " };
    uint32_t from, to, at = size, body, stop;
    *refs = (w3JassRefs_t){ 0 };
    if (W3_JassFind(script, size, JG_GLOBALS, &from, &to)) {
        uint32_t const groups = W3_FindLine(script, to, from, w3_lines_globals[8], false); /* the random groups */
        if (groups < to) to = W3_Prev(script, groups);                                     /* and the blank before */
        FOR_LOOP(k, sizeof(named) / sizeof(*named)) at = MIN(at, W3_FindLine(script, to, from, named[k], true));
        if (at < to) refs->globals = script + at, refs->len = to - at;
    }
    if (W3_JassFind(script, size, JG_MAIN, &body, &stop))
        refs->runinit = W3_FindLine(script, stop, body, "call RunInitializationTriggers(  )", false) < stop;
}

/* Whether the part's text in [start, end) is in World Editor's form: each line blank, a function's head or end, a
 * comment of the section's layout, or one of the part's statements, at World Editor's indent. main's is when it starts
 * with the camera bounds (or the weather's local). */
static bool W3_InForm(char const *s, uint32_t start, uint32_t end, w3JassPart_t part) {
    w3JassForm_t const *form = &w3_jass_forms[part];
    uint32_t l, next, e;
    if (part == JG_MAIN && (e = W3_Trim(s, end, start, &l, &next),
                            !W3_Starts(s, l, e, w3_lines_main[0]) && !W3_Starts(s, l, e, w3_lines_main[1])))
        return false;
    for (uint32_t p = start; p < end; p = next) {
        e = W3_Trim(s, end, p, &l, &next);
        char const *paren = memchr(s + l, '(', e - l);
        bool const head = W3_Starts(s, l, e, "function ") || W3_Starts(s, l, e, "endfunction") || W3_Starts(s, l, e, "//*") || W3_Starts(s, l, e, "//===");
        /* World Editor's indent and spacing: column 0 for a function's head and end and the section comments, four
         * spaces for a statement (a level each where they nest), a space after a call's parenthesis; an optimiser
         * strips both */
        bool const call = W3_Starts(s, l, e, "call ") && !W3_Starts(s, l, e, "call DestroyTrigger(");
        bool const spaced = !call || !paren || (paren + 1 < s + e && paren[1] == ' ');
        bool ok = l == e || (head ? l == p : (form->nested ? l > p && !((l - p) % 4) : l == p + 4) && spaced);
        if (part == JG_MAIN || part == JG_GLOBALS) ok &= !head;
        for (uint32_t k = 0; ok && !head && l < e; k++)
            if (!form->lines[k]) ok = false;
            else if (W3_Starts(s, l, e, form->lines[k])) break;
        if (!ok) return false;
    }
    return true;
}

/* The functions main calls for every map, which no part of the generator writes into a script that lacks them. */
static cstring_t const w3_main_needs[] = { "function InitGlobals takes nothing returns nothing",
                                           "function InitCustomTriggers takes nothing returns nothing" };

/* One change of a rewrite: [start, end) of the script becomes text (owned). */
typedef struct {
    uint32_t start, end;
    w3Text_t text;
} w3JassEdit_t;

/* Adds a change keeping the list in script order; changes at one place stay in the order they came. */
static void W3_Edit(w3JassEdit_t *edits, uint32_t *count, uint32_t start, uint32_t end, w3Text_t text) {
    uint32_t i = *count;
    for (; i && edits[i - 1].start > start; i--) edits[i] = edits[i - 1];
    edits[i] = (w3JassEdit_t){ start, end, text }, (*count)++;
}

/* Where a part the script lacks goes: a section before the next one, InitAllyPriorities past InitCustomTeams and the
 * blank line after it; size when the script has no such place. */
static uint32_t W3_Slot(char const *s, uint32_t size, w3JassPart_t part) {
    uint32_t start, end;
    if (w3_jass_forms[part].section) return W3_SectionSlot(s, size, w3_jass_forms[part].name);
    if (part != JG_ALLYPRI || !W3_JassFind(s, size, JG_TEAMS, &start, &end)) return size;
    return W3_Blank(s, size, end) ? W3_Next(s, size, end) : end;
}

w3JassResult_t W3_JassRewrite(w3JassIn_t const *in, char const *script, uint32_t size, w3Text_t *out) {
    char const *nl = memchr(script, '\n', size);
    cstring_t const eol = nl && nl > script && nl[-1] == '\r' ? "\r\n" : "\n";
    w3JassEdit_t edits[JG_COUNT];
    uint32_t count = 0, start, stop;
    w3JassResult_t r = { 0 };
    w3JassIn_t own = *in;
    W3_JassRefs(script, size, &own.refs); /* what the triggers name stays the script's: war3map.wtg is not read */
    FOR_LOOP(i, JG_COUNT) {
        w3JassPart_t const part = w3_part_order[i];
        w3Text_t t = { 0 };
        bool const found = W3_JassFind(script, size, part, &start, &stop);
        W3_JassPart(&own, part, eol, &t);
        if (!found && w3_jass_forms[part].optional && !t.len) continue;
        uint32_t const at = found ? start : W3_Slot(script, size, part);
        bool form = found ? W3_InForm(script, start, stop, part) : w3_jass_forms[part].optional && at < size;
        /* main calls InitGlobals and InitCustomTriggers, which every script World Editor wrote holds: one without
         * them is somebody's own, and the calls would name functions it lacks */
        FOR_LOOP(k, part == JG_MAIN ? sizeof(w3_main_needs) / sizeof(*w3_main_needs) : 0)
            form &= W3_FindLine(script, size, 0, w3_main_needs[k], false) < size;
        if (!form) {
            fprintf(stderr, "w3_jassgen: war3map.j's %s is not in World Editor's form, left as it is\n", w3_jass_parts[part]);
            r.foreign |= 1u << part, W3_TextFree(&t);
            continue;
        }
        if (!found) start = stop = at;
        if (t.len == stop - start && (!t.len || !memcmp(t.text, script + start, t.len))) {
            W3_TextFree(&t);
            continue;
        }
        r.changed |= 1u << part, W3_Edit(edits, &count, start, stop, t);
    }
    if (r.foreign) { /* a script World Editor did not write as a whole is left as it is */
        FOR_LOOP(i, count) W3_TextFree(&edits[i].text);
        count = 0, r.changed = 0;
    }
    *out = (w3Text_t){ 0 };
    uint32_t p = 0;
    FOR_LOOP(i, count) {
        W3_Append(out, script + p, edits[i].start - p), p = edits[i].end;
        if (edits[i].text.len) W3_Append(out, edits[i].text.text, edits[i].text.len);
        W3_TextFree(&edits[i].text);
    }
    W3_Append(out, script + p, size - p);
    return r;
}

