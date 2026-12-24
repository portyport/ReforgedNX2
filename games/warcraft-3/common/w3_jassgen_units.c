/*
 * w3_jassgen_units.c - the parts of war3map.j World Editor 1.29.2 writes from war3mapUnits.doo and war3map.doo
 * (w3_jassgen.h, docs/editor/map-script.md): the Unit Item Tables, Destructable Objects, Items and Unit Creation
 * sections. A placement is a unit, a building or an item by the data's tables (w3_jassdata.c); start locations are
 * config's. The forms were read off the 1.29.2 maps' scripts; maptool -jassgen measures them against every one.
 */
#include "games/warcraft-3/common/w3_jassgen_local.h"
#include <ctype.h>
#include <math.h>

#define W3_RANDOM_UNIT MAKEFOURCC('u', 'D', 'N', 'R')     // war3mapUnits.doo id of a random unit
#define W3_RANDOM_BUILDING MAKEFOURCC('b', 'D', 'N', 'R') // of a random building
#define W3_RANDOM_ITEM MAKEFOURCC('i', 'D', 'N', 'R')     // of a random item
#define W3_GOLD_MINE MAKEFOURCC('A', 'g', 'l', 'd')       // the ability of a unit that holds gold
#define W3_WAYGATE MAKEFOURCC('A', 'w', 'r', 'p')         // the ability of a way gate
#define W3_CAMP_RANGE 200.0f   // world units; the acquire range World Editor writes for Camp (W3_ACQUIRE_CAMP)
#define W3_RAND_ANY 0xFFFFFFu  // war3mapUnits.doo random level (24 bits): any level
#define W3_DEGREES (180.0f / 3.141593f) // degrees per radian as World Editor writes a facing: a float product with
                               // pi to seven digits. 15 of the 6,106 facings of 60 maps' scripts differ by 0.001 with it,
                               // 124 with pi itself; TODO: its exact conversion is not found
#define W3_UNITS_TABLES 11     // war3mapUnits.doo subversion from which a unit names one of the map's item tables
#define W3_PERCENT 100.0f      // war3mapUnits.doo life and war3map.doo life: percent of the object's own

/* Which placements a function of the Unit Creation section creates: an owner's buildings or its units. */
typedef struct {
    uint32_t owner;
    bool building;
} w3UnitGroup_t;

/* The placements a GUI trigger names, in the order World Editor declares their kinds (W3_JassPlaced): a variable's
 * prefix and its global's type. W3_Referred finds them by the same prefixes. */
static struct {
    cstring_t prefix, type;
} const w3_placed[] = {
    { "gg_unit_", "unit" },
    { "gg_dest_", "destructable" },
};

static uint32_t W3_Hostile(w3JassIn_t const *in) { return W3_NeutralSlot(in->w3i); }

/* Whether globals' lines declare name (n bytes): gg_unit_hfoo_0001 is not gg_unit_hfoo_00012. */
static bool W3_Declared(char const *globals, uint32_t len, char const *name, size_t n) {
    for (uint32_t i = 0; i + n < len; i++)
        if (!memcmp(globals + i, name, n) && (globals[i + n] < '0' || globals[i + n] > '9')) return true;
    return false;
}

bool W3_Referred(w3JassIn_t const *in, cstring_t kind, uint32_t id, uint32_t number, char *out, size_t size) {
    size_t const n = (size_t)snprintf(out, size, "gg_%s_%.4s_%04u", kind, (char const *)&id, number);
    return n < size && W3_Declared(in->refs.globals, in->refs.len, out, n);
}

static void W3_PlacedFunc(wtgFunc_t const *f, uint32_t kind, cstring_t eol, w3Text_t *t);

/* A placement's global of kind (w3_placed's) named by n bytes, declared when the text has none of it yet. */
static void W3_PlacedName(char const *name, uint32_t n, uint32_t kind, cstring_t eol, w3Text_t *t) {
    if (!W3_Declared(t->text, t->len, name, n)) W3_Line(t, eol, 1, "%-23s %-26.*s = null", w3_placed[kind].type, (int)n, name);
}

