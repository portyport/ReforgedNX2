#ifndef trigger_parts_h
#define trigger_parts_h

/* trigger_parts.h: the actions and conditions of triggers as handles in a save (trigger_parts.c). */

#include "game/g_local.h"

/* `type` is "triggeraction" or "triggercondition". False when no trigger has this one any more; its memory is not
 * looked at, which a script's old handle may have outlived. */
bool G_TriggerPartId(cstring_t type, void const *part, uint32_t *id);
/* Whether the numbers a loaded trigger's actions and conditions have were given; to be asked once all are read. */
bool G_TriggerPartNumbersValid(trigger_t const *trigger);
/* NULL when there is none. */
void *G_TriggerPartById(cstring_t type, uint32_t id);

#endif /* trigger_parts_h */
