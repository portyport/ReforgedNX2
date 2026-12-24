/* The natives common.j gained between 1.29.2 and 3.0.1 that the other api headers lack. Included last by api_module.c,
 * whose helpers they share; api_native3_rows.inc registers them and
 * api_native3_later.inc holds the ones without an effect yet. */

CONVERT_FUNC(FogStyle, fogstyle)
CONVERT_FUNC(EquipmentType, equipmentType)
CONVERT_FUNC(ItemTag, itemTag)
CONVERT_FUNC(LoadoutSlot, loadoutslot)

uint32_t MathRound(jass_t *j) { return jass_pushinteger(j, (int32_t)lroundf(jass_checknumber(j, 1))); }
uint32_t ParseTags(jass_t *j) { return jass_pushstring(j, jass_checkstring(j, 1)); }
uint32_t BlzGetLocale(jass_t *j) { return jass_pushstring(j, "enUS"); }

/* Blizzard.j's melee victory and cripple checks count key structures with this; a hall under construction counts, as
 * it did in the GetPlayerTypedUnitCount calls 3.0 replaced. */
uint32_t BlzGetPlayerTownHallCount(jass_t *j) {
    player_t *player = jass_checkhandle(j, 1, "player");
    int32_t count = 0;
    if (!player) return jass_pushinteger(j, 0);
    FOR_LOOP(i, globals.num_edicts) {
        edict_t *ent = globals.edicts + i;
        if (ent->inuse && ent->class_id && ent->s.player == PLAYER_NUM(player) && (ent->s.flags & EF_UNIT) &&
            !M_IsDead(ent) && G_UnitHasClassification(ent, WC3_UNIT_TYPE_TOWNHALL))
            count++;
    }
    return jass_pushinteger(j, count);
}
uint32_t BlzForceHasPlayer(jass_t *j) {
    uint32_t const *force = jass_checkhandle(j, 1, "force");
    player_t *player = jass_checkhandle(j, 2, "player");
    return jass_pushboolean(j, force && player && (*force & (1u << PLAYER_NUM(player))));
}
/* Scales what the player's units deal, scripts' and spells' damage too; 1 is the authored damage. */
uint32_t SetPlayerHandicapDamage(jass_t *j) {
    player_t *player = jass_checkhandle(j, 1, "player");
    if (player) PLAYER_CLIENT(player)->jass.handicap_damage = MAX(0, jass_checknumber(j, 2)) - 1.0f;
    return 0;
}
uint32_t GetPlayerHandicapDamage(jass_t *j) {
    player_t *player = jass_checkhandle(j, 1, "player");
    return jass_pushnumber(j, player ? PLAYER_CLIENT(player)->jass.handicap_damage + 1.0f : 1.0f);
}

uint32_t BlzUnitIsAlive(jass_t *j) {
    edict_t *unit = JassCheckUnit(j, 1);
    return jass_pushboolean(j, unit && !M_IsDead(unit));
}
/* The life the unit gained. TODO: applyStatBonuses, the healing bonuses of 3.0's items. */
uint32_t BlzUnitHeal(jass_t *j) {
    edict_t *unit = JassCheckUnit(j, 1);
    if (!unit || M_IsDead(unit)) return jass_pushnumber(j, 0);
    float const before = unit->health.value;
    S_SpellHeal(unit, jass_checknumber(j, 3));
    return jass_pushnumber(j, unit->health.value - before);
}
uint32_t BlzGetUnitSkin(jass_t *j) {
    edict_t *unit = JassCheckUnit(j, 1);
    return jass_pushinteger(j, unit ? (int32_t)(unit->skin ? unit->skin : unit->class_id) : 0);
}
uint32_t BlzGetItemSkin(jass_t *j) {
    edict_t *item = jass_checkhandle(j, 1, "item");
    return jass_pushinteger(j, item ? (int32_t)(item->skin ? item->skin : item->class_id) : 0);
}
uint32_t BlzSetItemSkin(jass_t *j) {
    edict_t *item = jass_checkhandle(j, 1, "item");
    uint32_t const skin = (uint32_t)jass_checkinteger(j, 2);
    if (G_IsItem(item) && skin) G_SetSkin(item, skin);
    return 0;
}
uint32_t BlzGetAbilityId(jass_t *j) {
    uint32_t const *ability = jass_checkhandle(j, 1, "ability");
    return jass_pushinteger(j, ability ? (int32_t)*ability : 0);
}

