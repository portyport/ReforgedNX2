#include "audio/sound_handle.h"
#include "audio/script_playback.h"
#include "audio/ability_sound.h"

extern player_t *currentplayer;

uint32_t GetAbilitySoundById(jass_t *j) {
    uint32_t const ability_id = (uint32_t)jass_checkinteger(j, 1);
    uint32_t const *type = jass_checkhandle(j, 2, "soundtype");
    cstring_t const label = type && *type <= 1 ? G_AbilitySoundLabel(ability_id, *type == 1) : NULL;
    return label ? jass_pushstring(j, label) : jass_pushnullhandle(j, "string");
}

uint32_t CreateSound(jass_t *j) {
    cstring_t fileName = jass_checkstring(j, 1);
    bool looping = jass_checkboolean(j, 2);
    bool is3D = jass_checkboolean(j, 3);
    bool stopwhenoutofrange = jass_checkboolean(j, 4);
    int32_t fadeInRate = jass_checkinteger(j, 5);
    int32_t fadeOutRate = jass_checkinteger(j, 6);
    cstring_t eaxSetting = jass_checkstring(j, 7);
    (void)eaxSetting;
    API_ALLOC(gsound_t, sound);
    strlcpy(sound->fileName, fileName, sizeof(sound->fileName));
    sound->looping = looping;
    sound->is3D = is3D;
    sound->stopwhenoutofrange = stopwhenoutofrange;
    sound->fadeInRate = fadeInRate;
    sound->fadeOutRate = fadeOutRate;
    sound->soundIndex = GI_SoundIndex(&gi, fileName);
    G_JassSoundRuntimeInit(sound);
    return 1;
}
/* Label constructors resolve WC3 sound-data rows into the same game-owned sound
 * descriptor as CreateSound. Playback is sent through the entity/server sound
 * path; JASS never owns or calls the client mixer directly. */
uint32_t CreateSoundFilenameWithLabel(jass_t *j) {
    cstring_t fileName = jass_checkstring(j, 1);
    bool looping = jass_checkboolean(j, 2);
    bool is3D = jass_checkboolean(j, 3);
    bool stopwhenoutofrange = jass_checkboolean(j, 4);
    int32_t fadeInRate = jass_checkinteger(j, 5);
    int32_t fadeOutRate = jass_checkinteger(j, 6);
    cstring_t SLKEntryName = jass_checkstring(j, 7);
    float volume = 1.0f;

    API_ALLOC(gsound_t, sound);
    strlcpy(sound->fileName, fileName, sizeof(sound->fileName));
    sound->looping = looping;
    sound->is3D = is3D;
    sound->stopwhenoutofrange = stopwhenoutofrange;
    sound->fadeInRate = fadeInRate;
    sound->fadeOutRate = fadeOutRate;
    sound->soundIndex = GI_SoundIndex(&gi, fileName);
    G_JassSoundRuntimeInit(sound);
    if (G_SoundLabelDescriptor(SLKEntryName, NULL, 0, NULL, &volume)) {
        G_JassSoundSetVolume(sound, volume);
        G_SoundIndexTakeLabel(sound->soundIndex, SLKEntryName);
    }
    return 1;
}
uint32_t CreateSoundFromLabel(jass_t *j) {
    cstring_t soundLabel = jass_checkstring(j, 1);
    bool looping = jass_checkboolean(j, 2);
    bool is3D = jass_checkboolean(j, 3);
    bool stopwhenoutofrange = jass_checkboolean(j, 4);
    int32_t fadeInRate = jass_checkinteger(j, 5);
    int32_t fadeOutRate = jass_checkinteger(j, 6);
    char path[sizeof(((gsound_t *)0)->fileName)] = { 0 };
    float volume = 1.0f;
    int sound_index = 0;

    API_ALLOC(gsound_t, sound);
    if (G_SoundLabelDescriptor(soundLabel, path, sizeof(path), &sound_index, &volume))
        strlcpy(sound->creationLabel, soundLabel, sizeof(sound->creationLabel));
    strlcpy(sound->fileName, path, sizeof(sound->fileName));
    sound->looping = looping;
    sound->is3D = is3D;
    sound->stopwhenoutofrange = stopwhenoutofrange;
    sound->fadeInRate = fadeInRate;
    sound->fadeOutRate = fadeOutRate;
    sound->soundIndex = sound_index;
    G_JassSoundRuntimeInit(sound);
    G_InitScriptLabelPitch(j, sound);
    G_JassSoundSetVolume(sound, volume);
    return 1;
}
/* Blizzard.j's map ambience: SetAmbientDaySound/SetAmbientNightSound create these from AmbientMusic.slk labels and
 * start and stop them by time of day. The sound is the looping, non-positional ambient loop (G_SetAmbientLoop). An
 * unknown label still makes a handle, which plays nothing. */
