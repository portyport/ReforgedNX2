/*
 * w3_jassgen_tables.c - the parts of war3map.j World Editor 1.29.2 writes from war3map.w3i's random tables
 * (w3_jassgen.h, docs/editor/map-script.md): the Random Groups section, which draws one row of each of the map's unit
 * tables into its gg_rg_ array, and the Map Item Tables section, a drop function per item table. The pieces of a
 * drop function are here too: the Unit Item Tables section (w3_jassgen_units.c) writes the same function per unit.
 */
#include "games/warcraft-3/common/w3_jassgen_local.h"

#define W3_CHANCES 100u // percent; what an item set's chances add up to, the rest being no item

cstring_t const w3_item_types[W3_ITEM_TYPES] = {
    "PERMANENT", "CHARGED", "POWERUP", "ARTIFACT", "PURCHASABLE", "CAMPAIGN", "MISCELLANEOUS", "UNKNOWN", "ANY",
};

/* An item of a drop set or a random pick: none, a random item of a class and level ('Y', the class letter from 'i'
 * on or 'Y' for any class, 'I', the level's digit or '/' for any), or the item. */
static void W3_DropId(uint32_t id, char *out, size_t size) {
    char const *c = (char const *)&id;
    int const cls = c[1] == 'Y' ? W3_ITEM_TYPES - 1 : c[1] - 'i';
    if (!id) snprintf(out, size, "-1");
    else if (c[0] == 'Y' && c[2] == 'I' && cls >= 0 && cls < W3_ITEM_TYPES)
        snprintf(out, size, "ChooseRandomItemEx( ITEM_TYPE_%s, %d )", w3_item_types[cls], c[3] == '/' ? -1 : c[3] - '0');
    else snprintf(out, size, "'%.4s'", c);
}

void W3_DropOpen(cstring_t kind, uint32_t index, cstring_t eol, w3Text_t *t) {
    static cstring_t const head[] = {
        "    local widget  trigWidget = null", "    local unit    trigUnit   = null", "    local integer itemID     = 0",
        "    local boolean canDrop    = true", "", "    set trigWidget = bj_lastDyingWidget",
        "    if (trigWidget == null) then", "        set trigUnit = GetTriggerUnit()", "    endif", "",
        "    if (trigUnit != null) then", "        set canDrop = not IsUnitHidden(trigUnit)",
        "        if (canDrop and GetChangingUnit() != null) then",
        "            set canDrop = (GetChangingUnitPrevOwner() == Player(PLAYER_NEUTRAL_AGGRESSIVE))", "        endif",
        "    endif", "", "    if (canDrop) then",
    };
    W3_Line(t, eol, 0, "function %s%06u_DropItems takes nothing returns nothing", kind, index);
    FOR_LOOP(i, sizeof(head) / sizeof(*head)) W3_Line(t, eol, 0, "%s", head[i]);
}

void W3_DropSet(uint32_t set, cstring_t eol, w3Text_t *t) {
    W3_Line(t, eol, 2, "// Item set %u", set);
    W3_Line(t, eol, 2, "call RandomDistReset(  )");
}

void W3_DropItem(uint32_t id, uint32_t chance, cstring_t eol, w3Text_t *t) {
    char item[W3_JASS_NAME];
    W3_DropId(id, item, sizeof(item));
    W3_Line(t, eol, 2, "call RandomDistAddItem( %s, %u )", item, chance);
}

void W3_DropPick(uint32_t chances, cstring_t eol, w3Text_t *t) {
    /* what the set's chances leave of a hundred is no item's */
    if (chances < W3_CHANCES) W3_Line(t, eol, 2, "call RandomDistAddItem( -1, %u )", W3_CHANCES - chances);
    W3_Line(t, eol, 2, "set itemID = RandomDistChoose(  )");
    W3_Line(t, eol, 2, "if (trigUnit != null) then");
    W3_Line(t, eol, 3, "call UnitDropItem( trigUnit, itemID )");
    W3_Line(t, eol, 2, "else");
    W3_Line(t, eol, 3, "call WidgetDropItem( trigWidget, itemID )");
    W3_Line(t, eol, 2, "endif");
    W3_Line(t, eol, 0, "");
}

