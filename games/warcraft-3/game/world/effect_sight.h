/* world/effect_sight.h - which players' snapshots carry a special effect (world/g_effect_sight.c, #2138,
 * docs/architecture/fog-leaks.md). */
#ifndef WORLD_EFFECT_SIGHT_H
#define WORLD_EFFECT_SIGHT_H

#include "g_local.h"

/* Whether player's snapshot carries effect, an edict with UNIT_FLAG_SPECIAL_EFFECT; BZ_REPLAY_OBSERVER sees all. */
bool G_EffectInSnapshot(uint32_t player, edict_t const *effect);
/* game_export.CanSeePoint: whether player sees a world point, as a unit standing there would be seen (fog, shared
 * vision, iseedeadpeople); BZ_REPLAY_OBSERVER sees all. A sound at a point reaches a client only then (#2203). */
bool G_SnapshotCanSeePoint(uint32_t player, vec3_t const *point);
/* Whether player's game datagram carries beam: while it sees one of its ends (#2204); BZ_REPLAY_OBSERVER sees all. */
bool G_LightningInDatagram(uint32_t player, gLightning_t const *beam);

#endif
