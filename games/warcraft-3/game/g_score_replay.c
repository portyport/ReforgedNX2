/*
 * g_score_replay.c - the score screen's Save Replay (issue #843), as 1.29.2 measured it
 * (docs/architecture/replays.md#save-replay): the replay ends with the score screen, Save Replay opens the panel
 * (hud/hud_save_replay.c), Save copies LastReplay under the typed name, first asking "overwrite?" when a replay has
 * that name, and leaves the score screen with a greyed Replay Saved; Delete asks, removes the replay and shows the
 * panel again with its name box empty. Only the viewer whose score screen offers Save Replay is heard.
 */

#include <ctype.h>

#include "g_local.h"
#include "hud/hud_local.h"
#include "common/replay_chooser.h"
#include "hud/score_screen_table.h"

#define REPLAY_LAST_NAME "LastReplay" // GAME_STORAGE_REPLAY name; the game the server just recorded (BZ_REPLAY_LAST)
#define REPLAY_YES "yes" // command argument; the Yes of the panel's box, after which nothing is asked again

typedef struct {
    string_t name; /* the name looked for, made the listed replay's own spelling when one matches */
    uint32_t size;
    bool found;
} replayFind_t;

/* The replay just ended goes to every player's machine as its LastReplay (#948): 1.29.2's guests recorded their own,
 * and the one recorded here holds every player's view. SendStorage skips this machine's own clients. */
void G_SendScoreReplay(void) {
    uint32_t clients = 0;
    FOR_LOOP(i, game.max_clients)
        if (game.clients[i].connected) clients |= 1u << i;
    gi.SendStorage(GAME_STORAGE_REPLAY, REPLAY_LAST_NAME, clients);
}

/* The viewer whose score screen offers Save Replay: the panel and its box answer to them alone. */
static wc3ScoreView_t *ReplayViewer(edict_t *ent) {
    wc3ScoreView_t *view = G_ScoreViewer(ent, NULL);
    return view && view->replay == WC3_SCORE_REPLAY_OFFER ? view : NULL;
}

/* A name from the panel, its spaces trimmed: one the panel's list could show and a command can quote. */
static bool ReplayName(uint32_t argc, cstring_t argv[], string_t out, uint32_t size) {
    cstring_t begin = argc > 1 ? argv[1] : "", end;
    while (isspace((unsigned char)*begin)) begin++;
    end = begin + strlen(begin);
    while (end > begin && isspace((unsigned char)end[-1])) end--;
    if (end - begin >= (ptrdiff_t)size) return false;
    snprintf(out, size, "%.*s", (int)(end - begin), begin);
    return UI_FileNameSafe(out) || (fprintf(stderr, "WC3 replay: \"%s\" is not a replay name\n", out), false);
}

static void ReplayFind(cstring_t name, void *context) {
    replayFind_t *find = context;
    if (find->found || strcasecmp(name, find->name)) return;
    snprintf(find->name, find->size, "%s", name);
    find->found = true;
}

/* Whether a replay has this name, case aside as on 1.29.2's Windows; `name` becomes that replay's spelling, so a
 * save over it replaces it where a folder tells the cases apart. */
static bool ReplayExists(cstring_t dir, string_t name, uint32_t size) {
    replayFind_t find = { .name = name, .size = size };
    gi.VisitCatalog(GAME_CATALOG_REPLAYS, dir, ReplayFind, &find);
    return find.found;
}

/* The box asking `key` about `name`, whose Yes sends `command "name" yes`. */
static void ReplayAsk(edict_t *ent, cstring_t key, cstring_t command, cstring_t name) {
    char yes[CMDARG_LEN * 2];
    snprintf(yes, sizeof(yes), "%s \"%s\" " REPLAY_YES, command, name);
    UI_AskSaveReplay(ent, key, name, yes);
}

static bool ReplayConfirmed(uint32_t argc, cstring_t argv[]) { return argc > 2 && !strcmp(argv[2], REPLAY_YES); }

