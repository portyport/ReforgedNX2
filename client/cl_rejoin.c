/*
 * cl_rejoin.c - LAN and Internet rejoin, client side (docs/architecture/network.md, "LAN rejoin";
 * docs/architecture/internet-rejoin.md). The Internet list offers the newest kept Internet game (CL_RejoinOnline).
 *
 * A LAN host hands every remote player the game's id and a token when the player begins (svc_rejoin). The client
 * keeps them, with the host's address, the map and the name it joined with, in <home>/rejoin.txt: newest first, the
 * last BZ_REJOIN_KEEP games. The LAN browser lists a running game only when this file has a token for its id; joining
 * it sends the token back and the host returns the player's own slot. A rejoin without the map downloads it first.
 */

#include "client.h"

#define CL_REJOIN_HEX "0123456789abcdef"

/* the game this connection rejoins, or plays once its host sent svc_rejoin; game[0] is empty for none */
static clRejoin_t cl_rejoin;
static bool cl_rejoin_waiting; /* "new" waits until the map download is done */

static bool CL_RejoinHexId(cstring_t text) {
    return text && strlen(text) == 16 && strspn(text, CL_REJOIN_HEX) == 16;
}

/* One rejoin.txt line: game, token, host, name and map, separated by tabs (a sanitized name holds no tab). Each tab
 * is matched as %1[\t], not as a "\t" directive, which would match no whitespace at all and let a field longer than
 * its buffer run on into the next one; %n makes sure the map was not cut short either. */
bool CL_RejoinParseLine(cstring_t line, clRejoin_t *out) {
    char tab[4][2];
    int end = 0;

    memset(out, 0, sizeof(*out));
    if (sscanf(line, "%16[0-9a-f]%1[\t]%16[0-9a-f]%1[\t]%63[^\t]%1[\t]%79[^\t]%1[\t]%255[^\t\r\n]%n", out->game, tab[0],
               out->token, tab[1], out->host, tab[2], out->name, tab[3], out->map, &end) != 9)
        return false;
    return (!line[end] || line[end] == '\r' || line[end] == '\n') && CL_RejoinHexId(out->game) &&
           CL_RejoinHexId(out->token);
}

static uint32_t CL_RejoinLoad(clRejoin_t *out) {
    PATHSTR path;
    char line[512];
    uint32_t count = 0;
    FILE *in;

    FS_UserPath("rejoin.txt", path, sizeof(path));
    if (!(in = fopen(path, "r"))) return 0;
    while (count < BZ_REJOIN_KEEP && fgets(line, sizeof(line), in))
        if (CL_RejoinParseLine(line, &out[count])) count++;
    fclose(in);
    return count;
}

bool CL_RejoinFind(cstring_t game, clRejoin_t *out) {
    clRejoin_t entries[BZ_REJOIN_KEEP];
    uint32_t const count = game && *game ? CL_RejoinLoad(entries) : 0;

    FOR_LOOP(i, count) {
        if (strcmp(entries[i].game, game)) continue;
        if (out) *out = entries[i];
        return true;
    }
    return false;
}

/* The newest kept game whose host is an Internet (EOS) one: the Internet list offers it as a rejoin. A LAN game is
 * only offered when its host answers, so a newer LAN game does not hide it. */
bool CL_RejoinOnline(clRejoin_t *out) {
    clRejoin_t entries[BZ_REJOIN_KEEP];
    uint32_t const count = CL_RejoinLoad(entries);
    netadr_t adr;

    FOR_LOOP(i, count) {
        if (!NET_StringToAdr(entries[i].host, 0, &adr) || adr.type != NA_EOS) continue;
        *out = entries[i];
        return true;
    }
    return false;
}

/* Put entry (if any) first and keep the other games but skip, up to BZ_REJOIN_KEEP. Written to a .part file and
 * renamed, so a crash while writing cannot cost the tokens already kept. */
