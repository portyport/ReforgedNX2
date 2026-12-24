#include "g_local.h"
#include "world/unit_tint.h"

/* Clamp a Warcraft playercolor to the payload width reserved by entityState_t. */
static uint32_t G_ClampTeamColor(uint32_t color) {
    uint32_t const max_color = (EFX_TEAM_COLOR_MASK >> EFX_TEAM_COLOR_SHIFT) - 1u;
    return MIN(color, max_color);
}

/* Resolve a player's configured color while retaining the slot default for unconfigured players. */
uint32_t G_PlayerTeamColor(uint32_t player) {
    gameClient_t *client = G_GetPlayerClientByNumber(player);
    if (client && client->ps.number == player) return G_ClampTeamColor(client->ps.color);
    return G_ClampTeamColor(player);
}

/* Ally Color Mode's colours are MiscData's (ColorIndexPlayer, ColorIndexAlly, ColorIndexEnemy, ColorIndexCreep);
 * nothing replaces a missing one, so the caller keeps the player colour and the gap is logged. */
bool G_TeamColorFilter(cstring_t key, uint32_t *index) {
    cstring_t const text = Stb_IniCacheFind(&game.config.misc, "TeamColorFilter", key);
    if (!text || !*text) {
        fprintf(stderr, "WC3 team color: missing TeamColorFilter.%s\n", key);
        return false;
    }
    *index = (uint32_t)strtoul(text, NULL, 10);
    return true;
}

/* The colour `viewer` sees `owner`'s `color` in: unchanged, or with Ally Color Mode in the world (mode 2) the filter's
 * colour for the viewer itself, an owner it is passive toward (whatever the owner's alliance back), an enemy or Neutral
 * Hostile, as 1.29.2 drew a chat line's name, units and buildings (measured, #785). The minimap-only mode keeps player
 * colours, as measured; so do an observer, with no allies or enemies, and Neutral Passive (measured); Neutral Victim
 * and Extra were not measured and keep theirs. */
uint32_t G_ViewedTeamColor(gameClient_t const *viewer, uint32_t owner, uint32_t color) {
    if (viewer->ps.stats[WC3_PLAYERSTAT_MINIMAP_ALLY_COLOR] != WC3_MINIMAP_ALLY_COLOR_WORLD ||
        viewer->ps.stats[PLAYERSTATE_OBSERVER] || owner >= PLAYER_NEUTRAL_VICTIM) return color;
    G_TeamColorFilter(owner == viewer->ps.number ? "ColorIndexPlayer" : owner == PLAYER_NEUTRAL_AGGRESSIVE
        ? "ColorIndexCreep" : G_PlayerTreatsPlayerAsAlly(viewer->ps.number, owner) ? "ColorIndexAlly"
        : "ColorIndexEnemy", &color);
    return color;
}

/* Return whether authored unit data owns the resolved color instead of the player slot. */
static bool G_UnitTeamColorIsAuthored(edict_t const *unit) {
    UnitUI_t const *ui = unit ? unit->data.UnitUI : NULL;
    return ui && W3_UnitColorAuthored(ui->teamColor, ui->customTeamColor);
}

/* Resolve the presentation color from an entity payload, authored data, or its owner. */
uint32_t G_GetUnitTeamColor(edict_t const *unit) {
    uint32_t encoded;

    if (!unit) return 0;
    encoded = (unit->s.effect_flags & EFX_TEAM_COLOR_MASK) >> EFX_TEAM_COLOR_SHIFT;
    if (encoded) return encoded - 1u;
    /* Retail rows omit utco for ordinary units; the SLK decoder represents
     * that missing integer as zero, which is also PLAYER_COLOR_RED.  Only
     * customTeamColor makes zero an authored unit-type color here. */
    if (G_UnitTeamColorIsAuthored(unit))
        return G_ClampTeamColor((uint32_t)unit->data.UnitUI->teamColor);
    return G_PlayerTeamColor(unit->s.player);
}

/* Publish a resolved playercolor without disturbing unrelated entity effect bits. */
void G_SetEntityTeamColor(entityState_t *state, uint32_t color) {
    uint32_t const encoded = G_ClampTeamColor(color) + 1u;

    if (!state) return;
    state->effect_flags = (state->effect_flags & ~EFX_TEAM_COLOR_MASK) |
        (uint16_t)(encoded << EFX_TEAM_COLOR_SHIFT);
}

/* Publish a resolved playercolor on a unit entity. */
void G_SetUnitTeamColor(edict_t *unit, uint32_t color) {
    if (unit) G_SetEntityTeamColor(&unit->s, color);
}

/* Copy the resolved presentation color from a source unit to an attached effect. */
void G_InheritUnitTeamColor(edict_t *entity, edict_t const *source) {
    if (entity && source) G_SetEntityTeamColor(&entity->s, G_GetUnitTeamColor(source));
}

/* Initialize a spawned unit's presentation color from authored data or its owner. */
void G_InitializeUnitTeamColor(edict_t *unit) {
    uint32_t color;

    if (!unit) return;
    color = G_UnitTeamColorIsAuthored(unit)
        ? (uint32_t)unit->data.UnitUI->teamColor : G_PlayerTeamColor(unit->s.player);
    G_SetUnitTeamColor(unit, color);
}

