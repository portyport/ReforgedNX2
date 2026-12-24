#include "g_local.h"
#include "g_unitrow.h"
#include "jass/jass.h"
#include "audio/ability_sound.h"
#include "audio/sound_handle.h"
#include "audio/script_playback.h"
#include "units/script_order.h"

static soundPolicy_t sound_index_policy[MAX_SOUNDS];
static int32_t sound_index_length[MAX_SOUNDS]; /* the file's length in ms + 1, read once per map; 0 not read yet */
static UnitAckSounds_t const *sound_index_row[MAX_SOUNDS];
static uint8_t sound_index_variant[MAX_SOUNDS]; /* which of the row's files */
static uint16_t sound_index_last[MAX_PLAYERS][MAX_SOUNDS];

void G_AcceptSoundVariant(int index, uint32_t owner) {
    if (index <= 0 || index >= MAX_SOUNDS || owner >= MAX_PLAYERS || !sound_index_row[index]) return;
    FOR_LOOP(i, MAX_SOUNDS)
        if (sound_index_row[i] == sound_index_row[index]) sound_index_last[owner][i] = index;
}

bool G_SoundVariantIsLast(int index, uint32_t owner) {
    return index > 0 && index < MAX_SOUNDS && owner < MAX_PLAYERS && sound_index_last[owner][index] == index;
}

static float sound_index_volume[MAX_SOUNDS];
static uint8_t sound_index_volume_valid[MAX_SOUNDS];



void G_ResetSoundPresentationState(void) {
    memset(sound_index_policy, 0, sizeof(sound_index_policy));
    memset(sound_index_row, 0, sizeof(sound_index_row));
    memset(sound_index_last, 0, sizeof(sound_index_last));
    memset(sound_index_volume, 0, sizeof(sound_index_volume));
    memset(sound_index_volume_valid, 0, sizeof(sound_index_volume_valid));
    memset(sound_index_length, 0, sizeof(sound_index_length));
    G_ResetScriptPlayback();
}

/* GetSoundDuration answered only what SetSoundDuration wrote, 0 for a sound that never called it; 1.29.2 answers
 * the file's length and never reads the set value back (#1838). The set value still times TriggerWaitForSound. */
int32_t G_JassSoundLength(handle_t handle) {
    gsound_t const *state = handle;
    bool const indexed = state && state->soundIndex > 0 && state->soundIndex < MAX_SOUNDS;
    int32_t ms;

    if (!state) return 0;
    if (indexed && sound_index_length[state->soundIndex]) ms = sound_index_length[state->soundIndex] - 1;
    else ms = G_SoundFileDuration(state->fileName);
    if (indexed) sound_index_length[state->soundIndex] = ms + 1;
    /* An unmeasured case: a sound whose file has no length (missing, or a MIDI label) answers what the script set,
     * 0 if nothing; 1.29.2 read 0 for a missing file that set none. */
    return ms ? ms : (int32_t)state->duration;
}

float G_SoundIndexVolume(int sound_index) {
    if (sound_index > 0 && sound_index < MAX_SOUNDS && sound_index_volume_valid[sound_index])
        return sound_index_volume[sound_index];
    return 1.0f;
}

/* Every frame, after the entities ran: each loop's s.sound_damp from its sound row's Volume, whoever set s.sound, so
 * the client plays ambience, doodad, movement and spell loops at their authored level (a sound with no row at full). */
void G_UpdateLoopVolumes(void) {
    FOR_LOOP(i, globals.num_edicts) {
        edict_t *ent = g_edicts + i;
        if (ent->inuse) ent->s.sound_damp = ent->s.sound ? (uint8_t)(255 - lrintf(G_SoundIndexVolume(ent->s.sound) * 255)) : 0;
    }
}

void G_JassSoundRuntimeInit(handle_t handle) {
    gsound_t *state = handle;
    if (!state) return;
    state->volume = 1.0f;
    state->start_time = 0;
    state->started = false;
    state->position = (vec3_t){ 0 };
    state->attached_entity = -1;
    state->attached_spawn_time = 0;
    state->has_position = false;
}

void G_JassSoundMarkStarted(handle_t handle) {
    gsound_t *state = handle;
    if (!state) return;
    state->start_time = G_Time();
    state->started = true;
}