/* The rest of a cooldown, in seconds or as a share (0-1) of the rank's whole one. */
static void JassSetCooldownRest(edict_t *unit, uint32_t code, float seconds) {
    if (!unit || !G_UnitAbilityLevel(unit, code)) return;
    if (seconds > 0) S_SpellStartCooldownDuration(unit, code, seconds);
    else S_SpellEndCooldown(unit, code);
}
static float JassWholeCooldown(edict_t *unit, uint32_t code) {
    uint32_t const rank = unit ? G_UnitAbilityLevel(unit, code) : 0;
    return rank ? S_SpellUnitCooldown(unit, code, rank) : 0;
}
uint32_t BlzGetUnitAbilityCooldownPercent(jass_t *j) {
    edict_t *unit = JassCheckUnit(j, 1);
    uint32_t const code = (uint32_t)jass_checkinteger(j, 2);
    float const whole = JassWholeCooldown(unit, code);
    return jass_pushnumber(j, whole > 0 ? S_SpellCooldownRemaining(unit, code) / whole : 0);
}
uint32_t BlzSetUnitAbilityCooldownRemaining(jass_t *j) {
    JassSetCooldownRest(JassCheckUnit(j, 1), (uint32_t)jass_checkinteger(j, 2), jass_checknumber(j, 3));
    return 0;
}
uint32_t BlzSetUnitAbilityCooldownPercent(jass_t *j) {
    edict_t *unit = JassCheckUnit(j, 1);
    uint32_t const code = (uint32_t)jass_checkinteger(j, 2);
    JassSetCooldownRest(unit, code, JassWholeCooldown(unit, code) * jass_checknumber(j, 3));
    return 0;
}
uint32_t BlzAdjustUnitAbilityCooldownRemaining(jass_t *j) {
    edict_t *unit = JassCheckUnit(j, 1);
    uint32_t const code = (uint32_t)jass_checkinteger(j, 2);
    if (unit) JassSetCooldownRest(unit, code, S_SpellCooldownRemaining(unit, code) + jass_checknumber(j, 3));
    return 0;
}
uint32_t BlzAdjustUnitAbilityCooldownPercent(jass_t *j) {
    edict_t *unit = JassCheckUnit(j, 1);
    uint32_t const code = (uint32_t)jass_checkinteger(j, 2);
    if (unit) JassSetCooldownRest(unit, code, S_SpellCooldownRemaining(unit, code) +
                                  JassWholeCooldown(unit, code) * jass_checknumber(j, 3));
    return 0;
}

/* The campaign scripts of 3.0 keep a voice line's speaker and text on its sound, and Blizzard.j's
 * PlayDialogueFromSpeaker* reads them back for the subtitle. */
static uint32_t JassSetSoundText(jass_t *j, size_t offset) {
    gsound_t *sound = jass_checkhandle(j, 1, "sound");
    cstring_t const text = jass_checkstring(j, 2);
    if (sound) strlcpy((char *)sound + offset, text ? text : "", sizeof(PATHSTR));
    return jass_pushboolean(j, sound != NULL);
}
static uint32_t JassGetSoundText(jass_t *j, size_t offset) {
    gsound_t *sound = jass_checkhandle(j, 1, "sound");
    return jass_pushstring(j, sound ? (char const *)sound + offset : "");
}
uint32_t SetDialogueSpeakerNameKey(jass_t *j) { return JassSetSoundText(j, offsetof(gsound_t, speakerKey)); }
uint32_t GetDialogueSpeakerNameKey(jass_t *j) { return JassGetSoundText(j, offsetof(gsound_t, speakerKey)); }
uint32_t SetDialogueTextKey(jass_t *j) { return JassSetSoundText(j, offsetof(gsound_t, dialogueKey)); }
uint32_t GetDialogueTextKey(jass_t *j) { return JassGetSoundText(j, offsetof(gsound_t, dialogueKey)); }
/* A line's group label only says which of the editor's lists it is from. */
uint32_t SetSoundFacialAnimationLabel(jass_t *j) { return JassSetSoundText(j, offsetof(gsound_t, faceLine)); }
uint32_t SetSoundFacialAnimationSetFilepath(jass_t *j) { return JassSetSoundText(j, offsetof(gsound_t, faceSet)); }
/* TODO: StartSoundEx's fade in. */
uint32_t StartSoundEx(jass_t *j) { return StartSound(j); }

