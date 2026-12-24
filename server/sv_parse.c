#include "server.h"

void SV_ParseCameraPosition(sizeBuf_t *msg, client_t *client) {
    edict_t *clent = client->edict;
    float x = MSG_ReadFloat(msg);
    float y = MSG_ReadFloat(msg);
    /* A map restart can leave the previous world's camera packet queued before
     * the replacement client completes `begin`; consume it without addressing
     * the new world's still-unassigned player edict. */
    if (client->state != cs_spawned || !clent) return;
    SV_ClientView(client, CLIENT_VIEW_ENTER); /* a pan moves this machine's camera only */
    ge->ClientInput(clent, &(inputCmd_t){ .action = BZ_INPUT_FOCUS, .focus = {x, y} });
    SV_ClientView(client, CLIENT_VIEW_EXIT);
}

/* A text of the player's own its client sends before begin (CL_GameUserText): the game reads it for the player. One
 * that claims more than the packet holds or BZ_USER_TEXT_MAX ends the message, as a truncated input does. */
static bool SV_ParseUserText(sizeBuf_t *msg, client_t *client) {
    int32_t const size = MSG_ReadLong(msg);
    char *text;
    if (size < 0 || size > BZ_USER_TEXT_MAX || (uint32_t)size > msg->cursize - msg->readcount) {
        fprintf(stderr, "SV_ParseUserText: client %ld sent %d bytes; %u left in the message\n", (long)(client - svs.clients),
                size, (unsigned)(msg->cursize - msg->readcount));
        return false;
    }
    if (!client->edict) {
        fprintf(stderr, "SV_ParseUserText: client %ld has no player yet; %d bytes dropped\n", (long)(client - svs.clients), size);
        msg->readcount += size;
        return true;
    }
    if (!(text = MemAlloc(size + 1))) return false;
    MSG_Read(msg, text, (uint32_t)size);
    text[size] = '\0';
    ge->ClientUserText(client->edict, text);
    MemFree(text);
    return true;
}

void SV_ParseClientMessage(sizeBuf_t *msg, client_t *client) {
    uint8_t pack_id = 0;
    while (MSG_Read(msg, &pack_id, 1)) {
        switch (pack_id) {
            case clc_input: {
                inputCmd_t cmd;
                if (!MSG_ReadInput(msg, &cmd)) {
                    fprintf(stderr, "SV_ParseClientMessage: invalid controller input\n");
                    msg->readcount = msg->cursize;
                    return;
                }
                /* Camera preferences precede `begin` on the same ordered
                 * message so the game can apply them before map scripts.
                 * No gameplay input is accepted until the client is spawned. */
                if (client->edict && client->state == cs_spawned) {
                    SV_ClientView(client, CLIENT_VIEW_ENTER);
                    ge->ClientInput(client->edict, &cmd);
                    SV_ClientView(client, CLIENT_VIEW_EXIT);
                } else if (client->edict && client->state == cs_connected && cmd.action == BZ_INPUT_CAMERA_PREFERENCE) {
                    ge->ClientInput(client->edict, &cmd);
                }
                break;
            }
            case clc_camera_position:
                SV_ParseCameraPosition(msg, client);
                break;;
            case clc_stringcmd:
                SV_ExecuteUserCommand(msg, client);
                break;
            case clc_user_text:
                if (SV_ParseUserText(msg, client)) break;
                msg->readcount = msg->cursize;
                return;
                
            // Phase 8: Unit UI data requests
            case clc_request_unit_ui:
                SV_HandleUnitUIRequest(client, msg);
                break;
                
            default:
                fprintf(stderr, "Unknown message %d\n", pack_id);
                return;
        }
    }
}
