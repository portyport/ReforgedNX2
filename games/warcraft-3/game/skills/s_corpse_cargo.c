#include "s_skills.h"

bool S_CorpseCargoIsStored(edict_t const *unit) {
    return unit && (unit->aiflags & AI_CORPSE_IN_CARGO) != 0;
}

/* Stored corpse edicts keep their identity and decay state, but corpse-fed
 * abilities treat them as physically present at their current holder.  Do not
 * rely on the hidden edict's stale pre-load origin after the Wagon moves. */
bool S_CorpseCargoPosition(edict_t const *corpse, vec2_t *out) {
    edict_t *transport;

    if (!corpse || !out) return false;
    *out = corpse->s.origin2;
    if (!S_CorpseCargoIsStored(corpse)) return true;
    transport = S_CargoTransportForUnit(corpse);
    if (!transport || !transport->inuse) return false;
    *out = transport->s.origin2;
    return true;
}
