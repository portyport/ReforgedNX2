/*
 * g_effect_sight.c - which players see a special effect (#2138, docs/architecture/fog-leaks.md).
 *
 * An effect from G_SpawnModelEffect has no owner, but its edict keeps G_Spawn's player 0, and the snapshot's
 * ownership shortcut (G_FowPlayerCanSeeEntity: an entity of a player whose sight you share is always seen) sent
 * Player 0, and every player Player 0 shares vision with, every effect on the map: spell art in fog, buff art on
 * enemies in fog. Art attached to a unit is drawn on that unit, so it is seen exactly when the unit is; it showed
 * wherever its cell was seen, which marked an invisible enemy's spot with its buff art.
 *
 * The same point rule decides who hears a sound at a point (game_export.CanSeePoint, server/sv_ents.c, #2203), and
 * with the snapshot's own rule who is sent a lightning beam (#2204).
 */
#include "world/effect_sight.h"
#include "g_minimap_markers.h"
#include "units/effect_draw.h"
#include "units/stock.h"

bool G_SnapshotCanSeePoint(uint32_t player, vec3_t const *point) {
    gameClient_t const *client = player < MAX_PLAYERS ? G_GetPlayerClientByNumber(player) : NULL;
    vec2_t const at = { point->x, point->y };
    if (player >= MAX_PLAYERS) return true;
    return (client && (client->chat_cheats & CHAT_CHEAT_SEE_ALL)) || G_FowPointIsVisible(player, &at);
}

/* One end of a beam: its attached unit as the snapshot sees it, or its point. */
static bool G_LightningEndSeen(uint32_t player, edict_t const *ent, vec3_t const *point) {
    return ent ? G_SnapshotCanSeeEntity(player, ent) : G_SnapshotCanSeePoint(player, point);
}

/* Fix (#2204): every beam went to every client with both ends, re-aimed each frame at units in fog. A beam neither end
 * of which the player sees is left out; one with an end in sight is sent whole, as 1.29.2's partial case is not
 * measured. */
bool G_LightningInDatagram(uint32_t player, gLightning_t const *beam) {
    return G_LightningEndSeen(player, beam->source_entity, &beam->state.source) ||
           G_LightningEndSeen(player, beam->target_entity, &beam->state.target);
}

bool G_EffectInSnapshot(uint32_t player, edict_t const *effect) {
    if (effect->status_effect_code == WC3_EFFECT_SHOP_PATRON_ARROW && !G_ShopArrowInView(player, effect)) return false;
    /* A unit that a script, a mine or a Zeppelin hides takes its art along, and so does one that is gone: the hidden
     * unit's own player still had the art, which stood on the ground alone. 1.29.2 shows none (#3133,
     * input-effect-points.j, stage s5). */
    if (effect->movetype == MOVETYPE_LINK) {
        edict_t const *wearer = G_EffectWearer(effect);
        return !S_UnitIsHiddenFromPlayer(wearer, player) && G_SnapshotCanSeeEntity(player, wearer);
    }
    /* A coin of a kill bounty is its recipient's, as the bounty text is (m_unit.c, hud_resource_text.c). */
    if (player >= MAX_PLAYERS || (effect->svflags & SVF_OWNER_ONLY))
        return G_FowPlayerCanSeeEntity(player, effect);
    /* Art on the ground shows where its cell is seen, or everywhere under iseedeadpeople, as units do: what every
     * player but Player 0 got before. */
    return G_SnapshotCanSeePoint(player, &MAKE(vec3_t, effect->s.origin2.x, effect->s.origin2.y, 0));
}