static void CL_RejoinWrite(clRejoin_t const *entry, cstring_t skip) {
    clRejoin_t entries[BZ_REJOIN_KEEP];
    uint32_t const count = CL_RejoinLoad(entries);
    uint32_t written = 0;
    PATHSTR path;
    char part[MAX_PATHLEN + 8];
    FILE *out;
    bool ok = true;

    FS_UserPath("rejoin.txt", path, sizeof(path));
    snprintf(part, sizeof(part), "%s.part", path);
    if (!(out = fopen(part, "w"))) {
        fprintf(stderr, "CL_Rejoin: cannot write %s\n", part);
        return;
    }
    for (int i = entry ? -1 : 0; i < (int)count && written < BZ_REJOIN_KEEP; i++) {
        clRejoin_t const *e = i < 0 ? entry : &entries[i];
        if (i >= 0 && !strcmp(e->game, skip)) continue;
        ok &= fprintf(out, "%s\t%s\t%s\t%s\t%s\n", e->game, e->token, e->host, e->name, e->map) > 0;
        written++;
    }
    ok &= fclose(out) == 0;
    remove(path); /* rename does not replace an existing file on Windows */
    if (!ok || rename(part, path) != 0) {
        fprintf(stderr, "CL_Rejoin: cannot write %s\n", path);
        remove(part);
    }
}

void CL_RejoinStore(clRejoin_t const *entry) {
    if (CL_RejoinHexId(entry->game) && CL_RejoinHexId(entry->token)) CL_RejoinWrite(entry, entry->game);
}

/* An Internet rejoin the host refused or never answered forgets its game: the Internet list asks only the newest kept
 * Internet game's host (CL_RejoinOnline, CL_OnlineRefresh), so forgetting it lets the next search ask about an older
 * one. A LAN game keeps its token: the LAN list asks every host that answers. */
void CL_RejoinFailed(void) {
    /* a watcher holds no token and keeps nothing to forget (issue #1260) */
    if (!cl_rejoin.game[0] || !cl_rejoin.token[0] || cls.netchan.remote_address.type != NA_EOS) return;
    fprintf(stderr, "CL_Rejoin: the Internet game %s is not there any more; forgetting it\n", cl_rejoin.game);
    CL_RejoinWrite(NULL, cl_rejoin.game);
    CL_RejoinSelect(NULL);
}

/* svc_rejoin: the host's game id, this player's token and its name as the host compares it (sanitized there), kept
 * with the host's address and the map. */
void CL_ParseRejoin(sizeBuf_t *msg) {
    clRejoin_t entry = { 0 };

    MSG_ReadStringN(msg, entry.game, sizeof(entry.game));
    MSG_ReadStringN(msg, entry.token, sizeof(entry.token));
    MSG_ReadStringN(msg, entry.name, sizeof(entry.name));
    snprintf(entry.host, sizeof(entry.host), "%s", NET_AdrToString(&cls.netchan.remote_address));
    snprintf(entry.map, sizeof(entry.map), "%s", cl.configstrings[CS_WORLD]);
    CL_RejoinStore(&entry);
    cl_rejoin = entry; /* the game a lost connection offers to rejoin (CL_RejoinOffer) */
}

/* The next connect rejoins this game; NULL makes it an ordinary join. A connect also ends the disconnect notice's
 * offer (CL_RejoinOffer). */
void CL_RejoinSelect(clRejoin_t const *entry) {
    if (entry) cl_rejoin = *entry;
    else memset(&cl_rejoin, 0, sizeof(cl_rejoin));
    cl_rejoin_waiting = false;
    Cvar_Set("cl_rejoin_game", "");
}

/* The connection to the host was lost (a timeout, an Internet room gone): the disconnect notice offers a Rejoin button
 * for this session's game while rejoin.txt still holds its token. The menu reads "cl_rejoin_game"; "rejoin" connects
 * (#1237). A refused or forgotten game, a game of another host (this session hosted, over loopback), or a disconnect
 * the host or the player chose, offers nothing. */
