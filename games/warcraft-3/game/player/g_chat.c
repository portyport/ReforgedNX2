/*
 * g_chat.c - who a player's chat line reaches and how it reads, as 1.29.2 measured it (issue #571,
 * docs/games/warcraft-3/chat.md).
 *
 * Enter (the client's messagemode, the say command) chats to the player's target and Shift+Enter (messagemode2,
 * say_all) to everyone. The target starts as the player's allies when it has one, a computer ally too, else everyone;
 * chatto picks another, a player for a private line. An observer reaches only the observers, with either key. A line
 * goes only into its recipients' message areas, so no other client is ever sent it, and reads "[target] name: text"
 * with the name in the colour the viewer sees its player in (an observer's plain). A single-player game's prompt is
 * "Message:"; its lines read "[All] name: text" all the same.
 */

#include "g_local.h"
#include "hud/chat_lines.h"
#include "jass/jass.h"

/* Each target's chatto word, the GlobalStrings tag before its lines and its chat box prompt ("To %s:" a player's). */
static struct { cstring_t name, tag, prompt; } const chat_targets[CHAT_TO_COUNT] = {
    [CHAT_TO_ALL] = { "all", "CHAT_RECIPIENT_ALL", "COLON_MESSAGE_ALL" },
    [CHAT_TO_ALLIES] = { "allies", "CHAT_RECIPIENT_ALLIES", "COLON_MESSAGE_ALLIES" },
    [CHAT_TO_OBSERVERS] = { "observers", "CHAT_RECIPIENT_OBSERVERS", "COLON_MESSAGE_OBSERVERS" },
    [CHAT_TO_PLAYER] = { "player", "CHAT_RECIPIENT_PRIVATE", "COLON_MESSAGE_PLAYER" },
};

static bool G_ChatWatches(gameClient_t const *client) { return client->ps.stats[PLAYERSTATE_OBSERVER]; }

/* A GlobalStrings text, the catalog loaded here as the console does rather than trusting a HUD panel parsed it first. */
static cstring_t G_ChatString(cstring_t key) {
    UI_EnsureFDF("UI\\FrameDef\\GlobalStrings.fdf");
    return UI_GetString(key);
}

static gameClient_t *G_ChatClient(uint32_t player) {
    FOR_LOOP(i, game.max_clients) if (game.clients[i].ps.number == player) return game.clients + i;
    return NULL;
}

/* The client's map slot; the map's roster when a load dropped the runtime pointer. */
static mapPlayer_t const *G_ChatSlot(gameClient_t const *client) {
    if (client->mapplayer) return client->mapplayer;
    return level.mapinfo && client->ps.number < MAX_PLAYERS ? &level.mapinfo->players[client->ps.number] : NULL;
}

/* A player of the game: a human or a computer the map or the lobby seated, not an observer. */
static bool G_ChatPlays(gameClient_t const *client) {
    mapPlayer_t const *slot = G_ChatSlot(client);
    return slot && !G_ChatWatches(client) &&
           (slot->playerType == kPlayerTypeHuman || slot->playerType == kPlayerTypeComputer);
}

/* 1.29.2's chat box opened on "To Allies:" for a player with an ally, a computer one too, and on "To All:" in a
 * free-for-all. */
static chatTo_t G_ChatDefault(gameClient_t const *client) {
    FOR_LOOP(i, game.max_clients) {
        gameClient_t const *other = game.clients + i;
        if (other != client && G_ChatPlays(other) && G_PlayerTreatsPlayerAsAlly(client->ps.number, other->ps.number))
            return CHAT_TO_ALLIES;
    }
    return CHAT_TO_ALL;
}

/* The target Enter chats to: an observer's observers, else the one picked or, the first time, the default. */
static chatTo_t G_ChatTarget(gameClient_t *client) {
    if (G_ChatWatches(client)) return CHAT_TO_OBSERVERS;
    if (client->chat.to == CHAT_TO_UNSET) client->chat.to = G_IsSinglePlayer() ? CHAT_TO_ALL : G_ChatDefault(client);
    return client->chat.to;
}

/* Whether `other` is given `sender`'s line: the sender always, then everyone, the allies who play, the observers, or
 * the one player of a private line. */
static bool G_ChatReaches(gameClient_t const *sender, chatTo_t to, gameClient_t const *other) {
    if (other == sender) return true;
    switch (to) {
        case CHAT_TO_ALL: return true;
        case CHAT_TO_ALLIES: return !G_ChatWatches(other) && G_PlayerTreatsPlayerAsAlly(sender->ps.number, other->ps.number);
        case CHAT_TO_OBSERVERS: return G_ChatWatches(other);
        case CHAT_TO_PLAYER: return other->ps.number == sender->chat.player;
        default: return false;
    }
}