/* A path of UI\war3skins.txt, for the race's skin where it has one. */
uint32_t SkinManagerGetLocalPath(jass_t *j) {
    cstring_t const key = jass_checkstring(j, 1);
    return jass_pushstring(j, key && *key ? Theme_String(key, "Default") : "");
}

/* One value of the terrain fog; the others stay. */
static void JassSetFog(wc3EnvironmentFogParams_t const *fog) { G_EnvironmentFogSet(fog); }
static wc3EnvironmentFogParams_t JassFog(void) {
    wc3EnvironmentFogState_t const *fog = &level.environment_fog.active;
    return (wc3EnvironmentFogParams_t){ .style = fog->style - 1, .start = fog->start, .end = fog->end,
                                        .density = fog->density, .color = fog->color, .height = fog->height };
}
#define JASS_FOG_SET(NAME, SET) \
uint32_t NAME(jass_t *j) { \
    wc3EnvironmentFogParams_t fog = JassFog(); \
    SET; \
    JassSetFog(&fog); \
    return 0; \
}
JASS_FOG_SET(BlzSetTerrainFogStyle, int32_t const *style = jass_checkhandle(j, 1, "fogstyle"); if (style) fog.style = *style)
JASS_FOG_SET(BlzSetTerrainFogZStart, fog.start = jass_checknumber(j, 1))
JASS_FOG_SET(BlzSetTerrainFogZEnd, fog.end = jass_checknumber(j, 1))
JASS_FOG_SET(BlzSetTerrainFogDensity, fog.density = jass_checknumber(j, 1))
JASS_FOG_SET(BlzSetTerrainFogHeightStart, fog.height.x = jass_checknumber(j, 1))
JASS_FOG_SET(BlzSetTerrainFogHeightEnd, fog.height.y = jass_checknumber(j, 1))
JASS_FOG_SET(BlzSetTerrainFogLinearStart, fog.height.z = jass_checknumber(j, 1))
JASS_FOG_SET(BlzSetTerrainFogLinearEnd, fog.height.w = jass_checknumber(j, 1))
JASS_FOG_SET(BlzSetTerrainFogColor, fog.color = ((vec3_t){ jass_checknumber(j, 1), jass_checknumber(j, 2), jass_checknumber(j, 3) }))

uint32_t BlzCameraSetupApplyForceDurationSmooth(jass_t *j) { return CameraSetupApplyForceDuration(j); } /* TODO: its easing */
uint32_t SaveGameCheckpoint(jass_t *j) { return SaveGame(j); }
uint32_t BlzIsTerrainPathableEx(jass_t *j) { return IsTerrainPathable(j); }

/* TODO: these three queue behind the unit's orders in 3.0. */
uint32_t BlzQueueBuildOrderById(jass_t *j) { return IssueBuildOrderById(j); }
uint32_t BlzQueueNeutralImmediateOrderById(jass_t *j) { return IssueNeutralImmediateOrderById(j); }
uint32_t BlzQueueNeutralPointOrderById(jass_t *j) { return IssueNeutralPointOrderById(j); }
uint32_t BlzQueueNeutralTargetOrderById(jass_t *j) { return IssueNeutralTargetOrderById(j); }

uint32_t BlzGetSpecialEffectScale(jass_t *j) {
    edict_t *effect = JassCheckEffect(j);
    return jass_pushnumber(j, effect ? effect->s.scale : 0);
}
uint32_t BlzSetSpecialEffectMatrixScale(jass_t *j) { return BlzSetSpecialEffectScale(j); } /* TODO: y and z of their own */
uint32_t BlzResetSpecialEffectMatrix(jass_t *j) {
    edict_t *effect = JassPointArt(j);
    if (effect) effect->s.scale = 1, effect->s.hover_value = 0, effect->facing = 0;
    return 0;
}
uint32_t BlzSetSpecialEffectAnimation(jass_t *j) {
    edict_t *effect = JassCheckEffect(j);
    if (effect) G_ScriptSetEffectClip(effect, jass_checkstring(j, 2));
    return 0;
}
static uint32_t BlzQueueSpecialEffectAnimation(jass_t *j) {
    edict_t *effect = JassCheckEffect(j);
    if (effect) G_ScriptQueueEffectClip(effect, jass_checkstring(j, 2));
    return 0;
}
static uint32_t BlzGetUnitAnimationDuration(jass_t *j) {
    edict_t *unit = jass_checkhandle(j, 1, "unit");
    cstring_t const name = jass_checkstring(j, 2);
    return jass_pushnumber(j, unit && name ? G_ScriptClipSeconds(unit, name, -1) : 0);
}
static uint32_t BlzGetUnitAnimationDurationByIndex(jass_t *j) {
    edict_t *unit = jass_checkhandle(j, 1, "unit");
    return jass_pushnumber(j, unit ? G_ScriptClipSeconds(unit, NULL, jass_checkinteger(j, 2)) : 0);
}
uint32_t BlzPlaySpecialEffectWithTimeScale(jass_t *j) {
    edict_t *effect = JassCheckEffect(j);
    BlzPlaySpecialEffect(j);
    if (effect) effect->animation_speed = MAX(0.0f, jass_checknumber(j, 3));
    return 0;
}
uint32_t BlzRemoveEffect(jass_t *j) { return DestroyEffect(j); } /* TODO: 3.0's leaves without the death animation */
uint32_t BlzGetAnimName(jass_t *j) {
    uint32_t const *anim = jass_checkhandle(j, 1, "animtype");
    return jass_pushstring(j, anim && *anim < sizeof(jass_anim_types) / sizeof(*jass_anim_types) ? jass_anim_types[*anim] : "");
}

