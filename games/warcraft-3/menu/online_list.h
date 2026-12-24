/*
 * online_list.h — what the Internet game browser (screens/online_browser.c) shows of the service's games: the
 * player's search text, filters and sort applied to the rows mi.Online_Game returns, and each row's columns.
 * Pure functions of their arguments, so tests/test_online_list.c checks them without the SDK or a screen.
 */
#ifndef ONLINE_LIST_H
#define ONLINE_LIST_H

#include "map_search.h"

#define ONLINE_LIST_MAX 64     // games; the service returns at most this many per search (ONLINE_MAX_GAMES)
#define ONLINE_LIST_QUERY 40   // characters of a search

/* The list's columns, in their order on screen; a header click sorts by one. */
typedef enum {
    ONLINE_SORT_PLAYERS, /* players in the room, then free slots */
    ONLINE_SORT_GAME,    /* the game's name, which is its map's title */
    ONLINE_SORT_HOST,    /* the host player's name */
    ONLINE_SORT_AGE,     /* time since the host created the room */
    ONLINE_SORT_COUNT,
} onlineSort_t;

/* The player's choices, owned by the browser screen. */
typedef struct {
    char query[ONLINE_LIST_QUERY + 1]; /* words of the game's name, map file or host, spelled right or nearly so */
    bool open_only;                    /* rooms with a free slot only (the service filters them: Online_Refresh) */
    bool have_map;                     /* games whose map this player has, in the host's version */
    onlineSort_t sort;
    bool descending;                   /* the clicked column again reverses it */
} onlineListView_t;

mapMatch_t OnlineList_Match(onlineListView_t const *view, menuLanGame_t const *game);
bool OnlineList_Matches(onlineListView_t const *view, menuLanGame_t const *game);
uint32_t OnlineList_Order(onlineListView_t const *view, menuLanGame_t const *games, uint32_t count, uint32_t *order);
void OnlineList_Age(uint32_t created, uint32_t now, string_t out, size_t size);
bool OnlineList_Joinable(menuLanGame_t const *game);
void OnlineList_Row(menuLanGame_t const *game, uint32_t now, string_t out, size_t size);
void OnlineList_Header(onlineListView_t const *view, string_t out, size_t size);

#endif
