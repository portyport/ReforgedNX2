#ifndef AUDIO_VOLUME_GROUPS_H
#define AUDIO_VOLUME_GROUPS_H

#include "server/game.h"

/* Zero-initialized losses give full gain to each group. */
typedef struct {
    float music_loss;
    uint8_t ui_loss;
    uint8_t ambient_loss;
    uint8_t effect_loss[5]; /* movement, units, combat, spells and fire */
} wc3VolumeGroups_t;

void G_AudioForRecipients(void (*callback)(gameClient_t *client, void *context), void *context);
edict_t *G_AudioRecipientEntity(gameClient_t *client);
void G_MusicSyncVolume(gameClient_t *client);
void G_VolumeGroupSyncClient(gameClient_t *client);
void G_VolumeGroupLoop(gameClient_t const *viewer, entityState_t *state);
void G_VolumeGroupSetVolume(int32_t group, float scale);
void G_VolumeGroupReset(void);

#endif