/* GetSoundIsPlaying answered false for every sound; 1.29.2 answers true from StartSound until the file's length has
 * passed, a looping sound until StopSound, and never for a missing file. The game owns this from the handle: the
 * client's mixer is not asked. 1.29.2 kept reading true about 0.3 s past the length (GoodJob.wav, 2548 ms, 0 at
 * +2.85 s), not modelled. */
bool G_JassSoundIsPlaying(handle_t handle) {
    gsound_t const *state = handle;
    int32_t length;

    if (!state || !state->started || !state->soundIndex) return false;
    length = G_JassSoundLength(handle);
    return length > 0 && (state->looping || G_Time() - state->start_time < (uint32_t)length);
}

uint32_t G_JassSoundRemainingDuration(handle_t handle) {
    gsound_t *state = handle;
    uint32_t elapsed;

    if (!state) return 0;
    if (!state->started) return state->duration;
    elapsed = G_Time() - state->start_time;
    return elapsed < state->duration ? state->duration - elapsed : 0;
}

void G_JassSoundSetVolume(handle_t handle, float volume) {
    gsound_t *state = handle;
    if (state) state->volume = MAX(0.0f, MIN(volume, 1.0f));
}

void G_JassSoundSetPosition(handle_t handle, vec3_t const *position) {
    gsound_t *state = handle;
    if (!state || !position) return;
    state->position = *position;
    state->attached_entity = -1;
    state->attached_spawn_time = 0;
    state->has_position = true;
}

void G_JassSoundAttach(handle_t handle, edict_t *unit) {
    gsound_t *state = handle;
    if (!state) return;
    state->attached_entity = unit ? (int32_t)unit->s.number : -1;
    state->attached_spawn_time = unit ? unit->spawn_time : 0;
    state->has_position = false;
}

void G_JassSoundPlayback(handle_t handle, jassSoundPlayback_t *playback) {
    gsound_t *state = handle;

    if (!playback) return;
    *playback = (jassSoundPlayback_t){ .volume = 1.0f };
    if (!state) return;
    playback->volume = state->volume;
    if (state->attached_entity >= 0 && (uint32_t)state->attached_entity < globals.num_edicts) {
        edict_t *unit = globals.edicts + state->attached_entity;
        if (unit->inuse && unit->spawn_time == state->attached_spawn_time) {
            playback->origin = unit->s.origin;
            playback->emitter = unit;
            playback->positioned = true;
            return;
        }
    }
    if (state->has_position) {
        playback->origin = state->position;
        playback->positioned = true;
    }
}

/* The variant-th non-empty entry of a FileNames list and its length, or NULL past the last with *count set to how
 * many there are. An empty entry is no file: 1.29.2's UnitCombatSounds.slk ends every MetalHeavy* list with a comma,
 * which counted as a fourth variant and played the bare directory (nothing) on about one heavy hit in four. */
static cstring_t G_SoundRowEntry(cstring_t list, uint32_t variant, int *length, uint32_t *count) {
    uint32_t n = 0;
    for (cstring_t p = list; p && *p;) {
        cstring_t comma = strchr(p, ',');
        int const len = comma ? (int)(comma - p) : (int)strlen(p);
        if (len && n++ == variant) return *length = len, p;
        p = comma ? comma + 1 : p + len;
    }
    if (count) *count = n;
    return NULL;
}

/* Resolve one authored file from a Warcraft sound-data row. */
static uint32_t G_SoundRowVariantCount(UnitAckSounds_t const *row) {
    uint32_t count = 0;
    int length;
    if (row) G_SoundRowEntry(row->FileNames, UINT32_MAX, &length, &count);
    return count;
}

static bool G_SoundRowVariantPath(UnitAckSounds_t const *row, uint32_t variant,
                                  string_t path, size_t path_size) {
    cstring_t chosen;
    char file[256];
    int length;

    if (!path || !path_size || !row || !(chosen = G_SoundRowEntry(row->FileNames, variant, &length, NULL)))
        return false;
    snprintf(file, sizeof(file), "%.*s", length, chosen);
    if (row->DirectoryBase && row->DirectoryBase[0]) {
        size_t n = strlen(row->DirectoryBase);
        snprintf(path, path_size, "%s%s%s", row->DirectoryBase,
                 row->DirectoryBase[n - 1] == '\\' || row->DirectoryBase[n - 1] == '/'
                     ? "" : "\\",
                 file);
    } else {
        snprintf(path, path_size, "%s", file);
    }
    return true;
}