/* A parameter's placement, then its call's and its array index's. A placement is a variable parameter World Editor
 * names gg_unit_<id>_<number>. */
static void W3_PlacedParam(wtgParam_t const *p, uint32_t kind, cstring_t eol, w3Text_t *t) {
    cstring_t const v = p->value ? p->value : "";
    if (p->type == WTG_VARIABLE && !strncmp(v, w3_placed[kind].prefix, strlen(w3_placed[kind].prefix))) W3_PlacedName(v, (uint32_t)strlen(v), kind, eol, t);
    if (p->hascall && p->call) W3_PlacedFunc(p->call, kind, eol, t);
    if (p->array && p->index) W3_PlacedParam(p->index, kind, eol, t);
}

/* A custom text's placements: each identifier that starts with kind's prefix. World Editor declares them too: a
 * 107-trigger GUI map declares 20 units that only its custom texts name, among the GUI triggers' in one order. */
static void W3_PlacedText(char const *s, uint32_t len, uint32_t kind, cstring_t eol, w3Text_t *t) {
    uint32_t const n = (uint32_t)strlen(w3_placed[kind].prefix);
    for (uint32_t i = 0, e; i + n <= len; i++) {
        if (memcmp(s + i, w3_placed[kind].prefix, n) || (i && (isalnum((unsigned char)s[i - 1]) || s[i - 1] == '_'))) continue;
        for (e = i + n; e < len && (isalnum((unsigned char)s[e]) || s[e] == '_'); e++);
        W3_PlacedName(s + i, e - i, kind, eol, t), i = e;
    }
}

/* A function's placements: those of its parameters and of the functions in its lists; a disabled one's are not
 * written, and World Editor declares none of them ((6)BomberCommand's one unit named only in a disabled action). */
static void W3_PlacedFunc(wtgFunc_t const *f, uint32_t kind, cstring_t eol, w3Text_t *t) {
    if (!f->enabled) return;
    FOR_EACH_ARRAY(wtgParam_t, p, f->params) W3_PlacedParam(p, kind, eol, t);
    FOR_EACH_ARRAY(wtgFunc_t, s, f->subs) W3_PlacedFunc(s, kind, eol, t);
}

void W3_JassPlaced(w3Triggers_t const *trigs, cstring_t eol, w3Text_t *t) {
    /* TODO: World Editor's order among the units (and among the destructables) is not the references', the creation
     * numbers', the names' or a Storm string hash's (docs/editor/map-script.md#placements-a-trigger-names); this is
     * the order of the first references, so the set and Unit Creation are World Editor's but the lines' order is not */
    FOR_LOOP(kind, sizeof(w3_placed) / sizeof(*w3_placed)) FOR_EACH_ARRAY(wtgTrigger_t, g, trigs->triggers) {
        if (g->comment || !g->enabled) continue; /* a trigger World Editor writes no function of */
        if (g->custom) W3_PlacedText((char const *)g->text, ARRAY_COUNT(g->text), (uint32_t)kind, eol, t);
        else FOR_EACH_ARRAY(wtgFunc_t, f, g->funcs) W3_PlacedFunc(f, (uint32_t)kind, eol, t);
    }
}

/* What a placement is. A random unit, building or item is one by its id; an id no table lists is logged once per
 * part and left out, as the game could not create it. */
static bool W3_KindOf(w3JassIn_t const *in, dooUnit_t const *u, w3UnitKind_t *kind) {
    if (u->id == W3_RANDOM_UNIT || u->id == W3_RANDOM_BUILDING || u->id == W3_RANDOM_ITEM)
        return *kind = u->id == W3_RANDOM_UNIT ? W3_UK_UNIT : u->id == W3_RANDOM_BUILDING ? W3_UK_BUILDING : W3_UK_ITEM, true;
    return u->id == W3_START_LOCATION ? (*kind = W3_UK_START, true) : in->data && W3_JassKind(in->data, u->id, kind);
}

