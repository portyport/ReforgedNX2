#ifndef S_HIT_CLOCK_H
#define S_HIT_CLOCK_H

#include "../g_local.h"

#define IMPALE_ECHO_ID MAKEFOURCC('I','m','p','E')

/* Transient deadlines for the current timer pass, reconstructed from live moves each frame. */
static inline uint32_t S_CastTime(void) { return level.timer_at ? level.timer_at : G_Time(); }
void S_CollectFrameHits(void);
void S_QueueFrameMove(edict_t *unit);
void S_QueueFrameBlight(edict_t *source);
void S_QueueFrameFire(edict_t *unit);
bool S_NextFrameHit(uint64_t *remaining);
void S_RunFrameHit(void);
bool S_IdleShotDeadline(edict_t *ent, uint64_t *remaining);
void S_StartIdleShot(edict_t *ent);
bool S_CastFrameDeadline(edict_t *ent, uint64_t *remaining);
bool S_BoardFrameDeadline(edict_t *unit, uint64_t *remaining);
bool S_IsTimedBolt(edict_t const *ent);
bool G_MissileTargetHidden(edict_t *missile); // core/g_phys.c; both a bolt's clock and its flight ask
bool S_InstantShotPending(edict_t *ent);
void S_ReleaseInstantShot(edict_t *ent);
float G_HealthRegenRate(edict_t *ent);
void G_RunManaRegen(edict_t *ent, float seconds);
void S_CollectMorphMana(edict_t *ent);
void S_TrackMorphMana(edict_t *caster, bool defer);
bool S_ManaRegenDeferred(edict_t const *ent);
void S_BeginFrameRegen(void);
void S_CollectFrameRegen(edict_t *ent);
bool S_FrameRegenPaid(edict_t const *ent);
void S_AdvanceFrameRegen(uint64_t ticks);
bool S_BlightFrameDeadline(edict_t *ent, uint64_t *remaining);
void S_BlightFrameStep(edict_t *ent);
bool S_WardDeadline(edict_t *source, uint64_t *remaining);
void S_WardCheck(edict_t *source);
void S_StartWardRegen(edict_t *ent, float previous);
void S_EndFrameRegen(edict_t *ent);
edict_t *SP_SpawnAtCastTime(uint32_t id, uint32_t player, vec2_t const *loc);

#endif