/* "[Allies] name: text" to each recipient, the name as G_PlayerColorName gives it to that viewer (g_pause.c): 1.29.2
 * coloured it by the viewer's Ally Color Mode when the line came, and a shown line kept its colour. A single-player
 * game's lines are tagged "[All]" too; only its prompt differs. */
void G_ChatDeliver(edict_t *ent, cstring_t text, bool all) {
    gameClient_t *sender = ent->client;
    chatTo_t const to = G_ChatWatches(sender) ? CHAT_TO_OBSERVERS : all ? CHAT_TO_ALL : G_ChatTarget(sender);
    cstring_t const tag = G_ChatString(chat_targets[to].tag);
    /* A co-op guest's line names the guest: it was sent from the player both machines play, so it read the host's
     * name (#1322). The colour stays the player's. */
    cstring_t const typist = G_ClientViewName(ent);
    char name[G_COLOR_NAME_LEN], line[400];
    FOR_LOOP(i, game.max_clients) {
        gameClient_t const *other = game.clients + i;
        if (!other->connected || !G_ChatReaches(sender, to, other)) continue;
        G_PlayerColorNameAs(sender, other, typist, name);
        edict_t *const to = G_GetPlayerEntityByNumber(other->ps.number);
        snprintf(line, sizeof(line), "%s %s: %s", tag, name, text);
        /* The history is the Messaging dialog's Chat History in a multiplayer game; a single-player game's is the
         * Message Log, which 1.29.2 kept for the game's text, never a chat line (measured, #786). Both were kept. */
        UI_ShowChatLine(to, line, !G_IsSinglePlayer());
    }
}

/* A line a script makes up, on one player's screen: 0 is everyone's tag, 1 the allies', 2 the observers', the rest a
 * private one's. */
void G_ChatShow(gameClient_t const *sender, gameClient_t const *viewer, int recipient, cstring_t text) {
    static uint8_t const tags[] = { CHAT_TO_ALL, CHAT_TO_ALLIES, CHAT_TO_OBSERVERS, CHAT_TO_PLAYER };
    edict_t *const ent = viewer->connected ? G_GetPlayerEntityByNumber(viewer->ps.number) : NULL;
    char name[G_COLOR_NAME_LEN], line[400];
    if (!ent || !text || !*text) return;
    G_PlayerColorName(sender, viewer, name);
    snprintf(line, sizeof(line), "%s %s: %s", G_ChatString(chat_targets[tags[MIN(MAX(recipient, 0), 3)]].tag), name, text);
    UI_ShowChatLine(ent, line, !G_IsSinglePlayer());
}

/* A prompt and the space before the text: GlobalStrings' "To Allies:", or "To %s:" with the private player's name. */
static void G_ChatPrompt(cstring_t key, cstring_t name, char *out, size_t size) {
    cstring_t const format = G_ChatString(key), at = strstr(format, "%s");
    if (at) snprintf(out, size, "%.*s%s%s ", (int)(at - format), format, name, at + 2);
    else snprintf(out, size, "%s ", format);
}

/* The chat box's two prompts (UI_WriteMessageInputLayout): Enter's target, and Shift+Enter's, everyone's or, for an
 * observer, the observers'. A single-player game says "Message:" for both. */
void G_ChatPrompts(gameClient_t *client, char *enter, char *all, size_t size) {
    chatTo_t const to = G_ChatTarget(client);
    gameClient_t const *target = to == CHAT_TO_PLAYER ? G_ChatClient(client->chat.player) : NULL;
    if (G_IsSinglePlayer()) {
        G_ChatPrompt("COLON_MESSAGE_SINGLEPLAYER", "", enter, size);
        G_ChatPrompt("COLON_MESSAGE_SINGLEPLAYER", "", all, size);
        return;
    }
    G_ChatPrompt(chat_targets[to].prompt, target && target->ps.name ? target->ps.name : "", enter, size);
    G_ChatPrompt(chat_targets[G_ChatWatches(client) ? CHAT_TO_OBSERVERS : CHAT_TO_ALL].prompt, "", all, size);
}

/* Whether `player` may be `client`'s private target: another human who plays (1.29.2's Send to Player lists no
 * observer and no computer). */
static bool G_ChatPrivateTarget(gameClient_t const *client, uint32_t player) {
    gameClient_t const *target = G_ChatClient(player);
    return target && target != client && G_ChatPlays(target) && G_ChatSlot(target)->playerType == kPlayerTypeHuman;
}

cstring_t G_ChatToName(chatTo_t to) { return to > CHAT_TO_UNSET && to < CHAT_TO_COUNT ? chat_targets[to].name : ""; }