/* The Sound options' volume bus follows the row's catalog: DialogSounds.slk holds every campaign transmission and
 * cinematic line (speech), UISounds.slk the interface's clicks, errors and alerts. Other rows play as effects. */
static uint16_t G_SoundRowBus(UnitAckSounds_t const *row) {
    if (row >= g_DialogSounds && row < g_DialogSounds + g_DialogSoundsCount) return SOUND_VOICE;
    return row >= g_UISounds && row < g_UISounds + g_UISoundsCount ? SOUND_INTERFACE : 0;
}

#define SOUND_ROW_SCALED (1u << 16) // past the policy's 16 flag bits; SCALEPRIORITY: a later variant has more priority

/* The words of a sound row's Flags, with what each does here (0: nothing). The first 18 are 1.29.2's own, in its
 * table's order (Warcraft III.exe at 0xe911c8). */
static struct { cstring_t name; uint32_t flag; } const sound_flag_words[] = {
    { "WANT3D", 0 },
    { "CHANNELFULLPREEMPT", SOUND_CHANNEL_PREEMPT },
    { "CHANNELFULLPREEMPTOLDEST", SOUND_CHANNEL_OLDEST },
    { "LISTFULLPREEMPT", SOUND_LIST_PREEMPT },
    { "LISTFULLPREEMPTOLDEST", SOUND_LIST_OLDEST },
    { "NODUPLICATES", SOUND_NO_DUPLICATES },
    { "DUPLICATEPREEMPT", SOUND_DUPLICATE_PREEMPT },
    { "NODUPEUSERNAMES", SOUND_NO_DUPLICATE_USERS },
    { "DUPUSERNAMEPREEMPT", SOUND_USER_PREEMPT },
    { "SCALEPRIORITY", SOUND_ROW_SCALED },
    { "NOECHODELAY", 0 },
    { "RANDOMPITCH", 0 },
    { "ZOOMEDINONLY", 0 },
    { "DYNAMICOCCLUSION", 0 },
    { "IGNOREUSERNAME", SOUND_IGNORE_USER },
    { "INGAMEONLY", 0 },
    { "CINEMATICSONLY", 0 },
    { "DONOTATTENUATE2D", 0 },
    /* Its own rows have these too, which are none of the 18 and name no flag there either (#2927). */
    { "LOOPING", 0 },
    /* 3.0.1's rows: every hit sound, every Hero's lines, and a bare 0 for none. */
    { "RANDOMVOLUME", 0 },
    { "DIALOG", 0 },
    { "0", 0 },
    { "CHANNELFULLPREEMPT|LISTFULLPREEMPT", 0 },
    { "CHANNELFULLPREEMPT|LISTFULLPREEMPT|LOOPING", 0 },
};

/* A row's Flags. 1.29.2 ends a word at a blank or a comma, never at a '|', and compares it whatever its case
 * (0x5bfb00). This ended it at the comma alone and dropped every word it did not know without a line in the log. */
static uint32_t G_SoundRowFlags(UnitAckSounds_t const *row) {
    static cstring_t const breaks = " ,\r\t\n";
    uint32_t flags = 0;
    for (cstring_t word = row->Flags ? row->Flags : ""; *(word += strspn(word, breaks));) {
        size_t const len = strcspn(word, breaks);
        bool known = false;
        FOR_LOOP(i, sizeof(sound_flag_words) / sizeof(*sound_flag_words)) {
            if (strlen(sound_flag_words[i].name) != len || strncasecmp(word, sound_flag_words[i].name, len)) continue;
            flags |= sound_flag_words[i].flag;
            known = true;
        }
        if (!known) fprintf(stderr, "WC3 sound %s: unknown flag '%.*s'\n", row->name, (int)len, word);
        word += len;
    }
    return flags;
}

/* Default channel budgets recovered at 6fab5ec8 (1.27.1.7085). These are
 * game policy, not mixer constants. SLK Channel is a numeric string. */
static soundPolicy_t G_SoundRowPolicy(UnitAckSounds_t const *row, uint32_t variant) {
    static uint8_t const limits[] = {16,3,3,3,3,8,2,3,5,3,3,8,1,6,2,2};
    soundPolicy_t policy = { .priority = (uint32_t)MAX(0, row->Priority), .max_total = 24, .max_duplicates = 4,
        .flags = G_SoundRowBus(row) };
    char *end;
    long channel = row->Channel && row->Channel[0] ? strtol(row->Channel, &end, 10) : 0;
    if (channel < 0 || channel >= sizeof(limits) || (row->Channel && row->Channel[0] && *end)) {
        fprintf(stderr, "WC3 sound %s: invalid Channel '%s'\n", row->name, row->Channel);
        return (soundPolicy_t){0};
    }
    policy.group = channel;
    policy.max_channel = limits[channel];
    uint32_t const flags = G_SoundRowFlags(row);
    policy.flags |= (uint16_t)flags;
    if (flags & SOUND_ROW_SCALED) policy.priority += variant;
    return policy;
}

