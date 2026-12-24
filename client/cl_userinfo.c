/* cl_userinfo.c — the player's own preferences the game is told (CVAR_USERINFO, as Quake 2's userinfo cvars): each goes
 * to the server as "userinfo <name> <value>" before begin and again whenever it changes in a game, so what the game
 * authors can follow a choice of the player's own (Warcraft III: the elapsed-game timer, cl_game_timer, issue #564).
 * The client names none of them: the flag on the cvar decides what is sent, the game what each means. */
#include "client.h"

#define CL_USERINFO_MAX 16 // cvars; CVAR_USERINFO preferences whose last sent value is kept (eight are registered)

static struct {
    char name[64], value[64];
} cl_userinfo[CL_USERINFO_MAX]; /* each preference's value as last sent */
static uint32_t cl_userinfo_count;

/* One cvar: its line goes out when it has the flag and its value is not the one last sent. Runs under cvar_lock. */
static void CL_UserinfoVisit(cstring_t name, void *unused) {
    static bool full_said;
    cstring_t value;
    uint32_t i = 0;

    (void)unused;
    if (!(Cvar_Flags(name) & CVAR_USERINFO)) return;
    value = Cvar_String(name, "");
    while (i < cl_userinfo_count && strcmp(cl_userinfo[i].name, name)) i++;
    if (i == CL_USERINFO_MAX || strlen(name) >= sizeof(cl_userinfo[i].name)) {
        if (!full_said) fprintf(stderr, "CL_SendUserinfo: %s is not sent; raise CL_USERINFO_MAX\n", name);
        full_said = true;
        return;
    }
    if (i < cl_userinfo_count && !strcmp(cl_userinfo[i].value, value)) return;
    if (i == cl_userinfo_count) strlcpy(cl_userinfo[cl_userinfo_count++].name, name, sizeof(cl_userinfo[i].name));
    strlcpy(cl_userinfo[i].value, value, sizeof(cl_userinfo[i].value));
    MSG_WriteByte(&cls.netchan.message, clc_stringcmd);
    SZ_Printf(&cls.netchan.message, "userinfo %s \"%s\"", name, cl_userinfo[i].value);
}

/* Before begin every preference goes, since a new map, a loaded game or another server knows none; in a game, each
 * frame, only one that changed (the Options rows edit them live). A change goes on the reliable stream, as begin's
 * message does as a whole (CL_SendBegin): it is not told again, and lost it left the server with the old choice. */
void CL_SendUserinfo(bool begin) {
    uint32_t const size = cls.netchan.message.cursize;
    if (begin) cl_userinfo_count = 0;
    else if (cls.state != ca_active) return;
    Cvar_ForEachVariable(CL_UserinfoVisit, NULL);
    if (!begin && cls.netchan.message.cursize > size) Netchan_MessageToReliable(&cls.netchan);
}

#ifdef BZ_TESTS
#include "test.h"

/* The line for cl_game_timer in msg, from its start; NULL when none went. */
static char const *cl_userinfo_line(sizeBuf_t const *msg) {
    FOR_LOOP(i, msg->cursize) {
        if (msg->data[i] != clc_stringcmd) continue;
        if (!strncmp((char const *)msg->data + i + 1, "userinfo cl_game_timer ", 23)) return (char const *)msg->data + i + 1;
    }
    return NULL;
}