/* The destructable constructors of 1.32 to 3.0 differ in which of these a call carries: a height, a roll and pitch, a
 * skin and a player colour. TODO: draw the tilt; every call in the maps of 3.0.1 gives 0. */
enum { MAKE_DEAD = 1, MAKE_Z = 2, MAKE_TILT = 4, MAKE_SKIN = 8, MAKE_COLOR = 16 };
static void JassColorDestructable(edict_t *d, int32_t const *color) {
    if (d && color && *color >= 0 && *color < MAX_PLAYERS) G_SetEntityTeamColor(&d->s, (uint32_t)*color);
}
static uint32_t JassMakeDestructable(jass_t *j, uint32_t has) {
    int arg = 1;
    uint32_t const id = (uint32_t)jass_checkinteger(j, arg++);
    float const x = jass_checknumber(j, arg++), y = jass_checknumber(j, arg++);
    float const z = has & MAKE_Z ? jass_checknumber(j, arg++) : CM_GetHeightAtPoint(x, y);
    float const face = DEG2RAD(jass_checknumber(j, arg++));
    if (has & MAKE_TILT) arg += 2;
    float const scale = jass_checknumber(j, arg++);
    int32_t const variation = jass_checkinteger(j, arg++);
    uint32_t const skin = has & MAKE_SKIN ? (uint32_t)jass_checkinteger(j, arg++) : 0;
    edict_t *d = has & MAKE_DEAD ? G_CreateDeadDestructable(id, x, y, z, face, scale, (uint32_t)MAX(0, variation))
                                 : G_CreateDestructable(id, x, y, z, face, scale, (uint32_t)MAX(0, variation));
    if (skin) G_SetSkin(d, skin);
    if (has & MAKE_COLOR) JassColorDestructable(d, jass_checkhandle(j, arg, "playercolor"));
    return jass_pushlighthandle(j, d, "destructable");
}
uint32_t SetDestructableColor(jass_t *j) {
    edict_t *d = jass_checkhandle(j, 1, "destructable");
    if (G_IsDestructable(d)) JassColorDestructable(d, jass_checkhandle(j, 2, "playercolor"));
    return 0;
}
uint32_t BlzSetItemColor(jass_t *j) {
    JassColorDestructable(jass_checkhandle(j, 1, "item"), jass_checkhandle(j, 2, "playercolor"));
    return 0;
}
#define JASS_MAKE_DESTRUCTABLE(NAME, HAS) uint32_t NAME(jass_t *j) { return JassMakeDestructable(j, HAS); }
JASS_MAKE_DESTRUCTABLE(BlzCreateDestructableWithSkin, MAKE_SKIN)
JASS_MAKE_DESTRUCTABLE(BlzCreateDestructableZWithSkin, MAKE_Z | MAKE_SKIN)
JASS_MAKE_DESTRUCTABLE(BlzCreateDeadDestructableWithSkin, MAKE_DEAD | MAKE_SKIN)
JASS_MAKE_DESTRUCTABLE(BlzCreateDeadDestructableZWithSkin, MAKE_DEAD | MAKE_Z | MAKE_SKIN)
JASS_MAKE_DESTRUCTABLE(BlzCreateDestructableWithSkinPitchRollColor, MAKE_TILT | MAKE_SKIN | MAKE_COLOR)
JASS_MAKE_DESTRUCTABLE(BlzCreateDestructablePitchRoll, MAKE_TILT)
JASS_MAKE_DESTRUCTABLE(BlzCreateDestructableZPitchRoll, MAKE_Z | MAKE_TILT)
JASS_MAKE_DESTRUCTABLE(BlzCreateDeadDestructablePitchRoll, MAKE_DEAD | MAKE_TILT)
JASS_MAKE_DESTRUCTABLE(BlzCreateDeadDestructableZPitchRoll, MAKE_DEAD | MAKE_Z | MAKE_TILT)
JASS_MAKE_DESTRUCTABLE(BlzCreateDestructableWithSkinPitchRoll, MAKE_TILT | MAKE_SKIN)
JASS_MAKE_DESTRUCTABLE(BlzCreateDestructableZWithSkinPitchRoll, MAKE_Z | MAKE_TILT | MAKE_SKIN)
JASS_MAKE_DESTRUCTABLE(BlzCreateDeadDestructableWithSkinPitchRoll, MAKE_DEAD | MAKE_TILT | MAKE_SKIN)
JASS_MAKE_DESTRUCTABLE(BlzCreateDeadDestructableZWithSkinPitchRoll, MAKE_DEAD | MAKE_Z | MAKE_TILT | MAKE_SKIN)
JASS_MAKE_DESTRUCTABLE(BlzCreateDestructableWithColor, MAKE_COLOR)
JASS_MAKE_DESTRUCTABLE(BlzCreateDestructableZWithColor, MAKE_Z | MAKE_COLOR)
JASS_MAKE_DESTRUCTABLE(BlzCreateDeadDestructableWithColor, MAKE_DEAD | MAKE_COLOR)
JASS_MAKE_DESTRUCTABLE(BlzCreateDeadDestructableZWithColor, MAKE_DEAD | MAKE_Z | MAKE_COLOR)
JASS_MAKE_DESTRUCTABLE(BlzCreateDestructableWithSkinColor, MAKE_SKIN | MAKE_COLOR)
JASS_MAKE_DESTRUCTABLE(BlzCreateDestructableZWithSkinColor, MAKE_Z | MAKE_SKIN | MAKE_COLOR)
JASS_MAKE_DESTRUCTABLE(BlzCreateDeadDestructableWithSkinColor, MAKE_DEAD | MAKE_SKIN | MAKE_COLOR)
JASS_MAKE_DESTRUCTABLE(BlzCreateDeadDestructableZWithSkinColor, MAKE_DEAD | MAKE_Z | MAKE_SKIN | MAKE_COLOR)
JASS_MAKE_DESTRUCTABLE(BlzCreateDestructablePitchRollWithColor, MAKE_TILT | MAKE_COLOR)
JASS_MAKE_DESTRUCTABLE(BlzCreateDestructableZPitchRollWithColor, MAKE_Z | MAKE_TILT | MAKE_COLOR)
JASS_MAKE_DESTRUCTABLE(BlzCreateDeadDestructablePitchRollWithColor, MAKE_DEAD | MAKE_TILT | MAKE_COLOR)
JASS_MAKE_DESTRUCTABLE(BlzCreateDeadDestructableZPitchRollWithColor, MAKE_DEAD | MAKE_Z | MAKE_TILT | MAKE_COLOR)
JASS_MAKE_DESTRUCTABLE(BlzCreateDestructableZWithSkinPitchRollColor, MAKE_Z | MAKE_TILT | MAKE_SKIN | MAKE_COLOR)
JASS_MAKE_DESTRUCTABLE(BlzCreateDeadDestructableWithSkinPitchRollColor, MAKE_DEAD | MAKE_TILT | MAKE_SKIN | MAKE_COLOR)
JASS_MAKE_DESTRUCTABLE(BlzCreateDeadDestructableZWithSkinPitchRollColor, MAKE_DEAD | MAKE_Z | MAKE_TILT | MAKE_SKIN | MAKE_COLOR)