soundPolicy_t const *G_SoundIndexPolicy(int index) {
    return index > 0 && index < MAX_SOUNDS && sound_index_policy[index].max_total ? &sound_index_policy[index] : NULL;
}

void G_PlaySound(vec3_t const *origin, edict_t *ent, int channel, int index, float volume, float attenuation, float timeofs) {
    soundPolicy_t const *registered = G_SoundIndexPolicy(index);
    uint32_t request = ent && ent->sound && ent->sound->pending == index && (channel & CHAN_OWNER) ? G_UnitResponseRequest(ent, index) : 0;
    if (registered || request) {
        /* Raw response paths have no authored row; retain generic capacity rules. */
        soundPolicy_t policy = registered ? *registered : (soundPolicy_t){ .priority = SOUND_PRIORITY(channel),
            .max_channel = 24, .max_total = 24, .max_duplicates = 4 };
        policy.request = request;
        /* Retail passes the unit pointer as username; an entity number is its
         * process-independent equivalent on our wire. Spatial origin is separate. */
        policy.user = ent ? ent->s.number : 0;
        if (ent && (channel & CHAN_OWNER) && (channel & 7) == CHAN_VOICE) policy.cooldown_ms = 250;
        if (request) policy.flags |= SOUND_RESPONSE; /* Options, Sound, Unit Responses lets its player mute it */
        /* A reply plays on the machine whose click or order asked for it (#1391); it is played a frame later, when no
         * machine acts, so it reached both machines of a shared seat. What the game sends next reaches every view. */
        int32_t const view = G_UnitResponseView(request);
        edict_t *const owner = view >= 0 ? G_GetPlayerEntityByNumber(ent->s.player) : NULL;
        int32_t const was = owner ? G_ClientActingView(owner->client) : -1;
        if (owner) gi.UnicastView(owner, view);
        GI_EmitSound(&gi, origin, ent, channel, index, volume, attenuation, timeofs, &policy);
        if (owner) gi.UnicastView(owner, was);
    } else GI_EmitSound(&gi, origin, ent, channel, index, volume, attenuation, timeofs, NULL);
}

/* Register metadata only. Mixer events time unit responses, so reading entire files here for durations
 * duplicated the client's audio reads during map load. */
static int G_RegisterSoundRowVariant(UnitAckSounds_t const *row, uint32_t variant) {
    char path[512];
    int sound;

    if (!G_SoundRowVariantPath(row, variant, path, sizeof(path))) return 0;
    soundPolicy_t policy = G_SoundRowPolicy(row, variant);
    if (!policy.max_total) return 0;
    char alias[256];
    if (snprintf(alias, sizeof(alias), "%s#%u", row->name, (unsigned)variant) >= sizeof(alias)) {
        fprintf(stderr, "WC3 sound alias too long: %s\n", row->name);
        return 0;
    }
    sound = GI_SoundIndexAlias(&gi, path, alias);
    if (sound > 0 && sound < MAX_SOUNDS) {
        sound_index_policy[sound] = policy;
        sound_index_row[sound] = row;
        sound_index_variant[sound] = (uint8_t)variant;
        /* Channel 8 UI cues match the measured script curve at 80 and 105. Linear gain made the upkeep
         * ring and completion announcements too loud by different amounts (#2437, #2415). */
        sound_index_volume[sound] = (policy.flags & SOUND_INTERFACE) && policy.group == 8
            ? G_JassSoundGainForVolume(lroundf(row->Volume))
            : MAX(0.0f, MIN(1.0f, row->Volume / 127.0f));
        sound_index_volume_valid[sound] = true;
    }
    return sound;
}

/* The file of a sound that a row registered, until the next call; NULL for any other. */
cstring_t G_SoundIndexFile(int index) {
    static char path[512];
    UnitAckSounds_t const *row = index > 0 && index < MAX_SOUNDS ? sound_index_row[index] : NULL;
    return row && G_SoundRowVariantPath(row, sound_index_variant[index], path, sizeof(path)) ? path : NULL;
}