/* Whether a placement belongs to a group: its owner's, and a building or not. A unit drawn from one of the map's
 * random groups is what the group's column holds. */
static bool W3_InGroup(w3JassIn_t const *in, dooUnit_t const *u, w3UnitGroup_t const *g) {
    w3UnitKind_t kind;
    if (u->player != g->owner || !W3_KindOf(in, u, &kind) || kind == W3_UK_ITEM || kind == W3_UK_START) return false;
    if (u->random == 1) {
        FOR_EACH_ARRAY(w3iUnitTable_t, tb, in->w3i->unitTables)
            if (tb->number == u->randGroup && u->randPos < ARRAY_COUNT(tb->kinds)) kind = tb->kinds[u->randPos] == 1 ? W3_UK_BUILDING : W3_UK_UNIT;
    }
    return (kind == W3_UK_BUILDING) == g->building;
}

/* The orders World Editor writes placements in: units by creation number; items and destructables by their type's
 * four letters, then by creation number. The file's order among equals. */
static int W3_ByNumber(void const *a, void const *b) {
    dooUnit_t const *x = *(dooUnit_t const *const *)a, *y = *(dooUnit_t const *const *)b;
    return x->editorId != y->editorId ? (x->editorId < y->editorId ? -1 : 1) : (x < y ? -1 : x > y);
}

static int W3_ByType(void const *a, void const *b) {
    dooUnit_t const *x = *(dooUnit_t const *const *)a, *y = *(dooUnit_t const *const *)b;
    int const type = memcmp(&x->id, &y->id, sizeof(x->id));
    return type ? type : W3_ByNumber(a, b);
}

static int W3_DestOrder(void const *a, void const *b) {
    dooDoodad_t const *x = *(dooDoodad_t const *const *)a, *y = *(dooDoodad_t const *const *)b;
    int const type = memcmp(&x->id, &y->id, sizeof(x->id));
    if (type || x->editorId != y->editorId) return type ? type : x->editorId < y->editorId ? -1 : 1;
    return x < y ? -1 : x > y;
}

/* The units file's placements in an order. The caller frees the pointers; NULL without placements. */
static dooUnit_t const **W3_Ordered(w3JassIn_t const *in, int (*order)(void const *, void const *), uint32_t *count) {
    *count = in->units ? ARRAY_COUNT(in->units->units) : 0;
    dooUnit_t const **list = *count ? malloc(*count * sizeof(*list)) : NULL;
    if (!list) return *count = 0, NULL;
    FOR_LOOP(i, *count) list[i] = &in->units->units[i];
    return qsort(list, *count, sizeof(*list), order), list;
}

/* A facing in degrees for the script. */
static float W3_Facing(float radians) {
    float const degrees = radians * W3_DEGREES;
    return degrees;
}

/* Whether a unit drops items of its own: a set with no item in it is none to World Editor ((3)Forestwalk). */
static bool W3_Drops(dooUnit_t const *u) {
    FOR_EACH_ARRAY(dooDropSet_t, set, u->drops) if (ARRAY_COUNT(set->items)) return true;
    return false;
}

/* A unit's item sets as the function its death runs: one item of each set, by the sets' chances. The function is
 * named by the unit's place in war3mapUnits.doo, not by its creation number. */
static void W3_DropTable(dooUnit_t const *u, uint32_t index, cstring_t eol, w3Text_t *t) {
    W3_DropOpen("Unit", index, eol, t);
    FOR_LOOP(i, ARRAY_COUNT(u->drops)) {
        W3_DropSet(i, eol, t);
        uint32_t sum = 0;
        FOR_EACH_ARRAY(dooDrop_t, d, u->drops[i].items) sum += d->chance, W3_DropItem(d->id, d->chance, eol, t);
        W3_DropPick(sum, eol, t);
    }
    W3_DropClose(eol, t);
}