uint32_t BlzShowUnitTeamGlow(jass_t *j) {
    edict_t *unit = jass_checkhandle(j, 1, "unit");
    if (unit) G_SetUnitFlag(unit, UNIT_FLAG_NO_TEAM_GLOW, !jass_checkboolean(j, 2));
    return 0;
}

/* The same light: a hero's glow is its team's. */
uint32_t AllowHeroGlowOnUnit(jass_t *j) {
    edict_t *unit = jass_checkhandle(j, 1, "unit");
    if (unit) G_SetUnitFlag(unit, UNIT_FLAG_NO_TEAM_GLOW, false);
    return 0;
}
uint32_t DisallowHeroGlowOnUnit(jass_t *j) {
    edict_t *unit = jass_checkhandle(j, 1, "unit");
    if (unit) G_SetUnitFlag(unit, UNIT_FLAG_NO_TEAM_GLOW, true);
    return 0;
}
uint32_t HeroGlowIsAllowedOnUnit(jass_t *j) {
    edict_t *unit = jass_checkhandle(j, 1, "unit");
    return jass_pushboolean(j, unit && !G_UnitHasFlag(unit, UNIT_FLAG_NO_TEAM_GLOW));
}

/* TODO: affectsUI, whether the buttons of the auras show it, changes nothing here. */
uint32_t BlzUnitEnableAuras(jass_t *j) {
    edict_t *unit = jass_checkhandle(j, 1, "unit");
    if (unit) G_SetUnitFlag(unit, UNIT_FLAG_NO_AURAS, !jass_checkboolean(j, 2));
    return 0;
}

