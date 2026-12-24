#ifndef S_MOVE_CROWD_H
#define S_MOVE_CROWD_H

#include "s_skills.h"

#define MOVE_CROWD_GOAL_TOLERANCE 32.0f // world units (1 path cell); settled allies within this distance share a destination
#define MOVE_CROWD_HYSTERESIS 32.0f // world units (1 path cell); settled stamp tolerates minor neighbor nudges without invalidating
#define MOVE_CROWD_RECHECK_MS 500u // ms; periodic forward-gap check interval for parked Attack-Move units
#define MOVE_CROWD_DETOUR_BASE_MS 500u // ms; baseline detour retry interval matching MOVE_DETOUR_RETRY_MS
#define MOVE_CROWD_DETOUR_MAX_MS 2000u // ms; exponential backoff cap when point-order detours repeatedly stall on a crowd
#define MOVE_CROWD_NEIGHBOR_PAD 96.0f // world units; local BoxEdicts search margin covering max unit collision + orbit slack

/* Transient per-entity crowd-arrival state owned by s_move_crowd.c (never saved; self-validating). */
void S_MoveCrowdReset(void);
void S_MoveCrowdClear(edict_t const *ent);
void S_MoveCrowdMarkSettled(edict_t const *ent, vec2_t const *goal);
void S_MoveCrowdMarkParked(edict_t const *ent, vec2_t const *goal);
bool S_MoveCrowdBodyIsParked(edict_t const *body);
bool S_MoveCrowdBodyMatchesGoal(edict_t const *self, edict_t const *body, vec2_t const *goal);
bool S_MoveCrowdTouchesSettled(edict_t const *self, vec2_t const *goal, float step);
bool S_MoveCrowdParkedDue(edict_t const *ent, vec2_t const *goal, bool *due);
void S_MoveCrowdScheduleRecheck(edict_t const *ent);
uint32_t S_MoveCrowdDetourRetryMs(edict_t const *self);
void S_MoveCrowdNoteDetour(edict_t const *self, bool stalled_on_crowd);
void S_MoveCrowdNoteProgress(edict_t const *self);

/* Shared Attack-Move crowd-settling hooks implemented in s_move.c and consumed by s_attack.c. */
bool S_MoveAttackMoveParkedHold(edict_t *ent, float distance, float move_distance);
bool S_MoveAttackMoveAtCrowd(edict_t *ent, float distance, float move_distance);
bool S_MoveCountBlocked(edict_t *ent, float distance, float move_distance, bool crowd);
void S_MoveAttackMovePark(edict_t *ent, vec2_t const *goal);

#ifdef BZ_TESTS
void S_MoveCrowdResetStats(void);
void S_MoveCrowdCountDetourSearch(void);
uint32_t S_MoveCrowdDetourSearches(void);
#endif

#endif