void W3_JassUnitTables(w3JassIn_t const *in, cstring_t eol, w3Text_t *t) {
    bool any = false;
    for (uint32_t i = 0; in->units && i < ARRAY_COUNT(in->units->units); i++) {
        dooUnit_t const *u = &in->units->units[i];
        w3UnitKind_t kind;
        if (!W3_Drops(u) || !W3_KindOf(in, u, &kind) || kind == W3_UK_ITEM || kind == W3_UK_START) continue;
        if (!any) W3_Header("Unit Item Tables", eol, t);
        any = true, W3_DropTable(u, i, eol, t);
    }
    if (any) W3_Line(t, eol, 0, ""); /* World Editor ends the section with a second blank line */
    /* TODO: a destructable's item sets (war3map.doo version 8) get no function: no 1.29.2 map's script holds one to
     * read the form off; said where the destructables are written (W3_JassDests). */
}

bool W3_HasItems(w3JassIn_t const *in) {
    w3UnitKind_t kind;
    for (uint32_t i = 0; in->units && i < ARRAY_COUNT(in->units->units); i++)
        if (W3_KindOf(in, &in->units->units[i], &kind) && kind == W3_UK_ITEM) return true;
    return false;
}

/* The destructables World Editor creates in the script: those the map's triggers name. Every other one the game
 * creates from war3map.doo itself. */
static bool W3_DestWritten(w3JassIn_t const *in, dooDoodad_t const *d, char *name, size_t size) {
    return W3_Referred(in, "dest", d->id, d->editorId, name, size);
}

bool W3_HasDests(w3JassIn_t const *in) {
    char name[W3_JASS_NAME];
    for (uint32_t i = 0; in->doo && i < ARRAY_COUNT(in->doo->doodads); i++)
        if (W3_DestWritten(in, &in->doo->doodads[i], name, sizeof(name))) return true;
    return false;
}

void W3_JassDests(w3JassIn_t const *in, cstring_t eol, w3Text_t *t) {
    char name[W3_JASS_NAME];
    if (!W3_HasDests(in)) return;
    W3_Header("Destructable Objects", eol, t);
    W3_Line(t, eol, 0, "function CreateAllDestructables takes nothing returns nothing");
    W3_Line(t, eol, 1, "local destructable d");
    W3_Line(t, eol, 1, "local trigger t");
    W3_Line(t, eol, 1, "local real life");
    uint32_t const count = ARRAY_COUNT(in->doo->doodads);
    dooDoodad_t const **list = malloc(count * sizeof(*list));
    if (!list) return (void)fprintf(stderr, "w3_jassgen: out of memory for %u destructables; none is written\n", count);
    FOR_LOOP(i, count) list[i] = &in->doo->doodads[i];
    qsort(list, count, sizeof(*list), W3_DestOrder);
    FOR_LOOP(i, count) {
        dooDoodad_t const *d = list[i];
        if (!W3_DestWritten(in, d, name, sizeof(name))) continue;
        float const ground = in->w3e ? W3_GroundZ(in->w3e, NULL, d->pos) : d->pos[2];
        cstring_t const fn = !d->life ? "CreateDeadDestructable" : "CreateDestructable";
        if (fabsf(d->pos[2] - ground) > W3_UNIT_EPSILON)
            W3_Line(t, eol, 1, "set %s = %sZ( '%.4s', %.1f, %.1f, %.1f, %.3f, %.3f, %u )", name, fn, (char const *)&d->id, W3_R1(d->pos[0]), W3_R1(d->pos[1]), W3_R1(d->pos[2]), W3_R3(W3_Facing(d->angle)), W3_R3(d->scale[0]), d->variation);
        else
            W3_Line(t, eol, 1, "set %s = %s( '%.4s', %.1f, %.1f, %.3f, %.3f, %u )", name, fn, (char const *)&d->id, W3_R1(d->pos[0]), W3_R1(d->pos[1]), W3_R3(W3_Facing(d->angle)), W3_R3(d->scale[0]), d->variation);
        if (d->life && d->life != (uint8_t)W3_PERCENT) {
            W3_Line(t, eol, 1, "set life = GetDestructableLife( %s )", name);
            W3_Line(t, eol, 1, "call SetDestructableLife( %s, %.2f * life )", name, d->life / W3_PERCENT);
        }
        /* TODO: World Editor's trigger for a destructable's item sets is not read off a map; they are not dropped */
        if (ARRAY_COUNT(d->drops)) fprintf(stderr, "w3_jassgen: destructable %s's item sets are not written\n", name);
    }
    free(list);
    W3_Line(t, eol, 0, "endfunction");
    W3_Line(t, eol, 0, "");
}

