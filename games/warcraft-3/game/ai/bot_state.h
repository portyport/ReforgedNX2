/* Parts of bot_t (g_local.h) with their own sources in ai/. Included by g_local.h once its entity types stand. */
#ifndef BOT_STATE_H
#define BOT_STATE_H

#include "common/shared.h"

struct edict_s;

/* AI captain role selecting attack versus defense force ownership. */
typedef enum {
    BOT_CAPTAIN_ATTACK,
    BOT_CAPTAIN_DEFENSE,
    BOT_CAPTAIN_COUNT,
} botCaptainType_t;

/* What a captain is at; the attack captain's own walk follows from it (ai/g_bot_captain_walk.c). Only
 * BOT_CAPTAIN_RETREATING answers CaptainRetreating, and InitAssault changes none of them (1.29.2). */
typedef enum {
    BOT_CAPTAIN_IDLE, /* at rest, at its home or where a script put it */
    BOT_CAPTAIN_GATHERING, /* the same, but going up to its home with a group that has new members */
    BOT_CAPTAIN_ACTIVE, /* sent out to its goal */
    BOT_CAPTAIN_RETURNING, /* on its way home: CaptainGoHome, or a goal with nothing to fight */
    BOT_CAPTAIN_RETREATING, /* running home from a fight, won or lost, ahead of its group */
} botCaptainState_t;

/* Player AI force membership, goal and own place of one captain. 1.29.2's attack captain is no unit but walks the
 * map by itself, and CaptainIsHome and CaptainAtGoal ask where it is, not where its units are
 * (docs/games/warcraft-3/player-ai-captain-walk.md). */
typedef struct {
    ARRAY(struct edict_s *, units); /* the first `claimed` are those AddAssault counted since InitAssault */
    uint32_t claimed, desired; /* units counted and asked for since InitAssault */
    bool full; /* CaptainIsFull: InitAssault ran, and every AddAssault since got as many as it asked for */
    bool called; /* AddAssault took new units: the group gets its order at the captain's next look */
    bool home_valid; /* home is the town's (G_BotTownHome) or a script's SetCaptainHome, not the unset (0, 0) */
    bool fresh; /* not out yet since CreateCaptains: its goal is the home it got then, whatever SetCaptainHome said */
    bool apart; /* sent on or home by its script in the middle of a fight: it walks there alone and then back to `foe` */
    vec2_t home, goal;
    vec2_t home_widget; /* the free cell at the home, where the captain stands and new units walk */
    vec2_t at; /* where the captain itself stands */
    float pace; /* world units a second; its slowest member's, and still that once the last one has left it */
    struct edict_s *target; /* the unit it goes for, or NULL; held with `born` as botHoming_t.unit is */
    uint32_t born; /* the target's spawn_time */
    /* Its fight (ai/g_bot_captain.c), from the enemy it takes until its group has nobody left to fight: CaptainInCombat. */
    struct edict_s *foe; /* the enemy it goes to, NULL at peace; held with `foe_born`, and no longer alive for a while */
    uint32_t foe_born; /* the foe's spawn_time */
    vec2_t foe_at; /* the point of the group's "attack": the foe's place at the last look at which one of them fought him */
    uint32_t blow; /* ms, game time of its group's last blow at an enemy or of their first meeting, 0 until one takes him up */
    uint32_t turned; /* ms, game time at which it last took an enemy or turned home: hits right after that count nothing */
    botCaptainState_t state;
} botCaptain_t;

/* Where a computer's unit stands with its AI's gathering (g_bot_home.c): sent home and not yet gathered, gathered
 * with AImove and on its way, or home (or ordered elsewhere after the AImove), which is never gathered again; or
 * answering a hit taken on its walk home until that attacker is gone (G_BotHomeHit); or sent to an ally's attacked
 * building until its order there ends (ai/g_bot_defend.c). */
typedef enum {
    BOT_HOMING_OUT,
    BOT_HOMING_GATHERED,
    BOT_HOMING_HOME,
    BOT_HOMING_FIGHT,
    BOT_HOMING_STEP,
    BOT_HOMING_DEFEND,
} botHomingState_t;

