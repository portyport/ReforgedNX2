/*
 * script_selection.c -- the selection events, and what SelectUnit and ClearSelection select (#3200).
 *
 * A selection belongs to one machine, and its player's selection events follow every change to it, a script's too.
 * 1.29.2 raised selected, selected, deselected, selected, deselected after a script that ran SelectUnit(u, true) twice,
 * SelectUnit(u, false), SelectUnit(u, true) and ClearSelection() (tools/parity/probes/silent-events.j):
 * SelectUnit raises its event for a unit selected already, as a click on it does. Only a player with a machine selects,
 * so a slot nobody plays raises nothing. See docs/games/warcraft-3/selection-and-control.md#jass-selection-events.
 */
#include "player/script_selection.h"
#include "skills/s_skills.h"

/* A player-unit selection event belongs to the player who selected, not to the unit's owner: hero-pick maps register
 * Player(0)'s selection trigger and click heroes that a neutral slot owns. The unit-scoped event keeps the owner. */
void G_PublishSelectionEvent(gameClient_t *client, edict_t *ent, bool selected) {
    gameEvent_t *evt = G_PublishEvent(ent, selected ? EVENT_PLAYER_UNIT_SELECTED : EVENT_PLAYER_UNIT_DESELECTED);
    if (WC3_TUTORIAL_DEBUG_ENABLED())
        fprintf(stderr, "WC3_QUEST_SELECT publish event=%s player=%u unit=%u id=%.4s\n",
                selected ? "SELECTED" : "DESELECTED", (unsigned)client->ps.number, (unsigned)ent->s.number,
                (cstring_t)&ent->class_id);
    if (evt) evt->player = client->ps.number + 1;
    G_PublishEvent(ent, selected ? EVENT_UNIT_SELECTED : EVENT_UNIT_DESELECTED);
}

/* The selection bits a script changes: its player's views in a player's context, every one in the shared context. */
static uint32_t script_selection_mask(player_t const *player) {
    return player ? G_PlayerSelectionMask(PLAYER_NUM(player)) : UINT32_MAX;
}

/* The clients whose selection a script changes; the machines that run it, so only connected ones. */
static bool script_selection_client(gameClient_t const *client, uint32_t mask) {
    return client->connected && (G_ClientSelectionMask(client) & mask);
}

/* No-op calls (deselecting a wave unit not in the player's selection) must not set selection_dirty: its resend
 * closed open Build and Hero Skills submenus and placement mode (#2789). Only dirty changed clients. */
static void script_selection_changed(uint32_t changed) {
    if (!changed) return;
    FOR_LOOP(i, game.max_clients)
        if (G_ClientSelectionMask(&game.clients[i]) & changed) game.clients[i].selection_dirty = true;
}

/* ShowUnit(unit, false): 1.29.2's hidden unit is out of every selection as the call returns, with no event known.
 * Fix (#3351): it waited for the frame's view pass, so IsUnitSelected still answered true in the same script. */
void G_ScriptDropHidden(edict_t *unit) {
    script_selection_changed(unit->selected);
    unit->selected = 0;
}

/* #3342: 1.29.2's SelectUnit of a Blademaster that Mirror Image hides raised the event and selected nothing, then or
 * once it had landed (input-mirror-select.j). Fix (#3351): one hidden by ShowUnit raised none either; ours selected
 * it for the rest of the frame. */
void G_ScriptSelectUnit(player_t const *player, edict_t *unit, bool selected) {
    uint32_t const mask = script_selection_mask(player), old = unit->selected;
    bool const hidden = selected && S_MirrorImageHides(unit);
    bool was[MAX_CLIENTS] = { false };
    if (selected && !hidden && G_UnitHasFlag(unit, UNIT_FLAG_SCRIPT_HIDDEN)) return;
    FOR_LOOP(i, MIN(game.max_clients, MAX_CLIENTS)) was[i] = G_IsEntitySelected(&game.clients[i], unit);
    if (!hidden) unit->selected = selected ? unit->selected | mask : unit->selected & ~mask;
    script_selection_changed(old ^ unit->selected);
    FOR_LOOP(i, MIN(game.max_clients, MAX_CLIENTS)) {
        gameClient_t *const client = &game.clients[i];
        if (!script_selection_client(client, mask)) continue;
        bool const now = hidden || G_IsEntitySelected(client, unit);
        if (selected ? now : was[i] && !now) G_PublishSelectionEvent(client, unit, selected);
    }
}

void G_ScriptClearSelection(player_t const *player) {
    uint32_t const mask = script_selection_mask(player);
    uint32_t changed = 0;
    FOR_LOOP(n, globals.num_edicts) {
        edict_t *const ent = &g_edicts[n];
        if (!(ent->selected & mask)) continue;
        FOR_LOOP(i, MIN(game.max_clients, MAX_CLIENTS)) {
            gameClient_t *const client = &game.clients[i];
            if (script_selection_client(client, mask) && G_IsEntitySelected(client, ent))
                G_PublishSelectionEvent(client, ent, false);
        }
        changed |= ent->selected & mask;
        ent->selected &= ~mask;
    }
    script_selection_changed(changed);
}
