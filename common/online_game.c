/* The public attributes of an Internet game's lobby, SDK-free so both the EOS adapter (common/online_eos.c) and
 * the tests without the SDK (tests/test_online_game.c) use one table. */
#include "common.h"
#include "online.h"
#include <stddef.h>

#define ONLINE_TEXT(key, field, required) \
    { key, BZ_FIELD_CHAR_ARRAY, offsetof(onlineGame_t, field), sizeof(((onlineGame_t *)0)->field), required }
#define ONLINE_U32(key, field, required) \
    { key, BZ_FIELD_U32, offsetof(onlineGame_t, field), sizeof(uint32_t), required }

/* The first six rows are what every copy since internet play began publishes and requires; later rows are
 * optional, so a lobby from an older copy still lists (with its host and age unknown). */
onlineAttribute_t const online_attributes[] = {
    ONLINE_TEXT("name", hostname, true),
    ONLINE_TEXT("map", mapname, true),
    ONLINE_U32("crc", crc, true),
    ONLINE_U32("speed", speed, true),
    ONLINE_U32("slots", slots, true),
    ONLINE_U32("players", players, true),
    ONLINE_TEXT("host", host, false),
    ONLINE_U32("created", created, false),
    ONLINE_TEXT("game", game, false),
    ONLINE_U32("observe", observe, false),
    { NULL },
};

/* Store one attribute the service returned: text for a string, value for an integer. A value of the wrong type,
 * out of range or too long for its field is refused, never cut; control characters a remote host sent become
 * spaces, so a name cannot break the browser's tab-separated columns or its lines. */
bool Online_SetAttribute(onlineGame_t *game, onlineAttribute_t const *attribute, cstring_t text, int64_t value) {
    uint8_t *field = (uint8_t *)game + attribute->offset;
    if (attribute->type == BZ_FIELD_U32) {
        if (text || value < 0 || value > UINT32_MAX) return false;
        *(uint32_t *)field = (uint32_t)value;
        return true;
    }
    if (!text || strlen(text) >= attribute->size) return false;
    for (char *out = memcpy(field, text, strlen(text) + 1); *out; out++)
        if ((unsigned char)*out < ' ') *out = ' ';
    return true;
}

onlineAdmission_t Online_Admission(onlineGame_t const *hosted, bool closed) {
    if (!closed) return (onlineAdmission_t){ .advertised = true, .members = hosted->maxPlayers };
    return (onlineAdmission_t){ .advertised = hosted->observe && hosted->game[0], .members = ONLINE_MAX_MEMBERS };
}
