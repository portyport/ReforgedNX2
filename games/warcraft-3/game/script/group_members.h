#ifndef SCRIPT_GROUP_MEMBERS_H
#define SCRIPT_GROUP_MEMBERS_H

#include <stdbool.h>

struct edict_s;

/* Script removals remain visible to group enumeration until the edict is retired. */
bool G_JassGroupCanVisitUnit(struct edict_s const *unit);

#endif
