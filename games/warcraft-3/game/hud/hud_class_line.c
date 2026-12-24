/* The line under a unit's name in the info panel: a creep's level and one class (#3305). */
#include "hud_local.h"

/* The classes that have a name, in Units\UnitGlobalStrings.txt's order: 1.29.2 writes the first the unit has. */
static struct { uint32_t type; cstring_t key; } const line_classes[] = {
    { 9, "GiantClass" }, /* UNIT_TYPE_GIANT, and so on */
    { WC3_UNIT_TYPE_UNDEAD, "UndeadClass" },
    { 15, "MechanicalClass" },
    { 20, "TaurenClass" },
};
#define LINE_CLASSES (sizeof(line_classes) / sizeof(line_classes[0])) // rows of line_classes; as a row, "no class"

static bool line_has_level(edict_t const *ent) {
    return ent->data.UnitData && WC3_RaceFromString(ent->data.UnitData->race) == RACE_CREEPS;
}

/* The row of the class the line names, LINE_CLASSES for none. A building names none, although nearly all of them are
 * Mechanical; an uprooted Ancient is no building. */
static uint32_t line_class(edict_t const *ent) {
    if (G_UnitIsStructure(ent)) return LINE_CLASSES;
    FOR_LOOP(i, LINE_CLASSES) if (G_UnitHasClassification(ent, line_classes[i].type)) return i;
    return LINE_CLASSES;
}

/* Fix (#3305): the line had the class of undead units (#2363) and the Orc Transport Ship (#2433) alone. 1.29.2 names the
 * class of every unit, after UnitAddType and UnitRemoveType, and ahead of it the level of a unit of the race `creeps`,
 * whoever owns it and also when it is 0 (input-class-line.j). `out` is empty for a unit without a line. */
void HUD_UnitClassLine(edict_t const *ent, string_t out, uint32_t size) {
    uint32_t const row = line_class(ent), level = (uint32_t)G_UnitLevel(ent);
    cstring_t const name = row < LINE_CLASSES ? G_DataConfigValue("Categories", line_classes[row].key) : NULL;

    if (!line_has_level(ent)) snprintf(out, size, "%s", name ? name : "");
    else if (name) snprintf(out, size, UI_GetString("INFOPANEL_LEVEL_CLASS"), level, name);
    else snprintf(out, size, UI_GetString("INFOPANEL_LEVEL"), level);
}
