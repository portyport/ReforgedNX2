#ifndef script_handle_reuse_h
#define script_handle_reuse_h

#include "g_local.h"
#include "jass/jass_api.h"

/* Who holds each number GetHandleId gives, and when the next object gets it (#2897, docs/games/warcraft-3/
 * handle-numbers.md). handle_ids.c says which number an object has. */
extern jassNumbers_t const jass_numbers; /* for jassHost_t.Numbers */

/* A new object's number, with the object's own count: the last one that came free, else the next in line. */
uint32_t G_AllocJassObjectId(jass_t *j);
/* Take back the number given last, for an object that was not made or that the engine gave up. */
void G_ReturnNewestJassObjectId(uint32_t *script_id);

/* The object with this number was destroyed, which gives up its own count. Once per object: a slot keeps the number of
 * what it held, and that may be another object's by the time a script destroys the same handle again. */
void G_EndJassNumber(uint32_t id);
void G_SpendJassNumber(uint32_t id); /* an item's last charge: 1.29.2's hashtables go on giving the item */
void G_EndJassEffectNumber(uint32_t id);
void G_EndJassUnitNumber(edict_t *unit); /* and of what it carries */
/* A trigger's registrations end with it, also those whose unit, region or item went first. */
void G_JoinJassEvent(trigger_t const *trigger, event_t const *event);
void G_EndJassTriggerNumbers(trigger_t *trigger); /* and of its events and conditions */
/* Free a trigger's actions. 1.29.2 gives their numbers to nobody then, only TriggerRemoveAction's. */
void G_LoseTriggerActions(trigger_t *trigger);

void G_ClearJassNumbers(void);
bool G_JassNumberSnapshot(jassSnapshot_t *stream, bool reading);

#endif
