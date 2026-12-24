/* Natives whose effect the engine cannot show or hold yet. A missing native ends the calling thread, and a campaign
 * trigger ended at a camera or a water setting stops its mission, so these answer as if nothing were set and the log
 * names each once. */
static void JassNotYet(cstring_t name, bool *said) {
    if (!*said) fprintf(stderr, "WC3: %s is not implemented; ignoring\n", name);
    *said = true;
}
#define JASS_NOT_YET(NAME, RESULT) \
uint32_t NAME(jass_t *j) { \
    static bool said; \
    (void)j; \
    JassNotYet(#NAME, &said); \
    return RESULT; \
}
/* Taken without a word: what they ask for is how the engine is already. The missions only ever set camera type 0, the
 * game's own; SetCinematicAudio lowers nothing here; the music and the game stop together when the window loses the
 * focus; checkpoints are not counted; nobody records or tests a map from its script; a talking head has no face bones to move by a clip yet. */
#define JASS_QUIET(NAME, RESULT) uint32_t NAME(jass_t *j) { (void)j; return RESULT; }
JASS_QUIET(SetMaxCheckpointSaves, 0)
JASS_NOT_YET(SetPortraitLight, 0)
/* A script waits behind a black screen until this says yes; models load where they are shown. */
JASS_QUIET(BlzPreloadModelCinematicGame, jass_pushboolean(j, true))
JASS_NOT_YET(BlzGetModelCinematicGameShotCount, jass_pushinteger(j, 0))
JASS_NOT_YET(BlzGetModelCinematicGameCurrentShot, jass_pushinteger(j, 0))
JASS_NOT_YET(BlzGetModelCinematicGameRemainingTime, jass_pushnumber(j, 0))
JASS_NOT_YET(BlzPlayModelCinematicGameAtPosition, 0)
JASS_QUIET(BlzSetCinematicEnabledDE, 0)
JASS_QUIET(BlzSetMinShadowCastingPointLightCount, 0)
JASS_NOT_YET(BlzGetMinShadowCastingPointLightCount, jass_pushinteger(j, 0))
JASS_NOT_YET(BlzGetHUDScale, jass_pushnumber(j, 1))
JASS_NOT_YET(BlzSetHUDScale, 0)
JASS_QUIET(BlzLockHUDScale, 0)
JASS_QUIET(BlzUnlockHUDScale, 0)
JASS_NOT_YET(SetCameraFieldControlledByInput, 0)
JASS_NOT_YET(GetCameraFieldControlledByInput, jass_pushboolean(j, false))
JASS_QUIET(BlzGetCameraAllowsHotkeyTargetLock, jass_pushboolean(j, false))
JASS_QUIET(BlzSetCameraAllowsHotkeyTargetLock, 0)
JASS_NOT_YET(BlzCameraSetupSetLabel, 0)
JASS_NOT_YET(BlzCameraSetupGetLabel, jass_pushstring(j, ""))
JASS_QUIET(SetCinematicAudio, 0)
JASS_NOT_YET(EnableCameraBlocker, 0)
JASS_NOT_YET(AddCameraBlocker, 0)
JASS_QUIET(BlzPauseThematicMusicOnFocusLost, 0)
JASS_NOT_YET(BlzSetThematicMusicAbsoluteVolume, 0)
JASS_QUIET(SetSoundFacialAnimationGroupLabel, jass_pushboolean(j, true))
JASS_NOT_YET(BlzHideCinematicPanels, 0)
JASS_QUIET(AutomationSetTestType, 0)
JASS_QUIET(AutomationTestingFinished, 0)
JASS_NOT_YET(BlzSetSpecialEffectAnimationBlendTime, 0)
JASS_NOT_YET(BlzEnableSelections, 0)
JASS_QUIET(BlzIsSelectionEnabled, jass_pushboolean(j, true))
JASS_NOT_YET(BlzIsSelectionCircleEnabled, jass_pushboolean(j, true))
JASS_NOT_YET(BlzEnableTargetIndicator, 0)
JASS_NOT_YET(BlzIsTargetIndicatorEnabled, jass_pushboolean(j, true))
JASS_NOT_YET(BlzShowTerrain, 0)
JASS_NOT_YET(BlzShowSkyBox, 0)
JASS_QUIET(BlzStartRecording, 0)
JASS_QUIET(BlzEndRecording, 0)
JASS_NOT_YET(BlzTextAreaFrameSetAutoScroll, 0)
JASS_NOT_YET(BlzSetMousePos, 0)
JASS_QUIET(BlzIsLocalClientActive, jass_pushboolean(j, true))
/* common.j has no constant of these field types, so no field has a list to read or to change. */
JASS_QUIET(BlzGetAbilityBooleanLevelArrayField, jass_pushboolean(j, false))
JASS_QUIET(BlzGetAbilityIntegerLevelArrayField, jass_pushinteger(j, 0))
JASS_QUIET(BlzGetAbilityRealLevelArrayField, jass_pushnumber(j, 0))
JASS_QUIET(BlzGetAbilityStringLevelArrayField, jass_pushstring(j, ""))
JASS_QUIET(BlzSetAbilityBooleanLevelArrayField, jass_pushboolean(j, false))
JASS_QUIET(BlzSetAbilityIntegerLevelArrayField, jass_pushboolean(j, false))
JASS_QUIET(BlzSetAbilityRealLevelArrayField, jass_pushboolean(j, false))
JASS_QUIET(BlzSetAbilityStringLevelArrayField, jass_pushboolean(j, false))
JASS_QUIET(BlzAddAbilityBooleanLevelArrayField, jass_pushboolean(j, false))
JASS_QUIET(BlzAddAbilityIntegerLevelArrayField, jass_pushboolean(j, false))
JASS_QUIET(BlzAddAbilityRealLevelArrayField, jass_pushboolean(j, false))
JASS_QUIET(BlzAddAbilityStringLevelArrayField, jass_pushboolean(j, false))
JASS_QUIET(BlzRemoveAbilityBooleanLevelArrayField, jass_pushboolean(j, false))
JASS_QUIET(BlzRemoveAbilityIntegerLevelArrayField, jass_pushboolean(j, false))
JASS_QUIET(BlzRemoveAbilityRealLevelArrayField, jass_pushboolean(j, false))
JASS_QUIET(BlzRemoveAbilityStringLevelArrayField, jass_pushboolean(j, false))
JASS_NOT_YET(BlzQueueInstantPointOrderById, jass_pushboolean(j, false))
JASS_NOT_YET(BlzQueueInstantTargetOrderById, jass_pushboolean(j, false))
