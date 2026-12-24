/*
 * g_bot_units.c -- every unit of the game in edict order, for what the computers' scripts ask again and again (#3394).
 *
 * common.ai counts each unit type it wants and asks for each town's hall and mine on every pass, and each such question
 * walked all edicts. On a map for twelve those are 7,700, of which 600 are units and most of the others trees: a third
 * of the computer players' time went into reading them. The list is made anew once an edict has been given out since,
 * as only G_InitEdict begins a unit. It draws a serial for each, and nobody asks for the list between that and
 * SVF_MONSTER, which stays until the edict is freed.
 */
#include "ai/bot_units.h"

static edict_t *bot_units[MAX_ENTITIES + 1]; /* ends with NULL */
static uint32_t bot_units_serial; /* level.edict_serial when the list was made */
static bool bot_units_valid;
#ifdef BZ_TESTS
static uint32_t test_bot_unit_walks;
uint32_t G_TestBotUnitWalks(void) { return test_bot_unit_walks; }
#endif

/* A new map and a load begin with other edicts under serials that were used before: G_BotShutdown. */
void G_BotUnitsReset(void) { bot_units_valid = false; }

edict_t *const *G_BotUnits(void) {
    uint32_t count = 0;
    if (bot_units_valid && bot_units_serial == level.edict_serial) return bot_units;
#ifdef BZ_TESTS
    test_bot_unit_walks++;
#endif
    FILTER_EDICTS(ent, ent->inuse && (ent->svflags & SVF_MONSTER)) bot_units[count++] = ent;
    bot_units[count] = NULL, bot_units_serial = level.edict_serial, bot_units_valid = true;
    return bot_units;
}