/* Begin sends the preference whatever its value; in a game only a change goes, once, and nothing while not active. */
TEST(client_userinfo, preferences_go_before_begin_and_on_change) {
    static uint8_t data[512];
    sizeBuf_t const kept = cls.netchan.message;
    connstate_t const state = cls.state;
    char saved[16];

    T_ASSERT(Cvar_Flags("cl_game_timer") & CVAR_USERINFO);
    T_ASSERT(Cvar_Flags("cl_quick_cast") & CVAR_USERINFO); /* the game's default for spells without their own (#2136) */
    strlcpy(saved, Cvar_String("cl_game_timer", "0"), sizeof(saved));
    Cvar_Set("cl_game_timer", "0");
    SZ_Init(&cls.netchan.message, data, sizeof(data));
    CL_SendUserinfo(true);
    T_STREQ(cl_userinfo_line(&cls.netchan.message), "userinfo cl_game_timer \"0\"");
    SZ_Clear(&cls.netchan.message);
    cls.state = ca_active;
    CL_SendUserinfo(false);
    T_NULL(cl_userinfo_line(&cls.netchan.message));
    Cvar_Set("cl_game_timer", "1");
    CL_SendUserinfo(false);
    T_STREQ(cl_userinfo_line(&cls.netchan.message), "userinfo cl_game_timer \"1\"");
    SZ_Clear(&cls.netchan.message);
    CL_SendUserinfo(false);
    T_NULL(cl_userinfo_line(&cls.netchan.message));
    cls.state = ca_connected;
    Cvar_Set("cl_game_timer", "0");
    CL_SendUserinfo(false);
    T_EQ(cls.netchan.message.cursize, 0u);
    Cvar_Set("cl_game_timer", saved);
    cls.netchan.message = kept, cls.state = state;
}

static void cl_userinfo_count_flag(cstring_t name, void *count) { *(uint32_t *)count += (Cvar_Flags(name) & CVAR_USERINFO) != 0; }

/* Every preference is kept, with room for more: one past the table never reached the game. */
TEST(client_userinfo, no_preference_is_left_out) {
    static uint8_t data[2048];
    sizeBuf_t const kept = cls.netchan.message;
    uint32_t flagged = 0;

    Cvar_ForEachVariable(cl_userinfo_count_flag, &flagged);
    SZ_Init(&cls.netchan.message, data, sizeof(data));
    CL_SendUserinfo(true);
    T_ASSERT(flagged && flagged < CL_USERINFO_MAX);
    T_EQ(cl_userinfo_count, flagged);
    cls.netchan.message = kept;
}

/* Over UDP a change is resent until the server has it: it counts as sent, so in a packet that got lost the player's choice
 * was gone for the rest of the game. A frame without a change moves nothing to the reliable stream: what else it sends,
 * such as the pointer's place, goes out once. */
TEST(client_userinfo, a_change_in_a_game_survives_a_lost_packet) {
    static uint8_t data[512], stream[512];
    sizeBuf_t const kept = cls.netchan.message, kept_stream = cls.netchan.reliable;
    netadr_t const address = cls.netchan.remote_address;
    connstate_t const state = cls.state;
    char saved[16];

    strlcpy(saved, Cvar_String("cl_game_timer", "0"), sizeof(saved));
    Cvar_Set("cl_game_timer", "0");
    SZ_Init(&cls.netchan.message, data, sizeof(data)), SZ_Init(&cls.netchan.reliable, stream, sizeof(stream));
    cls.netchan.remote_address.type = NA_IP;
    CL_SendUserinfo(true);
    T_EQ(cls.netchan.reliable.cursize, 0u); /* CL_SendBegin moves the whole of its message */
    SZ_Clear(&cls.netchan.message);
    cls.state = ca_active;
    MSG_WriteByte(&cls.netchan.message, clc_input);
    CL_SendUserinfo(false);
    T_EQ(cls.netchan.message.cursize, 1u); T_EQ(cls.netchan.reliable.cursize, 0u);
    Cvar_Set("cl_game_timer", "1");
    CL_SendUserinfo(false);
    T_STREQ(cl_userinfo_line(&cls.netchan.reliable), "userinfo cl_game_timer \"1\"");
    T_NULL(cl_userinfo_line(&cls.netchan.message));
    SZ_Clear(&cls.netchan.reliable);
    CL_SendUserinfo(false);
    T_EQ(cls.netchan.reliable.cursize, 0u);
    Cvar_Set("cl_game_timer", saved);
    cls.netchan.message = kept, cls.netchan.reliable = kept_stream, cls.netchan.remote_address = address, cls.state = state;
}
#endif