/* An item's id for CreateItem: a random item's is drawn by its class and level.
 * TODO: no 1.29.2 map places a random item; the lines are ChooseRandomItemEx as the item sets write it. */
void W3_JassItems(w3JassIn_t const *in, cstring_t eol, w3Text_t *t) {
    w3UnitKind_t kind;
    uint32_t count;
    if (!W3_HasItems(in)) return;
    dooUnit_t const **list = W3_Ordered(in, W3_ByType, &count);
    W3_Header("Items", eol, t);
    W3_Line(t, eol, 0, "function CreateAllItems takes nothing returns nothing");
    W3_Line(t, eol, 1, "local integer itemID");
    W3_Line(t, eol, 0, "");
    FOR_LOOP(i, count) {
        dooUnit_t const *u = list[i];
        if (!W3_KindOf(in, u, &kind) || kind != W3_UK_ITEM) continue;
        if (u->id != W3_RANDOM_ITEM) {
            W3_Line(t, eol, 1, "call CreateItem( '%.4s', %.1f, %.1f )", (char const *)&u->id, W3_R1(u->pos[0]), W3_R1(u->pos[1]));
            continue;
        }
        uint32_t const cls = u->randLevel >> 24, level = u->randLevel & W3_RAND_ANY;
        W3_Line(t, eol, 1, "set itemID = ChooseRandomItemEx( ITEM_TYPE_%s, %d )", w3_item_types[cls < W3_ITEM_TYPES ? cls : 0], level == W3_RAND_ANY ? -1 : (int)level);
        W3_Line(t, eol, 1, "if (itemID != -1) then");
        W3_Line(t, eol, 2, "call CreateItem( itemID, %.1f, %.1f )", W3_R1(u->pos[0]), W3_R1(u->pos[1]));
        W3_Line(t, eol, 1, "endif");
    }
    free(list);
    W3_Line(t, eol, 0, "endfunction");
    W3_Line(t, eol, 0, "");
}

/* The lines that draw a random unit's type into unitID: from one of the map's random groups, from the unit's own
 * table, or any creep of a level. False for a unit of a type of its own.
 * TODO: no 1.29.2 map places a random unit of a level; ChooseRandomCreep and ChooseRandomNPBuilding are common.j's. */
static bool W3_RandomUnit(w3JassIn_t const *in, dooUnit_t const *u, cstring_t eol, w3Text_t *t) {
    uint32_t group = 0;
    if (u->id != W3_RANDOM_UNIT && u->id != W3_RANDOM_BUILDING) return false;
    /* the unit names its group by the number war3map.w3i keeps; the script's array is the group's place */
    while (group < ARRAY_COUNT(in->w3i->unitTables) && in->w3i->unitTables[group].number != u->randGroup) group++;
    if (u->random == 1) W3_Line(t, eol, 1, "set unitID = gg_rg_%03u[%u]", group, u->randPos);
    else if (u->random == 2) {
        W3_Line(t, eol, 1, "call RandomDistReset(  )");
        FOR_EACH_ARRAY(dooDrop_t, d, u->randTable)
            W3_Line(t, eol, 1, "call RandomDistAddItem( '%.4s', %u )", (char const *)&d->id, d->chance);
        W3_Line(t, eol, 1, "set unitID = RandomDistChoose(  )");
    } else if (u->id == W3_RANDOM_BUILDING) W3_Line(t, eol, 1, "set unitID = ChooseRandomNPBuilding(  )");
    else {
        uint32_t const level = u->randLevel & W3_RAND_ANY;
        W3_Line(t, eol, 1, "set unitID = ChooseRandomCreep( %d )", level == W3_RAND_ANY ? -1 : (int)level);
    }
    return W3_Line(t, eol, 1, "if (unitID != -1) then"), true;
}

