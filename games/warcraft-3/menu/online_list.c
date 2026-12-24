/*
 * online_list.c — the Internet game browser's search, filters, sort and row text (online_list.h).
 */
#include <string.h>
#ifndef _WIN32
#include <strings.h>
#endif

#include "online_list.h"

#define ONLINE_LIST_BLUE "|cff99ccff"   // the map is not installed: joining downloads it from the host
#define ONLINE_LIST_ORANGE "|cffffa040" // another version is installed, or the map cannot be downloaded: no Join
#define ONLINE_LIST_RED "|cffff6060"    // a room without a free slot
#define ONLINE_LIST_WHITE "|cffffffff"  // the column the list is sorted by, in the header

/* The column titles, in onlineSort_t's order. */
static cstring_t const online_list_columns[ONLINE_SORT_COUNT] = { "Players", "Game", "Host", "Age" };

/* How close the game is to the player's search, by the matcher of the maps on disk (map_search.c). The words are
 * matched one by one (all must be found), each against the game's name, its map's file name and its host, so "dota
 * ffa" finds "DotA Allstars (FFA)" and so does "dotta ffa". The map's folders are left out: every melee map would
 * match "frozen" or "throne". */
mapMatch_t OnlineList_Match(onlineListView_t const *view, menuLanGame_t const *game) {
    cstring_t const slash = strrchr(game->mapname, '\\'), file = slash ? slash + 1 : game->mapname;
    mapSearchText_t const text = { .part = { [MSF_NAME] = game->hostname, [MSF_PATH] = file, [MSF_AUTHOR] = game->host } };
    return MapSearch_Text(view->query, &text).match;
}

/* Whether the game passes the player's filters and its search. */
bool OnlineList_Matches(onlineListView_t const *view, menuLanGame_t const *game) {
    if (view->open_only && game->slots && game->players >= game->slots) return false;
    if (view->have_map && game->map != MENU_GAME_MAP_SAME && game->map != MENU_GAME_MAP_UNKNOWN) return false;
    return OnlineList_Match(view, game) > MAP_MATCH_PART;
}

/* a before b in the view's order: the chosen column, then the newest room, then the address so equal rows keep a
 * fixed order between refreshes instead of trading places. An unknown age (a host from before the attribute)
 * sorts as the oldest. */
static int OnlineList_Compare(onlineListView_t const *view, menuLanGame_t const *a, menuLanGame_t const *b) {
    int order = 0;
    switch (view->sort) {
        case ONLINE_SORT_PLAYERS: order = (int)a->players - (int)b->players; break;
        case ONLINE_SORT_GAME: order = strcasecmp(a->hostname, b->hostname); break;
        case ONLINE_SORT_HOST: order = strcasecmp(a->host, b->host); break;
        case ONLINE_SORT_AGE: order = a->created == b->created ? 0 : a->created > b->created ? -1 : 1; break;
        case ONLINE_SORT_COUNT: break;
    }
    if (view->descending) order = -order;
    if (!order) order = a->created == b->created ? 0 : a->created > b->created ? -1 : 1;
    return order ? order : strcmp(a->address, b->address);
}

/* The indices of the games that pass the view; returns how many. The closest matches come first, and the view's
 * order holds among equally close ones. An insertion sort: at most ONLINE_LIST_MAX rows, and qsort has no way to
 * carry the view to its comparison. */
uint32_t OnlineList_Order(onlineListView_t const *view, menuLanGame_t const *games, uint32_t count, uint32_t *order) {
    mapMatch_t match[ONLINE_LIST_MAX];
    uint32_t shown = 0;
    FOR_LOOP(i, MIN(count, ONLINE_LIST_MAX)) {
        uint32_t at = shown;
        if (!OnlineList_Matches(view, &games[i])) continue;
        match[i] = OnlineList_Match(view, &games[i]);
        while (at > 0 && (match[i] == match[order[at - 1]] ? OnlineList_Compare(view, &games[i], &games[order[at - 1]]) < 0
                                                           : match[i] > match[order[at - 1]]))
            order[at] = order[at - 1], at--;
        order[at] = i;
        shown++;
    }
    return shown;
}