void W3_DropClose(cstring_t eol, w3Text_t *t) {
    W3_Line(t, eol, 1, "endif");
    W3_Line(t, eol, 0, "");
    W3_Line(t, eol, 1, "set bj_lastDyingWidget = null");
    W3_Line(t, eol, 1, "call DestroyTrigger(GetTriggeringTrigger())");
    W3_Line(t, eol, 0, "endfunction");
    W3_Line(t, eol, 0, "");
}

/* A group's array filled from one row, or with none (-1) for a pick past the rows. */
static void W3_GroupRow(w3iUnitTable_t const *g, uint32_t n, w3iUnitRow_t const *row, cstring_t eol, w3Text_t *t) {
    FOR_LOOP(k, g->columns) {
        uint32_t const id = row && k < ARRAY_COUNT(row->ids) ? row->ids[k] : 0;
        if (id) W3_Line(t, eol, 2, "set gg_rg_%03u[%u] = '%.4s'", n, k, (char const *)&id);
        else W3_Line(t, eol, 2, "set gg_rg_%03u[%u] = -1", n, k);
    }
}

void W3_JassGroups(w3JassIn_t const *in, cstring_t eol, w3Text_t *t) {
    if (!ARRAY_COUNT(in->w3i->unitTables)) return;
    W3_Header("Random Groups", eol, t);
    W3_Line(t, eol, 0, "function InitRandomGroups takes nothing returns nothing");
    W3_Line(t, eol, 1, "local integer curset");
    W3_Line(t, eol, 0, "");
    /* a group is numbered by its place among the map's, not by the number war3map.w3i keeps ((4)TranquilPaths) */
    FOR_LOOP(n, ARRAY_COUNT(in->w3i->unitTables)) {
        w3iUnitTable_t const *g = &in->w3i->unitTables[n];
        W3_Line(t, eol, 1, "// Group %u - %s", n, g->name ? g->name : "");
        W3_Line(t, eol, 1, "call RandomDistReset(  )");
        FOR_LOOP(r, ARRAY_COUNT(g->rows)) W3_Line(t, eol, 1, "call RandomDistAddItem( %u, %u )", r, g->rows[r].chance);
        W3_Line(t, eol, 1, "set curset = RandomDistChoose(  )");
        W3_Line(t, eol, 0, "");
        FOR_LOOP(r, ARRAY_COUNT(g->rows)) {
            W3_Line(t, eol, 1, "%s (curset == %u) then", r ? "elseif" : "if", r);
            W3_GroupRow(g, n, &g->rows[r], eol, t);
        }
        W3_Line(t, eol, 1, "else");
        W3_GroupRow(g, n, NULL, eol, t);
        W3_Line(t, eol, 1, "endif");
        W3_Line(t, eol, 0, "");
    }
    W3_Line(t, eol, 0, "endfunction");
    W3_Line(t, eol, 0, "");
}

void W3_JassItemTables(w3JassIn_t const *in, cstring_t eol, w3Text_t *t) {
    if (!ARRAY_COUNT(in->w3i->itemTables)) return;
    W3_Header("Map Item Tables", eol, t);
    FOR_EACH_ARRAY(w3iItemTable_t, tb, in->w3i->itemTables) {
        W3_DropOpen("ItemTable", tb->number, eol, t);
        FOR_LOOP(s, ARRAY_COUNT(tb->sets)) {
            W3_DropSet(s, eol, t);
            uint32_t sum = 0;
            FOR_EACH_ARRAY(w3iItem_t, it, tb->sets[s].items) sum += it->chance, W3_DropItem(it->id, it->chance, eol, t);
            W3_DropPick(sum, eol, t);
        }
        W3_DropClose(eol, t);
    }
    W3_Line(t, eol, 0, ""); /* World Editor ends the section with a second blank line, as the units' tables */
}