void CL_RejoinOffer(void) {
    bool const same = !strcmp(cl_rejoin.host, NET_AdrToString(&cls.netchan.remote_address));
    Cvar_Set("cl_rejoin_game", same && CL_RejoinFind(cl_rejoin.game, NULL) ? cl_rejoin.game : "");
}

/* The connect request's userinfo. A rejoin sends the game and token with the name the host knew it by; a game joined
 * without a token is one the host lets people watch (CL_LANConnectServer), and the connect asks to observe it. */
void CL_RejoinUserinfo(cstring_t name, string_t out, uint32_t size) {
    if (cl_rejoin.game[0] && !cl_rejoin.token[0])
        snprintf(out, size, "\\name\\%s\\game\\%s\\observe\\1", name, cl_rejoin.game);
    else if (cl_rejoin.game[0])
        snprintf(out, size, "\\name\\%s\\game\\%s\\rejoin\\%s", cl_rejoin.name, cl_rejoin.game, cl_rejoin.token);
    else
        snprintf(out, size, "\\name\\%s", name);
}

static void CL_RejoinSendNew(void) {
    MSG_WriteByte(&cls.netchan.message, clc_stringcmd);
    MSG_WriteString(&cls.netchan.message, "new");
    Netchan_MessageToReliable(&cls.netchan); /* the host waits for it and nobody asks twice (#2997) */
}

/* On the host's client_connect. A rejoin skips the lobby: the host is already in the game and answers "new" with the
 * loading screen. Only a rejoin whose map is not here (another PC, a cleared user folder) downloads it first. */
void CL_RejoinSignon(void) {
    cl_rejoin_waiting = cl_rejoin.game[0] && !FS_FileExists(cl_rejoin.map) && FS_UserMapPathValid(cl_rejoin.map);
    if (!cl_rejoin_waiting) {
        CL_RejoinSendNew();
        return;
    }
    fprintf(stderr, "CL_Rejoin: %s is not here; downloading it from the host first\n", cl_rejoin.map);
    CL_MapTransferLobby(cl_rejoin.map);
}

/* The map download finished: a waiting rejoin now asks for the game. */
void CL_RejoinMapReady(void) {
    if (!cl_rejoin_waiting) return;
    cl_rejoin_waiting = false;
    CL_RejoinSendNew();
}

#ifdef BZ_TESTS
#include "shared/test.h"

/* The scanf widths must stop at each field's capacity; an oversize line must not write past it. */
TEST(client_rejoin, line_parse_is_bounded_and_rejects_bad_ids) {
    struct { clRejoin_t entry; char sentinel; } box;
    char line[1024], longname[300];

    memset(longname, 'n', sizeof(longname) - 1);
    longname[sizeof(longname) - 1] = '\0';
    snprintf(line, sizeof(line), "00112233aabbccdd\t0123456789abcdef\t192.168.1.20:27910\tAlice\tMaps\\Download\\FF.w3x\n");
    box.sentinel = 'S';
    T_ASSERT(CL_RejoinParseLine(line, &box.entry));
    T_STREQ(box.entry.game, "00112233aabbccdd"); T_STREQ(box.entry.token, "0123456789abcdef");
    T_STREQ(box.entry.host, "192.168.1.20:27910"); T_STREQ(box.entry.name, "Alice");
    T_STREQ(box.entry.map, "Maps\\Download\\FF.w3x");
    snprintf(line, sizeof(line), "00112233aabbccdd\t0123456789abcdef\th\t%.200s\t%s", longname, longname);
    T_ASSERT(!CL_RejoinParseLine(line, &box.entry)); /* a name longer than its field: refused, not run into the map */
    T_EQ(box.sentinel, 'S');
    snprintf(line, sizeof(line), "00112233aabbccdd\t0123456789abcdef\th\tn\t%s\n", longname);
    T_ASSERT(!CL_RejoinParseLine(line, &box.entry)); /* a map longer than PATHSTR: refused, not cut short */
    T_EQ(box.sentinel, 'S');
    T_ASSERT(!CL_RejoinParseLine("0011\t0123456789abcdef\th\tn\tm", &box.entry)); /* short game id */
    T_ASSERT(!CL_RejoinParseLine("00112233AABBCCDD\t0123456789abcdef\th\tn\tm", &box.entry)); /* not lowercase hex */
}