/* Register one random authored file from a Warcraft sound-data row. */
static int G_RegisterSoundRow(UnitAckSounds_t const *row) {
    uint32_t count = G_SoundRowVariantCount(row);
    return count ? G_RegisterSoundRowVariant(row, (uint32_t)(G_Rand() % count)) : 0;
}

uint32_t G_UnitAckSoundVariantCount(cstring_t label, cstring_t suffix) {
    char key[128];
    if (!label || !label[0] || !suffix) return 0;
    snprintf(key, sizeof(key), "%s%s", label, suffix);
    return G_SoundRowVariantCount(G_UnitAckSound(key));
}

int G_UnitAckSoundVariantIndex(cstring_t label, cstring_t suffix, uint32_t variant) {
    char key[128];
    if (!label || !label[0] || !suffix) return 0;
    snprintf(key, sizeof(key), "%s%s", label, suffix);
    return G_RegisterSoundRowVariant(G_UnitAckSound(key), variant);
}

uint32_t G_UnitCombatSoundVariantCount(cstring_t key) {
    return G_SoundRowVariantCount(G_UnitCombatSound(key));
}

int G_UnitCombatSoundVariantIndex(cstring_t key, uint32_t variant) {
    return G_RegisterSoundRowVariant(G_UnitCombatSound(key), variant);
}

bool G_SoundLabelDescriptor(cstring_t alias, string_t path, size_t path_size,
                            int *sound_index, float *volume) {
    UnitAckSounds_t const *row = G_KeyedSound(alias);

    if (sound_index) *sound_index = 0;
    if (volume) *volume = 1.0f;
    if (!row || !row->name || !row->name[0]) return false;
    if (volume) *volume = MAX(0.0f, MIN(1.0f, row->Volume / 127.0f));
    if (!path) return true;
    if (!path_size || !G_SoundRowVariantPath(row, 0, path, path_size)) return false;
    if (sound_index) *sound_index = G_RegisterSoundRowVariant(row, 0);
    return true;
}

int G_SoundLabelIndex(cstring_t alias) {
    UnitAckSounds_t const *row = G_KeyedSound(alias);
    return row ? G_RegisterSoundRowVariant(row, 0) : 0;
}

/* Numeric indexes can name a different sound after load. The creation label distinguishes even identical files. */
int G_ResolveScriptSoundSource(gsound_t const *sound, float *base_rate) {
    *base_rate = 1.0f;
    if (!sound->creationLabel[0])
        return sound->fileName[0] ? GI_SoundIndex(&gi, sound->fileName) : 0;
    UnitAckSounds_t const *row = G_KeyedSound(sound->creationLabel);
    if (!row) {
        fprintf(stderr, "WC3 sound: missing creation label '%s'\n", sound->creationLabel);
        return 0;
    }
    if (isfinite(row->Pitch) && row->Pitch > 0) *base_rate = row->Pitch;
    return G_RegisterSoundRowVariant(row, 0);
}

/* SetSoundParamsFromLabel gives a map's sound file (CreateSound) its label row's playback rules, bus included: World
 * Editor writes every campaign line as CreateSound of the .mp3 and SetSoundParamsFromLabel of its DialogSounds row.
 * A file another row already registered keeps that row's rules. */
void G_SoundIndexTakeLabel(int index, cstring_t alias) {
    UnitAckSounds_t const *row = G_KeyedSound(alias);
    if (index <= 0 || index >= MAX_SOUNDS || !row || sound_index_policy[index].max_total) return;
    sound_index_policy[index] = G_SoundRowPolicy(row, 0);
}

/* CreateMIDISound's label is an AmbientMusic.slk row (retail 1.29 plays its .wav, not MIDISounds.slk's .mid). */
int G_AmbientMusicIndex(cstring_t label) {
    UnitAckSounds_t const *row = G_AmbientMusic(label);
    if (!row) fprintf(stderr, "WC3 sound: CreateMIDISound label '%s' is not in AmbientMusic.slk\n", label ? label : "");
    return row ? G_RegisterSoundRowVariant(row, 0) : 0;
}