/* A unit's variable in the script and the indent of its lines: a random unit's stand inside the test of its type. */
typedef struct {
    cstring_t v;
    int ind;
} w3UnitAt_t;

/* A hero's level and attributes, before its life and mana, which they change.
 * TODO: no 1.29.2 map's script sets a hero's attributes; SetHeroStr, SetHeroAgi and SetHeroInt are common.j's. */
static void W3_UnitLevel(dooUnit_t const *u, w3UnitAt_t at, cstring_t eol, w3Text_t *t) {
    static cstring_t const stats[3] = { "Str", "Agi", "Int" };
    if (u->level > W3_UNIT_LEVEL) W3_Line(t, eol, at.ind, "call SetHeroLevel( %s, %u, false )", at.v, u->level);
    FOR_LOOP(k, 3) if (u->stats[k]) W3_Line(t, eol, at.ind, "call SetHero%s( %s, %u, true )", stats[k], at.v, u->stats[k]);
}

/* A hero's skills, a point each level, and the abilities whose autocast the map turned on or off. */
static void W3_UnitSkills(w3JassIn_t const *in, dooUnit_t const *u, w3UnitAt_t at, cstring_t eol, w3Text_t *t) {
    cstring_t const v = at.v;
    int const ind = at.ind;
    FOR_EACH_ARRAY(dooAbility_t, a, u->abilities) {
        FOR_LOOP(k, a->level) W3_Line(t, eol, ind, "call SelectHeroSkill( %s, '%.4s' )", v, (char const *)&a->id);
        cstring_t const order = in->data ? W3_JassOrder(in->data, a->id, a->active) : NULL;
        if (order && *order) W3_Line(t, eol, ind, "call IssueImmediateOrder( %s, \"%s\" )", v, order);
    }
}

/* A way gate's target: the middle of the region it names. */
static void W3_UnitGate(w3JassIn_t const *in, dooUnit_t const *u, w3UnitAt_t at, cstring_t eol, w3Text_t *t) {
    char name[W3_JASS_NAME];
    for (uint32_t i = 0; (int32_t)u->waygate != W3_NO_INDEX && in->w3r && i < ARRAY_COUNT(in->w3r->regions); i++) {
        if (in->w3r->regions[i].index != u->waygate) continue;
        W3_VarName("gg_rct_", in->w3r->regions[i].name, name, sizeof(name));
        W3_Line(t, eol, at.ind, "call WaygateSetDestination( %s, GetRectCenterX(%s), GetRectCenterY(%s) )", at.v, name, name);
        W3_Line(t, eol, at.ind, "call WaygateActivate( %s, true )", at.v);
    }
}

/* The trigger that drops a unit's items when it dies or changes owner: its own sets' function, or one of the map's
 * item tables'. */
static void W3_UnitDrops(w3JassIn_t const *in, dooUnit_t const *u, w3UnitAt_t at, cstring_t eol, w3Text_t *t) {
    bool const table = in->units->subver >= W3_UNITS_TABLES && (int32_t)u->dropTable >= 0;
    if (!W3_Drops(u) && !table) return;
    W3_Line(t, eol, at.ind, "set t = CreateTrigger(  )");
    W3_Line(t, eol, at.ind, "call TriggerRegisterUnitEvent( t, %s, EVENT_UNIT_DEATH )", at.v);
    W3_Line(t, eol, at.ind, "call TriggerRegisterUnitEvent( t, %s, EVENT_UNIT_CHANGE_OWNER )", at.v);
    if (table) W3_Line(t, eol, at.ind, "call TriggerAddAction( t, function ItemTable%06u_DropItems )", u->dropTable);
    else W3_Line(t, eol, at.ind, "call TriggerAddAction( t, function Unit%06u_DropItems )", (uint32_t)(u - in->units->units));
}

