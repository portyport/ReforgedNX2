/* cl_user_text.c — a text of the player's own the game reads for it, sent before begin (clc_user_text). The game
 * names it through CL_GameUserText (Warcraft III: the player's CustomKeys.txt, which 1.29.2 read on each machine and
 * the host's game now needs for a guest's card, issue #724). */
#include "client.h"

_Static_assert(BZ_USER_TEXT_MAX + 4096 <= NETCHAN_RELIABLE_MAX, "a begin with the largest text fits one reliable message");

/* Before begin, beside the camera preference: the server hands the text to the game (ClientUserText). Too large a
 * text is logged and not sent: the game then keeps the data's keys for this player. */
void CL_SendUserText(void) {
    uint32_t size = 0;
    char *text = CL_GameUserText(&size);
    if (!text) return;
    if (size > BZ_USER_TEXT_MAX) fprintf(stderr, "CL_SendUserText: %u bytes, over %u; not sent\n", size, BZ_USER_TEXT_MAX);
    else {
        MSG_WriteByte(&cls.netchan.message, clc_user_text);
        MSG_WriteLong(&cls.netchan.message, (int)size);
        MSG_Write(&cls.netchan.message, text, size);
    }
    free(text);
}

#ifdef BZ_TESTS
#include "test.h"

/* Custom Keyboard Shortcuts on: the home file goes before begin, whole; off: nothing. */
TEST(client_user_text, the_players_custom_keys_go_before_begin) {
    static char const file[] = "[hpea]\r\nHotkey=Z\r\nTip=\"Train, now\"\r\n";
    static uint8_t data[256];
    sizeBuf_t const kept = cls.netchan.message;
    char saved[16];
    PATHSTR dir, path;
    FILE *f;
    sizeBuf_t msg;
    strlcpy(saved, Cvar_String("cl_custom_keys", "0"), sizeof(saved));
    FS_UserPath("CustomKeyBindings", dir, sizeof(dir));
    T_ASSERT(FS_CreateDirectoryPath(dir));
    FS_UserPath("CustomKeyBindings/CustomKeys.txt", path, sizeof(path));
    T_NOT_NULL(f = fopen(path, "wb"));
    T_ASSERT(f && fwrite(file, 1, sizeof(file) - 1, f) == sizeof(file) - 1);
    if (f) fclose(f);
    Cvar_Set("cl_custom_keys", "1");
    SZ_Init(&cls.netchan.message, data, sizeof(data));
    CL_SendUserText();
    msg = cls.netchan.message, msg.readcount = 0;
    T_EQ(MSG_ReadByte(&msg), clc_user_text);
    T_EQ(MSG_ReadLong(&msg), (int)sizeof(file) - 1);
    T_ASSERT(msg.cursize - msg.readcount == sizeof(file) - 1 && !memcmp(msg.data + msg.readcount, file, sizeof(file) - 1));
    Cvar_Set("cl_custom_keys", "0");
    SZ_Clear(&cls.netchan.message);
    CL_SendUserText();
    T_EQ(cls.netchan.message.cursize, 0u);
    Cvar_Set("cl_custom_keys", saved);
    cls.netchan.message = kept;
    T_EQ(remove(path), 0);
}
#endif