/* The map's day or night ambience (Blizzard.j's SetAmbientDaySound and DNC triggers start and stop CreateMIDISound
 * sounds) is the loop of one model-less world entity, on the ambient bus and heard everywhere; the snapshot sends it to
 * every player (G_SnapshotCanSeeEntity, G_IsSnapshotPriorityEntity). It is found by its flags, so a save needs no
 * reference to it. Stopping a sound that is not the one playing leaves the loop alone: dusk stops the day, then
 * starts the night, and SetAmbientDaySound stops an old day sound while the night plays. */
void G_SetAmbientLoop(int index, bool play) {
    edict_t *ent = NULL;
    if (index <= 0 || index >= MAX_SOUNDS) return;
    FILTER_EDICTS(e, e->inuse && (e->s.flags & EF_SOUND_EVERYWHERE)) { ent = e; break; }
    if (!play) {
        if (ent && ent->s.sound == index) ent->s.sound = 0;
        return;
    }
    if (!ent && !(ent = G_Spawn())) return;
    ent->s.flags |= EF_SOUND_AMBIENT | EF_SOUND_EVERYWHERE;
    ent->s.sound = (uint16_t)index;
}

/* MovementSoundLabel's loop plays while the unit holds its Walk pose, which s_move.c gives only to a step it takes
 * (G_SetUnitAnimation calls this on every pose). It never takes or clears a slot another loop holds: a building's
 * construction loop, an Ancient's while it is built. */
void G_SetMovementLoopSound(edict_t *unit, bool walking) {
    uint16_t loop = unit && unit->sound ? unit->sound->movement : 0;
    if (!loop) return;
    if (unit->svflags & SVF_DEADMONSTER) walking = false;
    if (walking && !unit->s.sound) unit->s.sound = loop;
    else if (!walking && unit->s.sound == loop) unit->s.sound = 0;
}

void G_SetConstructionLoopSound(edict_t *building, bool active) {
    UnitProfile_t const *profile;
    cstring_t alias;
    int sound;

    if (!building) return;
    building->s.sound = 0;
    if (!active) return;
    profile = building->data.UnitProfile;
    alias = profile ? profile->buildingSoundLabel : NULL;
    if (!W3_AssetPath(alias)) return;
    sound = G_SoundLabelIndex(alias);
    if (sound > 0 && sound < MAX_SOUNDS) building->s.sound = (uint16_t)sound;
}

/* Ability sounds are simulation-triggered presentation. Pick the first authored
 * variant on the server rather than consuming gameplay G_Rand(); presentation
 * variant randomization can move client-side without perturbing simulation RNG. */
static int G_RegisterAbilitySoundRow(UnitAckSounds_t const *row) {
    return G_RegisterSoundRowVariant(row, 0);
}

static int G_RegisterUISound(cstring_t alias) {
    UnitAckSounds_t const *row;

    if (!alias || !alias[0]) return 0;
    row = G_UISound(alias);
    return G_RegisterSoundRow(row);
}

int G_UISoundIndex(cstring_t alias) {
    return G_RegisterUISound(alias);
}

static bool G_HasAbilitySoundField(cstring_t value, bool authored) {
    return value && (authored || (*value && strcmp(value, "-") && strcmp(value, "_")));
}

static cstring_t G_FindAbilitySoundLabel(uint32_t ability_id, bool looped, bool authored) {
    char classname[5];
    cstring_t field = looped ? "Effectsoundlooped" : "Effectsound";
    cstring_t value;
    AbilityData_t const *ability;
    AbilityBuffData_t const *buff;

    if (!ability_id) return NULL;
    memcpy(classname, &ability_id, 4);
    classname[4] = '\0';
    value = FindConfigValue(classname, field);
    if (G_HasAbilitySoundField(value, authored)) return value;

    ability = G_AbilityData(ability_id);
    if (ability->code && ability->code != ability_id) {
        memcpy(classname, &ability->code, 4);
        classname[4] = '\0';
        value = FindConfigValue(classname, field);
        if (G_HasAbilitySoundField(value, authored)) return value;
    }

    /* Effect objects such as Blizzard's EfctID live in AbilityBuffData.slk. */
    buff = G_AbilityBuffData(ability_id);
    if (buff->id == ability_id) {
        value = looped ? buff->effectSoundLooped : buff->effectSound;
        if (G_HasAbilitySoundField(value, authored)) return value;
        if (buff->code && buff->code != ability_id) {
            AbilityBuffData_t const *base = G_AbilityBuffData(buff->code);
            if (base->id == buff->code) {
                value = looped ? base->effectSoundLooped : base->effectSound;
                if (G_HasAbilitySoundField(value, authored)) return value;
            }
        }
    }
    return NULL;
}