/* Tokens are kept per game, newest first, at most BZ_REJOIN_KEEP; storing a game again replaces its entry. */
TEST(client_rejoin, tokens_are_kept_per_game_in_the_user_folder) {
    PATHSTR old_home;
    clRejoin_t entry = { .host = "10.0.0.2:27910", .name = "Bob", .map = "Maps\\Download\\LTW.w3x" }, found;

    strlcpy(old_home, FS_HomePath(), sizeof(old_home));
    FS_SetHomeDirectory(Test_TempPath("rejoin-home"));
    FOR_LOOP(i, BZ_REJOIN_KEEP + 2) {
        snprintf(entry.game, sizeof(entry.game), "%016x", (unsigned)(i + 1));
        snprintf(entry.token, sizeof(entry.token), "%016x", (unsigned)(0x100 + i));
        CL_RejoinStore(&entry);
    }
    T_ASSERT(!CL_RejoinFind("0000000000000001", NULL)); /* the two oldest games fell off */
    T_ASSERT(!CL_RejoinFind("0000000000000002", NULL));
    T_ASSERT(CL_RejoinFind("0000000000000003", &found));
    T_STREQ(found.token, "0000000000000102"); T_STREQ(found.name, "Bob"); T_STREQ(found.map, "Maps\\Download\\LTW.w3x");
    strlcpy(entry.game, "0000000000000003", sizeof(entry.game));
    strlcpy(entry.token, "00000000000000ff", sizeof(entry.token));
    CL_RejoinStore(&entry);
    T_ASSERT(CL_RejoinFind("0000000000000003", &found));
    T_STREQ(found.token, "00000000000000ff");
    T_ASSERT(CL_RejoinFind("000000000000000a", NULL)); /* the newest stayed */
    T_ASSERT(!CL_RejoinFind("", NULL));
    FS_SetHomeDirectory(old_home);
}

/* svc_rejoin keeps the host's game id, the token and the name as the host knows it, with this connection's host and
 * the map, so a restarted game can find all of it. */
TEST(client_rejoin, svc_rejoin_is_kept_with_host_and_map) {
    struct client_static const old_cls = cls;
    PATHSTR old_home, old_world;
    uint8_t bytes[256];
    sizeBuf_t msg;
    clRejoin_t found;

    strlcpy(old_home, FS_HomePath(), sizeof(old_home));
    strlcpy(old_world, cl.configstrings[CS_WORLD], sizeof(old_world));
    FS_SetHomeDirectory(Test_TempPath("rejoin-parse-home"));
    strlcpy(cl.configstrings[CS_WORLD], "Maps\\Download\\FF.w3x", sizeof(cl.configstrings[CS_WORLD]));
    T_ASSERT(NET_StringToAdr("192.168.1.20:27910", PORT_SERVER, &cls.netchan.remote_address));
    SZ_Init(&msg, bytes, sizeof(bytes));
    MSG_WriteString(&msg, "0123456789abcdef");
    MSG_WriteString(&msg, "fedcba9876543210");
    MSG_WriteString(&msg, "Frank 'the tank'");
    CL_ParseRejoin(&msg);
    T_EQ(msg.readcount, msg.cursize);
    T_ASSERT(CL_RejoinFind("0123456789abcdef", &found));
    T_STREQ(found.token, "fedcba9876543210"); T_STREQ(found.name, "Frank 'the tank'");
    T_STREQ(found.host, "192.168.1.20:27910"); T_STREQ(found.map, "Maps\\Download\\FF.w3x");
    /* CL_ParseRejoin selected the game for the next connect too. Left selected, a later test's client_connect took the
     * rejoin path and downloaded FF.w3x instead of sending "new" (#1797, every TEST_ORDER=reverse run). */
    CL_RejoinSelect(NULL);
    strlcpy(cl.configstrings[CS_WORLD], old_world, sizeof(cl.configstrings[CS_WORLD]));
    FS_SetHomeDirectory(old_home);
    cls = old_cls;
}

