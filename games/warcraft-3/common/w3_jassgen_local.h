#ifndef W3_JASSGEN_LOCAL_H
#define W3_JASSGEN_LOCAL_H

#include "games/warcraft-3/common/w3_jassgen.h"
#include <math.h>

/* What the files of the map script generator share (w3_jassgen.c and its w3_jassgen_*.c): the text they write with and
 * each part's generator. Nothing outside the generator includes this. */

#define W3_JASS_LINE 1024 // bytes; the longest generated line (main's SetCameraBounds) is under 400
#define W3_JASS_NAME 256  // bytes; a variable's name with its gg_ prefix: World Editor's names are under 100

#define W3_TENTHS 10.0          // a coordinate's scale: World Editor writes one decimal
#define W3_THOUSANDTHS 1000.0   // a facing's or scale's: three decimals

/* A real as World Editor rounds it for the script: half away from zero at the scale's decimals, where printf rounds
 * the binary value to even ((4)HarvestMoon's -3722.25 is -3722.3). The result prints exactly with the same decimals. */
static inline double W3_Real(double v, double scale) {
    return (v < 0 ? -floor(-v * scale + 0.5) : floor(v * scale + 0.5)) / scale;
}
#define W3_R1(v) W3_Real(v, W3_TENTHS)
#define W3_R3(v) W3_Real(v, W3_THOUSANDTHS)

extern cstring_t const w3_rule; /* the line of asterisks around a section's header */

void W3_Append(w3Text_t *t, char const *text, uint32_t len);
/* One line: four spaces per indent, the formatted text, the script's line end. */
void W3_Line(w3Text_t *t, cstring_t eol, int indent, cstring_t fmt, ...);
/* A section's header comment and the blank line after it. */
void W3_Header(cstring_t word, cstring_t eol, w3Text_t *t);
/* A JASS string literal's body: World Editor doubles the backslashes of a path. */
void W3_Quote(cstring_t in, char *out, size_t size);
/* A region's, camera's or sound's variable: the prefix and the name with every byte that is no letter or digit as an
 * underscore. */
void W3_VarName(cstring_t prefix, cstring_t name, char *out, size_t size);
/* Whether the map's triggers name a placed unit ("unit") or destructable ("dest"), and then its variable in out. */
bool W3_Referred(w3JassIn_t const *in, cstring_t kind, uint32_t id, uint32_t number, char *out, size_t size);
/* w3_jassgen_units.c: the globals' lines of the placed units, then destructables, that what World Editor writes of
 * the triggers names (an enabled trigger's enabled functions, a call's parameters and a block's lists included, and
 * an enabled custom text), each once, appended to t: what W3_Referred finds in a whole script made from them. */
void W3_JassPlaced(w3Triggers_t const *trigs, cstring_t eol, w3Text_t *t);
/* Whether the map has placements a part creates: a section without any is not written. */
bool W3_HasItems(w3JassIn_t const *in);
bool W3_HasDests(w3JassIn_t const *in);

#define W3_ITEM_TYPES 9 // item classes a random item names: common.j's ITEM_TYPE_PERMANENT to ITEM_TYPE_ANY
extern cstring_t const w3_item_types[W3_ITEM_TYPES]; /* by the class's number in war3mapUnits.doo */

/* w3_jassgen_tables.c: a drop function's pieces, in the order they are written: its head, then per item set the
 * set's opening, an item a line and the pick, then its end. kind is "Unit" or "ItemTable". */
void W3_DropOpen(cstring_t kind, uint32_t index, cstring_t eol, w3Text_t *t);
void W3_DropSet(uint32_t set, cstring_t eol, w3Text_t *t);
void W3_DropItem(uint32_t id, uint32_t chance, cstring_t eol, w3Text_t *t);
void W3_DropPick(uint32_t chances, cstring_t eol, w3Text_t *t); /* chances: the sum of the set's */
void W3_DropClose(cstring_t eol, w3Text_t *t);
void W3_JassGroups(w3JassIn_t const *in, cstring_t eol, w3Text_t *t);
void W3_JassItemTables(w3JassIn_t const *in, cstring_t eol, w3Text_t *t);
/* w3_jassgen_places.c */
void W3_JassGlobals(w3JassIn_t const *in, cstring_t eol, w3Text_t *t);
void W3_JassSounds(w3JassIn_t const *in, cstring_t eol, w3Text_t *t);
void W3_JassRegions(w3JassIn_t const *in, cstring_t eol, w3Text_t *t);
void W3_JassCameras(w3JassIn_t const *in, cstring_t eol, w3Text_t *t);
/* w3_jassgen_units.c */
void W3_JassUnitTables(w3JassIn_t const *in, cstring_t eol, w3Text_t *t);
void W3_JassDests(w3JassIn_t const *in, cstring_t eol, w3Text_t *t);
void W3_JassItems(w3JassIn_t const *in, cstring_t eol, w3Text_t *t);
void W3_JassUnits(w3JassIn_t const *in, cstring_t eol, w3Text_t *t);
/* w3_jassgen_trig.c: a trigger variable type's script type, its base where UI\TriggerData.txt gives one (unitcode is
 * an integer); a [TriggerParams] preset's script text, name itself when the data has none (a variable's initial
 * value that is script text already). */
void W3_JassType(stbIniCache_t const *data, cstring_t type, char *out, size_t size);
void W3_JassPreset(stbIniCache_t const *data, cstring_t name, char *out, size_t size);

/* One GUI trigger being written (w3_jassgen_trig.c writes its frame, w3_jassgen_nest.c its functions): the whole's
 * data, the trigger, its name as the script spells it (Trig_<var>_Actions), the text and its line end. */
typedef struct {
    w3JassWhole_t const *w;
    wtgTrigger_t const *g;
    cstring_t var, eol;
    w3Text_t *t;
} w3JassGui_t;

/* w3_jassgen_nest.c: the functions nested out of the conditions and Trig_<var>_Conditions, then those of the actions
 * and Trig_<var>_Actions; the events' registrations in InitTrig_<var>; whether every function has a form, else the
 * first that has none in why. */
void W3_JassGuiFuncs(w3JassGui_t const *c);
void W3_JassGuiEvents(w3JassGui_t const *c);
bool W3_JassGuiFits(wtgTrigger_t const *g, stbIniCache_t const *data, char *why, size_t size);
/* Lists the writer executes, including empty ones the editor can fill. */
uint32_t W3_JassGuiGroups(wtgFunc_t const *f);

#endif
