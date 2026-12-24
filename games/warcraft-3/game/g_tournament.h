#ifndef G_TOURNAMENT_H
#define G_TOURNAMENT_H

#include "g_local.h"

#define TV_HIDE_HUD ((1u << LAYER_CONSOLE) | (1u << LAYER_COMMANDBAR) | (1u << LAYER_INFOPANEL) | \
                     (1u << LAYER_PORTRAIT) | (1u << LAYER_INVENTORY) | (1u << LAYER_BACKGROUND))

/* Transient spectator presentation. The zero state is the classic game. */
typedef enum {
    TV_CLOSED, TV_STATS, TV_HEROES, TV_PRODUCTION, TV_ARMY, TV_TRENDS, TV_CINEMA, TV_COUNT
} tournamentPanel_t;

/* Camera and controls for one observer. Optional player numbers are stored plus one. */
typedef struct {
    tournamentPanel_t panel;
    uint32_t page, vision, roster, next_player, focus, rival;
    uint32_t shot_frame, subject, spawn_time, last_second;
    uint32_t last_shown[MAX_PLAYERS];
    vec2_t point;
    bool defense;
    char title[48];
    uint32_t best_of, left, right;
} tournamentView_t;

#define TV_SAMPLES 13 // five-second samples, covering one rolling minute including both ends
/* One participant's match statistics and latest contested location. No edict pointers survive a frame. */
typedef struct {
    uint32_t actions, workers, army, gold, lumber;
    uint32_t mined[TV_SAMPLES], cut[TV_SAMPLES], value[TV_SAMPLES];
    uint32_t hit_frame, rival, weight;
    vec2_t fight;
    bool defense;
} tournamentPlayer_t;

/* One running map owns the views and the shared samples. */
typedef struct {
    tournamentView_t views[MAX_PLAYERS];
    tournamentPlayer_t players[MAX_PLAYERS];
    uint32_t sample, samples, last_sample, directors;
} tournament_t;

extern tournament_t tournament;
extern cstring_t const tournament_tabs[TV_COUNT];
bool G_TournamentPlayer(gameClient_t const *client);
bool G_TournamentFighter(edict_t const *unit);
uint32_t G_TournamentSeconds(void);
void G_TournamentReset(void);
void G_TournamentFrame(void);
void G_TournamentAction(gameClient_t const *client, cstring_t command);
void G_TournamentCommand(edict_t *ent, uint32_t argc, cstring_t argv[]);
void G_TournamentHit(edict_t const *target, edict_t const *attacker, float damage);
bool G_TournamentShot(gameClient_t *client, vec2_t *point);
void UI_WriteTournament(edict_t *ent);

#endif