uint32_t CreateMIDISound(jass_t *j) {
    cstring_t soundLabel = jass_checkstring(j, 1);
    API_ALLOC(gsound_t, sound);
    sound->looping = true;
    sound->ambient = true;
    sound->fadeInRate = jass_checkinteger(j, 2);
    sound->fadeOutRate = jass_checkinteger(j, 3);
    sound->soundIndex = G_AmbientMusicIndex(soundLabel);
    G_JassSoundRuntimeInit(sound);
    return 1;
}
uint32_t SetSoundParamsFromLabel(jass_t *j) {
    gsound_t *sound = jass_checkhandle(j, 1, "sound");
    cstring_t soundLabel = jass_checkstring(j, 2);
    float volume = 1.0f;

    /* This native changes the label-authored playback parameters, not the
     * filename chosen when the handle was created. Open Work Work currently
     * transports authored volume and the row's rules and bus (a DialogSounds
     * label is speech). Retail retained the rate of an existing file-based handle in the measured control. */
    if (sound && G_SoundLabelDescriptor(soundLabel, NULL, 0, NULL, &volume)) {
        /* A restored file can move to a new slot before its first StartSound (#2526). */
        if (sound->fileName[0] && !sound->creationLabel[0])
            sound->soundIndex = GI_SoundIndex(&gi, sound->fileName);
        G_JassSoundSetVolume(sound, volume);
        G_SoundIndexTakeLabel(sound->soundIndex, soundLabel);
    }
    return 0;
}
uint32_t SetSoundDistanceCutoff(jass_t *j) {
    //handle_t soundHandle = jass_checkhandle(j, 1, "sound");
    //float cutoff = jass_checknumber(j, 2);
    return 0;
}
uint32_t SetSoundChannel(jass_t *j) {
    //handle_t soundHandle = jass_checkhandle(j, 1, "sound");
    //int32_t channel = jass_checkinteger(j, 2);
    return 0;
}
uint32_t SetSoundVolume(jass_t *j) {
    gsound_t *sound = jass_checkhandle(j, 1, "sound");
    int32_t volume = jass_checkinteger(j, 2);
    if (sound) G_JassSoundSetVolume(sound, G_JassSoundGainForVolume(volume));
    return 0;
}
uint32_t SetSoundPitch(jass_t *j) {
    gsound_t *sound = jass_checkhandle(j, 1, "sound");
    float pitch = jass_checknumber(j, 2);
    if (sound) G_SetScriptSoundPitch(j, sound, pitch);
    return 0;
}
uint32_t SetSoundPlayPosition(jass_t *j) {
    gsound_t *sound = jass_checkhandle(j, 1, "sound");
    int32_t const position = jass_checkinteger(j, 2);
    if (sound) G_SeekScriptSound(j, sound, position);
    return 0;
}
uint32_t SetSoundDistances(jass_t *j) {
    //handle_t soundHandle = jass_checkhandle(j, 1, "sound");
    //float minDist = jass_checknumber(j, 2);
    //float maxDist = jass_checknumber(j, 3);
    return 0;
}
uint32_t SetSoundConeAngles(jass_t *j) {
    //handle_t soundHandle = jass_checkhandle(j, 1, "sound");
    //float inside = jass_checknumber(j, 2);
    //float outside = jass_checknumber(j, 3);
    //int32_t outsideVolume = jass_checkinteger(j, 4);
    return 0;
}
uint32_t SetSoundConeOrientation(jass_t *j) {
    //handle_t soundHandle = jass_checkhandle(j, 1, "sound");
    //float x = jass_checknumber(j, 2);
    //float y = jass_checknumber(j, 3);
    //float z = jass_checknumber(j, 4);
    return 0;
}
uint32_t SetSoundPosition(jass_t *j) {
    gsound_t *sound = jass_checkhandle(j, 1, "sound");
    float x = jass_checknumber(j, 2);
    float y = jass_checknumber(j, 3);
    float z = jass_checknumber(j, 4);
    if (sound) G_JassSoundSetPosition(sound, &MAKE(vec3_t, x, y, z));
    return 0;
}
uint32_t SetSoundVelocity(jass_t *j) {
    //handle_t soundHandle = jass_checkhandle(j, 1, "sound");
    //float x = jass_checknumber(j, 2);
    //float y = jass_checknumber(j, 3);
    //float z = jass_checknumber(j, 4);
    return 0;
}
uint32_t AttachSoundToUnit(jass_t *j) {
    gsound_t *sound = jass_checkhandle(j, 1, "sound");
    edict_t *whichUnit = jass_checkhandle(j, 2, "unit");
    if (sound) G_JassSoundAttach(sound, whichUnit);
    return 0;
}
uint32_t StartSound(jass_t *j) {
    gsound_t *sound = jass_checkhandle(j, 1, "sound");

    if (!sound) return 0;
    if (sound->ambient) {
        if (!sound->soundIndex || G_ScriptSoundDisposed(j)) return 0;
        /* TODO: one ambient entity serves every player, so a GetLocalPlayer block's StartSound reaches them all;
         * Blizzard.j starts and stops ambience for everyone. A per-player loop needs a per-player entity. */
        if (currentplayer) fprintf(stderr, "WC3 sound: a player-local ambient sound plays for every player\n");
        G_SetAmbientLoop(sound->soundIndex, true);
        G_JassSoundMarkStarted(sound);
        return 0;
    }
    G_StartScriptSound(j, sound);
    return 0;
}
uint32_t StopSound(jass_t *j) {
    gsound_t *sound = jass_checkhandle(j, 1, "sound");
    bool kill_when_done = jass_checkboolean(j, 2);
    bool fade = jass_checkboolean(j, 3);
    if (!sound) return 0;
    if (sound->ambient) {
        G_SetAmbientLoop(sound->soundIndex, false);
        sound->started = false;
    } else {
        G_StopScriptSound(j, sound, kill_when_done, fade);
    }
    return 0;
}
uint32_t KillSoundWhenDone(jass_t *j) {
    gsound_t *sound = jass_checkhandle(j, 1, "sound");
    if (sound) G_KillScriptSoundWhenDone(j, sound);
    return 0;
}
uint32_t SetMusicVolume(jass_t *j) {
    G_MusicSetVolume(jass_checkinteger(j, 1));
    return 0;
}
uint32_t SetMusicPlayPosition(jass_t *j) {
    G_MusicSetPosition(jass_checkinteger(j, 1));
    return 0;
}
uint32_t SetThematicMusicVolume(jass_t *j) {
    G_MusicSetThematicVolume(jass_checkinteger(j, 1));
    return 0;
}
uint32_t SetThematicMusicPlayPosition(jass_t *j) {
    G_MusicSetThematicPosition(jass_checkinteger(j, 1));
    return 0;
}
uint32_t PlayMusic(jass_t *j) {
    G_MusicPlay(jass_checkstring(j, 1), 0, 0);
    return 0;
}
uint32_t PlayMusicEx(jass_t *j) {
    cstring_t musicName = jass_checkstring(j, 1);
    int32_t frommsecs = jass_checkinteger(j, 2);
    int32_t fadeinmsecs = jass_checkinteger(j, 3);
    G_MusicPlay(musicName, MAX(0, frommsecs), MAX(0, fadeinmsecs));
    return 0;
}
uint32_t SetMapMusic(jass_t *j) {
    cstring_t musicName = jass_checkstring(j, 1);
    bool random = jass_checkboolean(j, 2);
    int32_t index = jass_checkinteger(j, 3);
    G_MusicSetMap(musicName, random, index);
    return 0;
}
uint32_t ClearMapMusic(jass_t *j) {
    G_MusicClearMap();
    return 0;
}
uint32_t PlayThematicMusic(jass_t *j) {
    G_MusicPlayThematic(jass_checkstring(j, 1), 0);
    return 0;
}
uint32_t PlayThematicMusicEx(jass_t *j) {
    cstring_t musicFileName = jass_checkstring(j, 1);
    int32_t frommsecs = jass_checkinteger(j, 2);
    G_MusicPlayThematic(musicFileName, MAX(0, frommsecs));
    return 0;
}
uint32_t EndThematicMusic(jass_t *j) {
    G_MusicEndThematic();
    return 0;
}
uint32_t StopMusic(jass_t *j) {
    G_MusicStop(jass_checkboolean(j, 1));
    return 0;
}
uint32_t ResumeMusic(jass_t *j) {
    G_MusicResume();
    return 0;
}
uint32_t SetSoundDuration(jass_t *j) {
    gsound_t *soundHandle = jass_checkhandle(j, 1, "sound");
    if (soundHandle) soundHandle->duration = jass_checkinteger(j, 2);
    return 0;
}
uint32_t GetSoundDuration(jass_t *j) {
    return jass_pushinteger(j, G_JassSoundLength(jass_checkhandle(j, 1, "sound")));
}
uint32_t GetSoundFileDuration(jass_t *j) {
    return jass_pushinteger(j, G_SoundFileDuration(jass_checkstring(j, 1)));
}
uint32_t VolumeGroupSetVolume(jass_t *j) {
    int32_t const *group = jass_checkhandle(j, 1, "volumegroup");
    float const scale = jass_checknumber(j, 2);
    if (group) G_VolumeGroupSetVolume(*group, scale);
    return 0;
}
uint32_t VolumeGroupReset(jass_t *j) {
    G_VolumeGroupReset();
    return 0;
}
uint32_t GetSoundIsPlaying(jass_t *j) {
    return jass_pushboolean(j, G_ScriptSoundIsPlaying(j, jass_checkhandle(j, 1, "sound")));
}
/* 1.29.2 reads true for 50 to 200 ms on the first StartSound of a cold file while its local async loader reads it
 * (#1836). Open Work Work preloads map sounds during registration and decodes mid-game sounds synchronously on the
 * client, so the shared game module never enters an async loading state; neither a fixed delay nor a listener's mixer
 * receipt drives shared JASS. */
uint32_t GetSoundIsLoading(jass_t *j) {
    (void)jass_checkhandle(j, 1, "sound");
    return jass_pushboolean(j, 0);
}
uint32_t RegisterStackedSound(jass_t *j) {
    //handle_t soundHandle = jass_checkhandle(j, 1, "sound");
    //bool byPosition = jass_checkboolean(j, 2);
    //float rectwidth = jass_checknumber(j, 3);
    //float rectheight = jass_checknumber(j, 4);
    return 0;
}
uint32_t UnregisterStackedSound(jass_t *j) {
    //handle_t soundHandle = jass_checkhandle(j, 1, "sound");
    //bool byPosition = jass_checkboolean(j, 2);
    //float rectwidth = jass_checknumber(j, 3);
    //float rectheight = jass_checknumber(j, 4);
    return 0;
}
