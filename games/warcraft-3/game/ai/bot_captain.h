#ifndef BOT_CAPTAIN_H
#define BOT_CAPTAIN_H

#include "g_local.h"

/* A computer's captains, between the sources that share one. The natives' entry points are in g_local.h. */

#define BOT_CAPTAIN_HOME_RANGE 700.0f // world units; CaptainIsHome in 1.29.2: yes 688 to 704 from the home, no from 710
#define BOT_CAPTAIN_REST 500.0f // world units; how near its home it stops on the way back: 487 to 498

/* Which of the attack captain's group an order is for. */
typedef enum {
    BOT_CAPTAIN_ALL,
    BOT_CAPTAIN_FREE, /* those who do not fight */
    BOT_CAPTAIN_NEW, /* those who neither fight nor have this order yet */
} botCaptainWho_t;

typedef struct {
    uint32_t id; /* order id: "AImove", "attack" or "move" */
    vec2_t to;
    botCaptainWho_t who;
} botCaptainOrder_t;

/* ai/g_bot_assault.c: who they lead */
void G_BotCaptainDrop(botCaptain_t *captain, uint32_t index);
void G_BotCaptainPrune(bot_t *bot);

/* ai/g_bot_captain_home.c: where they are at home */
void G_BotTownHome(bot_t *bot);

/* ai/g_bot_captain_orders.c: what the attack captain's group is told */
edict_t *G_BotCaptainLead(botCaptain_t const *captain);
edict_t *G_BotCaptainMemberFoe(edict_t *unit);
void G_BotCaptainOrder(bot_t *bot, botCaptainOrder_t const *order);
void G_BotCaptainCall(botCaptain_t *captain, edict_t *unit);
void G_BotCaptainGather(botCaptain_t const *captain);

/* ai/g_bot_captain.c: its fight */
bool G_BotCaptainLook(bot_t *bot, bool called);
void G_BotCaptainRejoin(bot_t *bot);
botCaptain_t *G_BotCaptainOf(edict_t const *unit);
edict_t *G_BotCaptainFoe(botCaptain_t const *captain);

/* ai/g_bot_captain_walk.c: where it is and what it goes for */
void G_BotCaptainWalk(bot_t *bot);
edict_t *G_BotCaptainTarget(botCaptain_t const *captain);
void G_BotCaptainSetOut(botCaptain_t *captain, vec2_t const *goal, edict_t *target);
void G_BotCaptainSend(bot_t *bot, vec2_t const *goal, edict_t *target);
void G_BotCaptainReturn(bot_t *bot, botCaptainState_t state);

/* ai/g_bot_home.c */
void G_BotHomeTaken(edict_t const *unit);

#endif