/* A computer's unit that came into play while its AI ran (G_BotSendHome), until RemoveGuardPosition, its death or
 * the AI's end. */
typedef struct {
    struct edict_s *unit;
    uint32_t spawn_time; /* the unit's, so a reused edict is never taken for it */
    uint32_t idle_order; /* the Hero's own cast to resume from, cleared by a different order */
    botHomingState_t state;
    struct edict_s *foe; /* BOT_HOMING_FIGHT: the attacker answered, NULL otherwise; held with foe_born as `unit` is */
    uint32_t foe_born; /* the attacker's spawn_time, so a freed and reused edict is never taken for it */
    vec2_t foe_at; /* where the attacker last stood, the point of the attack issued once it is gone */
    vec2_t flee_point; /* BOT_HOMING_STEP: distinguish the fight's step from a replacement move */
} botHoming_t;

#define BOT_TOWN_TREES 8 // trees; 1.29.2's woodcutting list of a computer town held 8 in every probe (#1226); bounds botTown_t.trees

/* One slot of a town's woodcutting list (g_bot_tree.c). A slot whose tree is gone keeps its place and its trip until
 * a tree takes it, and one that never held a tree has the trip 0 and so sorts first (#2725). */
typedef struct {
    struct edict_s *tree;
    uint32_t spawn_time; /* the tree's, so a freed and reused edict is never taken for it */
    int32_t trip; /* G_BotTreeRoute's score when the tree joined: 1.29.2 never measures a listed tree again (#2725) */
} botTree_t;

/* One AI town of a player (bot_t.towns; g_bot.c and the town natives of api_ai.h). Its index is the town id of
 * common.ai and never changes. A town is the place a hall stood on first and outlives that hall: the site keeps its
 * mine, its units and its build centre, so the script can ask for a hall there again after loading. */
typedef struct {
    vec2_t origin; /* the hall's position, as last seen standing */
    struct edict_s *hall; /* the standing hall; NULL once it is lost, until a hall stands at the site again */
    uint32_t spawn_time; /* the hall's, so a recycled edict is not taken for it */
    /* The woodcutting list (G_BotNextTree): filled at the town's first wood pass and kept, its woodcutters sent to
     * its slots in turn. */
    botTree_t trees[BOT_TOWN_TREES];
    uint32_t nexttree; /* the slot the next woodcutter goes to */
} botTown_t;

/* What TownThreatened answers for (ai/g_bot_threat.c): the enemy whose hit began it and when the answer ends. */
typedef struct {
    struct edict_s *unit; /* the attacker, NULL when no hit counts; held with `born` as botHoming_t.unit is */
    uint32_t born; /* the attacker's spawn_time */
    uint32_t beat; /* ms, game time of CreateCaptains: a SetMeleeAI script looks at its threat each second from here */
    uint32_t hold; /* looks left before the answer ends, 0 before the first one */
    bool captains; /* CreateCaptains ran: without it 1.29.2 never answers true */
    bool melee; /* SetMeleeAI ran last; StartMeleeAI alone leaves the campaign's shorter answer */
    bool leads; /* StopGathering ran: every unit made since is the army's, not only what a captain took */
} botThreat_t;

/* A unit kept across frames. */
typedef struct {
    struct edict_s *unit;
    uint32_t serial; /* the unit's, so a freed and reused edict is never taken for it */
} botUnit_t;

/* What a computer's script is told of its enemies (ai/g_bot_enemy.c). */
typedef struct {
    ARRAY(botUnit_t, left); /* StartGetEnemyBase's enemies, the newest first; freed once the search is through them */
    uint32_t next; /* the one of them whose way is measured next */
    bool search; /* WaitGetEnemyBase: the search is not through yet */
    int32_t walk; /* half path cells, how far on foot `base` is from the computer's nearest hall */
    botUnit_t base; /* GetEnemyBase: the nearest found so far */
    botUnit_t mega; /* GetMegaTarget, from its last look */
} botEnemies_t;

#endif