/* An authored default tint: UnitUI.slk red/green/blue, DestructableData.slk colorR/colorG/colorB. Keep the normal
 * white case unset so this presentation extension is only sent for entities that actually differ from the
 * renderer's white default; a script's tint (SetUnitVertexColor, SetDestructableVertexColor) is kept. */
void G_InitializeAuthoredVertexColor(edict_t *ent, int32_t const rgb[3]) {
    bool white;

    if (!ent || G_UnitHasFlag(ent, UNIT_FLAG_VERTEX_COLOR_OVERRIDE_SET)) return;
    white = rgb[0] == 255 && rgb[1] == 255 && rgb[2] == 255;
    ent->vertex_color = white ? COLOR32_WHITE
                              : MAKE(color32_t, BZ_CLAMP_U8(rgb[0]), BZ_CLAMP_U8(rgb[1]), BZ_CLAMP_U8(rgb[2]), 255);
    G_SetUnitFlag(ent, UNIT_FLAG_VERTEX_COLOR_SET, !white);
}

/* A new unit's or a new form's colour. Fix (#2989): a script's colour outlived every change of form. In 1.29.2
 * (tint-morph.j) its alpha ends with the first one and its RGB with the second, or with the first while a state draws
 * the unit: a Druid of the Claw keeps the RGB in Bear Form and is plain again afterwards, a burrowed Crypt Fiend is
 * plain at once. A colour set between two changes lasts through the second. */
void G_InitializeUnitVertexColor(edict_t *unit) {
    UnitUI_t const *ui = unit ? unit->data.UnitUI : NULL;

    if (!ui) return;
    if (G_UnitHasFlag(unit, UNIT_FLAG_VERTEX_COLOR_OVERRIDE_SET)) {
        G_SetUnitFlag(unit, UNIT_FLAG_VERTEX_COLOR_OVERRIDE_SET, false);
        if (!G_UnitStateDraws(unit)) {
            unit->vertex_color.a = 255;
            return;
        }
    }
    G_InitializeAuthoredVertexColor(unit, (int32_t const[3]){ ui->tintRed, ui->tintGreen, ui->tintBlue });
}

/* Ends a script's colour altogether, for the type's own. */
void G_DropUnitVertexColor(edict_t *unit) {
    G_SetUnitFlag(unit, UNIT_FLAG_VERTEX_COLOR_OVERRIDE_SET, false);
    G_InitializeUnitVertexColor(unit);
}

/* Apply the map placement custom color when the unit type permits authored colors. */
void G_ApplyMapUnitTeamColor(edict_t *unit, doodad_t const *placement) {
    UnitUI_t const *ui = unit ? unit->data.UnitUI : NULL;
    if (!unit || !placement) return;
    if (!ui) {
        G_InitializeUnitTeamColor(unit);
        return;
    }
    uint32_t const owner = G_PlayerTeamColor(unit->s.player);
    G_SetUnitTeamColor(unit, W3_UnitColor(ui->teamColor, ui->customTeamColor, (int32_t)placement->color, owner));
}

/* Recolor only units whose presentation still belongs to the changing player. */
void G_ChangePlayerTeamColor(player_t *player, uint32_t previous_color, uint32_t new_color) {
    uint32_t const player_num = player ? PLAYER_NUM(player) : MAX_PLAYERS;

    if (!player || previous_color == new_color) return;
    FILTER_EDICTS(unit, (unit->svflags & SVF_MONSTER) && unit->s.player == player_num) {
        if (!G_GetUnitColorOverride(unit, NULL) && !G_UnitTeamColorIsAuthored(unit) &&
            G_GetUnitTeamColor(unit) == G_ClampTeamColor(previous_color))
            G_SetUnitTeamColor(unit, new_color);
    }
}

/* Read an explicit JASS/game-cache unit color, including legacy unflagged values. */
bool G_GetUnitColorOverride(edict_t const *unit, uint32_t *color) {
    uint32_t stored;

    if (!unit || !(stored = unit->unit_color)) return false;
    if (stored & WC3_UNIT_COLOR_OVERRIDE_FLAG)
        stored = G_ClampTeamColor(stored & WC3_UNIT_COLOR_VALUE_MASK);
    else
        stored = G_ClampTeamColor(stored); /* pre-flag game-cache/save compatibility */
    if (color) *color = stored;
    return true;
}

/* Store an explicit JASS unit color and publish it immediately. */
void G_SetUnitColorOverride(edict_t *unit, uint32_t color) {
    uint32_t const clamped = G_ClampTeamColor(color);

    if (!unit) return;
    unit->unit_color = WC3_UNIT_COLOR_OVERRIDE_FLAG | clamped;
    G_SetUnitTeamColor(unit, clamped);
}

/* Remove an explicit JASS unit color so future owner changes can apply. */
void G_ClearUnitColorOverride(edict_t *unit) {
    if (unit) unit->unit_color = 0;
}