/* A native reads the authored field itself. An explicit empty field is different from an absent field. */
cstring_t G_AbilitySoundLabel(uint32_t ability_id, bool looped) {
    return G_FindAbilitySoundLabel(ability_id, looped, true);
}

int G_AbilityEffectSoundIndex(uint32_t ability_id, bool looped) {
    cstring_t alias = G_FindAbilitySoundLabel(ability_id, looped, false);
    return alias ? G_RegisterAbilitySoundRow(G_AbilitySound(alias)) : 0;
}

/* The entity flags an ability's Effectsoundlooped asks for: a row of AmbienceSounds.slk (creep sleep's
 * CreepSleepSnoreLoop) is on 1.29.2's ambient volume group (muting it silenced the snore, #756), so its loop plays on
 * the ambient bus. */
uint32_t G_AbilityLoopSoundFlags(uint32_t ability_id) {
    cstring_t alias = G_FindAbilitySoundLabel(ability_id, true, false);
    UnitAckSounds_t const *row = alias ? G_AbilitySound(alias) : NULL;
    return row && row >= g_AmbienceSounds && row < g_AmbienceSounds + g_AmbienceSoundsCount ? EF_SOUND_AMBIENT : 0;
}

void G_PlayAbilityEffectSound(uint32_t ability_id, vec2_t const *point) {
    cstring_t alias = G_FindAbilitySoundLabel(ability_id, false, false);
    UnitAckSounds_t const *row = alias ? G_AbilitySound(alias) : NULL;
    int sound = row ? G_RegisterAbilitySoundRow(row) : 0;
    /* The cast path played this cast's one-shot at its effect (issue #603); its handler's call would be a second. */
    if (sound && point && !G_CastEffectSoundPlayed(ability_id)) {
        vec3_t origin = { point->x, point->y, CM_GetHeightAtPoint(point->x, point->y) };
        float volume = MAX(0.0f, MIN(1.0f, row->Volume / 127.0f));
        G_PlaySound(&origin, NULL, CHAN_RELIABLE, sound, volume, 1.0f, 0.0f);
    }
}


static cstring_t G_ArmorSoundSuffix(edict_t const *target) {
    int32_t armor;

    if (!target) return NULL;
    if (G_IsDestructable(target)) armor = target->data.DestructableData->armor;
    else if (G_IsItem(target)) armor = target->data.ItemData->armor;
    else if (target->data.UnitUI) armor = target->data.UnitUI->armorType;
    else return NULL;
    switch (armor) {
    case 1: return "Flesh";
    case 2: return "Metal";
    case 3: return "Wood";
    case 4: return "Ethereal";
    case 5: return "Stone";
    default: return NULL;
    }
}

void G_PlayCombatImpactSound(edict_t *attacker, edict_t *target) {
    UnitAckSounds_t const *row;
    cstring_t weapon, armor;
    char key[128];
    int sound;
    float volume;

    if (!attacker || !target || !attacker->data.UnitWeapons) return;
    weapon = attacker->data.UnitWeapons->attack1.weaponSound;
    armor = G_ArmorSoundSuffix(target);
    if (!weapon || !weapon[0] || weapon[0] == '_' || !armor) return;
    snprintf(key, sizeof(key), "%s%s", weapon, armor);
    row = G_UnitCombatSound(key);
    sound = G_RegisterSoundRow(row);
    if (!sound) return;
    volume = G_SoundIndexVolume(sound);
    G_PlaySound(NULL, target, CHAN_WEAPON, sound, volume, 1.0f, 0.0f);
}

void G_PlayUISoundForPlayer(edict_t *clent, cstring_t alias) {
    int sound;

    /* UI sounds use the reliable owner-only sound packet and remain non-positional. */
    if (!clent || !clent->client || !clent->client->connected || !alias || !alias[0]) return;
    sound = G_RegisterUISound(alias);
    if (sound) G_PlaySound(NULL, clent, CHAN_OWNER | CHAN_RELIABLE, sound, G_SoundIndexVolume(sound), 0.0f, 0.0f);
}

static void G_PlayCommandErrorSound(edict_t *clent, cstring_t error_key) {
    gameClient_t *client;
    cstring_t alias;
    char skin_key[128];

    if (!clent || !(client = clent->client) || !error_key || !error_key[0]) return;
    snprintf(skin_key, sizeof(skin_key), "%sSound", error_key);
    alias = Theme_PlayerString(client, skin_key, NULL);
    if (!alias || !alias[0]) alias = "InterfaceError";
    G_PlayUISoundForPlayer(clent, alias);
}