/* One unit: created, then each thing the map gave it that its type does not, in World Editor's order: level, life,
 * mana, gold, a way gate's target, colour (its own, else its type's team colour), acquire range, skills and autocast,
 * the items it carries and the items it drops. */
static void W3_Unit(w3JassIn_t const *in, dooUnit_t const *u, cstring_t eol, w3Text_t *t) {
    char name[W3_JASS_NAME], id[16];
    bool const random = W3_RandomUnit(in, u, eol, t);
    w3UnitAt_t const at = { W3_Referred(in, "unit", u->id, u->editorId, name, sizeof(name)) ? name : "u", random ? 2 : 1 };
    cstring_t const v = at.v;
    int const ind = at.ind;
    /* a random unit has no type to take a team colour from (editor builds 6030 and 6031 wrote colour 0 for one:
     * (6)GnollWood, (4)Monolith; 6037 on write none) */
    int32_t const own = random || !in->data ? W3_NO_INDEX : W3_JassTeamColor(in->data, u->id);
    int32_t const color = (int32_t)u->color != W3_NO_INDEX ? (int32_t)u->color : own;
    snprintf(id, sizeof(id), random ? "unitID" : "'%.4s'", (char const *)&u->id);
    W3_Line(t, eol, ind, "set %s = CreateUnit( p, %s, %.1f, %.1f, %.3f )", v, id, W3_R1(u->pos[0]), W3_R1(u->pos[1]), W3_R3(W3_Facing(u->angle)));
    W3_UnitLevel(u, at, eol, t);
    if (u->life != W3_UNIT_OWN) {
        W3_Line(t, eol, ind, "set life = GetUnitState( %s, UNIT_STATE_LIFE )", v);
        W3_Line(t, eol, ind, "call SetUnitState( %s, UNIT_STATE_LIFE, %.2f * life )", v, (float)u->life / W3_PERCENT);
    }
    if (u->mana != W3_UNIT_OWN) W3_Line(t, eol, ind, "call SetUnitState( %s, UNIT_STATE_MANA, %d )", v, u->mana);
    if (!random && in->data && W3_JassUnitHas(in->data, u->id, W3_GOLD_MINE)) W3_Line(t, eol, ind, "call SetResourceAmount( %s, %u )", v, u->gold);
    W3_UnitGate(in, u, at, eol, t);
    if (color != W3_NO_INDEX) W3_Line(t, eol, ind, "call SetUnitColor( %s, ConvertPlayerColor(%d) )", v, color);
    if (u->acquire != W3_ACQUIRE_NORMAL)
        W3_Line(t, eol, ind, "call SetUnitAcquireRange( %s, %.1f )", v, u->acquire == W3_ACQUIRE_CAMP ? W3_CAMP_RANGE : u->acquire);
    W3_UnitSkills(in, u, at, eol, t);
    FOR_EACH_ARRAY(dooInventory_t, it, u->items)
        W3_Line(t, eol, ind, "call UnitAddItemToSlotById( %s, '%.4s', %u )", v, (char const *)&it->id, it->slot);
    W3_UnitDrops(in, u, at, eol, t);
    if (random) W3_Line(t, eol, 1, "endif");
}

/* One function of the section: a group's placements by creation number. False, nothing written, without any. */
static bool W3_UnitFn(w3JassIn_t const *in, w3UnitGroup_t const *g, cstring_t name, cstring_t player, cstring_t eol, w3Text_t *t) {
    bool any = false;
    for (uint32_t i = 0; in->units && !any && i < ARRAY_COUNT(in->units->units); i++) any = W3_InGroup(in, &in->units->units[i], g);
    if (!any || !t) return any;
    W3_Line(t, eol, 0, "//===========================================================================");
    W3_Line(t, eol, 0, "function %s takes nothing returns nothing", name);
    W3_Line(t, eol, 1, "local player p = Player(%s)", player);
    W3_Line(t, eol, 1, "local unit u");
    W3_Line(t, eol, 1, "local integer unitID");
    W3_Line(t, eol, 1, "local trigger t");
    W3_Line(t, eol, 1, "local real life");
    W3_Line(t, eol, 0, "");
    uint32_t count;
    dooUnit_t const **list = W3_Ordered(in, W3_ByNumber, &count);
    FOR_LOOP(i, count) if (W3_InGroup(in, list[i], g)) W3_Unit(in, list[i], eol, t);
    free(list);
    W3_Line(t, eol, 0, "endfunction");
    W3_Line(t, eol, 0, "");
    return true;
}