/* How long ago the room was created, as the list's Age column says it: "new" under a minute, then minutes, hours
 * and days. Another machine's clock can be ahead of this one, so a time in the future is "new" too. */
void OnlineList_Age(uint32_t created, uint32_t now, string_t out, size_t size) {
    uint32_t const age = now > created ? now - created : 0;
    if (!created) snprintf(out, size, "?");
    else if (age < 60) snprintf(out, size, "new");
    else if (age < 3600) snprintf(out, size, "%u min", age / 60);
    else if (age < 86400) snprintf(out, size, "%u h", age / 3600);
    else snprintf(out, size, "%u d", age / 86400);
}

/* Whether Join can take this game: its map is installed in the host's version or downloads after joining
 * (Online_Join's rule), and it has a free slot. A rejoin takes the player's own held slot and a watcher an observer's
 * seat, so a full game is no bar to either. */
bool OnlineList_Joinable(menuLanGame_t const *game) {
    return (game->map == MENU_GAME_MAP_SAME || game->map == MENU_GAME_MAP_MISSING) &&
           (game->rejoin || game->observe || !game->slots || game->players < game->slots);
}

/* One row of the list: players, game, host and age, separated by tabs for the list's columns. A game whose map
 * downloads on joining is blue, one that cannot be joined for its map orange, and a full room's player count red.
 * The name and host are cut to what their columns show, so the whole row fits uiMapListItem_t.name with every
 * cell's colour. */
void OnlineList_Row(menuLanGame_t const *game, uint32_t now, string_t out, size_t size) {
    char age[16], count[24], name[sizeof(game->mapname) + 32];
    cstring_t const tint = game->map == MENU_GAME_MAP_MISSING ? ONLINE_LIST_BLUE
                         : game->map == MENU_GAME_MAP_DIFFERENT || game->map == MENU_GAME_MAP_UNSAFE ? ONLINE_LIST_ORANGE : "";
    cstring_t const slash = strrchr(game->mapname, '\\');
    bool const full = !game->rejoin && !game->observe && game->slots && game->players >= game->slots;
    OnlineList_Age(game->created, now, age, sizeof(age));
    /* A game in progress this player can rejoin (client/cl_rejoin.c), listed once its host answered (#1236): its name
     * and players come from that answer, as the LAN list says it; the map's file stands in for a name not given */
    if (game->rejoin) {
        if (game->slots) snprintf(count, sizeof(count), "%u/%u", game->players, game->slots);
        else snprintf(count, sizeof(count), "-");
        snprintf(name, sizeof(name), "%s (in progress - rejoin)",
                 game->hostname[0] ? game->hostname : slash ? slash + 1 : game->mapname);
    } else {
        /* a running game listed for observers (issue #1260) says so, as the LAN list's row does */
        snprintf(count, sizeof(count), "%u/%u", game->players, game->slots);
        snprintf(name, sizeof(name), game->observe ? "%s (in progress - observe)" : "%s",
                 game->hostname[0] ? game->hostname : game->mapname);
    }
    snprintf(out, size, "%s%s\t%s%.48s\t%s%.20s\t%s%s", full ? ONLINE_LIST_RED : tint, count, tint, name, tint,
             game->host[0] ? game->host : "?", tint, age);
}

/* The header row's titles, the sorted column in white. */
void OnlineList_Header(onlineListView_t const *view, string_t out, size_t size) {
    size_t used = 0;
    out[0] = '\0';
    FOR_LOOP(i, ONLINE_SORT_COUNT) {
        int const n = snprintf(out + used, size - used, "%s%s%s%s", i ? "\t" : "", i == (uint32_t)view->sort ? ONLINE_LIST_WHITE : "",
                               online_list_columns[i], i == (uint32_t)view->sort ? (view->descending ? " -" : " +") : "");
        if (n < 0 || (size_t)n >= size - used) return;
        used += (size_t)n;
    }
}