/* CommandStrings [Errors] owns Warcraft's player-facing command failures.
 * Most entries are a single localized string; the handful of race-specific
 * entries (notably Nofood) store Human, Orc, Undead, Night Elf variants as a
 * comma-separated value. Keep simulation callers on the external error key so
 * text and the matching <Key>Sound skin lookup cannot drift apart. */
static uint32_t G_CommandErrorRaceIndex(gameClient_t const *client) {
    if (!client) return 0;
    switch (client->ps.race) {
    case kPlayerRaceHuman: return 0;
    case kPlayerRaceOrc: return 1;
    case kPlayerRaceUndead: return 2;
    case kPlayerRaceNightElf: return 3;
    default: return 0;
    }
}

cstring_t G_ResolveCommandErrorText(gameClient_t const *client, cstring_t error_key) {
    static char selected[4][MAX_GAMECACHE_STRING];
    static uint32_t cursor;
    char *out = selected[cursor++ & 3];
    cstring_t value;
    uint32_t wanted, index = 0;

    if (!error_key || !error_key[0]) return NULL;
    /* A map's war3mapSkin.txt [Errors] replaces the stock text (Castle Fight's Nofood); this read only the stock. */
    if (!(value = G_MapSkinText("Errors", error_key))) value = FindConfigValue("Errors", error_key);
    if (!value || !value[0]) return NULL;
    if (!strchr(value, ',')) return G_LevelString(value);

    wanted = G_CommandErrorRaceIndex(client);
    while (*value) {
        cstring_t begin, end;
        size_t length;
        while (*value == ',' || isspace((unsigned char)*value)) value++;
        begin = value;
        while (*value && *value != ',') value++;
        end = value;
        while (end > begin && isspace((unsigned char)end[-1])) end--;
        if (index++ == wanted) {
            length = MIN((size_t)(end - begin), sizeof(selected[0]) - 1);
            memcpy(out, begin, length);
            out[length] = '\0';
            return G_LevelString(out);
        }
        if (*value == ',') value++;
    }
    return NULL;
}

void G_ShowCommandErrorKey(edict_t *clent, cstring_t error_key, cstring_t fallback) {
    cstring_t text;

    if (G_ScriptOrderActive() || !clent || !clent->client || !error_key || !error_key[0]) return;
    text = G_ResolveCommandErrorText(clent->client, error_key);
    if (!text || !text[0]) text = fallback;
    if (text && text[0]) G_ShowCommandNotificationText(clent, text);
    G_PlayCommandErrorSound(clent, error_key);
}

void G_ShowCommandErrorText(edict_t *clent, cstring_t text) {
    if (G_ScriptOrderActive() || !clent || !text || !text[0]) return;
    /* Plain text remains available for engine-specific failures that do not
     * have a Warcraft CommandStrings key. Known Warcraft failures must call
     * G_ShowCommandErrorKey directly so simulation reasons are never recovered
     * by reverse-matching localized English. */
    G_ShowCommandNotificationText(clent, text);
    G_PlayUISoundForPlayer(clent, "InterfaceError");
}

void G_QueueReadySound(edict_t *ent) {
    if (!ent || !ent->sound || !ent->sound->num_ready) return;
    ent->sound->owner_pending = ent->sound->ready[G_Rand() % ent->sound->num_ready];
}

void G_QueueOwnerSoundAlias(edict_t *ent, cstring_t alias) {
    int sound;

    if (!ent || ent->s.player >= MAX_PLAYERS || !alias || !alias[0]) return;
    sound = G_RegisterUISound(alias);
    if (sound) { G_InitSounds(ent); ent->sound->owner_pending = sound; }
}

void G_QueueOwnerUISound(edict_t *ent, cstring_t skin_key) {
    gameClient_t *client;
    cstring_t alias;

    if (!ent || !skin_key || ent->s.player >= MAX_PLAYERS) return;
    client = G_GetPlayerClientByNumber(ent->s.player);
    if (!client || client->ps.number != ent->s.player) return;
    alias = Theme_PlayerString(client, skin_key, NULL);
    if (!alias || !alias[0]) return;
    G_QueueOwnerSoundAlias(ent, alias);
}