/* The Internet list's game is the newest kept Internet one, even behind a newer LAN game. A failed rejoin forgets an
 * Internet game (its list asks only the newest one's host) but keeps a LAN one (its list asks every host). */
TEST(client_rejoin, a_failed_internet_rejoin_forgets_its_game_and_a_lan_one_keeps_it) {
    struct client_static const old_cls = cls;
    PATHSTR old_home;
    clRejoin_t online = { .game = "00000000000000a1", .token = "00000000000000a2", .host = "eos:0002eeeeeeeeeeeeeeeeeeeeeeeeeeee",
                          .name = "Ida", .map = "Maps\\Download\\A.w3x" };
    clRejoin_t lan = { .game = "00000000000000b1", .token = "00000000000000b2", .host = "10.0.0.2:27910", .name = "Ida",
                       .map = "Maps\\Download\\B.w3x" }, found;

    strlcpy(old_home, FS_HomePath(), sizeof(old_home));
    FS_SetHomeDirectory(Test_TempPath("rejoin-online-home"));
    T_ASSERT(!CL_RejoinOnline(&found));
    CL_RejoinStore(&online);
    CL_RejoinStore(&lan);
    T_ASSERT(CL_RejoinOnline(&found)); T_STREQ(found.game, online.game); T_STREQ(found.host, online.host);
    CL_RejoinSelect(&lan);
    T_ASSERT(NET_StringToAdr(lan.host, PORT_SERVER, &cls.netchan.remote_address));
    CL_RejoinFailed();
    T_ASSERT(CL_RejoinFind(lan.game, NULL));
    CL_RejoinSelect(&online);
    T_ASSERT(NET_StringToAdr(online.host, 0, &cls.netchan.remote_address));
    CL_RejoinFailed();
    T_ASSERT(!CL_RejoinFind(online.game, NULL)); T_ASSERT(!CL_RejoinOnline(&found));
    T_ASSERT(CL_RejoinFind(lan.game, NULL));
    CL_RejoinSelect(NULL);
    FS_SetHomeDirectory(old_home);
    cls = old_cls;
}

/* A rejoin repeats the stored name and carries game and token; an ordinary join sends only the current name. */
TEST(client_rejoin, connect_userinfo_carries_the_token_only_for_a_rejoin) {
    clRejoin_t entry = { .game = "00112233aabbccdd", .token = "0123456789abcdef", .name = "Carol" };
    char info[256];

    CL_RejoinSelect(&entry);
    CL_RejoinUserinfo("Renamed", info, sizeof(info));
    T_STREQ(info, "\\name\\Carol\\game\\00112233aabbccdd\\rejoin\\0123456789abcdef");
    CL_RejoinSelect(NULL);
    CL_RejoinUserinfo("Renamed", info, sizeof(info));
    T_STREQ(info, "\\name\\Renamed");
}

/* A running game joined without a token (the host lets people watch it, issue #557) asks to observe it under the
 * current name; with the map here it asks for the game at once, as a rejoin does. */
TEST(client_rejoin, a_game_joined_without_a_token_asks_to_observe) {
    clRejoin_t const watch = { .game = "00112233aabbccdd", .map = "Maps\\Watch.w3m" };
    char info[256];

    CL_RejoinSelect(&watch);
    CL_RejoinUserinfo("Caster", info, sizeof(info));
    T_STREQ(info, "\\name\\Caster\\game\\00112233aabbccdd\\observe\\1");
    CL_RejoinSelect(NULL);
}
#endif
