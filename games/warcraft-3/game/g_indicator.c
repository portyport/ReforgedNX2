#include "g_local.h"
#include "games/warcraft-3/common/selection_circle.h"

#define WC3_SMART_UNIT_INDICATOR_ALPHA 240 // 0..255; 1.29.2 overwrites the unit ring's alpha byte with 0xF0

_Static_assert(SELECT_RELATION_NEUTRAL == (int)WC3_RING_NEUTRAL && SELECT_RELATION_ENEMY == (int)WC3_RING_ENEMY,
               "the ring palette is indexed by selectionRelation_t");

/* Retail Smart-click acknowledgement uses the selection-circle palette. The
 * 1.29.2 widget indicator (Warcraft III.exe 0x60d5d0) colours a unit target by
 * the issuing player's relationship and forces its alpha to 0xF0; every other
 * widget (destructable or item) takes ColorNeutral unchanged, whoever owns it. */
color32_t G_SmartTargetIndicatorColor(uint32_t viewer, edict_t const *widget) {
    bool const unit = widget && (widget->svflags & SVF_MONSTER);
    selectionRelation_t relation = unit ? G_SelectionRelation(viewer, widget) : SELECT_RELATION_NEUTRAL;
    color32_t color;

    if ((uint32_t)relation >= WC3_RING_RELATIONS) relation = SELECT_RELATION_ENEMY;
    color = WC3_RingColor(&game.config.misc, (wc3RingRelation_t)relation);
    if (unit) color.a = WC3_SMART_UNIT_INDICATOR_ALPHA;
    return color;
}

/* Retail 1.29.2 also tints a Smart-targeted destructable's model (0x60cb10, reached only when the widget is neither
 * unit nor item). Items and units get the ring alone. Starting it in the same server frame as the ring's
 * TE_ENTITY_INDICATOR keeps the two in step. */
void G_AddTargetTint(edict_t const *widget, uint32_t player) {
    if (player >= MAX_PLAYERS || !G_IsDestructable(widget)) return;
    level.target_tints[player][level.target_tint_next[player]++ % WC3_TARGET_TINTS] =
        MAKE(targetTint_t, .entity = widget->s.number, .start = G_Time());
}

/* The model tint this recipient sees on a destructable while one of their Smart flashes on it is lit: retail sets
 * [TargetingColors] SelTargetColor with alpha 0xff on each lit phase and re-applies the destructable's own colour
 * between them (0x619d6e), which here is the normal tint snapshot. Server ticks sample the 300 ms phases exactly. */
bool G_TargetTintColor(edict_t const *client_ent, edict_t const *ent, color32_t *out) {
    uint32_t const player = client_ent && client_ent->client ? client_ent->client->ps.number : MAX_PLAYERS;
    if (player >= MAX_PLAYERS || !ent->inuse || !ent->s.number) return false;
    FOR_LOOP(i, WC3_TARGET_TINTS) {
        targetTint_t const *tint = &level.target_tints[player][i];
        uint32_t const age = G_Time() - tint->start;
        if (tint->entity != ent->s.number || age >= ENTITY_INDICATOR_LIFETIME ||
            age % ENTITY_INDICATOR_PERIOD >= ENTITY_INDICATOR_ON_TIME || !G_IsDestructable(ent)) continue;
        *out = WC3_MiscColor(&game.config.misc, "TargetingColors", "SelTargetColor", MAKE(color32_t, .r = 240, .g = 200, .b = 0));
        out->a = 255;
        return true;
    }
    return false;
}

/* Serialize one indicator to a target client's temporary-entity stream. */
static void G_SendWidgetIndicatorClient(gameClient_t *client, edict_t const *widget, color32_t color) {
    edict_t *clent;
    uint32_t packed;

    if (!client || !widget || !color.a || !client->connected || !gi.Write || !gi.unicast) return;
    clent = G_GetPlayerEntityByNumber(client->ps.number);
    if (!clent || !clent->client) return;

    packed = (uint32_t)color.r | ((uint32_t)color.g << 8) |
             ((uint32_t)color.b << 16) | ((uint32_t)color.a << 24);
    gi.Write(PF_BYTE, &(int32_t){ svc_temp_entity });
    gi.Write(PF_BYTE, &(int32_t){ TE_ENTITY_INDICATOR });
    gi.Write(PF_LONG, &(int32_t){ (int32_t)widget->s.number });
    gi.Write(PF_LONG, &(int32_t){ (int32_t)packed });
    gi.unicast(clent);
}

/* AddIndicator is local presentation, not simulation state. Keep its lifetime
 * on the client and send only the source widget/color for each recipient. */
void G_SendWidgetIndicator(edict_t *widget, color32_t color, player_t *local_player) {
    if (!widget || !color.a) return;
    if (local_player) {
        G_SendWidgetIndicatorClient(PLAYER_CLIENT(local_player), widget, color);
        return;
    }
    FOR_LOOP(i, game.max_clients)
        G_SendWidgetIndicatorClient(&game.clients[i], widget, color);
}
