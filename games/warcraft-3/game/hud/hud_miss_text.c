#include "../g_local.h"
#include "units/effect_draw.h"

#define MISS_TEXT_HEIGHT 0.024f // WC3 UI units; the data has no MissTextHeight, so the gold text's size; font size

/* A combat text about `unit` that rises from `origin`, in the style of the "<name>Text*" keys of UI\MiscData.txt. A
 * data set without them shows nothing, and no stock value stands in. */
static void combat_text(edict_t const *unit, vec3_t origin, cstring_t name, cstring_t text) {
    static cstring_t const keys[] = { "Color", "Velocity", "Lifetime", "FadeStart" };
    char key[48];
    miscText_t const tag = {
        .name = name,
        .text = text,
        .origin = origin,
        .fallback_height = MISS_TEXT_HEIGHT,
    };
    edict_t *viewers[MAX_CLIENTS];

    if (!name || !text || !*text) return;
    FOR_LOOP(i, sizeof(keys) / sizeof(*keys)) {
        snprintf(key, sizeof(key), "%sText%s", name, keys[i]);
        if (!Stb_IniCacheFind(&game.config.misc, "Misc", key)) return;
    }
    G_MiscFloatingText(&tag, viewers, G_UnitTextViewers(unit, viewers));
}

/* Retail combat floating text (CriticalStrike, ShadowStrike, ManaBurn), from where the unit is drawn. Bash has BashText*
 * keys too, but 1.29.2 showed no text over a Mountain King's bashes (measured, issue #591): none is sent. */
void G_CombatFloatingText(edict_t const *unit, cstring_t name, cstring_t text) {
    if (unit) combat_text(unit, G_UnitDrawPlace(unit), name, text);
}

/* Every connected player who sees `unit` (fog, invisibility), into `viewers` (MAX_CLIENTS long): the audience of a
 * text over it, so a player who cannot see the unit is not told where it stands. Returns how many. */
uint32_t G_UnitTextViewers(edict_t const *unit, edict_t **viewers) {
    uint32_t count = 0;
    FOR_LOOP(i, MIN((uint32_t)game.max_clients, (uint32_t)MAX_CLIENTS)) {
        gameClient_t *client = &game.clients[i];
        edict_t *ent = client->connected ? G_GetPlayerEntityByNumber(client->ps.number) : NULL;
        if (!ent || ent->client != client || !G_FowPlayerCanSeeEntity(client->ps.number, unit)) continue;
        viewers[count++] = ent;
    }
    return count;
}

/* Retail's floating "miss" over a unit whose attack just missed (the hit resolver in skills/s_attack.c calls this for
 * Evasion, Drunken Brawler, Drunken Haze, Curse and the high-ground miss). The word is GlobalStrings.fdf's MISS and
 * the color, velocity, lifetime and fade are UI\MiscData.txt's "missile 'miss' text tag data". That the text is over the
 * attacker, and that every player who sees the attacker sees it, is established behavior, not data: a player who cannot
 * see the unit is not told where it stands. 1.29.2 puts it on the attacker's position itself, where every other text
 * is on the place his model is drawn at (input-gain-place.j's s7, #2139). */
void G_AttackMissEvent(edict_t const *attacker) {
    if (attacker) combat_text(attacker, attacker->s.origin, "Miss", UI_GetString("MISS"));
}