/* The Messaging dialog's choices: the popup shows the private target while Enter chats to it, else the first player. */
void G_ChatChoices(gameClient_t *client, chatChoices_t *out) {
    *out = (chatChoices_t){ .to = G_ChatTarget(client), .watches = G_ChatWatches(client), .shown = MAX_PLAYERS };
    FOR_LOOP(player, MAX_PLAYERS)
        if (!out->watches && G_ChatPrivateTarget(client, player)) out->players[out->count++] = player;
    if (out->to == CHAT_TO_PLAYER && G_ChatPrivateTarget(client, client->chat.player)) out->shown = client->chat.player;
    else if (out->count) out->shown = out->players[0];
}

/* chatto all|allies|observers|player N: the target Enter chats to from now on, as 1.29.2's chat dialog picks it. An
 * observer keeps the observers, the only target its dialog takes; a refused pick keeps the last good one. The
 * Messaging dialog is authored again for a client that has it open. */
void G_ChatToCommand(edict_t *ent, uint32_t argc, cstring_t argv[]) {
    gameClient_t *client = ent ? ent->client : NULL;
    uint32_t to = CHAT_TO_ALL, player = 0;
    if (!client || argc < 2) return;
    while (to < CHAT_TO_COUNT && strcmp(argv[1], chat_targets[to].name)) to++;
    if (to == CHAT_TO_PLAYER) player = argc > 2 ? (uint32_t)strtoul(argv[2], NULL, 10) : MAX_PLAYERS;
    /* An observer's dialog checks Observers and runs it; only another target is refused. */
    if (to == CHAT_TO_COUNT || (G_ChatWatches(client) && to != CHAT_TO_OBSERVERS) ||
        (to == CHAT_TO_PLAYER && !G_ChatPrivateTarget(client, player))) {
        fprintf(stderr, "WC3 chat: player %u may not chat to %s %s\n", client->ps.number, argv[1], argc > 2 ? argv[2] : "");
        return;
    }
    client->chat.to = (uint8_t)to, client->chat.player = (uint8_t)player;
    UI_WriteMessageInputLayout(ent);
    UI_WriteChatDialog(ent, true);
}

char g_chat_text[256], g_chat_match[256];

/* Retail 1.29.2 matches "" (and null) against every chat line even when exactMatchOnly is true (World Editor's
 * default); non-empty patterns match case-insensitively as a full line or substring (#2760). */
static bool G_ChatMatches(event_t const *evt, cstring_t text) {
    cstring_t const pattern = evt->variable ? evt->variable : "";
    if (!*pattern) return true;
    if (evt->state) return !strcasecmp(text, pattern);
    size_t const length = strlen(pattern);
    for (; *text; text++) {
        if (!strncasecmp(text, pattern, length)) return true;
    }
    return false;
}

typedef struct {
    uint32_t slot, generation;
} chatEventRef_t;

/* A chat line reaches its recipients (Enter's target, or everyone) and drives the sender's EVENT_PLAYER_CHAT triggers
 * synchronously in registration order. Snapshot matching slots first so a trigger that disables, destroys, or registers
 * chat triggers during dispatch matches retail 1.29.2 (#2760). */
void G_PlayerChat(edict_t *ent, cstring_t text, bool all) {
    uint32_t number, high_water, count = 0;
    chatEventRef_t local[32], *refs = local;

    if (!ent || !ent->client || !text || !*text) return;
    /* A single-player game's cheat code is no chat: it reaches no one and no trigger (g_chat_cheats.c, issue #623). */
    if (G_ChatCheat(ent, text) || UI_ChatGameTimer(ent, text)) return; /* "/time" is no chat either (#564) */
    number = ent->client->ps.number;
    G_ChatDeliver(ent, text, all);
    strlcpy(g_chat_text, text, sizeof(g_chat_text));
    if (!level.vm) return;
    high_water = G_EventRegistryHighWater();
    FOR_LOOP(i, high_water) {
        event_t const *evt = level.events.handlers + i;
        if (!evt->inuse || evt->type != EVENT_PLAYER_CHAT || !evt->trigger) continue;
        if (!evt->subject || !evt->subject->client || evt->subject->client->ps.number != number) continue;
        if (!G_ChatMatches(evt, text)) continue;
        if (count == sizeof(local) / sizeof(*local) && refs == local) {
            refs = gi.MemAlloc(high_water * sizeof(*refs));
            memcpy(refs, local, sizeof(local));
        }
        refs[count++] = MAKE(chatEventRef_t, i, evt->handle_generation);
    }
    FOR_LOOP(i, count) {
        event_t *evt = level.events.handlers + refs[i].slot;
        cstring_t pattern;
        if (!evt->inuse || evt->handle_generation != refs[i].generation ||
            evt->type != EVENT_PLAYER_CHAT || !evt->trigger || !level.vm) continue;
        pattern = evt->variable ? evt->variable : "";
        strlcpy(g_chat_match, pattern, sizeof(g_chat_match));
        jass_callchattrigger_now(level.vm, evt->trigger, number, text, pattern);
    }
    if (refs != local) gi.MemFree(refs);
}