/* A function that only calls others, each already a whole line. */
static void W3_Caller(cstring_t name, w3Text_t const *calls, cstring_t eol, w3Text_t *t) {
    W3_Line(t, eol, 0, "//===========================================================================");
    W3_Line(t, eol, 0, "function %s takes nothing returns nothing", name);
    if (calls->len) W3_Append(t, calls->text, calls->len);
    W3_Line(t, eol, 0, "endfunction");
    W3_Line(t, eol, 0, "");
}

/* A function per player for its buildings and one for its units, in the players' order, then the neutrals'; then
 * CreatePlayerBuildings and CreatePlayerUnits calling the players', and CreateAllUnits: buildings before units, the
 * neutrals' before the players'. */
void W3_JassUnits(w3JassIn_t const *in, cstring_t eol, w3Text_t *t) {
    static struct { cstring_t name, player; uint32_t slot; bool building; } const neutrals[] = {
        { "CreateNeutralHostileBuildings", "PLAYER_NEUTRAL_AGGRESSIVE", 0, true },
        { "CreateNeutralHostile", "PLAYER_NEUTRAL_AGGRESSIVE", 0, false },
        { "CreateNeutralPassiveBuildings", "PLAYER_NEUTRAL_PASSIVE", W3_PASSIVE, true },
        { "CreateNeutralPassive", "PLAYER_NEUTRAL_PASSIVE", W3_PASSIVE, false },
    };
    static uint32_t const order[] = { 0, 2, 4, 1, 3, 5 }; /* CreateAllUnits' calls: the neutrals' rows, 4 and 5 the players' */
    uint32_t const hostile = W3_Hostile(in);
    w3Text_t calls[2] = { { 0 } }, all = { 0 };
    char name[W3_JASS_NAME], number[16];
    uint32_t const none = t->len;
    bool has[4], any = false;
    W3_Header("Unit Creation", eol, t);
    FOR_LOOP(p, hostile) FOR_LOOP(b, 2) {
        snprintf(name, sizeof(name), "Create%sForPlayer%u", b ? "Units" : "Buildings", p), snprintf(number, sizeof(number), "%u", p);
        if (!W3_UnitFn(in, &(w3UnitGroup_t){ p, !b }, name, number, eol, t)) continue;
        any = true, W3_Line(&calls[b], eol, 1, "call %s(  )", name);
    }
    FOR_LOOP(k, 4) has[k] = W3_UnitFn(in, &(w3UnitGroup_t){ hostile + neutrals[k].slot, neutrals[k].building }, neutrals[k].name, neutrals[k].player, eol, t);
    FOR_LOOP(k, 4) any |= has[k];
    /* a map that places nothing but start locations has no section, and main no CreateAllUnits ((12)WormWar) */
    if (!any) return (void)(t->len = none, t->text ? t->text[none] = 0 : 0);
    W3_Caller("CreatePlayerBuildings", &calls[0], eol, t), W3_Caller("CreatePlayerUnits", &calls[1], eol, t);
    FOR_LOOP(i, sizeof(order) / sizeof(*order)) {
        uint32_t const k = order[i];
        if (k >= 4 || has[k]) W3_Line(&all, eol, 1, "call %s(  )", k == 4 ? "CreatePlayerBuildings" : k == 5 ? "CreatePlayerUnits" : neutrals[k].name);
    }
    W3_Caller("CreateAllUnits", &all, eol, t);
    W3_TextFree(&calls[0]), W3_TextFree(&calls[1]), W3_TextFree(&all);
}