/* The remote panel reports only intent or success. No guest request ever selects a file on the host. */
static void GuestReplay(edict_t *ent, wc3ScoreView_t *view, cstring_t action) {
    if (!action) UI_ShowSaveReplay(ent, NULL);
    else if (!strcmp(action, "saved")) {
        view->replay = WC3_SCORE_REPLAY_SAVED;
        UI_HideSaveReplay(ent);
        G_ScoreTransitionShow(ent);
    } else if (!strcmp(action, "delete") || !strcmp(action, "overwrite")) {
        cstring_t key = !strcmp(action, "delete") ? "DELETE_REPLAY_MESSAGE" : "OVERWRITE_REPLAY_MESSAGE";
        UI_AskSaveReplay(ent, key, UI_REPLAY_NAME, NULL);
    }
}

/* Start at the root on every visit. Navigation takes one listed child or strips one component locally.
 * The parent row is never passed to storage as a path. */
void CMD_ScoreScreenReplay(edict_t *clent, uint32_t argc, cstring_t argv[]) {
    wc3ScoreView_t *view = G_ScoreViewer(clent, NULL);
    char child[CMDARG_LEN];
    if (view && view->replay == WC3_SCORE_REPLAY_GUEST) {
        GuestReplay(clent, view, argc > 1 ? argv[1] : NULL);
        return;
    }
    if (!view || view->replay != WC3_SCORE_REPLAY_OFFER) return;
    if (argc == 1) view->folder[0] = '\0';
    else if (!strcmp(argv[1], "../")) {
        if (!*view->folder) return;
        view->folder[strlen(view->folder) - 1] = '\0';
        char *last = strrchr(view->folder, '/');
        *(last ? last + 1 : view->folder) = '\0';
    } else {
        size_t n = strlcpy(child, argv[1], sizeof(child));
        if (n < 2 || n >= sizeof(child) || child[n - 1] != '/' || strlen(view->folder) + n >= sizeof(view->folder))
            return;
        child[n - 1] = '\0';
        if (!UI_FileNameSafe(child) || child[0] == '.' || child[n - 2] == ' ') return;
        child[n - 1] = '/';
        if (!ReplayExists(view->folder, child, sizeof(child))) return;
        strcat(view->folder, child);
    }
    UI_ShowSaveReplay(clent, view->folder);
}

/* scorescreen_replay_save "name" [yes]: the panel's Save, and Yes in its "overwrite?" box. */
void CMD_ScoreScreenReplaySave(edict_t *clent, uint32_t argc, cstring_t argv[]) {
    wc3ScoreView_t *view = ReplayViewer(clent);
    char name[CMDARG_LEN];
    if (!view || !ReplayName(argc, argv, name, sizeof(name))) return;
    if (ReplayExists(view->folder, name, sizeof(name)) && !ReplayConfirmed(argc, argv)) {
        ReplayAsk(clent, "OVERWRITE_REPLAY_MESSAGE", "scorescreen_replay_save", name);
        return;
    }
    PATHSTR path;
    if (snprintf(path, sizeof(path), "%s%s", view->folder, name) >= (int)sizeof(path) ||
        !gi.EditStorage(GAME_STORAGE_REPLAY, GAME_STORAGE_COPY, REPLAY_LAST_NAME, path)) {
        fprintf(stderr, "WC3 replay: could not save the replay as \"%s\"\n", name);
        return;
    }
    view->replay = WC3_SCORE_REPLAY_SAVED;
    UI_HideSaveReplay(clent);
    G_ScoreTransitionShow(clent);
}

/* scorescreen_replay_delete "name" [yes]: the panel's Delete, and Yes in its "delete?" box. */
void CMD_ScoreScreenReplayDelete(edict_t *clent, uint32_t argc, cstring_t argv[]) {
    wc3ScoreView_t *view = ReplayViewer(clent);
    char name[CMDARG_LEN];
    if (!view || !ReplayName(argc, argv, name, sizeof(name))) return;
    if (!ReplayExists(view->folder, name, sizeof(name))) {
        fprintf(stderr, "WC3 replay: no replay \"%s\" to delete\n", name);
        return;
    }
    if (!ReplayConfirmed(argc, argv)) {
        ReplayAsk(clent, "DELETE_REPLAY_MESSAGE", "scorescreen_replay_delete", name);
        return;
    }
    PATHSTR path;
    if (snprintf(path, sizeof(path), "%s%s", view->folder, name) >= (int)sizeof(path) ||
        !gi.EditStorage(GAME_STORAGE_REPLAY, GAME_STORAGE_REMOVE, path, NULL)) return;
    UI_ShowSaveReplay(clent, view->folder);
}