uint32_t BlzTriggerIsRunning(jass_t *j) {
    return jass_pushboolean(j, jass_triggerruns(j, jass_checkhandle(j, 1, "trigger")));
}
uint32_t BlzTriggerInterrupt(jass_t *j) {
    jass_interrupttrigger(j, jass_checkhandle(j, 1, "trigger"));
    return 0;
}

uint32_t BlzDisplayChatMessage(jass_t *j) {
    API_EACH_PLAYER(BlzDisplayChatMessage);
    player_t *sender = jass_checkhandle(j, 1, "player");
    API_PLAYERSTATE(playerstate);
    gameClient_t *const viewer = playerstate ? G_GetPlayerClientByNumber(PLAYER_NUM(playerstate)) : NULL;
    if (sender && viewer) G_ChatShow(PLAYER_CLIENT(sender), viewer, jass_checkinteger(j, 2), jass_checkstring(j, 3));
    return 0;
}

#include "api_native3_marks.inc"
#include "api_camera3.inc"
static uint32_t BlzHideOriginFrames(jass_t *j) {
    API_EACH_PLAYER(BlzHideOriginFrames);
    API_PLAYERSTATE(playerstate);
    gameClient_t *client = playerstate ? G_GetPlayerClientByNumber(PLAYER_NUM(playerstate)) : NULL;
    if (client) UI_HideConsole(client, jass_checkboolean(j, 1));
    return 0;
}
uint32_t SetHDWaterParams(jass_t *j) { return JassHdWater(j, 0, HD_WATER_ENV_STRENGTH); }
uint32_t BlzSetHDWaterColor(jass_t *j) { return JassHdWater(j, HD_WATER_RED, 3); }
uint32_t BlzSetHDWaterColorOverride(jass_t *j) { return JassHdWater(j, HD_WATER_OVERRIDE, 1); }
uint32_t BlzSetHDWaterVertexDisplacement(jass_t *j) { return JassHdWater(j, HD_WATER_DISPLACEMENT, 1); }
uint32_t BlzSetHDWaterMinOpacity(jass_t *j) { return JassHdWater(j, HD_WATER_MIN_OPACITY, 1); }
uint32_t BlzSetHDWaterMaxOpacity(jass_t *j) { return JassHdWater(j, HD_WATER_MAX_OPACITY, 1); }
uint32_t BlzSetHDWaterReflectivity(jass_t *j) { return JassHdWater(j, HD_WATER_REFLECTIVITY, 1); }
uint32_t BlzSetHDWaterEmissivity(jass_t *j) { return JassHdWater(j, HD_WATER_EMISSIVITY, 1); }
uint32_t BlzSetHDWaterEdgeSoftness(jass_t *j) { return JassHdWater(j, HD_WATER_EDGE_SOFTNESS, 1); }
uint32_t BlzSetHDWaterWaveStrength(jass_t *j) { return JassHdWater(j, HD_WATER_WAVE_STRENGTH, 1); }
uint32_t BlzSetHDWaterEnvMapStrength(jass_t *j) { return JassHdWater(j, HD_WATER_ENV_STRENGTH, 1); }
#include "api_equipment.inc"
#include "api_native3_later.inc"
#include "api_mouse.inc"
