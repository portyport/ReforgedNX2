/*
 * hud_deny_text.c — Deny Indicator (Options, Interface; issue #566, after Reforged 2.0's): a unit that the damage of its
 * owner or an ally kills gets a floating "Denied" over it (docs/games/warcraft-3/deny-indicator.md).
 *
 * The game tells every player who sees the dying unit, as it does a miss; the text carries UI_TEXT_OPTION with
 * cl_deny_indicator, on until the player turns it off, and a client with it off draws nothing. Reforged's own marker is
 * not measured: the look is this project's (the game-design skill), and a map may restyle it with DenyText* keys in its
 * UI\MiscData.txt. 1.29.2 has no deny marker.
 */
#include "g_local.h"
#include "skills/s_skills.h"
#include "units/effect_draw.h"

#define DENY_TEXT "\x10" "cl_deny_indicator" "\x10" "Denied" // UI_TEXT_OPTION, the viewer's cvar, the word shown
#define DENY_TEXT_HEIGHT 0.024f   // WC3 UI units; the gold text's size, readable beside a bounty
#define DENY_TEXT_LIFETIME 1.5f   // seconds; a confirmation, shorter than a critical strike's 5
#define DENY_TEXT_FADE_START 0.75f // seconds; fades over its second half
#define DENY_TEXT_RISE 0.03f      // share of the viewport height per second; the bounty text's stock rise

/* Damage takes the victim's last hit point (attack_hit_reacts). It is a deny when the victim is on the killer's side, as
 * the `friend` of a target list means it: every player is passive to a critter too, and it stood here as denied. A unit
 * that kills itself, one without a killer and one that comes back are none. Asked at every death with a killer before,
 * it also marked what a spell gives up: Dark Ritual's Skeletons, an unsummoned building, the wolves of a Feral Spirit
 * cast again. A cutscene hides the interface, and what its script lets units do to each other is no news to a viewer. */
void G_DenyEvent(edict_t const *victim, edict_t const *killer) {
    miscText_t const tag = {
        .name = "Deny",
        .text = DENY_TEXT,
        .origin = G_UnitDrawPlace(victim),
        .fallback_color = MAKE(color32_t, 230, 230, 255, 255), /* cool white: not gold's yellow nor damage's red */
        .fallback_lifetime = DENY_TEXT_LIFETIME,
        .fallback_fade_start = DENY_TEXT_FADE_START,
        .fallback_height = DENY_TEXT_HEIGHT,
        .fallback_velocity = { 0.0f, DENY_TEXT_RISE },
    };
    edict_t *viewers[MAX_CLIENTS];
    uint32_t told = 0;

    if (!killer || killer == victim || !S_SharesSpells(killer, victim) || S_UnitWillReincarnate(victim)) return;
    FOR_LOOP(i, G_UnitTextViewers(victim, viewers))
        if (viewers[i]->client->ps.client_ui_state == CLIENT_UI_GAME) viewers[told++] = viewers[i];
    G_MiscFloatingText(&tag, viewers, told);
}
