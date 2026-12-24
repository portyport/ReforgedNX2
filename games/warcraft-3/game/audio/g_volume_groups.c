#include "g_local.h"
#include "audio/sound_handle.h"
#include "jass/jass.h"

enum {
    WC3_VOLUME_GROUP_UI = 4, WC3_VOLUME_GROUP_MUSIC = 5, WC3_VOLUME_GROUP_AMBIENT = 6,
    WC3_VOLUME_GROUP_FIRE = 7
};

/* Saved effect slots in common.j order, skipping the three existing buses. Only SLK channels with
 * an isolated mute in 1.29.2 belong here. Raw handles have no policy, even after SetSoundChannel. */
static struct {
    uint8_t group, first, last;
} const effect_groups[] = {
    {0, 9, 9}, /* HumanKnightMovement */
    {1, 1, 4}, /* FootmanWhat, YesAttack, Yes and Ready */
    {2, 5, 5}, /* MetalHeavyBashFlesh */
    {3, 11, 11}, /* HolyBolt. BlizzardWave on 13 did not mute. */
    {WC3_VOLUME_GROUP_FIRE, 14, 14}, /* HumanFireSmall */
};

typedef struct {
    int32_t group;
    float scale;
} volumeGroupChange_t;

void G_AudioForRecipients(void (*callback)(gameClient_t *client, void *context), void *context) {
    if (currentplayer) {
        gameClient_t *client = PLAYER_CLIENT(currentplayer);
        if (client) callback(client, context);
        return;
    }
    FOR_LOOP(i, game.max_clients) callback(game.clients + i, context);
}

edict_t *G_AudioRecipientEntity(gameClient_t *client) {
    if (!client || !client->connected) return NULL;
    return G_GetPlayerEntityByNumber(client->ps.number);
}

static void G_VolumeGroupWriteBus(gameClient_t *client, int32_t bus, uint8_t loss) {
    edict_t *recipient = G_AudioRecipientEntity(client);
    if (!recipient) return;

    gi.Write(PF_BYTE, &(int32_t){ svc_sound_bus_gain });
    gi.Write(PF_BYTE, &(int32_t){ bus });
    gi.Write(PF_BYTE, &(int32_t){ UINT8_MAX - loss });
    gi.unicast(recipient);
}

/* The four unit responses have distinct admission budgets but share one script control. */
static void G_SendEffectGain(gameClient_t *client, unsigned slot) {
    for (int channel = effect_groups[slot].first; channel <= effect_groups[slot].last; channel++)
        G_VolumeGroupWriteBus(client, S_BUS_COUNT + channel, client->volume_groups.effect_loss[slot]);
}

void G_VolumeGroupSyncClient(gameClient_t *client) {
    G_VolumeGroupWriteBus(client, S_BUS_INTERFACE, client->volume_groups.ui_loss);
    G_VolumeGroupWriteBus(client, S_BUS_AMBIENT, client->volume_groups.ambient_loss);
    FOR_LOOP(i, sizeof(effect_groups) / sizeof(effect_groups[0])) G_SendEffectGain(client, i);
}

/* Snapshot loops have no one-shot policy packet. Scale only the viewer's copy of the authored volume. */
void G_VolumeGroupLoop(gameClient_t const *viewer, entityState_t *state) {
    soundPolicy_t const *policy = G_SoundIndexPolicy(state->sound);
    if (!policy) return;
    FOR_LOOP(i, sizeof(effect_groups) / sizeof(effect_groups[0])) {
        if (policy->group < effect_groups[i].first || policy->group > effect_groups[i].last) continue;
        uint8_t const gain = UINT8_MAX - viewer->volume_groups.effect_loss[i];
        state->sound_damp = 255 - ((255 - state->sound_damp) * gain + 127) / 255;
        return;
    }
}

/* Interpolate the measured quarter steps. The quieter movement and fire rows have distinct curves. */
static uint8_t G_GroupLoss(int32_t group, float scale) {
    static uint8_t const ambient[] = { 0, 21, 64, 128, 255 };
    static uint8_t const movement[] = { 0, 85, 85, 170, 255 };
    static uint8_t const fire[] = { 0, 33, 77, 143, 255 };
    uint8_t const *gain;
    switch (group) {
    case 0: gain = movement; break;
    case WC3_VOLUME_GROUP_FIRE: gain = fire; break;
    case WC3_VOLUME_GROUP_AMBIENT: gain = ambient; break;
    default: return UINT8_MAX - lroundf(UINT8_MAX * G_JassSoundGainForVolume(lroundf(127 * scale)));
    }
    float const step = scale * 4;
    unsigned const lower = MIN((unsigned)step, 3u);
    return UINT8_MAX - lroundf(gain[lower] + (step - lower) * (gain[lower + 1] - gain[lower]));
}

static void G_VolumeGroupUpdateClient(gameClient_t *client, void *context) {
    volumeGroupChange_t const *change = context;
    if (change->group == WC3_VOLUME_GROUP_MUSIC) {
        client->volume_groups.music_loss = 1.0f - change->scale;
        G_MusicSyncVolume(client);
    } else if (change->group == WC3_VOLUME_GROUP_AMBIENT) {
        client->volume_groups.ambient_loss = G_GroupLoss(change->group, change->scale);
        G_VolumeGroupWriteBus(client, S_BUS_AMBIENT, client->volume_groups.ambient_loss);
    } else if (change->group == WC3_VOLUME_GROUP_UI) {
        client->volume_groups.ui_loss = G_GroupLoss(change->group, change->scale);
        G_VolumeGroupWriteBus(client, S_BUS_INTERFACE, client->volume_groups.ui_loss);
    } else {
        FOR_LOOP(i, sizeof(effect_groups) / sizeof(effect_groups[0])) {
            if (change->group != effect_groups[i].group) continue;
            client->volume_groups.effect_loss[i] = G_GroupLoss(change->group, change->scale);
            G_SendEffectGain(client, i);
            return;
        }
    }
}

void G_VolumeGroupSetVolume(int32_t group, float scale) {
    if (group < 0 || group > WC3_VOLUME_GROUP_FIRE || !isfinite(scale)) return;
    volumeGroupChange_t change = { group, MAX(0.0f, MIN(scale, 1.0f)) };
    G_AudioForRecipients(G_VolumeGroupUpdateClient, &change);
}

static void G_VolumeGroupResetClient(gameClient_t *client, void *context) {
    client->volume_groups = (wc3VolumeGroups_t){0};
    G_MusicSyncVolume(client);
    G_VolumeGroupSyncClient(client);
}

void G_VolumeGroupReset(void) {
    G_AudioForRecipients(G_VolumeGroupResetClient, NULL);
}
