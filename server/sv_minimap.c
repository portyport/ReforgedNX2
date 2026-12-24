#include "server.h"

/* Send one reliable transient attention marker without adding snapshot or save state. */
void SV_MinimapPing(edict_t *ent, vec2_t const *position, float duration, color32_t color, uint32_t flags) {
    client_t *client = NULL;

    if (!ent || !position || !isfinite(position->x) || !isfinite(position->y) || !isfinite(duration) ||
        duration <= 0.0f || duration > MINIMAP_PING_DURATION_MAX || flags > 0xff) {
        fprintf(stderr, "SV_MinimapPing: invalid duration=%.3f flags=0x%x\n", duration, (unsigned)flags);
        return;
    }
    client = SV_ClientForEntityRecipient(ent);
    if (!client) {
        fprintf(stderr, "SV_MinimapPing: no recipient for player=%u\n", (unsigned)ent->s.player);
        return;
    }

    FOR_SEAT_CLIENTS(client->edict, cl) { /* each connection of a shared seat sees its player's pings */
        sizeBuf_t *msg = SV_ClientMessage(cl, 1 + 3 * sizeof(float) + 5); /* a delayed observer's comes late (sv_delay.c) */
        MSG_WriteByte(msg, svc_minimap_ping);
        MSG_WriteFloat(msg, position->x);
        MSG_WriteFloat(msg, position->y);
        MSG_WriteFloat(msg, duration);
        MSG_WriteByte(msg, color.r);
        MSG_WriteByte(msg, color.g);
        MSG_WriteByte(msg, color.b);
        MSG_WriteByte(msg, color.a);
        MSG_WriteByte(msg, (int)flags);
        Netchan_Transmit(NS_SERVER, &cl->netchan);
    }
}
